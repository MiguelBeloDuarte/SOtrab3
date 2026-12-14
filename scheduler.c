//
// Escalonadores FIFO, RR e MLFQ sobre uma ready queue partilhada por vários cores (TP3).
//
// Quem chama o quê:
//   command_worker → ready_put()        uma tarefa pediu RUN
//   core_worker    → ready_take()       o core está livre: espera por uma tarefa e escolhe-a
//                  → sched_tick()       a cada tick: continua com a mesma tarefa ou há preempção?
//                  → sched_burst_done() a tarefa acabou o burst; o core fica livre
//   main           → ready_shutdown()   fim da simulação: acorda os cores parados
//
// Sincronização (ready_queue_t, scheduler.h):
//   - rq->lock: todas as funções públicas que mexem na fila fazem lock → ... → unlock.
//     As funções *_locked() só são chamadas com o lock já na mão.
//   - rq->not_empty: ready_take() espera com pthread_cond_wait dentro de um while
//     (a condição volta a ser testada ao acordar: pode ter havido outro core mais rápido,
//     ou um acordar espúrio). ready_put() faz pthread_cond_signal (acorda UM core);
//     ready_shutdown() faz pthread_cond_broadcast (acorda TODOS).
//
// O algoritmo e o time-slice são escolhidos no main, antes de as threads arrancarem;
// depois só são lidos, por isso não precisam de lock.
//

#include "scheduler.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "msg.h"
#include "trace.h"

static const char *SCHED_NAMES[] = { "FIFO", "RR", "MLFQ", NULL };
static sched_algo_en sched_algo = SCHED_ALGO_FIFO;
static uint32_t time_slice_ms = TIME_SLICE_MS;

int set_sched_algo(const char *name) {
    for (int i = 0; SCHED_NAMES[i] != NULL; i++) {
        if (strcasecmp(SCHED_NAMES[i], name) == 0) {
            sched_algo = (sched_algo_en) i;
            return sched_algo;
        }
    }
    return -1;
}

const char *get_sched_algo_str(void) {
    return SCHED_NAMES[sched_algo];
}

int set_time_slice(int ms) {
    if (ms < TICKS_MS) return -1;   // um slice mais curto do que um tick não faz sentido
    time_slice_ms = (uint32_t) ms;
    return 0;
}

uint32_t get_time_slice(void) {
    return time_slice_ms;
}

/* ------------------------------------------------------------------ */
/* Criação / destruição                                               */
/* ------------------------------------------------------------------ */

void ready_init(ready_queue_t *rq, int num_cores) {
    memset(rq, 0, sizeof(*rq));
    pthread_mutex_init(&rq->lock, NULL);
    pthread_cond_init(&rq->not_empty, NULL);
    rq->num_cores = num_cores;
    for (int c = 0; c < MAX_CORES; c++) rq->core_pid[c] = -1;
    rq->last_boost_ms = now_ms();
}

void ready_destroy(ready_queue_t *rq) {
    pthread_cond_destroy(&rq->not_empty);
    pthread_mutex_destroy(&rq->lock);
}

/* ------------------------------------------------------------------ */
/* Auxiliares (chamar SEMPRE com rq->lock)                            */
/* ------------------------------------------------------------------ */

/* Nível não vazio de maior prioridade, ou -1 se não houver tarefas prontas. */
static int highest_level_locked(ready_queue_t *rq) {
    for (int l = 0; l < MLFQ_LEVELS; l++) {
        if (rq->level[l].head != NULL) return l;
    }
    return -1;
}

/* snprintf que acumula no buffer sem nunca passar do fim. */
static void append(char *buf, size_t n, size_t *off, const char *fmt, ...) {
    if (*off >= n) return;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(buf + *off, n - *off, fmt, ap);
    va_end(ap);
    if (w > 0) *off += (size_t) w;
    if (*off >= n) *off = n - 1;
}

/* Retrato do estado, para o log de cada decisão:
 *   FIFO/RR: "READY=[457,458] | cores: c0=455 c1=456"
 *   MLFQ:    "N0=[457] N1=[] N2=[458] | cores: c0=455 c1=livre" */
static void describe_locked(ready_queue_t *rq, char *buf, size_t n) {
    size_t off = 0;
    buf[0] = '\0';
    int nlev = (sched_algo == SCHED_ALGO_MLFQ) ? MLFQ_LEVELS : 1;
    for (int l = 0; l < nlev; l++) {
        if (sched_algo == SCHED_ALGO_MLFQ) append(buf, n, &off, "%sN%d=[", l ? " " : "", l);
        else                          append(buf, n, &off, "READY=[");
        for (queue_elem_t *e = rq->level[l].head; e != NULL; e = e->next) {
            append(buf, n, &off, "%d%s", e->pcb->pid, e->next ? "," : "");
        }
        append(buf, n, &off, "]");
    }
    append(buf, n, &off, " | cores:");
    for (int c = 0; c < rq->num_cores; c++) {
        if (rq->core_pid[c] >= 0) append(buf, n, &off, " c%d=%d", c, rq->core_pid[c]);
        else                      append(buf, n, &off, " c%d=livre", c);
    }
}

