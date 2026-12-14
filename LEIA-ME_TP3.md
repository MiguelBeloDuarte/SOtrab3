# TP3 · Simulador concorrente

Sistemas Operativos 2026/27 · Miguel Duarte (22506369) e Tiago Costa (22504146)
Repositório: github.com/MiguelBeloDuarte/SOtrab3

O simulador do TP2 (memória virtual com FIFO, RANDOM, LRU, NRU e CLOCK) passa a:

- ter **vários cores** (`--cores N`), um burst por core ao mesmo tempo;
- ser **concorrente**: N threads `core_worker`, 1 `command_worker` e 1 `block_worker`;
- ter os escalonadores **FIFO, RR e MLFQ** (`--sched`), vindos do TP1 e adaptados a vários cores;
- ter **sincronização**: um mutex por estrutura partilhada e variáveis de condição para esperar por trabalho.

## Compilar e correr (DOLOS)

**Guia rápido: [`COMO_CORRER.md`](COMO_CORRER.md)** (uma página).

```sh
cmake -S . -B build && cmake --build build
chmod +x *.sh
sed -i 's/\r$//' *.sh                 # só se aparecer "bad interpreter" ou "\r: not found"

./correr.sh                           # ajuda + lista de cenários
./correr.sh memoria RR LRU 2          # um cenário: THREADS, ESCALONAMENTO, MEMÓRIA, TOTAIS
./tabela.sh memoria                   # as 15 combinações escalonador × memória numa tabela
./correr.sh 7,0,1,2,0,3,0,4 - LRU --pframes 3    # uma sequência de páginas pedida na hora
```

Resultados em `resultados/<cenário>/<ESC>-<MEM>-<N>cores/relatorio.txt`; a tabela em `resultados/<cenário>/tabela.txt`.

| Opção do `ossim` | Significado |
| --- | --- |
| `--cores N` | Nº de cores = nº de threads `core_worker` (1 a 16; omissão 1). **Novo.** |
| `--sched FIFO\|RR\|MLFQ` | Escalonador (omissão FIFO). RR e MLFQ **novos** no simulador do TP2. |
| `--slice MS` | Time-slice do RR e do MLFQ (omissão 500 ms). **Novo.** |
| `--vm FIFO\|RANDOM\|LRU\|NRU\|CLOCK` | Substituição de páginas (TP2). |
| `--pframes N`, `--threshold N` | Frames da RAM; `--threshold 0` = expulsa só na falta (TP2). |
| `--quiet`, `--seed N` | Sem trace de cada acesso; semente do RANDOM (TP2). |

## Onde está cada coisa

| Ficheiro | O que tem | Funções principais |
| --- | --- | --- |
| `ossim.c` | `main`: argumentos, estado partilhado, **lançamento e fim das threads**, sinais | `main`, `start_threads`, `stop_threads`, `print_core_stats` |
| `sim.h` | Estado partilhado (`sim_t`, `core_t`) e **tabela-resumo da sincronização** | `sim_running` |
| `core_worker.c` | Thread de cada **CORE**: tira tarefas, serve as páginas, simula os ticks | `core_worker`, `finish_burst` |
| `command_worker.c` | Thread que **recebe os pedidos** das aplicações | `command_worker`, `check_new_commands`, `accept_new_clients`, `terminate_process` |
| `block_worker.c` | Thread dos **bloqueios** (E/S) | `block_worker`, `check_blocked_queue` |
| `scheduler.c/.h` | **ready_queue** partilhada (mutex + cond) e **FIFO / RR / MLFQ** | `ready_put`, `ready_take`, `sched_tick`, `sched_burst_done`, `ready_shutdown` |
| `virtmem.c/.h` | Memória virtual do TP2 + **`vm_lock`** | `handle_pages`, `free_pages` (as únicas com lock) |
| `queue.c/.h` | Filas de PCBs, `shared_queue_t` (fila + mutex + cond), relógio, sockets | `shared_queue_put`, `enqueue_pcb`, `dequeue_pcb` |
| `sim.c` | Comum às threads: nome/TID da thread, envio de ACK/DONE | `thread_announce`, `send_to_app` |
| `pcb.h` | PCB com os campos do RR/MLFQ e a **regra de posse** | — |
| `trace.h` | `LOG` / `LOG_CORE`: `[t=   412] [CORE 1]  ...` | — |

