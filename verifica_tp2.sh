#!/bin/sh
# Regressão: os cenários do TP2 (uma aplicação) têm de dar EXATAMENTE os mesmos totais de
# memória que no TP2, com qualquer escalonador e qualquer nº de cores.
# (Com uma só aplicação, os bursts chegam um de cada vez: o escalonador e os cores mudam
#  QUANDO e ONDE o burst corre, mas não a ordem dos acessos à memória.)
#
# Uso (na raiz do projeto):
#   ./verifica_tp2.sh                 3 escalonadores × cores 1 e 2 × 5 algoritmos (demora ~8 min)
#   ./verifica_tp2.sh MLFQ 2          só um escalonador e um nº de cores (~1,5 min)
#
# Esperado: scenarios/tp2/esperado_tp2.txt (o resultados.csv entregue no TP2).
# Saída:    resultados/verifica_tp2.csv e, no fim, o nº de diferenças (tem de ser 0).
SCHEDS="${1:-FIFO RR MLFQ}"
CORES="${2:-1 2}"
ALGOS="FIFO LRU NRU CLOCK RANDOM"   # RANDOM com --seed 1
ESP=scenarios/tp2/esperado_tp2.txt     # (CSV com os totais do TP2)
mkdir -p resultados
OUT=resultados/verifica_tp2.csv

echo "sched,cores,cenario,parametros,algoritmo,seed,obtido(acessos/faltas/swap_in/swap_out),esperado,igual" > "$OUT"
total=0; erros=0

corre() {   # $1 sched, $2 cores, $3 cenário, $4 parâmetros, $5 algoritmo
    seed=""; extra=""
    [ "$5" = RANDOM ] && seed=1 && extra="--seed 1"
    ./run.sh --cores "$2" --sched "$1" --slice 50 $4 --vm "$5" $extra --quiet \
        --scen "scenarios/tp2/$3.csv" > /dev/null 2>&1
    log=$(ls -t ossim-*.log | head -1)
    obt=$(grep -a " stats:" "$log" | tail -1 |
          sed 's/.*accesses=\([0-9]*\) faults=\([0-9]*\) swap-in=\([0-9]*\) swap-out=\([0-9]*\).*/\1\/\2\/\3\/\4/')
    rm -f "$log" basic-*.log
    esp=$(grep "^$3,$4,$5,$seed," "$ESP" | head -1 | awk -F, '{print $5"/"$6"/"$7"/"$8}')
    igual=sim; [ "$obt" = "$esp" ] || { igual=NAO; erros=$((erros + 1)); }
    total=$((total + 1))
    echo "$1,$2,$3,$4,$5,$seed,$obt,$esp,$igual" >> "$OUT"
    printf '  %-5s %s core(s)  %-16s %-27s %-6s obtido %-12s esperado %-12s %s\n' \
        "$1" "$2" "$3" "$4" "$5" "$obt" "$esp" "$igual"
}

for s in $SCHEDS; do
  for c in $CORES; do
    for a in $ALGOS; do
      corre "$s" "$c" t00_infografico "--pframes 3 --threshold 0" "$a"
      corre "$s" "$c" t01_slides      "--pframes 3 --threshold 0" "$a"
      corre "$s" "$c" t02_belady      "--pframes 3 --threshold 0" "$a"
      corre "$s" "$c" t02_belady      "--pframes 4 --threshold 0" "$a"
      corre "$s" "$c" t03_localidade  "--pframes 4 --threshold 0" "$a"
      corre "$s" "$c" t04_loop        "--pframes 4 --threshold 0" "$a"
      corre "$s" "$c" t05_sujas       "--pframes 4 --threshold 0" "$a"
      corre "$s" "$c" t06_clock       "--pframes 4 --threshold 0" "$a"
      corre "$s" "$c" t08_misto       "--pframes 20 --threshold 4" "$a"
    done
  done
done

echo
echo "$total execuções, $erros diferenças em relação ao TP2 (ver $OUT)"
[ "$erros" -eq 0 ]
