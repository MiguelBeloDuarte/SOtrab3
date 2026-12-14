# Como correr — cábula

## 0. Compilar (uma vez)

```sh
cmake -S . -B build && cmake --build build
chmod +x *.sh
sed -i 's/\r$//' *.sh        # só se der "bad interpreter"
```

## 1. Um cenário → `./correr.sh`

```
./correr.sh <cenário> [escalonador] [memória] [cores] [opções]
```

| Posição | Valores | Se não puseres |
| --- | --- | --- |
| escalonador | `FIFO` `RR` `MLFQ` | o do cenário, ou FIFO |
| memória | `FIFO` `RANDOM` `LRU` `NRU` `CLOCK` | FIFO |
| cores | número | o do cenário, ou 2 |
| opções | `--pframes N` `--threshold N` `--slice MS` `--seed N` `--quiet` | as do cenário |

- `-` numa posição = "deixa o valor por omissão". Exemplo: `./correr.sh t01 - LRU`.
- `./correr.sh` sozinho mostra a ajuda e a **lista de cenários**.

**O que sai** (no ecrã e em `resultados/<cenário>/<ESC>-<MEM>-<N>cores/relatorio.txt`):

1. **THREADS**: as 4 threads com TIDs diferentes do mesmo PID.
2. **ESCALONAMENTO**: cada decisão, por ordem de tempo: quem escolheu quem, fim de slice, preempções, bloqueios.
3. **MEMÓRIA**: cada acesso (HIT/FAULT/EVICT/SWAP) e a tabela "Resumo dos acontecimentos" de cada processo.
4. **TOTAIS**: tempos de cada aplicação; nº de escolhas e preempções; faltas, swap-in e swap-out **com a verificação ✓**; utilização de cada core.

## 2. Todas as combinações → `./tabela.sh`

```
./tabela.sh <cenário> [cores] [opções]
```

Corre as 15 combinações (FIFO/RR/MLFQ × FIFO/RANDOM/LRU/NRU/CLOCK) e mostra **uma tabela** com faltas, swap-in, swap-out, verificação, escolhas, preempções e fim. Fica em `resultados/<cenário>/tabela.txt`.

## 3. Se pedirem um cenário específico

| Pedido | Comando |
| --- | --- |
| "Mostra o LRU com esta sequência e 3 frames" | `./correr.sh 7,0,1,2,0,3,0,4 - LRU --pframes 3` |
| "Compara os algoritmos para esta sequência" | `./tabela.sh 7,0,1,2,0,3,0,4 1 --pframes 3` |
| "E com 4 frames?" | acrescenta `--pframes 4` |
| "Corre o RR com slice de 200" | `./correr.sh rr RR - 2 --slice 200` |
| "Com 1 core / com 4 cores" | muda o 4.º valor: `./correr.sh paralelo - - 1` |
| "Estes processos com estes bursts" | cria uma pasta com um `.csv` por processo (ver abaixo) e `./correr.sh minha_pasta RR LRU 2` |

Formato de cada linha do `.csv` (ver `FORMATO_CSV.md`):

```
tempo_cpu_ms,tempo_bloqueio_ms,0,[páginas]
```

Página negativa = escrita. Exemplo para dois processos:

```sh
mkdir minha
echo "500,100,0,[1,2,-3]" >  minha/A.csv
echo "300,0,0,[4,1]"      >> minha/A.csv
echo "800,0,0,[1,2]"      >  minha/B.csv
./correr.sh minha RR LRU 2 --slice 200 --pframes 3 --threshold 0
```

## 4. Cenários que já existem

| Nome | O que mostra | Comando típico |
| --- | --- | --- |
| `paralelo` | 2 apps CPU-bound: 1 core ~4 s vs 2 cores ~2 s | `./correr.sh paralelo - - 1` e `... - - 2` |
| `rr` | 3 tarefas a rodar por 2 cores (slice 300) | `./correr.sh rr` |
| `mlfq` | BATCH desce de nível, interativos preemptam, boost aos 5 s (1 core) | `./correr.sh mlfq` |
| `memoria` | 3 processos a partilhar 6 frames | `./correr.sh memoria RR LRU` / `./tabela.sh memoria` |
| `t00`…`t08` | os cenários do TP2 (uma aplicação) | `./correr.sh t01 - LRU` |

## 5. Ver em direto (com cores)

```sh
./build/ossim --cores 2 --sched RR --slice 300 --vm LRU --pframes 6 --threshold 0     # terminal 1
./build/application scenarios/tp3/rr/A.csv & ./build/application scenarios/tp3/rr/B.csv # terminal 2
ps -L -o pid,tid,comm -p $(pgrep -x ossim)                                             # terminal 3: threads
```

No fim, Ctrl-C no terminal 1.

## 6. Prova de que nada partiu face ao TP2 (opcional, demora)

`./verifica_tp2.sh MLFQ 2` (~1 min) ou `./verifica_tp2.sh` (~6 min). Tem de acabar com `0 diferenças`.
