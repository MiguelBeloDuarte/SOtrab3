//
// command_worker: thread que recebe os pedidos das aplicações (TP3).
//
// A cada tick executa check_new_commands():
//   1. aceita as aplicações que se ligaram ao socket → novo PCB na command_queue
//   2. percorre a command_queue (com o lock) e lê, sem bloquear, a mensagem de cada PCB:
//        RUN   → sai da command_queue e vai para a ready_queue   (acorda um core)
//        BLOCK → sai da command_queue e vai para a blocked_queue (acorda o block_worker)
//        socket fechado → a aplicação terminou: liberta a memória e o PCB
//   3. só DEPOIS de largar o lock da command_queue responde (ACK) e publica os PCBs nas
//      outras filas. Assim nunca tem dois locks ao mesmo tempo (não há risco de deadlock)
//      e não segura a command_queue enquanto escreve nos sockets.
//
// Ordem importante: o ACK é enviado ANTES de o PCB entrar na ready/blocked queue.
// Se fosse ao contrário, um core podia correr o burst e enviar o DONE antes do ACK,
// e a aplicação (que espera ACK e depois DONE) recebia as mensagens trocadas.
//
#include "sim.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/socket.h>

#include "debug.h"
#include "trace.h"

static uint32_t next_pcb_id = 0;   // só o command_worker cria PCBs: não precisa de lock

/* Aceita todas as ligações pendentes (o socket é não bloqueante) e cria um PCB para cada. */
static void accept_new_clients(sim_t *sim) {
    while (1) {
        int client_fd = accept(sim->server_fd, NULL, NULL);
        if (client_fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            if (errno == EMFILE || errno == ENFILE) perror("accept: too many fds");
            else if (errno != EAGAIN && errno != EWOULDBLOCK) perror("accept");
            return;                                     // não há mais ligações pendentes
        }
        int flags = fcntl(client_fd, F_GETFL, 0);
        if (flags != -1 && fcntl(client_fd, F_SETFL, flags | O_NONBLOCK) == -1) {
            perror("fcntl: set non-blocking");
        }
        int fdflags = fcntl(client_fd, F_GETFD, 0);
        if (fdflags != -1) fcntl(client_fd, F_SETFD, fdflags | FD_CLOEXEC);

        pcb_t *pcb = new_pcb((int32_t) ++next_pcb_id, (uint32_t) client_fd, 0);
        if (!pcb) {
            close(client_fd);
            continue;
        }
        LOG("[CMD]", "nova aplicação ligada (fd %d) → command_queue", client_fd);
        shared_queue_put(&sim->command_queue, pcb);
    }
}

/* A aplicação fechou o socket: resumo + libertar memória (vm_lock), fechar e libertar o PCB. */
static void terminate_process(sim_t *sim, pcb_t *pcb) {
    LOG("[CMD]", "pid %d terminou (socket fechado) → liberta a memória", pcb->pid);
    free_pages(sim->frame_table, &sim->swap, pcb);
    free(pcb->page_table.ptes);
    close(pcb->sockfd);
    free(pcb);
}

void check_new_commands(sim_t *sim) {
    accept_new_clients(sim);

    // Listas LOCAIS (só desta thread): o que sai da command_queue nesta passagem
    queue_t to_ready = {0}, to_blocked = {0}, closed = {0};

    pthread_mutex_lock(&sim->command_queue.lock);
    queue_elem_t *elem = sim->command_queue.q.head;
    while (elem != NULL) {
        pcb_t *pcb = elem->pcb;
        queue_elem_t *next = elem->next;
        msg_t msg;

        ssize_t n = receive_msg((int) pcb->sockfd, &msg, sizeof(msg_t));   // não bloqueia
        if (n == 0) {                    // ainda não há mensagem desta aplicação
            elem = next;
            continue;
        }

        if (n < 0) {
            DBG("Connection closed by client (fd=%d)", pcb->sockfd);
            enqueue_pcb(&closed, pcb);
        } else if (msg.request == PROCESS_REQUEST_RUN) {
            pcb->pid = msg.pid;
            pcb->time_ms = msg.time_ms;
            pcb->ellapsed_time_ms = 0;
            pcb->status = TASK_RUNNING;
            pcb->requested_pages = msg.pages;
            if (pcb->arrival_ms < 0) pcb->arrival_ms = (int32_t) now_ms();   // 1.º RUN = chegada
            enqueue_pcb(&to_ready, pcb);
        } else if (msg.request == PROCESS_REQUEST_BLOCK) {
            pcb->pid = msg.pid;
            pcb->time_ms = msg.time_ms;
            pcb->status = TASK_BLOCKED;
            enqueue_pcb(&to_blocked, pcb);
        } else {
            printf("Unexpected message received from client\n");
            elem = next;
            continue;
        }
        remove_queue_elem(&sim->command_queue.q, elem);
        free(elem);
        elem = next;
    }
    pthread_mutex_unlock(&sim->command_queue.lock);

    // Fora do lock da command_queue: responder e passar os PCBs às outras threads
    pcb_t *pcb;
    while ((pcb = dequeue_pcb(&closed)) != NULL) {
        terminate_process(sim, pcb);
    }
    while ((pcb = dequeue_pcb(&to_ready)) != NULL) {
        send_to_app(pcb, PROCESS_REQUEST_ACK);                      // 1.º o ACK ...
        LOG("[CMD]", "pid %d pede RUN de %u ms (%u páginas) → ready_queue",
            pcb->pid, pcb->time_ms, pcb->requested_pages.count);
        ready_put(&sim->ready_queue, pcb);                          // ... depois publica (acorda um core)
    }
    while ((pcb = dequeue_pcb(&to_blocked)) != NULL) {
        send_to_app(pcb, PROCESS_REQUEST_ACK);
        LOG("[CMD]", "pid %d pede BLOCK de %u ms → blocked_queue", pcb->pid, pcb->time_ms);
        shared_queue_put(&sim->blocked_queue, pcb);                // acorda o block_worker
    }
}

void *command_worker(void *arg) {
    sim_t *sim = (sim_t *) arg;
    thread_announce("command_worker", "[CMD]");

    // Os sockets são não bloqueantes: verifica-os a cada tick (como o ciclo do código base)
    while (sim_running(sim)) {
        check_new_commands(sim);
        usleep(TICKS_MS * 1000);
    }

    LOG("[CMD]", "[THREAD] command_worker termina");
    return NULL;
}
