//
// core_worker: uma thread por CORE simulado (TP3).
//
// Ciclo de um core:
//   1. ready_take()      dorme na variável de condição da ready_queue até haver uma tarefa
//   2. handle_pages()    na 1.ª vez que o burst entra num core: acessos à memória (com o vm_lock)
//   3. 1 tick de CPU     usleep(TICKS_MS) e conta o tempo do burst e do slice
//   4. burst acabou?     sim → DONE à aplicação, PCB para a command_queue, volta a 1
//                        não → sched_tick(): continua com a mesma tarefa ou troca (RR/MLFQ)
//
// Os N cores correm ao mesmo tempo: enquanto o core 0 dorme o seu tick, o core 1 dorme o
// dele, por isso dois bursts de 1 s em 2 cores acabam ao fim de ~1 s (e não de 2 s).
//
#include "sim.h"

#include <unistd.h>

#include "trace.h"

/* O burst acabou: avisa a aplicação (DONE) e devolve o PCB à command_queue, onde o
 * command_worker vai esperar pelo próximo pedido. A partir do put, este core já não lhe toca. */
static void finish_burst(sim_t *sim, pcb_t *task) {
    task->status = TASK_COMMAND;
    send_to_app(task, PROCESS_REQUEST_DONE);
    shared_queue_put(&sim->command_queue, task);
}

void *core_worker(void *arg) {
    core_t *core = (core_t *) arg;
    sim_t  *sim  = core->sim;

    char name[16];
    snprintf(name, sizeof name, "core_worker_%d", core->id);
    char who[16];
    snprintf(who, sizeof who, "[CORE %d]", core->id);
    thread_announce(name, who);

    pcb_t *task = ready_take(&sim->ready_queue, core->id);   // bloqueia até haver trabalho

    while (task != NULL && sim_running(sim)) {
        // 1.ª vez no CPU neste burst: serve a lista de páginas (uma só vez por burst,
        // mesmo que depois seja preemptado e volte a entrar)
        if (task->ellapsed_time_ms == 0) {
            handle_pages(core->id, task, sim->frame_table, &sim->swap, sim->threshold);
        }

        // Simula 1 tick de CPU. O PCB está neste core: só esta thread lhe mexe (sem lock).
        usleep(TICKS_MS * 1000);
        task->ellapsed_time_ms += TICKS_MS;
        task->slice_used_ms    += TICKS_MS;
        core->busy_ms          += TICKS_MS;

        if (task->ellapsed_time_ms >= task->time_ms) {
            // Fim do burst (tem prioridade sobre a preempção)
            sched_burst_done(&sim->ready_queue, core->id, task);
            core->bursts_done++;
            finish_burst(sim, task);
            task = ready_take(&sim->ready_queue, core->id);
        } else {
            // Decisão de escalonamento: continua com a mesma ou o escalonador troca-a
            task = sched_tick(&sim->ready_queue, core->id, task);
        }
    }

    LOG(who, "[THREAD] %s termina", name);
    return NULL;
}
