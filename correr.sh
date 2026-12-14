#!/bin/sh
# correr.sh — corre UM cenário e mostra o resultado arrumado em 4 partes:
#   1. THREADS   2. ESCALONAMENTO   3. MEMÓRIA   4. TOTAIS
#
#   ./correr.sh <cenário> [escalonador] [memória] [cores] [opções do ossim]
#
# Sem argumentos mostra a ajuda e a lista de cenários.
# O resultado fica em resultados/<cenário>/<ESCALONADOR>-<MEMÓRIA>-<N>cores/:
#   relatorio.txt   o que aparece no ecrã
#   ossim.log       log completo do simulador
#   aplicacoes.log  output das aplicações
#
# SILENCIOSO=1 ./correr.sh ...   não imprime o relatório (usado pelo tabela.sh)

cd "$(dirname "$0")" || exit 1

# ---------------------------------------------------------------- ajuda
lista_cenarios() {
    for f in scenarios/basico.csv scenarios/tp2/*.csv scenarios/tp3/*/; do
        [ -e "$f" ] || continue
        if [ -d "$f" ]; then primeiro=$(ls "$f"*.csv | head -1); n=$(ls "$f"*.csv | wc -l)
        else primeiro=$f; n=1; fi
        nome=$(basename "$f" .csv)
        desc=$(head -1 "$primeiro" | sed 's/^# *[^ ]* - //' | tr -d '\r')
        params=$(grep -h '^# parametros:' "$primeiro" | head -1 | sed 's/^# parametros: *//' | tr -d '\r')
        printf '  %-16s %d app(s)  %s\n' "$nome" "$n" "$desc"
        printf '  %-16s           [%s]\n' "" "$params"
    done
}

ajuda() {
    cat <<'TXT'
COMO CORRER
  ./correr.sh <cenário> [escalonador] [memória] [cores] [opções]

  escalonador  FIFO | RR | MLFQ                  memória  FIFO | RANDOM | LRU | NRU | CLOCK
  cores        nº de cores (omissão: 2)          -        = usa o valor do cenário
  opções       --pframes N  --threshold N  --slice MS  --seed N  --quiet
               (ganham aos parâmetros do cenário)

  <cenário> pode ser:
    um nome da lista abaixo                      ./correr.sh memoria RR LRU
    uma sequência de páginas (1 aplicação)       ./correr.sh 1,2,3,4,1,2,5 - LRU --pframes 3
    um ficheiro .csv (1 aplicação)               ./correr.sh meu.csv RR CLOCK
    uma pasta com .csv (1 aplicação por ficheiro, todas em simultâneo)
                                                 ./correr.sh minha_pasta MLFQ NRU 2

TABELA com todas as combinações (3 escalonadores × 5 algoritmos de memória):
  ./tabela.sh <cenário> [cores] [opções]         ./tabela.sh memoria

CENÁRIOS (entre [ ] os parâmetros que cada um já traz)
TXT
    lista_cenarios
    cat <<'TXT'

EXEMPLOS
  ./correr.sh paralelo - - 1        e depois   ./correr.sh paralelo - - 2   (1 core vs 2 cores)
  ./correr.sh rr                    RR com 3 tarefas em 2 cores
  ./correr.sh mlfq                  MLFQ (BATCH + 2 interativos, 1 core)
  ./correr.sh t01 - LRU             sequência dos slides com LRU
  ./correr.sh t02 - FIFO --pframes 4     anomalia de Belady com 4 frames

Resultado: no ecrã e em resultados/<cenário>/<ESC>-<MEM>-<N>cores/relatorio.txt
TXT
}

[ $# -ge 1 ] || { ajuda; exit 0; }
case "$1" in -h|--help|ajuda) ajuda; exit 0 ;; esac

# ---------------------------------------------------------------- argumentos
CEN="$1"; shift
SCHED=""; VM=""; CORES=""
for slot in sched vm cores; do
    [ $# -gt 0 ] || break
    case "$1" in --*) break ;; esac          # a partir de --opção é tudo para o ossim
    v=$(echo "$1" | tr '[:lower:]' '[:upper:]'); shift
    [ "$v" = "-" ] && continue
    case $slot in
        sched) case "$v" in FIFO|RR|MLFQ) SCHED=$v ;;
                   *) echo "Escalonador inválido: $v (FIFO, RR ou MLFQ)" >&2; exit 1 ;; esac ;;
        vm)    case "$v" in FIFO|RANDOM|LRU|NRU|CLOCK) VM=$v ;;
                   *) echo "Memória inválida: $v (FIFO, RANDOM, LRU, NRU ou CLOCK)" >&2; exit 1 ;; esac ;;
        cores) case "$v" in *[!0-9]*|'') echo "Cores inválido: $v" >&2; exit 1 ;; esac; CORES=$v ;;
    esac
