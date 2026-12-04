# CPU de la Kria KV260 (Cortex-A53, 4 núcleos, 1333 MHz fijos)
Config: mnist, cpu, 100 gen, 1000 img, pop 150, semilla 42, 3 repeticiones por punto (tN_rM.log: N hilos, repetición M).

| Hilos | Total (s) | evaluar | T_eval (s) | especiar | cruzar |
|---|---|---|---|---|---|
| 1 | 1785.3 +- 0.3 | 39 % | ~696 | 30 % | 31 % |
| 4 | 886.4 +- 13 | 23 % | ~204 | 61 % | 16 % |

T_eval = porcentaje x total (error de redondeo +-0.5 puntos).
Speedup OpenMP 4 hilos: 2.01x.
FPGA v2_lanes8 (T_eval ~564 s): 1.23x frente a 1 hilo, 0.36x frente a 4 hilos.
