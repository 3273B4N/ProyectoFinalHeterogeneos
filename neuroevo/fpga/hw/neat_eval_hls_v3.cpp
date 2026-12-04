#include "neat_eval_hls.h"

#ifdef __VITIS_HLS__
#include "hls_math.h"
static data_t exp_fn(data_t x) { return hls::exp(x); }
#else
#include <cmath>
static data_t exp_fn(data_t x) { return std::exp(x); }
#endif

#ifndef MAX_LAYERS
#define MAX_LAYERS 64
#endif
#ifndef ACC_LAT
#define ACC_LAT 8  // latencia de la suma float, se sube para controlar el pipeline (que se a II=1) en caso de que vitis sintetice un pipeline mayor
#endif
#define LANES NUM_LANES

static data_t sigmoid_exact(data_t x) {
#pragma HLS INLINE
  return (data_t)1 / ((data_t)1 + exp_fn(-x));
}

extern "C" {

void neat_eval_hls(const int32_t* nodeOff, const int32_t* connOff,
                   const int32_t* layer, const int32_t* src, const int32_t* dst,
                   const data_t* w, const data_t* inputs, data_t* outputs,
                   int nGenomes, int nSamples, int nIn, int nOut) {

#pragma HLS INTERFACE m_axi port=nodeOff offset=slave bundle=gmem0 depth=16
#pragma HLS INTERFACE m_axi port=connOff offset=slave bundle=gmem1 depth=16
#pragma HLS INTERFACE m_axi port=layer   offset=slave bundle=gmem2 depth=1024
#pragma HLS INTERFACE m_axi port=src     offset=slave bundle=gmem3 depth=8192
#pragma HLS INTERFACE m_axi port=dst     offset=slave bundle=gmem4 depth=8192
#pragma HLS INTERFACE m_axi port=w       offset=slave bundle=gmem5 depth=8192
#pragma HLS INTERFACE m_axi port=inputs  offset=slave bundle=gmem6 depth=8192
#pragma HLS INTERFACE m_axi port=outputs offset=slave bundle=gmem7 depth=8192
#pragma HLS INTERFACE s_axilite port=nodeOff  bundle=control
#pragma HLS INTERFACE s_axilite port=connOff  bundle=control
#pragma HLS INTERFACE s_axilite port=layer    bundle=control
#pragma HLS INTERFACE s_axilite port=src      bundle=control
#pragma HLS INTERFACE s_axilite port=dst      bundle=control
#pragma HLS INTERFACE s_axilite port=w        bundle=control
#pragma HLS INTERFACE s_axilite port=inputs   bundle=control
#pragma HLS INTERFACE s_axilite port=outputs  bundle=control
#pragma HLS INTERFACE s_axilite port=nGenomes bundle=control
#pragma HLS INTERFACE s_axilite port=nSamples bundle=control
#pragma HLS INTERFACE s_axilite port=nIn      bundle=control
#pragma HLS INTERFACE s_axilite port=nOut     bundle=control
#pragma HLS INTERFACE s_axilite port=return   bundle=control

  // Red en BRAM, conexiones agrupadas por nodo destino 
  int16_t c_src[MAX_CONNS];       // origen de cada conexion
  data_t  c_w[MAX_CONNS];         // peso de cada conexion
  int32_t c_ini[MAX_NODES + 1];   // donde empiezan las conexiones de cada nodo
  int32_t pos[MAX_NODES];         // puntero de escritura por nodo
  int32_t grado[MAX_NODES];       // conexiones de entrada por nodo
  int32_t capa_nodo[MAX_NODES];
  int16_t orden[MAX_NODES];       // nodos que no son entrada son ordenados por capa
  int32_t cnt_capa[MAX_LAYERS + 1];

  // Valor de cada nodo para cada imagen
  data_t val[LANES][MAX_NODES];
#pragma HLS ARRAY_PARTITION variable=val complete dim=1

  GENOMAS:
  for (int g = 0; g < nGenomes; g++) {
    const int base_nodos = nodeOff[g];
    const int n_nodos    = nodeOff[g + 1] - base_nodos;
    const int base_conn  = connOff[g];
    const int n_conns    = connOff[g + 1] - base_conn;

    // Si no cabe en BRAM devuelve ceros por lo que el host debe revisar el tamaño antes
    bool cabe = !(n_nodos > MAX_NODES || n_conns > MAX_CONNS || n_nodos <= nIn + 1);
    int capa_salida = 0;
    if (cabe) {
      capa_salida = layer[base_nodos + nIn + 1];
      if (capa_salida < 1 || capa_salida >= MAX_LAYERS) cabe = false;
    }
    if (!cabe) {
      for (int i = 0; i < nSamples * nOut; i++) {
#pragma HLS PIPELINE II=1
        outputs[(g * nSamples) * nOut + i] = 0;
      }
      continue;
    }

    //Capa de cada nodo
    CARGA_NODOS:
    for (int n = 0; n < n_nodos; n++) {
#pragma HLS PIPELINE II=1
      capa_nodo[n] = layer[base_nodos + n];
    }

    // Grado de entrada por nodo, solo se tomane en cuenta conexiones feed-forward validas
    INIT_GRADO:
    for (int n = 0; n < n_nodos; n++) {
#pragma HLS PIPELINE II=1
      grado[n] = 0;
    }
    CUENTA_CONEXIONES:
    for (int c = 0; c < n_conns; c++) {
#pragma HLS PIPELINE
      int s = src[base_conn + c] - base_nodos;
      int d = dst[base_conn + c] - base_nodos;
      bool valida = (s >= 0) && (s < n_nodos) && (d > nIn) && (d < n_nodos);
      if (valida && capa_nodo[s] < capa_nodo[d]) grado[d] = grado[d] + 1;
    }

    // 3. Offsets por nodo destino
    c_ini[0] = 0;
    PREFIJO_NODOS:
    for (int n = 0; n < n_nodos; n++) {
#pragma HLS PIPELINE
      c_ini[n + 1] = c_ini[n] + grado[n];
      pos[n] = c_ini[n];
    }

    // ordenamiento de conexiones
    ORDENA_CONEXIONES:
    for (int c = 0; c < n_conns; c++) {
#pragma HLS PIPELINE
      int s = src[base_conn + c] - base_nodos;
      int d = dst[base_conn + c] - base_nodos;
      data_t wv = w[base_conn + c];
      bool valida = (s >= 0) && (s < n_nodos) && (d > nIn) && (d < n_nodos);
      if (valida && capa_nodo[s] < capa_nodo[d]) {
        int q = pos[d];
        c_src[q] = (int16_t)s;
        c_w[q]   = wv;
        pos[d]   = q + 1;
      }
    }

    // se ordenan los nodos que no son de entrada por capas
    INIT_CAPAS:
    for (int l = 0; l <= MAX_LAYERS; l++) {
#pragma HLS PIPELINE II=1
      cnt_capa[l] = 0;
    }
    CUENTA_CAPAS:
    for (int n = nIn + 1; n < n_nodos; n++) {
#pragma HLS PIPELINE
      int l = capa_nodo[n];
      if (l >= 1 && l <= capa_salida) cnt_capa[l] = cnt_capa[l] + 1;
    }
    int suma_capas = 0;
    PREFIJO_CAPAS:
    for (int l = 1; l <= capa_salida; l++) {
#pragma HLS PIPELINE
      int c = cnt_capa[l];
      cnt_capa[l] = suma_capas;
      suma_capas += c;
    }
    const int n_orden = suma_capas;
    ORDENA_NODOS:
    for (int n = nIn + 1; n < n_nodos; n++) {
#pragma HLS PIPELINE
      int l = capa_nodo[n];
      if (l >= 1 && l <= capa_salida) {
        int q = cnt_capa[l];
        orden[q] = (int16_t)n;
        cnt_capa[l] = q + 1;
      }
    }

    // se cargan valores iniciales como el bias=1
    INIT_VALS:
    for (int n = 0; n < n_nodos; n++) {
#pragma HLS PIPELINE II=1
      for (int p = 0; p < LANES; p++) {
#pragma HLS UNROLL
        val[p][n] = (n == 0) ? (data_t)1 : (data_t)0;
      }
    }

    // Imagenes en bloques de LANES
    IMAGENES:
    for (int m0 = 0; m0 < nSamples; m0 += LANES) {
      int n_img = nSamples - m0;
      if (n_img > LANES) n_img = LANES;

      // Entradas del bloque 
      const int total_ent = n_img * nIn;
      const int base_ent  = m0 * nIn;
      int i_img = 0, i_ent = 0;
      CARGA_IMAGENES:
      for (int i = 0; i < total_ent; i++) {
#pragma HLS PIPELINE II=1
        val[i_img][i_ent + 1] = inputs[base_ent + i];
        i_ent++;
        if (i_ent == nIn) { i_ent = 0; i_img++; }
      }


      NODOS:
      for (int k = 0; k < n_orden; k++) {
        const int n  = orden[k];
        const int eb = c_ini[n];
        const int ee = c_ini[n + 1];

        data_t acc[LANES][ACC_LAT];  // sumas parciales para esconder la latencia del add
#pragma HLS ARRAY_PARTITION variable=acc complete dim=0
        for (int p = 0; p < LANES; p++) {
#pragma HLS UNROLL
          for (int j = 0; j < ACC_LAT; j++) {
#pragma HLS UNROLL
            acc[p][j] = 0;
          }
        }

        ACUMULA:
        for (int e = eb; e < ee; e++) {
#pragma HLS PIPELINE II=1
#pragma HLS LOOP_TRIPCOUNT min=1 max=6144 avg=200
          const int    s  = c_src[e];
          const data_t wv = c_w[e];
          for (int p = 0; p < LANES; p++) {
#pragma HLS UNROLL
            data_t prod = wv * val[p][s];
            data_t suma = acc[p][ACC_LAT - 1] + prod;
            for (int j = ACC_LAT - 1; j > 0; j--) {
#pragma HLS UNROLL
              acc[p][j] = acc[p][j - 1];
            }
            acc[p][0] = suma;
          }
        }

        // Juntar las sumas parciales de cada lane
        data_t total[LANES];
#pragma HLS ARRAY_PARTITION variable=total complete dim=1
        REDUCE:
        for (int p = 0; p < LANES; p++) {
#pragma HLS UNROLL
          data_t t = 0;
          for (int j = 0; j < ACC_LAT; j++) t += acc[p][j];
          total[p] = t;
        }

        // Sigmoide
        ACTIVACION:
        for (int p = 0; p < LANES; p++) {
#pragma HLS PIPELINE II=1
          val[p][n] = sigmoid_exact(total[p]);
        }
      }

      // Salidas 
      const int total_sal = n_img * nOut;
      const int base_sal  = ((g * nSamples) + m0) * nOut;
      int i_img_s = 0, i_sal = 0;
      SALIDAS:
      for (int i = 0; i < total_sal; i++) {
#pragma HLS PIPELINE II=1
        outputs[base_sal + i] = val[i_img_s][nIn + 1 + i_sal];
        i_sal++;
        if (i_sal == nOut) { i_sal = 0; i_img_s++; }
      }
    }
  }
}

}
