//
// block_worker: thread que trata dos processos bloqueados (E/S) (TP3).
//
// Enquanto a blocked_queue está vazia, dorme na variável de condição blocked_queue.not_empty
// (espera passiva: não gasta CPU). Quando o command_worker lá põe um PCB, é acordado e passa
// a executar check_blocked_queue() a cada tick até a fila voltar a ficar vazia.
//
#include "sim.h"

#include <stdlib.h>
#include <unistd.h>

#include "trace.h"

/**
 * Um tick de bloqueio: desconta TICKS_MS ao tempo de cada PCB bloqueado. Os que chegam a 0
 * saem da blocked_queue (com o lock) para uma lista local; depois, já sem o lock, recebem
 * DONE e voltam para a command_queue à espera do próximo pedido.
 */
void check_blocked_queue(sim_t *sim) {
    queue_t done = {0};   // lista local: só esta thread a usa

    pthread_mutex_lock(&sim->blocked_queue.lock);
    queue_elem_t *elem = sim->blocked_queue.q.head;
    while (elem != NULL) {
        pcb_t *pcb = elem->pcb;
        queue_elem_t *next = elem->next;

        pcb->time_ms = (pcb->time_ms > TICKS_MS) ? pcb->time_ms - TICKS_MS : 0;
        if (pcb->time_ms == 0) {
            remove_queue_elem(&sim->blocked_queue.q, elem);
            free(elem);
            enqueue_pcb(&done, pcb);
        }
        elem = next;
    }
    pthread_mutex_unlock(&sim->blocked_queue.lock);

    pcb_t *pcb;
    while ((pcb = dequeue_pcb(&done)) != NULL) {
        LOG("[BLOCK]", "pid %d acabou o bloqueio → DONE, volta à command_queue", pcb->pid);
        pcb->status = TASK_COMMAND;
        send_to_app(pcb, PROCESS_REQUEST_DONE);
        shared_queue_put(&sim->command_queue, pcb);
    }
}

void *block_worker(void *arg) {
    sim_t *sim = (sim_t *) arg;
    thread_announce("block_worker", "[BLOCK]");

    while (1) {
        // Espera passiva enquanto não houver processos bloqueados (o while volta a testar
        // a condição ao acordar, como manda o padrão das variáveis de condição)
        pthread_mutex_lock(&sim->blocked_queue.lock);
        while (sim->blocked_queue.q.head == NULL && sim_running(sim)) {
            pthread_cond_wait(&sim->blocked_queue.not_empty, &sim->blocked_queue.lock);
        }
        pthread_mutex_unlock(&sim->blocked_queue.lock);
        if (!sim_running(sim)) break;

        usleep(TICKS_MS * 1000);      // passa um tick ...
        check_blocked_queue(sim);     // ... e desconta-o a todos os bloqueados
    }

    LOG("[BLOCK]", "[THREAD] block_worker termina");
    return NULL;
}