## As threads

### Como são lançadas (`ossim.c`)

1. O `main` cria o estado partilhado (`sim_t`): filas, frame table, swap e socket.
2. Bloqueia `SIGINT`/`SIGTERM` com `pthread_sigmask`, **antes** de criar as threads. As threads herdam a máscara: nenhum worker é interrompido por um sinal (por exemplo, com um lock na mão).
3. `start_threads()` faz `pthread_create`:
   - `command_worker(sim)` e `block_worker(sim)`, que recebem o `sim_t*`;
   - `core_worker(&cores[c])` para `c = 0 .. N-1`, que recebe o seu `core_t*` (com o `id` e um ponteiro para o `sim_t`).
4. O `main` fica parado em `sigwait()` até ao Ctrl-C (ou ao `kill -INT` que o `run.sh` envia no fim).
5. `stop_threads()`: põe `running = 0` (atómico), acorda quem está a dormir em variáveis de condição (`ready_shutdown` faz broadcast aos cores; broadcast na `blocked_queue`) e faz `pthread_join` de todas.

### O que faz cada uma

| Thread | Ciclo | Espera por trabalho |
| --- | --- | --- |
| `core_worker` × N | `ready_take` → `handle_pages` (1.ª vez do burst) → 1 tick (`usleep`) → acabou? `finish_burst` : `sched_tick` | `pthread_cond_wait` em `ready_queue.not_empty` |
| `command_worker` | `check_new_commands` a cada tick: `accept` + lê RUN/BLOCK dos PCBs da `command_queue` | `usleep` de um tick (espera mensagens nos sockets, não elementos numa fila) |
| `block_worker` | `check_blocked_queue` a cada tick: desconta o tempo e devolve os que acabaram | `pthread_cond_wait` em `blocked_queue.not_empty` quando não há bloqueados |
| `main` | `sigwait`, depois `stop_threads` e arrumação | `sigwait` |

### Como provar que são threads independentes

- No arranque, cada thread escreve o seu **TID** (`syscall(SYS_gettid)`): todos diferentes, com o mesmo PID.
  ```
  [t=     0] [CMD]     [THREAD] command_worker a correr: tid 859 (pid do ossim 857)
  [t=     1] [BLOCK]   [THREAD] block_worker   a correr: tid 860 (pid do ossim 857)
  [t=     1] [CORE 0]  [THREAD] core_worker_0  a correr: tid 861 (pid do ossim 857)
  [t=     1] [CORE 1]  [THREAD] core_worker_1  a correr: tid 862 (pid do ossim 857)
  ```
- Cada thread tem um nome (`pthread_setname_np`). O `correr.sh` lista-as na secção 1 (a partir de `/proc/<pid>/task`) (o mesmo que `ps -L` ou `top -H`).
- **Paralelismo real**: `./correr.sh paralelo - - 1` e `./correr.sh paralelo - - 2` correm as mesmas 2 aplicações (2 × 1 s de CPU cada) com 1 e com 2 cores. Com 1 core, cada aplicação demora ~4 s; com 2 cores, ~2 s. O log mostra o core 0 e o core 1 a escolher tarefas no mesmo milissegundo.
- **Migração**: no RR, a mesma tarefa corre ora no core 0 ora no core 1 (`./correr.sh rr`).

### Ciclo de vida de um pedido

```
application ──RUN──► [command_worker] ACK ─► ready_queue ─► [core_worker n] handle_pages + ticks ─► DONE ─► command_queue
application ─BLOCK─► [command_worker] ACK ─► blocked_queue ─► [block_worker] ticks ─────────────► DONE ─► command_queue
application fecha ─► [command_worker] free_pages (resumo + liberta memória) e liberta o PCB
```

