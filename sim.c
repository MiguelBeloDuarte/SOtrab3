//
// Funções comuns às threads do simulador (TP3).
//
#define _GNU_SOURCE
#include "sim.h"

#include <pthread.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/syscall.h>

#include "trace.h"

/**
 * Chamada no início de cada thread: dá-lhe um nome (aparece em `ps -L` e `top -H`) e
 * escreve no log o seu TID (identificador da thread no kernel Linux). TIDs diferentes
 * com o mesmo PID = threads independentes do mesmo processo.
 */
void thread_announce(const char *thread_name, const char *log_who) {
    pthread_setname_np(pthread_self(), thread_name);   // nome com no máximo 15 caracteres
    LOG(log_who, "[THREAD] %-14s a correr: tid %ld (pid do ossim %d)",
        thread_name, (long) syscall(SYS_gettid), (int) getpid());
}

/**
 * Envia ACK ou DONE à aplicação dona do PCB, com o instante atual do simulador.
 * Cada aplicação tem o seu socket e só uma thread de cada vez tem o PCB (regra de posse,
 * pcb.h), por isso nunca há duas threads a escrever no mesmo socket ao mesmo tempo.
 */
int send_to_app(pcb_t *pcb, process_request_t request) {
    msg_t msg = {
        .pid = pcb->pid,
        .request = request,
        .time_ms = now_ms()
    };
    if (write(pcb->sockfd, &msg, sizeof(msg_t)) != sizeof(msg_t)) {
        perror("write");
        return -1;
    }
    return 0;
}
