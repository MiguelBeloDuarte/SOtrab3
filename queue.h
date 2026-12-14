#ifndef QUEUE_H
#define QUEUE_H
#include <stdint.h>
#include <pthread.h>
#include <sys/types.h>

#define MAX_CLIENTS 128

#include "pcb.h"
#include "virtmem_types.h"

// Define singly linked list elements
typedef struct queue_elem_st queue_elem_t;

typedef struct queue_elem_st {
    pcb_t *pcb;
    struct queue_elem_st *next;
} queue_elem_t;

// Define the queue structure
// We define the head and the tail to make it easier to enqueue and dequeue
// NOTA (TP3): queue_t não tem lock. Sozinha serve para listas locais de uma thread;
// para filas partilhadas entre threads usa-se shared_queue_t (abaixo).
typedef struct queue_st  {
    queue_elem_t* head;
    queue_elem_t* tail;
    ssize_t size;
} queue_t;

/*
 * Fila partilhada entre threads (TP3): command_queue e blocked_queue.
 *   lock       exclusão mútua: só uma thread de cada vez lê ou altera a fila
 *   not_empty  variável de condição: quem precisa de trabalho dorme até a fila ter elementos
 *              (usada pelo block_worker na blocked_queue; a command_queue não a usa, porque o
 *              command_worker espera por mensagens nos sockets e não por elementos na fila)
 * A ready_queue tem um tipo próprio (ready_queue_t, scheduler.h): no MLFQ tem vários níveis.
 */
typedef struct shared_queue_st {
    queue_t         q;
    pthread_mutex_t lock;
    pthread_cond_t  not_empty;
} shared_queue_t;

void shared_queue_init(shared_queue_t *sq);
void shared_queue_destroy(shared_queue_t *sq);
void shared_queue_put(shared_queue_t *sq, pcb_t *pcb);   // lock → enqueue → signal → unlock

uint32_t now_ms(void);
void reset_time(void);

/**
 * @brief Create a new pcb (process control block)
 *
 * @param pid The process ID of the task
 * @param sockfd The socket file descriptor for communication with the application
 * @param time_ms a time field (either for run or block)
 */
pcb_t *new_pcb(int32_t pid, uint32_t sockfd, uint32_t time_ms);

/**
 * @brief Enqueue a pcb into the queue (at the tail, FIFO order)
 * @return 1 on success, 0 on failure
 */
int enqueue_pcb(queue_t* q, pcb_t* task);

/**
 * @brief Dequeue a pcb from the head of the queue (FIFO order)
 * @return The pcb at the front of the queue, or NULL if the queue is empty
 */
pcb_t* dequeue_pcb(queue_t* q);

/**
 * @brief Remove a specific element from the queue.
 * Neither the element, nor the pcb inside the element, are freed.
 * @return The removed element, or NULL if the element was not found
 */
queue_elem_t *remove_queue_elem(queue_t* q, queue_elem_t* elem);

ssize_t receive_msg(int sockfd, void *msg, ssize_t msg_len);

int setup_server_socket(const char *socket_path);
#endif //QUEUE_H