## Sincronização

### Regra de posse do PCB (`pcb.h`)

Em cada instante, um PCB está num **só** sítio: `command_queue`, `ready_queue`, `blocked_queue` ou um core. Quem o tem é o único que lhe mexe.

- Nas filas, o acesso é protegido pelo lock da fila.
- Num core, o PCB é privado do `core_worker`. Por isso, os ticks (`ellapsed_time_ms`, `slice_used_ms`) são atualizados **sem lock**.
- Depois de pôr o PCB noutra fila, a thread deixa de lhe tocar. Por isso, o `finish_burst` envia o DONE **antes** do `shared_queue_put`.

### Recursos partilhados

| Recurso | Quem acede | Exclusão mútua | Espera por condição |
| --- | --- | --- | --- |
| `command_queue` | command_worker (lê/retira), cores e block_worker (põem) | `command_queue.lock` | — (o command_worker espera nos sockets) |
| `ready_queue` (1 fila, ou 3 níveis no MLFQ) | command_worker (põe), cores (tiram, preemptam) | `ready_queue.lock` | `ready_queue.not_empty`: cores sem trabalho |
| `blocked_queue` | command_worker (põe), block_worker (desconta e retira) | `blocked_queue.lock` | `blocked_queue.not_empty`: block_worker |
| RAM, swap, tabelas de páginas, contadores | cores (`handle_pages`), command_worker (`free_pages`) | `vm_lock` (`virtmem.c`) | — |
| `running` (fim da simulação) | todas lêem, o main escreve | `atomic_int` | — |
| estatísticas de um core | só o próprio core | não precisa (o main só as lê depois do `join`) | — |

### Porquê assim (e alternativas)

- **Um mutex por fila, e não um lock global.** Um lock global serializava tudo: um core a escolher uma tarefa bloqueava o `block_worker`. Com um lock por estrutura, cada fila só serializa quem a usa.
- **Mutex e não rwlock.** Todas as operações sobre as filas **alteram-nas** (pôr, tirar, descontar tempo, mudar de nível). Um rwlock só compensa com muitas leituras e poucas escritas; aqui não havia leitores para pôr em paralelo, e um rwlock tem mais custo.
- **Variáveis de condição e não espera ativa.** Um core sem trabalho dorme em `pthread_cond_wait` (gasta 0 % de CPU) e é acordado pelo `ready_put` (`pthread_cond_signal`, acorda **um**). No fim, `pthread_cond_broadcast` acorda **todos**. A alternativa (ver a fila a cada 10 ms com o lock) gastava CPU e competia pelo lock.
  - A espera está sempre num **`while`**: ao acordar, a condição volta a ser testada, porque outro core pode ter levado a tarefa primeiro ou pode ter havido um acordar espúrio.
- **Semáforos?** Um semáforo contador também servia para "há N tarefas prontas". Mas o core precisa de escolher **qual** tarefa (nível do MLFQ) com a fila trancada, e a preempção do MLFQ depende de "há cores parados?" (`idle_cores`). A variável de condição associada ao mutex da fila testa essas condições com o lock na mão.
- **Decisões atómicas.** Escolher a tarefa, preemptar e meter a preemptada na fila acontecem **dentro do mesmo lock** (`sched_tick`).
  - Dois cores nunca escolhem a mesma tarefa.
  - Na preempção por prioridade do MLFQ, dois cores não preemptam ao mesmo tempo por causa de **uma** tarefa que chegou.
  - Se houver um core parado (`idle_cores > 0`), ninguém é preemptado: é o core parado que a vai buscar.
- **`vm_lock` por burst e não por acesso.** Servir as páginas não gasta tempo simulado (o tempo de CPU é o dos ticks). Por isso, trancar o burst inteiro custa pouco e tem duas vantagens:
  - os acessos de um burst são atómicos para a memória;
  - o trace sai seguido no log, porque o `flockfile(stdout)` impede que linhas de outras threads se metam no meio.

  Com um lock por acesso, os acessos de dois cores intercalavam-se, o que é mais realista, mas o trace ficava ilegível. A RAM é **uma** estrutura partilhada (o core 0 pode expulsar uma página de um processo que corre no core 1), por isso o lock é um só.