/* Põe `task` no core `core` (já foi retirada da fila). Escreve a decisão no log. */
static void dispatch_locked(ready_queue_t *rq, int core, pcb_t *task, int level) {
    uint32_t now = now_ms();
    // RR: cada vez que entra num core começa um slice novo.
    // MLFQ: o slice é acumulado no nível (só é reposto ao descer de nível, ao acabar o burst ou no boost).
    if (sched_algo != SCHED_ALGO_MLFQ) task->slice_used_ms = 0;
    task->slice_start_ms = now;
    rq->core_pid[core] = task->pid;

    char state[512];
    describe_locked(rq, state, sizeof state);
    if (sched_algo == SCHED_ALGO_MLFQ) {
        LOG_CORE(core, "MLFQ escolheu pid %d do nível %d (burst %u ms, feito %u ms, slice %u/%u ms) | %s",
                 task->pid, level, task->time_ms, task->ellapsed_time_ms,
                 task->slice_used_ms, time_slice_ms, state);
    } else {
        LOG_CORE(core, "%s escolheu pid %d (burst %u ms, feito %u ms) | %s",
                 get_sched_algo_str(), task->pid, task->time_ms, task->ellapsed_time_ms, state);
    }

    // Tempo de resposta = 1.ª vez num core - 1.º pedido RUN
    if (task->first_run_ms < 0) {
        task->first_run_ms = (int32_t) now;
        LOG_CORE(core, "pid %d entra num core pela 1.ª vez: chegada=%d ms, resposta=%d ms",
                 task->pid, task->arrival_ms, task->first_run_ms - task->arrival_ms);
    }
}

/* Tira a tarefa mais prioritária (FIFO/RR: a cabeça da fila) e põe-na no core. */
static pcb_t *take_next_locked(ready_queue_t *rq, int core) {
    int l = highest_level_locked(rq);
    if (l < 0) return NULL;
    pcb_t *task = dequeue_pcb(&rq->level[l]);
    dispatch_locked(rq, core, task, l);
    return task;
}

/* MLFQ: boost periódico — todas as tarefas da ready queue voltam ao nível 0 (evita starvation).
 * As que estão nos cores não são tocadas aqui (pertencem ao core): cada core vê que
 * boost_seen != boost_count no próximo sched_tick() e sobe a sua. As que estão bloqueadas
 * ou à espera de comando sobem quando voltarem a entrar (ready_put). */
static void mlfq_maybe_boost_locked(ready_queue_t *rq) {
    uint32_t now = now_ms();
    if (now - rq->last_boost_ms < MLFQ_BOOST_MS) return;
    rq->boost_count++;
    rq->last_boost_ms = now;

    for (int l = 1; l < MLFQ_LEVELS; l++) {
        pcb_t *task;
        while ((task = dequeue_pcb(&rq->level[l])) != NULL) {
            task->level = 0;
            task->slice_used_ms = 0;
            enqueue_pcb(&rq->level[0], task);
        }
    }
    for (queue_elem_t *e = rq->level[0].head; e != NULL; e = e->next) {
        e->pcb->boost_seen = rq->boost_count;
    }

    int busy = 0;
    for (int c = 0; c < rq->num_cores; c++) if (rq->core_pid[c] >= 0) busy = 1;
    if (busy || rq->level[0].head) {   // em idle não imprime (evita ruído)
        LOG("[MLFQ]", "BOOST #%u: todas as tarefas voltam ao nível 0", rq->boost_count);
    }
}

/* ------------------------------------------------------------------ */
/* Funções públicas (cada uma faz lock / unlock)                      */
/* ------------------------------------------------------------------ */

int ready_put(ready_queue_t *rq, pcb_t *task) {
    pthread_mutex_lock(&rq->lock);
    if (sched_algo == SCHED_ALGO_MLFQ) {
        mlfq_maybe_boost_locked(rq);
        if (task->boost_seen != rq->boost_count) {   // houve um boost enquanto estava fora
            task->level = 0;
            task->slice_used_ms = 0;
            task->boost_seen = rq->boost_count;
        }
    } else {
        task->level = 0;
    }
    enqueue_pcb(&rq->level[task->level], task);
    int level = task->level;
    if (sched_algo == SCHED_ALGO_MLFQ) {
        LOG("[CMD]", "MLFQ: pid %d entra na fila do nível %d", task->pid, level);
    }
    pthread_cond_signal(&rq->not_empty);       // acorda UM core que esteja parado (se houver)
    pthread_mutex_unlock(&rq->lock);
    return level;
}

