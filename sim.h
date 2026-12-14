//
// Estado partilhado do simulador concorrente (TP3) e declaração das threads.
//
// Threads (criadas no main, ossim.c):
//   core_worker     × N  (core_worker.c)    tira tarefas da ready_queue e simula os bursts no seu core
//   command_worker  × 1  (command_worker.c) aceita aplicações e lê os pedidos RUN/BLOCK (check_new_commands)
//   block_worker    × 1  (block_worker.c)   conta o tempo dos bloqueios (check_blocked_queue)
//   main                                    espera pelo Ctrl-C (sigwait), termina as threads e arruma
//
// Recurso partilhado       | Protegido por                     | Espera por condição
// -------------------------+-----------------------------------+----------------------------------
// command_queue            | command_queue.lock (mutex)        | —  (o command_worker espera nos sockets)
// ready_queue (+ MLFQ)     | ready_queue.lock (mutex)          | ready_queue.not_empty (cores parados)
// blocked_queue            | blocked_queue.lock (mutex)        | blocked_queue.not_empty (block_worker)
// RAM, swap, tabelas pág.  | vm_lock (mutex, em virtmem.c)     | —
// running                  | atomic_int                        | —
// estatísticas de um core  | só o próprio core escreve         | (lidas pelo main depois do join)
//

#ifndef SIM_H
#define SIM_H

#include <pthread.h>
#include <stdatomic.h>

#include "queue.h"
#include "scheduler.h"
#include "virtmem.h"

struct sim_st;

/* Um CORE simulado = uma thread core_worker. */
typedef struct core_st {
    int            id;
    pthread_t      thread;
    struct sim_st *sim;
    // estatísticas (só esta thread as escreve)
    uint32_t       busy_ms;        // tempo de CPU simulado neste core
    uint32_t       bursts_done;    // bursts que acabaram neste core
} core_t;

typedef struct sim_st {
    int            num_cores;
    int            threshold;      // --threshold (daemon da memória)
    int            server_fd;      // socket onde as aplicações se ligam

    atomic_int     running;        // 1 enquanto o simulador corre; o main põe 0 no Ctrl-C

    shared_queue_t command_queue;  // PCBs à espera do próximo pedido da aplicação
    ready_queue_t  ready_queue;    // PCBs prontos a correr (FIFO / RR / MLFQ)
    shared_queue_t blocked_queue;  // PCBs bloqueados (E/S)

    frame_table_t *frame_table;    // RAM   } protegidas pelo vm_lock (virtmem.c)
    swap_hash_t    swap;           // swap  }

    core_t        *cores;          // num_cores elementos
    pthread_t      command_thread;
    pthread_t      block_thread;
} sim_t;

static inline int sim_running(sim_t *sim) {
    return atomic_load(&sim->running);
}

/* Corpos das threads (o argumento é core_t* no core_worker e sim_t* nos outros dois). */
void *core_worker(void *arg);
void *command_worker(void *arg);
void *block_worker(void *arg);

/* Rotinas que cada worker executa em ciclo (nomes do código base). */
void check_new_commands(sim_t *sim);
void check_blocked_queue(sim_t *sim);

/* sim.c */
void thread_announce(const char *thread_name, const char *log_who);
int  send_to_app(pcb_t *pcb, process_request_t request);

#endif // SIM_H