- **Sem deadlocks.** Nenhuma thread segura dois destes locks ao mesmo tempo: `command_queue`, `ready_queue`, `blocked_queue`, `vm_lock`. Quando é preciso passar um PCB de uma fila para outra, a thread tira-o para uma **lista local** e larga o lock antes de o pôr na outra fila (`check_new_commands`, `check_blocked_queue`). O `stdout` é sempre o último lock (`vm_lock → stdout`, `ready_queue.lock → stdout`). Sem espera circular, não pode haver deadlock.
- **ACK antes de publicar.** O `command_worker` envia o ACK **antes** de pôr o PCB na `ready_queue`. Ao contrário, um core podia acabar o burst e enviar o DONE antes do ACK, e a aplicação, que espera ACK e depois DONE, recebia-os trocados. Com uma só thread (TP2) isto não acontecia.
- **Sinais com `sigwait`.** Um handler não pode chamar `pthread_cond_broadcast` (não é async-signal-safe). Com os sinais bloqueados em todas as threads e o `main` em `sigwait`, o fim é feito em código normal.

Verificação: o simulador compilado com `-fsanitize=thread` (ThreadSanitizer) correu todos os cenários do TP3 (até 7 aplicações em 4 cores, slice de 50 ms, os 3 escalonadores) **sem nenhum aviso** de data race ou de ordem de locks.

## Escalonadores com vários cores (`scheduler.c`)

| Algoritmo | Fila | Decisão (sempre com `ready_queue.lock`) |
| --- | --- | --- |
| FIFO | `level[0]` | Não preemptivo: a tarefa fica no core até acabar o burst. `sched_tick` nem toma o lock. |
| RR | `level[0]` | No fim do slice (`slice_used_ms >= --slice`): a tarefa vai para o **fim** da READY e o core tira a da cabeça, que é a mesma se estiver sozinha. Slice novo a cada entrada. |
| MLFQ | `level[0..2]` | Escolhe do nível mais prioritário. Gasta o slice todo → **desce** um nível (batch). Acaba o burst antes → **mantém** o nível (interativo). Chega uma tarefa de nível mais prioritário e não há cores parados → **preempção** (mantém o nível e o slice gasto). **Boost** a cada 5 s: todos voltam ao nível 0. |

- **Boost.** As tarefas que estão nos cores pertencem aos cores, por isso o boost não lhes mexe. Cada core vê `boost_seen != boost_count` no seu próximo `sched_tick` e sobe a sua. As bloqueadas sobem quando voltam a entrar (`ready_put`).
- **Páginas de um burst.** São servidas **uma vez**, quando o burst entra num core pela 1.ª vez (`ellapsed_time_ms == 0`). Se for preemptado e voltar, não repete os acessos, por isso os totais de memória não dependem do escalonador.
- Cada decisão sai no log com o estado das filas e dos cores:
  ```
  [t=   415] [CORE 0]  RR: pid 1090 esgotou o time-slice de 300 ms (feito 300/1000 ms) → fim da READY
  [t=   415] [CORE 0]  RR escolheu pid 1088 (burst 1000 ms, feito 300 ms) | READY=[1090] | cores: c0=1088 c1=1089
  [t=   778] [CORE 0]  MLFQ: pid 1144 (nível 1, slice 180/300 ms) preemptado: há uma tarefa pronta no nível 0
  ```

## Memória virtual

Os algoritmos e os traces são os do TP2 (ver o relatório do TP2): `[HIT]`, `[FAULT]`, `[EVICT]`, `[SWAP-OUT]`, `[SWAP-IN]`, a linha `Estado: RAM tem ... | Swap tem ...` e a tabela "Resumo dos acontecimentos".

No TP3:

