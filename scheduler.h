#ifndef SCHEDULER_H
#define SCHEDULER_H

#include <pthread.h>
#include "queue.h"

// Time-slice por omissão do RR e do MLFQ (alterável com --slice N). Não é usado pelo FIFO.
#define TIME_SLICE_MS 500

// MLFQ: número de níveis de prioridade (0 = mais alta) e período do boost
#define MLFQ_LEVELS   3
#define MLFQ_BOOST_MS 5000

// Máximo de cores (--cores N)
#define MAX_CORES 16

// Escalonadores disponíveis (--sched). A ordem tem de ser a de SCHED_NAMES (scheduler.c).
// Prefixo SCHED_ALGO_: SCHED_FIFO e SCHED_RR já existem em <sched.h> (políticas reais do
// Linux), que o <pthread.h> inclui.
typedef enum {
    SCHED_ALGO_FIFO = 0,
    SCHED_ALGO_RR,
    SCHED_ALGO_MLFQ,
} sched_algo_en;

/*
 * Fila de prontos (ready_queue), partilhada pelos core_worker (tiram tarefas) e pelo
 * command_worker (põe as tarefas que pedem RUN).
 *
 *   lock        mutex: protege TUDO o que está nesta estrutura. Todas as decisões de
 *               escalonamento são tomadas com ele na mão, por isso dois cores nunca
 *               ficam com a mesma tarefa.
 *   not_empty   variável de condição: um core sem trabalho dorme em ready_take() e é
 *               acordado por ready_put() quando chega uma tarefa (ou no fim, por ready_shutdown()).
 *
 * FIFO e RR usam só level[0] (uma fila simples). O MLFQ usa os MLFQ_LEVELS níveis.
 */
typedef struct ready_queue_st {
    queue_t         level[MLFQ_LEVELS];
    pthread_mutex_t lock;
    pthread_cond_t  not_empty;

    int             num_cores;
    int32_t         core_pid[MAX_CORES];  // pid que cada core está a correr (-1 = livre); só para os logs
    int             idle_cores;           // cores a dormir em ready_take()
    int             shutdown;             // 1 = o simulador está a terminar

    uint32_t        boost_count;          // MLFQ: nº de boosts já feitos
    uint32_t        last_boost_ms;        // MLFQ: instante do último boost
} ready_queue_t;

int  set_sched_algo(const char *name);   // -1 se o nome for inválido
const char *get_sched_algo_str(void);
int  set_time_slice(int ms);             // -1 se for inválido
uint32_t get_time_slice(void);

void ready_init(ready_queue_t *rq, int num_cores);
void ready_destroy(ready_queue_t *rq);

/** command_worker: uma tarefa pediu RUN → entra na ready queue (acorda um core). Devolve o nível. */
int ready_put(ready_queue_t *rq, pcb_t *task);

/** core_worker: espera (bloqueado) até haver uma tarefa e escolhe-a. NULL = o simulador terminou. */
pcb_t *ready_take(ready_queue_t *rq, int core);

/**
 * core_worker: chamada a cada tick, com a tarefa que o core está a correr (burst ainda não acabou).
 * Devolve a tarefa com que o core continua: a mesma, ou outra se houve preempção
 * (RR: fim do time-slice; MLFQ: fim do time-slice ou chegou uma tarefa de nível mais prioritário).
 * A tarefa preemptada volta para a ready queue na mesma operação atómica.
 */
pcb_t *sched_tick(ready_queue_t *rq, int core, pcb_t *task);

/** core_worker: a tarefa terminou o burst; o core fica livre (só atualiza o estado e escreve o log). */
void sched_burst_done(ready_queue_t *rq, int core, pcb_t *task);

/** main: acorda todos os cores parados para terminarem. */
void ready_shutdown(ready_queue_t *rq);

#endif //SCHEDULER_H
