#!/bin/sh
# tabela.sh — corre UM cenário com as 15 combinações (3 escalonadores × 5 algoritmos de memória)
# e mostra uma tabela com os resultados de cada uma.
#
#   ./tabela.sh <cenário> [cores] [opções do ossim]
#
#   ./tabela.sh memoria                  3 processos, 2 cores
#   ./tabela.sh t01                      sequência dos slides (1 aplicação)
#   ./tabela.sh 1,2,3,4,1,2,5 2 --pframes 3
#
# O <cenário> aceita o mesmo que o correr.sh (nome, sequência de páginas, .csv ou pasta).
# O RANDOM corre com --seed 1 (resultado reprodutível).
# Tabela guardada em resultados/<cenário>/tabela.txt; cada combinação tem o seu relatório completo
# em resultados/<cenário>/<ESC>-<MEM>-<N>cores/relatorio.txt (igual ao do ./correr.sh).

cd "$(dirname "$0")" || exit 1

if [ $# -lt 1 ] || [ "$1" = "-h" ] || [ "$1" = "--help" ]; then
    sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'
    exit 0
fi

CEN="$1"; shift
CORES="-"
case "$1" in ''|--*) ;; *) CORES="$1"; shift ;; esac
# "$@" = opções extra para o ossim

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
LINHAS="$TMP/linhas"
: > "$LINHAS"

echo "A correr as 15 combinações de '$CEN' (cada uma demora o tempo do cenário)..."
for s in FIFO RR MLFQ; do
    for v in FIFO RANDOM LRU NRU CLOCK; do
        dest=$(SILENCIOSO=1 ./correr.sh "$CEN" "$s" "$v" "$CORES" --seed 1 "$@" | sed -n 's/^Resultados em: //p')
        if [ -z "$dest" ]; then
            echo "Falhou: ./correr.sh $CEN $s $v $CORES $*" >&2
            SILENCIOSO=0 ./correr.sh "$CEN" "$s" "$v" "$CORES" --seed 1 "$@" >&2
            exit 1
        fi
        R="$dest/relatorio.txt"
        mem=$(grep -a '^  acessos:' "$R" | sed 's/.*faltas: \([0-9]*\) | swap-in: \([0-9]*\) | swap-out: \([0-9]*\).*/\1 \2 \3/')
        [ -n "$mem" ] || mem="- - -"
        if   grep -aq 'Verificação:.*✓' "$R"; then ver=ok
        elif grep -aq 'Verificação:' "$R";    then ver=FALHA
        else ver=-; fi
        esc=$(grep -a '^  escolhas:' "$R" | sed 's/.*escolhas: \([0-9]*\) | preempções: \([0-9]*\).*/\1 \2/')
        fim=$(awk '/^  Aplicação  PID/ {m=1; next} m && /^  [^ ]/ && $3 ~ /^[0-9]+$/ {if ($3 > x) x = $3} /^Escalonamento/ {m=0} END {print x}' "$R")
        echo "$s $v $mem $ver $esc $fim" >> "$LINHAS"
        printf '  %-4s + %-6s feito\n' "$s" "$v"
    done
done

# nome da pasta de resultados e configuração (da última execução)
NOMEDIR=$(dirname "$dest")
CONF=$(sed -n '3p' "$R" | sed 's/^ OSSIM: //; s/scheduler=[A-Z]*\( (slice=[0-9]* ms)\)\{0,1\}, //; s/eviction=[A-Z]*, //')
APPS=$(sed -n '4p' "$R" | sed 's/^ //')
MIN=$(awk '$3 != "-" {print $3}' "$LINHAS" | sort -n | head -1)

{
echo "TABELA — cenário $(basename "$NOMEDIR") — $CONF"
echo "$APPS"
echo "RANDOM com --seed 1. * = menos faltas. Verificação: faltas = swap-in + nº de páginas distintas."
echo
echo "Escalonador  Memória │ Faltas  Swap-in  Swap-out │ Verificação │ Escolhas  Preempções │ Fim (ms)"
echo "─────────────────────┼───────────────────────────┼─────────────┼──────────────────────┼─────────"
awk -v min="$MIN" '{
    m = ($3 == min) ? "*" : " ";
    v = ($6 == "ok") ? "✓" : ($6 == "FALHA") ? "✗" : "-";
    printf "%-11s  %-7s │ %5s%s %7s %9s │      %s      │ %8s %11s │ %8s\n", $1, $2, $3, m, $4, $5, v, $7, $8, $9
    if ($2 == "CLOCK" && $1 != "MLFQ") print "─────────────────────┼───────────────────────────┼─────────────┼──────────────────────┼─────────"
}' "$LINHAS"
echo
echo "Relatório completo de cada linha: $NOMEDIR/<ESC>-<MEM>-<N>cores/relatorio.txt"
} > "$NOMEDIR/tabela.txt"

echo
cat "$NOMEDIR/tabela.txt"