- o cabeçalho de cada burst diz **em que core** corre:
  ```
  [t=   485] [CORE 1]  === burst do pid 863: 6 acessos [7,-8,9,10,-11,12] ===
  ```
- com várias aplicações, `p<pid>:<página>` mostra de que processo é cada página, e uma aplicação pode expulsar páginas de outra.

## Cenários (`scenarios/`)

Cada `.csv` começa com duas linhas que o `correr.sh` lê:

```
# <nome> - <descrição>
# parametros: --pframes 6 --threshold 0 --slice 100
```

Assim, `./correr.sh memoria` já usa as frames, o slice e o nº de cores certos. As opções que deres na linha de comandos ganham a estes. Uma pasta = várias aplicações em simultâneo (uma por `.csv`).

| Nome | Aplicações | Parâmetros do cenário | O que mostra |
| --- | --- | --- | --- |
| `paralelo` | A, B: 2 × 1000 ms de CPU | `--pframes 10 --threshold 0` | Paralelismo: correr com `- - 1` e `- - 2`; o tempo de cada aplicação cai de ~4 s para ~2 s |
| `rr` | A, B, C: 1 burst de 1000 ms | `--sched RR --slice 300` | 3 tarefas a rodar por 2 cores; migração entre cores |
| `mlfq` | BATCH (2 × 3000 ms) + I1, I2 (80–100 ms com bloqueios) | `--sched MLFQ --slice 300 --cores 1` | BATCH desce 0 → 1 → 2; interativos ficam no nível 0 e preemptam o BATCH; boost aos 5 s |
| `memoria` | P1, P2, P3 com páginas e bloqueios | `--pframes 6 --threshold 0 --slice 100` | 18 páginas distintas para 6 frames: expulsões entre processos; bloqueios (block_worker) |
| `t00` … `t08`, `basico` | os cenários do TP2 (1 aplicação) | os do TP2 | Totais de memória iguais ao TP2 com qualquer escalonador e nº de cores |

## Scripts

| Script | Uso | O que faz |
| --- | --- | --- |
| `correr.sh` | `./correr.sh <cenário> [esc] [mem] [cores] [opções]` | Corre um cenário. Aceita um nome, uma sequência de páginas, um `.csv` ou uma pasta. Mostra 4 secções: THREADS, ESCALONAMENTO, MEMÓRIA e TOTAIS (com a verificação faltas = swap-in + páginas distintas). Guarda o relatório e os logs em `resultados/`. |
| `tabela.sh` | `./tabela.sh <cenário> [cores] [opções]` | As 15 combinações escalonador × memória numa tabela (`resultados/<cenário>/tabela.txt`). |
| `verifica_tp2.sh` | `./verifica_tp2.sh [esc] [cores]` | Regressão: cenários do TP2 × 3 escalonadores × 1 e 2 cores × 5 algoritmos, comparados com os totais do TP2 (`scenarios/tp2/esperado_tp2.txt`). Escreve `resultados/verifica_tp2.csv`. |
| `run.sh` | `./run.sh [opções do ossim] --scen a.csv --scen b.csv` | O "motor" que os outros usam: arranca o ossim, lança as aplicações em simultâneo e lista as threads. |

## Resultados

**Regressão (`verifica_tp2.sh`)**

- **270 execuções, 0 diferenças**: 9 cenários × 5 algoritmos × 3 escalonadores × 1 e 2 cores, comparados com os totais do TP2.
- Com uma aplicação, a memória dá exatamente o mesmo que no TP2. A concorrência não estragou os algoritmos de substituição.

**Paralelismo (`correr.sh paralelo` com 1 e 2 cores)**, com 2 aplicações de 2 × 1000 ms:

| Cores | Elapsed de A / B | Utilização |
| --- | --- | --- |
| 1 | 3,0 s / 4,0 s | core 0 ocupado 4000 ms |
| 2 | 2,0 s / 2,0 s | core 0 e core 1 com 2000 ms cada; 4000 ms de CPU em ~2,6 s reais |

**Combinações (`./tabela.sh memoria`)**: as 15 combinações escalonador × memória, com P1, P2 e P3 em 2 cores, 6 frames e slice de 100 ms.

