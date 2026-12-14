//
// Estruturas de dados de base: filas de PCBs, relógio, criação de PCBs e sockets.
// TP3: check_new_commands() passou para command_worker.c e check_blocked_queue() para
// block_worker.c (cada rotina fica junto da thread que a executa). Acrescentada a
// shared_queue_t (fila + mutex + variável de condição) para as filas partilhadas.
//
#include "queue.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/errno.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "debug.h"
#include "virtmem.h"

// escrito só por reset_time(), no main, antes de as threads arrancarem (depois é só lido)
static uint32_t start_time_ms = 0;

void reset_time(void) {
    start_time_ms = 0;
    start_time_ms = now_ms();
}

uint32_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ((uint32_t)(uint64_t)ts.tv_sec * 1000
         + (uint64_t)ts.tv_nsec / 1000000) - start_time_ms;
}

pcb_t *new_pcb(pid_t pid, uint32_t sockfd, uint32_t time_ms) {
    pcb_t *new_task = malloc(sizeof(pcb_t));
    if (!new_task) return NULL;

    new_task->pid = pid;
    new_task->status = TASK_COMMAND;
    new_task->slice_start_ms = 0;
    new_task->sockfd = sockfd;
    new_task->time_ms = time_ms;
    new_task->ellapsed_time_ms = 0;
    new_task->last_update_time_ms = 0;

    new_task->slice_used_ms = 0;
    new_task->arrival_ms = -1;
    new_task->first_run_ms = -1;
    new_task->level = 0;
    new_task->boost_seen = 0;

    new_task->requested_pages.count = 0;
    for (int i = 0; i < MAX_PAGES; i++) new_task->requested_pages.ids[i] = 0;
    if (create_page_table(&new_task->page_table, MAX_PAGES) < 0) {
        free(new_task);
        return NULL;
    }
    return new_task;
}

/* ------------------------------------------------------------------ */
/* Fila partilhada entre threads (command_queue, blocked_queue)        */
/* ------------------------------------------------------------------ */

void shared_queue_init(shared_queue_t *sq) {
    sq->q.head = NULL;
    sq->q.tail = NULL;
    sq->q.size = 0;
    pthread_mutex_init(&sq->lock, NULL);
    pthread_cond_init(&sq->not_empty, NULL);
}

void shared_queue_destroy(shared_queue_t *sq) {
    pthread_cond_destroy(&sq->not_empty);
    pthread_mutex_destroy(&sq->lock);
}

/* Põe o PCB na cauda e acorda uma thread que esteja à espera de elementos (se houver).
 * O signal é feito com o lock na mão: quem acorda só avança quando este unlock acontecer. */
void shared_queue_put(shared_queue_t *sq, pcb_t *pcb) {
    pthread_mutex_lock(&sq->lock);
    enqueue_pcb(&sq->q, pcb);
    pthread_cond_signal(&sq->not_empty);
    pthread_mutex_unlock(&sq->lock);
}

/* ------------------------------------------------------------------ */
/* Operações sobre queue_t (sem lock: quem chama tem de ter o lock     */
/* da fila, ou a fila tem de ser local à thread)                       */
/* ------------------------------------------------------------------ */

int enqueue_pcb(queue_t* q, pcb_t* task) {
    queue_elem_t* elem = malloc(sizeof(queue_elem_t));
    if (!elem) return 0;

    elem->pcb = task;
    elem->next = NULL;

    if (q->tail) {
        q->tail->next = elem;
    } else {
        q->head = elem;
    }
    q->tail = elem;
    q->size++;
    return 1;
}

pcb_t* dequeue_pcb(queue_t* q) {
    if (!q || !q->head) return NULL;

    queue_elem_t* node = q->head;
    pcb_t* task = node->pcb;

    q->head = node->next;
    if (!q->head)
        q->tail = NULL;

    free(node);
    q->size--;
    return task;
}

queue_elem_t *remove_queue_elem(queue_t* q, queue_elem_t* elem) {
    queue_elem_t* it = q->head;
    queue_elem_t* prev = NULL;
    while (it != NULL) {
        if (it == elem) {
            if (prev) {
                prev->next = it->next;
            } else {
                q->head = it->next;
            }
            if (it == q->tail) {
                q->tail = prev;
            }
            q->size--;
            return it;
        }
        prev = it;
        it = it->next;
    }
    printf("Queue element not found in queue\n");
    return NULL;
}

/**
 * @brief Set up the server socket for the scheduler.
 *
 * Creates a UNIX domain socket, binds it to SOCKET_PATH, sets it to listen and
 * to non-blocking mode.
 *
 * @return the server file descriptor on success, or -1 on failure
 */
int setup_server_socket(const char *socket_path) {
    int server_fd;
    struct sockaddr_un addr;

    unlink(socket_path);

    if ((server_fd = socket(AF_UNIX, SOCK_STREAM, 0)) < 0) {
        perror("socket");
        return -1;
    }

    memset(&addr, 0, sizeof(struct sockaddr_un));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, SOCKET_PATH, sizeof(addr.sun_path) - 1);

    if (bind(server_fd, (struct sockaddr *) &addr, sizeof(struct sockaddr_un)) < 0) {
        perror("bind");
        close(server_fd);
        return -1;
    }

    if (listen(server_fd, MAX_CLIENTS) < 0) {
        perror("listen");
        close(server_fd);
        return -1;
    }

    int flags = fcntl(server_fd, F_GETFL, 0);
    if (flags != -1) {
        if (fcntl(server_fd, F_SETFL, flags | O_NONBLOCK) == -1) {
            perror("fcntl: set non-blocking");
        }
    }
    return server_fd;
}

/**
 * When using read() we can get partial reads, so loop until the full message arrives.
 * @return bytes read, 0 if no data available (non-blocking), -1 on error / peer closed
 */
ssize_t receive_msg(int sockfd, void *msg, ssize_t msg_len) {
    ssize_t want = msg_len;
    ssize_t off = 0;

    while (off < want) {
        ssize_t n = read(sockfd, ((char*)msg) + off, want - off);
        if (n > 0) {
            off += n;
            if (off == want) return off;
        }
        if (n == 0)  return -1; // peer closed
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            perror("read");
            return -1;
        }
    }
    return off;
}
