//
// Created by Martijn Kuipers on 20/10/2025.
//
// TP3: campos do RR/MLFQ (vindos do TP1) e regra de posse do PCB.
//

#ifndef PCB_H
#define PCB_H
#include <stdint.h>

#include "msg.h"
#include "virtmem_types.h"

typedef enum  {
    TASK_COMMAND = 0,   // Task has connected and is waiting for instructions
    TASK_BLOCKED,       // Task is blocked (waiting/IO wait)
    TASK_RUNNING,       // Task is in the ready queue or currently running
    TASK_STOPPED,       // Task has finished execution (sent DONE), waiting for more messages
    TASK_TERMINATED,    // Task has been terminated and will be removed
} task_status_en;

/*
 * Regra de posse (TP3): em cada instante, um PCB está num SÓ sítio:
 *   command_queue | ready_queue | blocked_queue | um core
 * Quem o tem é o único que lhe mexe. Nas filas, o acesso é protegido pelo lock da fila.
 * Num core, o PCB é privado desse core_worker, por isso não precisa de lock.
 * Ao passar o PCB para outra fila, a thread deixa de lhe tocar.
 */
typedef struct pcb_st{
    int32_t pid;                   // Process ID
    task_status_en status;         // Current status of the task defined by the pcb
    uint32_t time_ms;              // Time requested by application in milliseconds
    uint32_t ellapsed_time_ms;     // Time ellapsed since start in milliseconds
    uint32_t slice_start_ms;       // Time when the current time slice started
    uint32_t sockfd;               // Socket file descriptor for communication with the application
    uint32_t last_update_time_ms;  // Last time the PCB was updated

    // Escalonamento (RR / MLFQ, como no TP1)
    uint32_t slice_used_ms;        // tempo de CPU gasto no time-slice atual
    int32_t  arrival_ms;           // instante do 1.º RUN (-1 = ainda não chegou)
    int32_t  first_run_ms;         // 1.ª vez num core (-1 = ainda não correu)
    int32_t  level;                // MLFQ: nível de prioridade (0 = mais alta)
    uint32_t boost_seen;           // MLFQ: último boost que este PCB já recebeu

    page_info_t requested_pages;   // Pages requested by the application in the current burst
    page_table_t page_table;       // Page table of the application
} pcb_t;

#endif //PCB_H
