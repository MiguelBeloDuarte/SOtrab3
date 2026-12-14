//
// Output do simulador.
//
// 1) Traces da memória virtual: HIT, FAULT, EVICT, DIRTY, SWAP-IN, SWAP-OUT.
//    Ligados por omissão; --quiet desliga-os (útil para cenários grandes).
// 2) LOG / LOG_CORE: uma linha de escalonamento ou de thread, com o instante e quem a escreveu:
//       [t=  1230] [CORE 1]  RR escolheu pid 456 ...
//       [t=  1240] [CMD]     pid 457 pede RUN de 300 ms ...
//    Cada LOG é UM printf: o stdio do glibc tranca o stdout em cada chamada, por isso uma
//    linha nunca sai misturada com a de outra thread.
//
// As cores só são usadas quando o stdout é um terminal (num ficheiro .log saem sem códigos ANSI).
//

#ifndef TRACE_H
#define TRACE_H

#include <stdio.h>
#include <stdint.h>

extern int vm_trace;    // 1 = imprime cada acesso à memória; 0 = só os totais
extern int vm_color;    // 1 = cores ANSI

uint32_t now_ms(void);  // queue.c: ms desde o arranque do simulador

#define C_HEAD  (vm_color ? "\033[1;36m" : "")   // cabeçalho do burst
#define C_HIT   (vm_color ? "\033[32m"   : "")   // acerto
#define C_FAULT (vm_color ? "\033[31m"   : "")   // falta de página
#define C_EVICT (vm_color ? "\033[35m"   : "")   // substituição
#define C_DIRTY (vm_color ? "\033[33m"   : "")   // página suja / escrita
#define C_SWAP  (vm_color ? "\033[34m"   : "")   // acesso ao disco (swap)
#define C_DIM   (vm_color ? "\033[2m"    : "")   // informação secundária
#define C_RST   (vm_color ? "\033[0m"    : "")

// printf condicional: só imprime com os traces da memória ligados
#define TRACE(...) do { if (vm_trace) printf(__VA_ARGS__); } while (0)

// Linha de log de uma thread: who = "[CMD]", "[BLOCK]", "[MAIN]", "[THREAD]", "[MLFQ]"
#define LOG(who, fmt, ...) \
    printf("[t=%6u] %-9s " fmt "\n", now_ms(), who, ##__VA_ARGS__)

// Linha de log de um core_worker: [CORE n]
#define LOG_CORE(core_id, fmt, ...) \
    printf("[t=%6u] [CORE %d]  " fmt "\n", now_ms(), core_id, ##__VA_ARGS__)

#endif // TRACE_H
