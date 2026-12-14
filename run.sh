#!/bin/sh
# Corre o ossim e a(s) application, cada um com o output para um .log.
# (Para o dia a dia usa o ./correr.sh, que chama este script e organiza o resultado.)
#
#   ./run.sh [argumentos do ossim] --scen ficheiro.csv [--scen ficheiro2.csv ...]
#
# Todos os argumentos que nao sao --scen sao passados ao ossim (ver ./build/ossim --help).
# Cria ossim-<datetime>.log e basic-<datetime>.log na pasta atual.
# Com varios --scen, as aplicacoes correm em SIMULTANEO (uma por ficheiro).
# BUILD_DIR (por omissao: build ou cmake-build-debug) indica onde estao os binarios.

usage() {
    cat <<USAGE
Uso: $0 [argumentos do ossim] --scen ficheiro.csv [--scen ficheiro2.csv ...]

Arranca o ossim, corre uma application por cada --scen (em simultaneo), mostra as
threads do ossim, termina o ossim no fim e guarda o output em:
  ossim-<data-hora>.log   output do simulador (inclui a linha "stats" e as threads)
  basic-<data-hora>.log   output da(s) aplicacao(oes)

Opcoes:
  --scen FICHEIRO     perfil .csv de uma aplicacao (obrigatorio; pode repetir)
  --cores N           nº de cores = threads core_worker   (omissao: 1)
  --sched ALGO        FIFO | RR | MLFQ                    (omissao: FIFO)
  --slice MS          time-slice do RR e do MLFQ          (omissao: 500)
  --vm ALGO           FIFO | RANDOM | LRU | NRU | CLOCK   (omissao: FIFO)
  --vpages N          paginas virtuais por processo       (omissao: 16)
  --pframes N         frames fisicas                      (omissao: 10)
  --threshold N       frames livres minimas; 0 = expulsa so na falta (omissao: 3)
  --quiet             desliga os traces de cada acesso a memoria
  --seed N            semente do RANDOM (reprodutivel)
  -h, --help          mostra esta ajuda

Qualquer outro argumento e passado tal e qual ao ossim.
Variavel BUILD_DIR: pasta dos binarios (omissao: build ou cmake-build-debug).

Exemplos:
  $0 --cores 2 --sched RR --slice 300 --scen scenarios/tp3/rr/A.csv --scen scenarios/tp3/rr/B.csv
  $0 --cores 2 --sched MLFQ --vm LRU --pframes 6 --threshold 0 --scen a.csv --scen b.csv
  $0 --pframes 3 --threshold 0 --vm FIFO --scen scenarios/tp2/t00_infografico.csv
USAGE
}

[ $# -eq 0 ] && { usage; exit 0; }

# Separa --scen FICHEIRO (guardados em SCENS) dos restantes argumentos (para o ossim).
SCENS=""
n=$#
while [ $n -gt 0 ]; do
    a="$1"; shift; n=$((n - 1))
    case "$a" in
        -h|--help) usage; exit 0 ;;
        --scen)
            [ $n -gt 0 ] || { echo "Erro: --scen precisa de um ficheiro." >&2; usage >&2; exit 1; }
            SCENS="$SCENS $1"; shift; n=$((n - 1)) ;;
        *) set -- "$@" "$a" ;;   # fica para o ossim (rodado para o fim da lista)
    esac
done
# Os argumentos do ossim ficaram em "$@".
[ -n "$SCENS" ] || { echo "Erro: indique pelo menos um --scen ficheiro.csv." >&2; usage >&2; exit 1; }
for f in $SCENS; do
    [ -f "$f" ] || { echo "Erro: ficheiro nao encontrado: $f" >&2; exit 1; }
done

if [ -z "$BUILD_DIR" ]; then
    for d in build cmake-build-debug; do
        [ -x "$d/ossim" ] && [ -x "$d/application" ] && BUILD_DIR="$d" && break
    done
fi
if [ -z "$BUILD_DIR" ] || [ ! -x "$BUILD_DIR/ossim" ] || [ ! -x "$BUILD_DIR/application" ]; then
    echo "Nao encontrei ossim e application compilados (build/ ou cmake-build-debug/)." >&2
    echo "Compile os dois alvos primeiro (ver README.md)." >&2
    exit 1
fi

# OUT_DIR (usado pelo correr.sh): os logs vao para essa pasta com nomes fixos
if [ -n "$OUT_DIR" ]; then
    mkdir -p "$OUT_DIR"
    OSSIM_LOG="$OUT_DIR/ossim.log"
    APP_LOG="$OUT_DIR/aplicacoes.log"
    : > "$APP_LOG"
else
    STAMP=$(date +%Y%m%d-%H%M%S)
    OSSIM_LOG="ossim-$STAMP.log"
    APP_LOG="basic-$STAMP.log"
fi

# Se ficou um socket de uma execucao anterior, apaga-o (senao o ciclo abaixo nao espera pelo novo).
rm -f /tmp/scheduler.sock

"$BUILD_DIR/ossim" "$@" > "$OSSIM_LOG" 2>&1 &
OSSIM_PID=$!

# Espera que o ossim crie o socket (ou falhe a arrancar).
i=0
while [ ! -S /tmp/scheduler.sock ]; do
    if ! kill -0 "$OSSIM_PID" 2>/dev/null; then
        echo "O ossim terminou ao arrancar; ver $OSSIM_LOG" >&2
        cat "$OSSIM_LOG" >&2
        exit 1
    fi
    i=$((i + 1))
    [ $i -gt 50 ] && { echo "Timeout a esperar pelo ossim" >&2; kill "$OSSIM_PID"; exit 1; }
    sleep 0.1
done

echo "ossim:       $BUILD_DIR/ossim $*  ->  $OSSIM_LOG"
echo "application:$SCENS  ->  $APP_LOG"

# Uma application por ficheiro, em simultaneo; todas escrevem em $APP_LOG.
# Guarda os PIDs das aplicações: com o dash (/bin/sh do Debian/DOLOS), "wait $(jobs -p ...)"
# corria numa subshell, ficava vazio e o wait esperava também pelo ossim (nunca terminava).
APP_PIDS=""
for f in $SCENS; do
    "$BUILD_DIR/application" "$f" >> "$APP_LOG" 2>&1 &
    APP_PIDS="$APP_PIDS $!"
done

# Threads do ossim, vistas pelo kernel: o mesmo PID, um TID por thread (nome dado por pthread_setname_np).
sleep 0.2
THREADS="Threads do processo ossim (PID $OSSIM_PID), vistas pelo Linux em /proc/$OSSIM_PID/task:
  TID      NOME"
for t in /proc/"$OSSIM_PID"/task/*; do
    [ -r "$t/comm" ] && THREADS="$THREADS
  $(printf '%-8s %s' "$(basename "$t")" "$(cat "$t/comm")")"
done
echo "$THREADS"

wait $APP_PIDS

# Pequena pausa para o ossim imprimir os totais e termina-o (Ctrl-C).
sleep 0.5
kill -INT "$OSSIM_PID" 2>/dev/null
wait "$OSSIM_PID" 2>/dev/null
printf '\n%s\n' "$THREADS" >> "$OSSIM_LOG"

echo "Concluido."
grep -a -A1 "stats" "$OSSIM_LOG" | grep -v "^--$" | tail -2
grep -a "^Application" "$APP_LOG"
grep -a -A20 "^Utilização dos cores" "$OSSIM_LOG" | grep -a "CORE\|Total"