pcb_t *ready_take(ready_queue_t *rq, int core) {
    pthread_mutex_lock(&rq->lock);
    rq->core_pid[core] = -1;
    rq->idle_cores++;
    // Espera passiva: o pthread_cond_wait liberta o lock enquanto dorme e volta a obtê-lo ao acordar.
    // É um while (e não um if) porque, ao acordar, outro core pode já ter levado a tarefa.
    while (highest_level_locked(rq) < 0 && !rq->shutdown) {
        pthread_cond_wait(&rq->not_empty, &rq->lock);
    }
    rq->idle_cores--;

    pcb_t *task = NULL;
    if (!rq->shutdown) {
        if (sched_algo == SCHED_ALGO_MLFQ) mlfq_maybe_boost_locked(rq);
        task = take_next_locked(rq, core);
    }
    pthread_mutex_unlock(&rq->lock);
    return task;
}

pcb_t *sched_tick(ready_queue_t *rq, int core, pcb_t *task) {
    // FIFO: não preemptivo, a tarefa fica no core até acabar o burst.
    if (sched_algo == SCHED_ALGO_FIFO) return task;
    // RR: só há decisão no fim do slice. O slice_used_ms é da tarefa deste core: lê-se sem lock.
    if (sched_algo == SCHED_ALGO_RR && task->slice_used_ms < time_slice_ms) return task;

    pthread_mutex_lock(&rq->lock);
    pcb_t *next = task;

    if (sched_algo == SCHED_ALGO_RR) {
        // Preempção: a tarefa vai para o FIM da fila e o core tira a da cabeça
        // (que é a mesma, se estiver sozinha). Tudo dentro do mesmo lock.
        LOG_CORE(core, "RR: pid %d esgotou o time-slice de %u ms (feito %u/%u ms) → fim da READY",
                 task->pid, time_slice_ms, task->ellapsed_time_ms, task->time_ms);
        enqueue_pcb(&rq->level[0], task);
        next = take_next_locked(rq, core);

    } else {   // SCHED_ALGO_MLFQ
        mlfq_maybe_boost_locked(rq);
        if (task->boost_seen != rq->boost_count) {
            LOG_CORE(core, "MLFQ: pid %d sobe do nível %d para o nível 0 (boost #%u)",
                     task->pid, task->level, rq->boost_count);
            task->level = 0;
            task->slice_used_ms = 0;
            task->boost_seen = rq->boost_count;
        }

        if (task->slice_used_ms >= time_slice_ms) {
            // Gastou o slice inteiro: comporta-se como batch → desce um nível.
            int old = task->level;
            if (task->level < MLFQ_LEVELS - 1) task->level++;
            task->slice_used_ms = 0;
            if (task->level != old) {
                LOG_CORE(core, "MLFQ: pid %d esgotou o time-slice no nível %d → desce para o nível %d (feito %u/%u ms)",
                         task->pid, old, task->level, task->ellapsed_time_ms, task->time_ms);
            } else {
                LOG_CORE(core, "MLFQ: pid %d esgotou o time-slice no nível %d → fica no nível %d, o último (feito %u/%u ms)",
                         task->pid, old, task->level, task->ellapsed_time_ms, task->time_ms);
            }
            enqueue_pcb(&rq->level[task->level], task);
            next = take_next_locked(rq, core);

        } else if (rq->idle_cores == 0) {
            // Preempção por prioridade: há uma tarefa pronta num nível mais prioritário.
            // Só se nenhum core estiver parado — se houver, é esse que a vai buscar.
            int best = highest_level_locked(rq);
            if (best >= 0 && best < task->level) {
                LOG_CORE(core, "MLFQ: pid %d (nível %d, slice %u/%u ms) preemptado: há uma tarefa pronta no nível %d",
                         task->pid, task->level, task->slice_used_ms, time_slice_ms, best);
                enqueue_pcb(&rq->level[task->level], task);   // mantém o nível e o slice gasto
                next = take_next_locked(rq, core);
            }
        }
    }
    pthread_mutex_unlock(&rq->lock);
    return next;
}

void sched_burst_done(ready_queue_t *rq, int core, pcb_t *task) {
    pthread_mutex_lock(&rq->lock);
    rq->core_pid[core] = -1;
    if (sched_algo == SCHED_ALGO_MLFQ) {
        // Acabou o burst antes de gastar o slice: comporta-se como interativo → mantém o nível.
        task->slice_used_ms = 0;
        LOG_CORE(core, "MLFQ: pid %d terminou o burst de %u ms → mantém o nível %d",
                 task->pid, task->time_ms, task->level);
    } else {
        LOG_CORE(core, "%s: pid %d terminou o burst de %u ms",
                 get_sched_algo_str(), task->pid, task->time_ms);
    }
    pthread_mutex_unlock(&rq->lock);
}

void ready_shutdown(ready_queue_t *rq) {
    pthread_mutex_lock(&rq->lock);
    rq->shutdown = 1;
    pthread_cond_broadcast(&rq->not_empty);    // acorda TODOS os cores parados
    pthread_mutex_unlock(&rq->lock);
}
