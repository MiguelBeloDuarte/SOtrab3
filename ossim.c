//
// OSSIM — programa principal do simulador concorrente (TP3).
//
// main():
//   1. lê os argumentos (--cores, --sched, --slice, --vm, --pframes, ...)
//   2. cria as estruturas partilhadas (filas, frame table, swap) e o socket
//   3. bloqueia SIGINT/SIGTERM (as threads criadas a seguir herdam a máscara)
//   4. lança as threads: N core_worker + 1 command_worker + 1 block_worker
//   5. espera pelo Ctrl-C com sigwait() — só o main recebe o sinal
//   6. termina as threads (running = 0, acorda quem está a dormir, pthread_join) e arruma
//
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "sim.h"
#include "trace.h"

static int rand_seed = -1;     // --seed N: torna o RANDOM reprodutível

int parse_uint_arg(const char *name, const char *val, int min, int *out) {
    char *endptr;
    errno = 0;
    long v = strtol(val, &endptr, 10);
    if (errno != 0 || *endptr != '\0' || v < min) {
        fprintf(stderr, "Error: invalid number for %s: %s\n", name, val);
        return -1;
    }
    *out = (int)v;
    return 0;
}

static void usage(const char *prog) {
    printf("Usage: %s [--cores N] [--sched FIFO|RR|MLFQ] [--slice MS]\n"
           "          [--vm FIFO|RANDOM|LRU|NRU|CLOCK] [--vpages N] [--pframes N] [--threshold N]\n"
           "          [--quiet] [--seed N]\n"
           "  --cores N      nº de cores = nº de threads core_worker (omissão: 1, máx. %d)\n"
           "  --sched ALGO   escalonador (omissão: FIFO)\n"
           "  --slice MS     time-slice do RR e do MLFQ (omissão: %d ms)\n"
           "  --vm ALGO      substituição de páginas (omissão: FIFO)\n"
           "  --pframes N    frames da RAM (omissão: 10)\n"
           "  --threshold N  frames livres mínimas; 0 = expulsa só na falta (omissão: 3)\n"
           "  --quiet        sem trace de cada acesso à memória\n"
           "  --seed N       semente do RANDOM\n",
           prog, MAX_CORES, TIME_SLICE_MS);
}