- Em todas, as 3 aplicações terminam e **faltas = swap-in + 18**.
- Os totais variam um pouco entre combinações e entre execuções, porque a ordem dos bursts depende do tempo real.
- Escolhas do escalonador: FIFO 8 (uma por burst); RR 16 (8 bursts + 8 preempções por fim de slice); MLFQ 16–17.

| sched | vm | faltas | swap-in | swap-out | invariante |
| --- | --- | --- | --- | --- | --- |
| FIFO | FIFO | 28 | 10 | 15 | 28 = 10 + 18 |
| RR | LRU | 27 | 9 | 15 | 27 = 9 + 18 |
| MLFQ | CLOCK | 27 | 9 | 16 | 27 = 9 + 18 |

(tabela completa em `resultados/memoria/tabela.txt`; os números variam um pouco de execução para execução)

**ThreadSanitizer**: 0 avisos em todos os cenários do TP3. O teste mais duro: 7 aplicações, 4 cores, slice de 50 ms, `--pframes 5`, com FIFO, RR e MLFQ. Um Ctrl-C a meio de uma execução termina as 5 threads com `pthread_join`.

Para repetir o teste com o ThreadSanitizer:

```sh
cmake -S . -B build-tsan -DCMAKE_C_FLAGS="-fsanitize=thread -g -O1" && cmake --build build-tsan
BUILD_DIR=build-tsan ./run.sh --cores 4 --sched MLFQ --slice 50 --pframes 5 --threshold 1 --quiet \
    --scen scenarios/tp3/memoria/P1.csv --scen scenarios/tp3/memoria/P2.csv --scen scenarios/tp3/memoria/P3.csv
grep -c "WARNING: ThreadSanitizer" ossim-*.log      # 0  (o run.sh sem OUT_DIR deixa o log na pasta atual)
```

## O que mudou em relação ao TP2

| Ficheiro | Alteração |
| --- | --- |
| `ossim.c` | `main` reescrito: `--cores`, `--slice`, lançamento/fim das threads, `sigwait`, utilização dos cores. O ciclo único (`while (keep_running) {...}`) desapareceu: cada parte passou para a sua thread. |
| `core_worker.c`, `command_worker.c`, `block_worker.c`, `sim.c`, `sim.h` | **Novos**: as três threads, o estado partilhado e as funções comuns. |
| `queue.c/.h` | `shared_queue_t` (fila + mutex + cond). `check_new_commands` e `check_blocked_queue` saíram para junto das threads que as executam, agora sem nunca segurarem dois locks ao mesmo tempo. |
| `scheduler.c/.h` | Reescrito: `ready_queue_t` sincronizada; FIFO, RR e MLFQ (do TP1) para N cores; preempção atómica; boost por `boost_seen`. Enum `SCHED_ALGO_*`, porque `SCHED_FIFO`/`SCHED_RR` já existem em `<sched.h>`. |
| `virtmem.c/.h` | `vm_lock`; `handle_pages` veio do `ossim.c` (com o nº do core no cabeçalho). **Correção**: `free_frames_from_swap` ia da página 1 à `nvalid` e esquecia a página 0 no swap. |
| `pcb.h` | Campos do RR/MLFQ (`slice_used_ms`, `level`, `boost_seen`, `arrival_ms`, `first_run_ms`) e a regra de posse. |
| `trace.h` | `LOG` / `LOG_CORE` com instante e thread. |
| `CMakeLists.txt` | Novos ficheiros e `Threads::Threads` (pthreads). |
| `run.sh` | Novas opções; lista as threads do ossim; `OUT_DIR` para escolher onde ficam os logs. |
| `correr.sh`, `tabela.sh`, `verifica_tp2.sh`, `COMO_CORRER.md` | **Novos**: correr um cenário, tabela das combinações, regressão e cábula. |
| `scenarios/` | Cabeçalho `# parametros:` em cada `.csv`; pastas `tp2/` e `tp3/`. |