done
# "$@" = opções extra para o ossim

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

# ---------------------------------------------------------------- cenário → ficheiros .csv
if echo "$CEN" | grep -Eq '^-?[0-9]+(,-?[0-9]+)*$'; then
    NOME=sequencia
    { echo "# sequencia - sequencia de paginas dada na linha de comandos"
      echo "# parametros: --pframes 3 --threshold 0"
      echo "100,0,0,[$CEN]"; } > "$TMP/sequencia.csv"
    FICHEIROS="$TMP/sequencia.csv"
else
    ALVO=""
    if [ -e "$CEN" ]; then
        ALVO="$CEN"
    else
        ALVO=$(find scenarios \( -type d -o -name '*.csv' \) -name "$CEN*" | sort | head -1)
    fi
    [ -n "$ALVO" ] || { echo "Cenário não encontrado: $CEN   (./correr.sh sem argumentos mostra a lista)" >&2; exit 1; }
    if [ -d "$ALVO" ]; then
        FICHEIROS=$(ls "$ALVO"/*.csv 2>/dev/null)
        [ -n "$FICHEIROS" ] || { echo "A pasta $ALVO não tem ficheiros .csv" >&2; exit 1; }
    else
        FICHEIROS="$ALVO"
    fi
    NOME=$(basename "$ALVO" .csv)
fi
PRIMEIRO=$(echo "$FICHEIROS" | head -1)
PARAMS=$(grep -h '^# parametros:' "$PRIMEIRO" | head -1 | sed 's/^# parametros://' | tr -d '\r')   # tr: aceita .csv com fins de linha do Windows

# cores: o que foi pedido > o do cenário > 2
if [ -z "$CORES" ]; then
    case "$PARAMS $*" in *--cores*) ;; *) CORES=2 ;; esac
fi

SCENS=""
for f in $FICHEIROS; do SCENS="$SCENS --scen $f"; done

# ---------------------------------------------------------------- correr
OUT_DIR="$TMP/out" ./run.sh $PARAMS ${SCHED:+--sched $SCHED} ${VM:+--vm $VM} ${CORES:+--cores $CORES} \
    "$@" $SCENS > "$TMP/run.out" 2>&1
if [ ! -s "$TMP/out/ossim.log" ] || ! grep -q "^OSSIM:" "$TMP/out/ossim.log"; then
    echo "O simulador não arrancou:" >&2; cat "$TMP/run.out" >&2; exit 1
fi

L="$TMP/out/ossim.log"
A="$TMP/out/aplicacoes.log"
CONF=$(grep -a -m1 "^OSSIM:" "$L")
S=$(echo "$CONF" | sed 's/.*scheduler=\([A-Z]*\).*/\1/')
V=$(echo "$CONF" | sed 's/.*eviction=\([A-Z]*\).*/\1/')
C=$(echo "$CONF" | sed 's/.*cores=\([0-9]*\).*/\1/')
DEST="resultados/$NOME/$S-$V-${C}cores"
rm -rf "$DEST"; mkdir -p "$DEST"
mv "$L" "$A" "$DEST/"
L="$DEST/ossim.log"; A="$DEST/aplicacoes.log"

# ---------------------------------------------------------------- relatório
# páginas distintas: em cada aplicação (ficheiro), conta os |nº de página| diferentes
DISTINTAS=0
for f in $FICHEIROS; do
    n=$(grep -v '^#' "$f" | grep -o '\[[^]]*\]' | tr -d '[]' | tr ',' '\n' | sed 's/^ *-*//; s/ *$//' |
        grep -v '^$' | sort -un | wc -l)
    DISTINTAS=$((DISTINTAS + n))
done

APPS=""
for f in $FICHEIROS; do APPS="$APPS $(basename "$f" .csv)"; done

relatorio() {
    LINHA="════════════════════════════════════════════════════════════════════════════"
    echo "$LINHA"
    echo " CENÁRIO $NOME — $S + $V — $C core(s) — $(echo "$FICHEIROS" | wc -l | tr -d ' ') aplicação(ões)"
    echo " $CONF"
    echo " Aplicações: $(grep -a '^Application' "$A" | sed 's/Application \([^ ]*\) (PID \([0-9]*\)).*/\1 = pid \2/' | sort | paste -sd ',' - | sed 's/,/, /g')"
    echo " Comando: ossim$(echo " $PARAMS ${SCHED:+--sched $SCHED} ${VM:+--vm $VM} ${CORES:+--cores $CORES} $*" | tr -s ' ')"
    echo "$LINHA"

    echo
    echo "1. THREADS DO SIMULADOR (mesmo PID, um TID por thread)"
    echo "────────────────────────────────────────────────────────────────────────────"
    grep -a "\[THREAD\].*a correr" "$L" | sed 's/^\[t=[ 0-9]*\] *\[[A-Z0-9 ]*\] *\[THREAD\] /  /'

    echo
    echo "2. ESCALONAMENTO (decisões por ordem de tempo; [CMD]=command_worker, [BLOCK]=block_worker)"
    echo "────────────────────────────────────────────────────────────────────────────"
    grep -a '^\[t=' "$L" | grep -av '=== burst\|\[THREAD\]\|\[MAIN\]'

    echo
    echo "3. MEMÓRIA ($V)"
    echo "────────────────────────────────────────────────────────────────────────────"
    if grep -aq '=== burst' "$L"; then
        echo "3.1 Acessos de cada burst (o cabeçalho diz o instante e o core)"
        awk '/=== burst/ {m=1; print ""; print; next}
             /^\[t=/ || /^Resumo dos/ || /^Process / || / stats:/ {m=0}
             m && NF {print}' "$L"
        echo
    fi
    if grep -aq '^Resumo dos' "$L"; then
        echo "3.2 Resumo por processo"
        awk '/^Resumo dos/ {m=1; print ""} m {print} /^\(Página/ {m=0}' "$L"
    else
        echo "  (sem acessos à memória)"
    fi

    echo
    echo "4. TOTAIS"
    echo "────────────────────────────────────────────────────────────────────────────"
    echo "Aplicações"
    echo "  Aplicação  PID      Terminou (ms)  Tempo total      CPU  Bloqueada"
    grep -a '^Application' "$A" |
        sed 's/Application \([^ ]*\) (PID \([0-9]*\)) finished at time \([0-9]*\) ms, Elapsed: \([0-9.]*\) seconds, CPU: \([0-9.]*\) seconds, BLOCKED: \([0-9.]*\) seconds/\1 \2 \3 \4 \5 \6/' |
        sort -k3 -n | awk '{printf "  %-10s %-8s %13s %10s s %6s s %8s s\n", $1, $2, $3, $4, $5, $6}'

    echo "Escalonamento ($S)"
    printf '  escolhas: %s | preempções: %s | boosts: %s\n' \
        "$(grep -ac 'escolheu pid' "$L")" "$(grep -ac 'esgotou o time-slice\|preemptado' "$L")" "$(grep -ac 'BOOST' "$L")"

    echo "Memória ($V)"
    ST=$(grep -a ' stats:' "$L" | tail -1)
    if [ -n "$ST" ]; then
        set -- $(echo "$ST" | sed 's/.*accesses=\([0-9]*\) faults=\([0-9]*\) swap-in=\([0-9]*\) swap-out=\([0-9]*\).*/\1 \2 \3 \4/')
        echo "  acessos: $1 | faltas: $2 | swap-in: $3 | swap-out: $4"
        grep -a 'detalhe:' "$L" | tail -1 | sed 's/^ *detalhe: /  /'
        if [ "$2" -eq $(($3 + DISTINTAS)) ]; then ok="✓"; else ok="✗"; fi
        echo "  Verificação: faltas $2 = swap-in $3 + $DISTINTAS páginas distintas $ok"
    else
        echo "  (sem acessos à memória)"
    fi

    echo "Cores"
    awk '/^Utilização dos cores/ {m=1; next} m && /CORE|Total/ {print}' "$L"

    echo
    echo "Ficheiros: $DEST/relatorio.txt | ossim.log (completo) | aplicacoes.log"
}

relatorio "$@" > "$DEST/relatorio.txt"
[ "$SILENCIOSO" = 1 ] || cat "$DEST/relatorio.txt"
echo "Resultados em: $DEST" > "$TMP/dest"; [ "$SILENCIOSO" = 1 ] && cat "$TMP/dest"
exit 0