int parse_args(int argc, char *argv[], int *cores, int *vpages, int *pframes, int *threshold) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--cores") == 0) {
            if (i + 1 >= argc || parse_uint_arg("--cores", argv[++i], 1, cores) < 0) return -1;
            if (*cores > MAX_CORES) {
                fprintf(stderr, "Error: --cores must be between 1 and %d\n", MAX_CORES);
                return -1;
            }
        } else if (strcmp(argv[i], "--vpages") == 0) {
            if (i + 1 >= argc || parse_uint_arg("--vpages", argv[++i], 1, vpages) < 0) return -1;
        } else if (strcmp(argv[i], "--pframes") == 0) {
            if (i + 1 >= argc || parse_uint_arg("--pframes", argv[++i], 1, pframes) < 0) return -1;
        } else if (strcmp(argv[i], "--threshold") == 0) {
            if (i + 1 >= argc || parse_uint_arg("--threshold", argv[++i], 0, threshold) < 0) return -1;
        } else if (strcmp(argv[i], "--vm") == 0) {
            if (i + 1 >= argc || set_eviction_algo(argv[++i]) < 0) {
                fprintf(stderr, "Error: --vm requires FIFO, RANDOM, LRU, NRU or CLOCK\n");
                return -1;
            }
        } else if (strcmp(argv[i], "--sched") == 0) {
            if (i + 1 >= argc || set_sched_algo(argv[++i]) < 0) {
                fprintf(stderr, "Error: --sched requires FIFO, RR or MLFQ\n");
                return -1;
            }
        } else if (strcmp(argv[i], "--slice") == 0) {
            int ms;
            if (i + 1 >= argc || parse_uint_arg("--slice", argv[++i], 1, &ms) < 0) return -1;
            if (set_time_slice(ms) < 0) {
                fprintf(stderr, "Error: --slice must be >= %d ms (1 tick)\n", TICKS_MS);
                return -1;
            }
        } else if (strcmp(argv[i], "--quiet") == 0) {
            vm_trace = 0;                                    // só os totais
        } else if (strcmp(argv[i], "--trace") == 0) {
            vm_trace = 1;                                    // (já é o valor por omissão)
        } else if (strcmp(argv[i], "--seed") == 0) {
            if (i + 1 >= argc || parse_uint_arg("--seed", argv[++i], 0, &rand_seed) < 0) return -1;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 1;
        } else {
            fprintf(stderr, "Unknown option: %s\nTry --help\n", argv[i]);
            return -1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Lançamento e fim das threads                                       */
/* ------------------------------------------------------------------ */

/* Cria as 2 + N threads. Todas recebem um ponteiro para o estado partilhado (sim_t);
 * cada core_worker recebe o seu core_t (que aponta para o sim_t). */
static int start_threads(sim_t *sim) {
    if (pthread_create(&sim->command_thread, NULL, command_worker, sim) != 0) {
        perror("pthread_create command_worker");
        return -1;
    }
    if (pthread_create(&sim->block_thread, NULL, block_worker, sim) != 0) {
        perror("pthread_create block_worker");
        return -1;
    }
    for (int c = 0; c < sim->num_cores; c++) {
        core_t *core = &sim->cores[c];
        core->id = c;
        core->sim = sim;
        if (pthread_create(&core->thread, NULL, core_worker, core) != 0) {
            perror("pthread_create core_worker");
            return -1;
        }
    }
    LOG("[MAIN]", "lançadas %d threads: %d core_worker + command_worker + block_worker",
        sim->num_cores + 2, sim->num_cores);
    return 0;
}

/* Pede a todas as threads que terminem e espera por elas (pthread_join). */
static void stop_threads(sim_t *sim) {
    atomic_store(&sim->running, 0);

    // Acordar quem está a dormir numa variável de condição (senão nunca via running == 0)
    ready_shutdown(&sim->ready_queue);                       // cores parados em ready_take()
    pthread_mutex_lock(&sim->blocked_queue.lock);
    pthread_cond_broadcast(&sim->blocked_queue.not_empty);   // block_worker
    pthread_mutex_unlock(&sim->blocked_queue.lock);

    pthread_join(sim->command_thread, NULL);
    pthread_join(sim->block_thread, NULL);
    for (int c = 0; c < sim->num_cores; c++) {
        pthread_join(sim->cores[c].thread, NULL);
    }
    LOG("[MAIN]", "todas as threads terminaram (pthread_join)");
}

/* Depois do join: quanto trabalhou cada core (prova de que os bursts correram em paralelo). */
static void print_core_stats(sim_t *sim) {
    uint32_t total = now_ms();
    uint32_t sum = 0;
    printf("\nUtilização dos cores (%s, %d core(s), %u ms de simulação):\n",
           get_sched_algo_str(), sim->num_cores, total);
    for (int c = 0; c < sim->num_cores; c++) {
        core_t *core = &sim->cores[c];
        sum += core->busy_ms;
        printf("  CORE %d: %u bursts concluídos, %u ms ocupado (%.0f%%)\n", c, core->bursts_done,
               core->busy_ms, total ? 100.0 * core->busy_ms / total : 0.0);
    }
    printf("  Total de CPU simulado: %u ms em %u ms de tempo real\n", sum, total);
}

int main(int argc, char *argv[]) {
    // stdout linha a linha: com o output num .log, os traces não se perdem nem se baralham com o stderr
    setvbuf(stdout, NULL, _IOLBF, 0);
    vm_color = isatty(STDOUT_FILENO);

    int num_cores = 1;
    int num_vpages = 16;
    int num_pframes = 10;
    int min_pages_threshold = 3;

    int res = parse_args(argc, argv, &num_cores, &num_vpages, &num_pframes, &min_pages_threshold);
    if (res > 0) return EXIT_SUCCESS;
    if (res < 0) return EXIT_FAILURE;

    printf("OSSIM: cores=%d, scheduler=%s", num_cores, get_sched_algo_str());
    if (strcmp(get_sched_algo_str(), "FIFO") != 0) printf(" (slice=%u ms)", get_time_slice());
    printf(", eviction=%s, vpages=%d, pframes=%d, threshold=%d\n",
           get_eviction_algo_str(), num_vpages, num_pframes, min_pages_threshold);
    if (min_pages_threshold == 0) {
        printf("       threshold 0: substituição a pedido (expulsa só numa falta com a RAM cheia, como nos slides)\n");
    } else {
        printf("       threshold %d: o daemon mantém %d frames livres antes de cada acesso (memória útil = %d frames)\n",
               min_pages_threshold, min_pages_threshold, num_pframes - min_pages_threshold);
    }

    // ---- Estado partilhado ----
    sim_t sim;
    memset(&sim, 0, sizeof sim);
    sim.num_cores = num_cores;
    sim.threshold = min_pages_threshold;
    atomic_init(&sim.running, 1);
    shared_queue_init(&sim.command_queue);
    shared_queue_init(&sim.blocked_queue);

    sim.frame_table = create_frame_table(num_pframes);
    if (sim.frame_table == NULL) {
        fprintf(stderr, "Failed to create frame table\n");
        return EXIT_FAILURE;
    }
    if (rand_seed >= 0) srand((unsigned)rand_seed);  // depois de create_frame_table(), que faz srand(time(NULL))

    sim.cores = calloc((size_t) num_cores, sizeof(core_t));
    if (sim.cores == NULL) {
        fprintf(stderr, "Failed to allocate cores\n");
        return EXIT_FAILURE;
    }

    sim.server_fd = setup_server_socket(SOCKET_PATH);
    if (sim.server_fd < 0) {
        fprintf(stderr, "Failed to set up server socket\n");
        return EXIT_FAILURE;
    }
    printf("Scheduler server listening on %s...\n", SOCKET_PATH);
    reset_time();
    ready_init(&sim.ready_queue, num_cores);         // depois do reset_time (instante do 1.º boost)

    // ---- Sinais ----
    // Escrever num socket de uma aplicação que já fechou não deve matar o simulador.
    signal(SIGPIPE, SIG_IGN);
    // SIGINT/SIGTERM bloqueados ANTES de criar as threads: elas herdam a máscara, por isso
    // nenhum worker é interrompido a meio (ex.: com um lock na mão). Só o main os recebe, com sigwait.
    sigset_t stop_signals;
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGINT);
    sigaddset(&stop_signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &stop_signals, NULL);

    // ---- Threads ----
    if (start_threads(&sim) < 0) return EXIT_FAILURE;

    int sig = 0;
    sigwait(&stop_signals, &sig);                    // o main dorme aqui até ao Ctrl-C
    LOG("[MAIN]", "recebido o sinal %d → a terminar as threads", sig);

    stop_threads(&sim);
    print_core_stats(&sim);

    printf("[Scheduler] Cleaning up and shutting down...\n");
    close(sim.server_fd);
    unlink(SOCKET_PATH);
    destroy_swap(&sim.swap);
    ready_destroy(&sim.ready_queue);
    shared_queue_destroy(&sim.command_queue);
    shared_queue_destroy(&sim.blocked_queue);
    free(sim.cores);
    printf("[Scheduler] Shutdown complete.\n");
    return 0;
}
