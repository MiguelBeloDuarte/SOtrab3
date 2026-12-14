//
// Subsistema de memória virtual (TP2) — partilhado pelos vários cores no TP3.
//
// Algoritmos FIFO, RANDOM, LRU, NRU e CLOCK, instrumentados. Em cada acesso imprime o que acontece na RAM e no swap:
//   [HIT]      a página está em RAM: apenas atualiza o campo de acesso
//   [FAULT]    falta de página
//   [EVICT]    é preciso expulsar uma página: o algoritmo escolhe a vítima
//   [DIRTY]    a vítima está suja (M=1) e tem de ir para o swap / uma escrita sujou a página
//   [CLEAN]    a vítima está limpa (M=0) e é descartada sem escrita
//   [SWAP-OUT] guarda a página no swap      [SWAP-IN] traz a página do swap
//   [LOAD]     a página ocupa uma frame
//   [DAEMON]   (só com --threshold > 0) faltam frames livres antes do acesso
// Depois de cada acesso imprime "Estado: RAM tem ... | Swap tem ..." e, quando o processo
// termina, a tabela "Resumo dos acontecimentos" com os totais.
//
// SINCRONIZAÇÃO (TP3): vm_lock
//   A RAM (frame table), o swap, as tabelas de páginas, a estrutura de evicção, o relógio
//   lógico, os contadores e o registo de acontecimentos são UM recurso partilhado por todos os
//   cores (o core 0 pode expulsar uma página de um processo que corre no core 1).
//   Por isso há um único mutex, vm_lock, e só as duas funções públicas o usam:
//     handle_pages()  (core_worker)     serve a lista de páginas de um burst
//     free_pages()    (command_worker)  liberta a memória de um processo que terminou
//   Todas as outras funções deste ficheiro são chamadas a partir destas duas, já com o lock.
//   O lock é tomado uma vez por burst (e não por acesso): os acessos de um burst ficam
//   seguidos no log e o burst é atómico para a memória. Como servir as páginas não consome
//   tempo simulado (o tempo de CPU é o do burst), o lock é curto.
//   Ordem dos locks: vm_lock → stdout (flockfile). Nunca o contrário, por isso não há deadlock.
//

#include "virtmem_types.h"
#include "virtmem.h"
#include "trace.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <pthread.h>

#include "queue.h"

/* Algoritmos disponíveis, pela MESMA ordem do enum eviction_algo_en (virtmem.h):
 * o índice da string é o valor do enum. */
const char* eviction_algo_str[] = { "FIFO", "RANDOM", "LRU", "NRU", "CLOCK", NULL };

static eviction_algo_en eviction_algo = FIFO;   // escolhido no main antes das threads; depois só é lido

static pthread_mutex_t vm_lock = PTHREAD_MUTEX_INITIALIZER;   // protege todo o estado da memória

int vm_trace = 1;                 // traces ligados por omissão (--quiet desliga)
int vm_color = 0;                 // definido no main(): só com terminal

static uint32_t vm_clock = 0;     // relógio lógico: nº do acesso (timestamp sem empates, preciso para o LRU)

static int npageacc = 0;          // acessos
static int npagehits = 0;         // acertos
static int npagefaults = 0;       // faltas de página (= novas + swap-in)
static int npagenew = 0;          // faltas de páginas usadas pela 1.ª vez
static int nswapin = 0;           // leituras do disco
static int nswapout = 0;          // escritas no disco
static int ndiscarded = 0;        // expulsões de páginas limpas (sem escrita)

int set_eviction_algo(const char *ev_str) {
    for (int i = 0; eviction_algo_str[i] != NULL; i++) {
        if (strcasecmp(eviction_algo_str[i], ev_str) == 0) {
            eviction_algo = (eviction_algo_en) i;
            return eviction_algo;
        }
    }
    return -1;
}

const char *get_eviction_algo_str(void) {
    return eviction_algo_str[eviction_algo];
}

/* Porque é que o algoritmo escolheu a vítima (para o trace). */
static const char *eviction_reason(void) {
    switch (eviction_algo) {
        case FIFO:   return "escolhe a mais antiga";
        case RANDOM: return "escolhe ao acaso";
        case LRU:    return "escolhe a usada há mais tempo";
        case NRU:    return "escolhe a menos usada nos últimos bursts";
        case CLOCK:  return "escolhe a primeira com U=0 a partir do ponteiro";
    }
    return "escolhe";
}

/* Título da estrutura de evicção no trace, conforme o algoritmo. */
static const char *queue_label(int before) {
    switch (eviction_algo) {
        case FIFO:   return before ? "fila FIFO antes (cabeça → cauda)" : "fila FIFO depois (entra na cauda)";
        case RANDOM: return before ? "frames candidatas" : "frames ocupadas";
        case LRU:    return before ? "frames antes (t = último acesso)" : "frames depois (t = último acesso)";
        case NRU:    return before ? "frames antes (R, M, h = histórico de R)" : "frames depois (R, M, h = histórico de R)";
        case CLOCK:  return before ? "relógio antes (> = ponteiro, U = use bit)" : "relógio depois (> = ponteiro, U = use bit)";
    }
    return "frames";
}

/* ------------------------------------------------------------------ */
/* Registo dos acontecimentos (para a tabela de resumo)              */
/* ------------------------------------------------------------------ */

#define MAX_EVICT_PER_ACCESS 8

typedef struct {
    int     n;                                  // nº global do acesso
    int32_t pid;                                // processo que fez o acesso
    int     vpn;
    int     write;                              // 1 = escrita
    char    result;                             // 'H' hit, 'F' fault, 'E' erro
    int     nevict;                             // expulsões feitas durante este acesso
    int32_t ev_pid[MAX_EVICT_PER_ACCESS];
    int     ev_vpn[MAX_EVICT_PER_ACCESS];
    int     ev_swapout[MAX_EVICT_PER_ACCESS];   // 1 = foi gravada no swap
    int     swapin;                             // 1 = a página veio do swap
} vm_event_t;

static vm_event_t *events = NULL;
static int nevents = 0, cap_events = 0;
static int cur_event = -1;                      // acesso em curso (-1 fora de handle_pages)

static vm_event_t *current_event(void) {
    return (cur_event >= 0) ? &events[cur_event] : NULL;
}

void vm_access_begin(int32_t pid, int vpn, int is_write) {
    if (nevents == cap_events) {
        int ncap = cap_events ? cap_events * 2 : 64;
        vm_event_t *tmp = realloc(events, (size_t)ncap * sizeof(vm_event_t));
        if (!tmp) { cur_event = -1; return; }     // sem memória: perde-se só o resumo
        events = tmp;
        cap_events = ncap;
    }
    cur_event = nevents++;
    vm_event_t *ev = &events[cur_event];
    memset(ev, 0, sizeof(*ev));
    ev->n = cur_event + 1;
    ev->pid = pid;
    ev->vpn = vpn;
    ev->write = is_write;
    ev->result = 'E';
    TRACE("[acesso %d] pid %d %s da página %d\n", ev->n, pid, is_write ? "ESCRITA" : "leitura", vpn);
}

/* ------------------------------------------------------------------ */
/* Criação de estruturas                                              */
/* ------------------------------------------------------------------ */

frame_table_t *create_frame_table(int num_pframes) {
    if (num_pframes <= 0) {
        printf("create_frame_table: invalid num_pframes=%d\n", num_pframes);
        return NULL;
    }

    frame_table_t *ft = malloc(sizeof(frame_table_t));
    if (!ft) {
        printf("Cannot allocate memory for frame table\n");
        return NULL;
    }

    ft->frames = calloc((size_t)num_pframes, sizeof(frame_desc_t));
    if (!ft->frames) {
        printf("Cannot allocate memory for frame descriptors\n");
        free(ft);
        return NULL;
    }
    ft->num_pframes = num_pframes;
    for (int i = 0; i < num_pframes; i++) ft->frames[i].pid = -1;   // frame sem dono

    if (init_free_stack(&ft->free_stack, num_pframes) < 0) {
        free(ft->frames);
        free(ft);
        return NULL;
    }
    if (init_eviction_arr(&ft->eviction_order, num_pframes) < 0) {
        printf("Cannot allocate memory for eviction order\n");
        free(ft->free_stack.ids);
        free(ft->frames);
        free(ft);
        return NULL;
    }
    return ft;
}

int create_page_table(page_table_t *pt, int num_vpages) {
    if (pt == NULL || num_vpages <= 0) {
        printf("Invalid page table\n");
        return -1;
    }
    pt->ptes = malloc((size_t)num_vpages * sizeof(pte_t));
    if (pt->ptes == NULL) {
        printf("Cannot allocate memory for page table\n");
        return -1;
    }
    pt->nvalid = num_vpages;
    for (int i = 0; i < num_vpages; ++i) {
        pt->ptes[i].pfn = INVALID_PFN;
        pt->ptes[i].present = 0;
        pt->ptes[i].referenced = 0;
        pt->ptes[i].dirty = 0;
        pt->ptes[i].last_accessed = 0;
    }
    return 0;
}

int is_active(pte_t *page) {
    return page != NULL && page->present;
}

int is_valid(pte_t *page) {
    return page != NULL && page->pfn != INVALID_PFN;
}

pte_t *find_page(page_table_t *pt, int32_t vpn) {
    // correção: era "vpn > nvalid", o que deixava ler ptes[nvalid] (fora do array)
    if (pt == NULL || vpn < 0 || (uint32_t)vpn >= pt->nvalid) {
        return NULL;
    }
    return &pt->ptes[vpn];
}

/* ------------------------------------------------------------------ */
/* Pilha de frames livres                                            */
/* ------------------------------------------------------------------ */

int init_free_stack(free_stack_t *stack, int num_pframes) {
    if (stack == NULL || num_pframes <= 0) {
        printf("Invalid free stack\n");
        return -1;
    }
    stack->ids = malloc((size_t)num_pframes * sizeof(uint32_t));
    if (stack->ids == NULL) {
        printf("Cannot allocate memory for free stack\n");
        return -1;
    }
    stack->top = num_pframes - 1;
    stack->max_size = num_pframes;
    for (int i = 0; i < num_pframes; ++i) stack->ids[i] = i;
    return 0;
}

int push_free_frame(free_stack_t *stack, int pfn) {
    if (stack == NULL || pfn < 0 || stack->top >= (stack->max_size - 1)) {
        return 0;
    }
    stack->ids[++(stack->top)] = (uint32_t)pfn;
    return 1;
}

// FIFO na prática: devolve o elemento mais antigo (fundo) e faz shift.
int pop_free_frame(free_stack_t *stack) {
    if (stack == NULL || stack->top < 0) return INVALID_PFN;
    int pfn = stack->ids[0];
    for (int i = 1; i <= stack->top; ++i) stack->ids[i - 1] = stack->ids[i];
    stack->top--;
    return pfn;
}

/* ------------------------------------------------------------------ */
/* Traces: fila de evicção e estado da RAM / swap                    */
/* ------------------------------------------------------------------ */

/* Imprime a fila (eviction_order) da cabeça (próxima vítima) para a cauda (mais recente).
 * Formato: <página>@f<frame>, com '*' se a página estiver suja. O pid só aparece
 * quando há páginas de mais de um processo na fila. */
static void print_queue(frame_table_t *ft, const char *label) {
    array_t *a = &ft->eviction_order;
    printf("              %s%s:", C_DIM, label);
    if (a->top < 0) {
        printf(" (vazia)%s\n", C_RST);
        return;
    }
    int multi = 0;
    for (int i = 1; i <= a->top; ++i) {
        if (ft->frames[a->ids[i].pfn].pid != ft->frames[a->ids[0].pfn].pid) multi = 1;
    }
    int hand = (a->last_index > a->top) ? 0 : a->last_index;
    for (int i = 0; i <= a->top; ++i) {
        frame_desc_t *fd = &ft->frames[a->ids[i].pfn];
        printf(" %s", (eviction_algo == CLOCK && i == hand) ? ">" : "");
        if (multi) printf("p%d:", fd->pid);
        printf("%u@f%u", fd->vpn, a->ids[i].pfn);
        switch (eviction_algo) {
            case LRU:   printf("(t%u)", a->ids[i].last_accessed); break;
            case CLOCK: printf("(U%u)", a->ids[i].use_bit); break;
            case NRU:   printf("(R%d M%d h%02x)", fd->pte ? fd->pte->referenced : 0,
                               fd->pte ? fd->pte->dirty : 0, a->ids[i].age); break;
            default:    break;
        }
        if (eviction_algo != NRU && fd->pte && fd->pte->dirty) printf("*");
    }
    printf("%s\n", C_RST);
}

/* A página (pid, vpn) está neste momento numa frame? */
static int in_ram(frame_table_t *ft, int32_t pid, uint32_t vpn) {
    for (int i = 0; i < ft->num_pframes; i++) {
        if (ft->frames[i].pte && ft->frames[i].pid == pid && ft->frames[i].vpn == vpn) return 1;
    }
    return 0;
}

/* "Estado: RAM tem 4,2,3 | Swap tem 1"
 * RAM pela ordem das frames (f0, f1, ...), '_' = frame livre.
 * Swap pela ordem em que as páginas lá entraram; "(cópia)" = a página voltou à RAM
 * mas a cópia continua no swap (por isso, se não for escrita, não precisa de novo swap-out). */
void vm_print_state(frame_table_t *ft, swap_hash_t *swap) {
    if (!vm_trace) return;
    int32_t first = -1;
    int multi = 0;
    for (int i = 0; i < ft->num_pframes; i++) {
        if (!ft->frames[i].pte) continue;
        if (first < 0) first = ft->frames[i].pid; else if (ft->frames[i].pid != first) multi = 1;
    }
    swapped_page_t *sp, *tmp;
    HASH_ITER(hh, swap->pages, sp, tmp) {
        int32_t pid = (int32_t)(sp->page_id >> 32);
        if (first < 0) first = pid; else if (pid != first) multi = 1;
    }

    printf("   %sEstado: RAM tem ", C_HEAD);
    for (int i = 0; i < ft->num_pframes; i++) {
        frame_desc_t *fd = &ft->frames[i];
        if (i) printf(",");
        if (!fd->pte) { printf("_"); continue; }
        if (multi) printf("p%d:", fd->pid);
        printf("%u", fd->vpn);
    }
    printf(" | Swap tem ");
    if (swap->pages == NULL) printf("-");
    int k = 0;
    HASH_ITER(hh, swap->pages, sp, tmp) {
        int32_t pid = (int32_t)(sp->page_id >> 32);
        uint32_t vpn = (uint32_t)(sp->page_id & 0xFFFFFFFFu);
        if (k++) printf(",");
        if (multi) printf("p%d:", pid);
        printf("%u%s", vpn, in_ram(ft, pid, vpn) ? "(cópia)" : "");
    }
    printf("%s\n", C_RST);
}

/* ------------------------------------------------------------------ */
/* Swap (backing store)                                              */
/* ------------------------------------------------------------------ */

int swap_out(swap_hash_t *swap, frame_desc_t *fd) {
    pte_t *pte = fd->pte;
    uint64_t page_key = (((uint64_t)fd->pid) << 32) | ((uint64_t)fd->vpn);

    // B4: se a página já lá está (foi swap-in sem apagar), atualiza no lugar.
    swapped_page_t *existing = NULL;
    HASH_FIND(hh, swap->pages, &page_key, sizeof(uint64_t), existing);
    if (existing) {
        existing->dirty = pte->dirty;
        existing->last_accessed = pte->last_accessed;
        nswapout++;
        TRACE("   %s[SWAP-OUT]%s guarda a página %u no swap (atualiza a cópia que já lá estava)\n",
              C_SWAP, C_RST, fd->vpn);
        return 0;
    }

    swapped_page_t *swapped_page = malloc(sizeof(swapped_page_t));
    if (!swapped_page) {
        printf("Cannot allocate memory for swapped page\n");
        return -1;
    }
    swapped_page->page_id = page_key;
    swapped_page->dirty = pte->dirty;
    swapped_page->last_accessed = pte->last_accessed;
    HASH_ADD(hh, swap->pages, page_id, sizeof(uint64_t), swapped_page);
    swap->num_swapped += 1;
    nswapout++;
    TRACE("   %s[SWAP-OUT]%s guarda a página %u no swap\n", C_SWAP, C_RST, fd->vpn);
    return 0;
}

void destroy_swap(swap_hash_t *swap) {
    if (swap == NULL) return;
    swapped_page_t *swapped_page, *tmp;
    HASH_ITER(hh, swap->pages, swapped_page, tmp) {
        HASH_DEL(swap->pages, swapped_page);
        free(swapped_page);
    }
    swap->num_swapped = 0;
}

int swap_in(swap_hash_t *swap, frame_desc_t *fd) {
    pte_t *pte = fd->pte;
    uint64_t page_key = (((uint64_t)fd->pid) << 32) | ((uint64_t)fd->vpn);
    swapped_page_t *swapped_page = NULL;
    HASH_FIND(hh, swap->pages, &page_key, sizeof(uint64_t), swapped_page);
    if (!swapped_page) {
        printf("vpn %d of process %d not found in swap\n", fd->vpn, fd->pid);
        return -1;
    }
    // A cópia em swap mantém-se: a página volta limpa e, se não for escrita,
    // não precisa de ser escrita outra vez na próxima evicção.
    pte->dirty = 0;
    pte->last_accessed = swapped_page->last_accessed;
    nswapin++;
    vm_event_t *ev = current_event();
    if (ev) ev->swapin = 1;
    TRACE("   %s[SWAP-IN]%s  traz a página %u do swap (volta limpa, M=0; a cópia fica no swap)\n",
          C_SWAP, C_RST, fd->vpn);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Pedido e evicção de páginas                                       */
/* ------------------------------------------------------------------ */

/* Expulsa UMA página: o algoritmo escolhe a vítima, grava-a no swap se estiver suja
 * e devolve a frame à pilha de livres. Usada pela falta de página (--threshold 0)
 * e pelo daemon (--threshold > 0). */
static int evict_one(frame_table_t *frame_table, swap_hash_t *swap) {
    if (vm_trace) print_queue(frame_table, queue_label(1));
    int evict_pfn = evict(frame_table);
    if (evict_pfn == INVALID_PFN) {
        printf("No pframe to evict!\n");
        return -1;
    }
    frame_desc_t *fd = &frame_table->frames[evict_pfn];
    pte_t *pte = fd->pte;
    if (!pte) {
        printf("pfn %d has no valid vpn to evict!\n", evict_pfn);
        return 0;
    }
    TRACE("   %s[EVICT]%s    %s %s: página %u (pid %d, frame %d)\n",
          C_EVICT, C_RST, get_eviction_algo_str(), eviction_reason(), fd->vpn, fd->pid, evict_pfn);

    vm_event_t *ev = current_event();
    int slot = -1;
    if (ev && ev->nevict < MAX_EVICT_PER_ACCESS) {
        slot = ev->nevict++;
        ev->ev_pid[slot] = fd->pid;
        ev->ev_vpn[slot] = (int)fd->vpn;
    }

    pte->present = 0;
    if (pte->dirty) {
        TRACE("   %s[DIRTY]%s    a página %u está suja (M=1: foi escrita ou é nova) → tem de ir para o swap\n",
              C_DIRTY, C_RST, fd->vpn);
        if (swap_out(swap, fd) < 0) {
            printf("Failed to swap out vpn %d of process %d\n", fd->vpn, fd->pid);
        } else if (slot >= 0) {
            ev->ev_swapout[slot] = 1;
        }
    } else {
        ndiscarded++;
        TRACE("   %s[CLEAN]%s    a página %u está limpa (M=0) → descartada sem escrita (a cópia no swap está atualizada)\n",
              C_HIT, C_RST, fd->vpn);
    }
    push_free_frame(&frame_table->free_stack, evict_pfn);
    // correção: a frame fica sem dono. Sem isto, quando o processo termina,
    // free_frames_from_memory() voltava a pô-la na pilha de livres (frame duplicada).
    fd->pte = NULL;
    fd->pid = -1;
    fd->vpn = 0;
    return 0;
}

pte_t *page_request(pcb_t *pcb, frame_table_t *frame_table, swap_hash_t *swap, int vpn) {
    uint32_t current_time_ms = ++vm_clock;   // relógio lógico (era now_ms(): todos os acessos de um burst empatavam)
    npageacc++;
    vm_event_t *ev = current_event();

    pte_t *pte = find_page(&pcb->page_table, vpn);
    if (pte == NULL) {
        printf("ERROR: invalid vpn %d for process %d\n", vpn, pcb->pid);
        return NULL;
    }

    if (is_active(pte)) {                       // page hit
        npagehits++;
        if (ev) ev->result = 'H';
        update_eviction_array(&frame_table->eviction_order, pte->pfn, current_time_ms);
        TRACE("   %s[HIT]%s      a página %d está na frame %d: apenas atualiza o campo de acesso (não há swap nem expulsão)\n",
              C_HIT, C_RST, vpn, pte->pfn);
        return pte;
    }

    npagefaults++;
    if (ev) ev->result = 'F';

    // Falta de página. Sem frames livres (só acontece com --threshold 0): é preciso expulsar uma página.
    if (frame_table->free_stack.top < 0) {
        TRACE("   %s[FAULT]%s    a página %d não está em RAM e a RAM está cheia → é preciso expulsar uma página\n",
              C_FAULT, C_RST, vpn);
        if (evict_one(frame_table, swap) < 0) return NULL;
    } else {
        TRACE("   %s[FAULT]%s    a página %d não está em RAM (há %d frame(s) livre(s))\n",
              C_FAULT, C_RST, vpn, frame_table->free_stack.top + 1);
    }

    if (is_valid(pte)) {                        // já esteve em RAM: está em swap
        int32_t next_pfn = pop_free_frame(&frame_table->free_stack);
        if (next_pfn == INVALID_PFN) {     // B2
            printf("ERROR: no free pframe to swap in vpn %d of process %d\n", vpn, pcb->pid);
            return NULL;
        }
        TRACE("   %s[LOAD]%s     a página %d já foi usada e está no swap → frame %d\n",
              C_FAULT, C_RST, vpn, next_pfn);
        frame_desc_t *fd = &frame_table->frames[next_pfn];
        fd->pte = pte;
        fd->pid = pcb->pid;
        fd->vpn = vpn;
        if (swap_in(swap, fd) < 0) {
            printf("WARNING: swap-in failed for vpn %d of process %d\n", vpn, pcb->pid);
        }
        pte->pfn = next_pfn;
        update_eviction_array(&frame_table->eviction_order, next_pfn, current_time_ms);
        if (vm_trace) print_queue(frame_table, queue_label(0));
        return pte;
    }

    // Página nunca alocada → alocar frame livre
    int32_t next_pfn = pop_free_frame(&frame_table->free_stack);
    if (next_pfn == INVALID_PFN) {          // B2
        printf("ERROR: no free pframe to allocate vpn %d of process %d\n", vpn, pcb->pid);
        return NULL;
    }
    npagenew++;
    TRACE("   %s[LOAD]%s     a página %d nunca foi usada → página nova na frame %d (nasce suja, M=1)\n",
          C_FAULT, C_RST, vpn, next_pfn);
    frame_desc_t *fd = &frame_table->frames[next_pfn];
    pte->pfn = next_pfn;
    fd->pte = pte;
    fd->pid = pcb->pid;
    fd->vpn = vpn;
    fd->pte->dirty = 1;                          // páginas novas nascem "dirty"
    update_eviction_array(&frame_table->eviction_order, next_pfn, current_time_ms);
    if (vm_trace) print_queue(frame_table, queue_label(0));
    return pte;
}

/* Daemon: antes de cada acesso, expulsa páginas até haver min_pages_threshold frames livres.
 * Com --threshold 0 não faz nada: a expulsão acontece na própria falta (page_request). */
int page_eviction(frame_table_t *frame_table, swap_hash_t *swap, int32_t min_pages_threshold) {
    while (frame_table->free_stack.top + 1 < min_pages_threshold) {
        TRACE("   %s[DAEMON]%s   livres=%d < threshold=%d → é preciso expulsar uma página antes do acesso\n",
              C_EVICT, C_RST, frame_table->free_stack.top + 1, min_pages_threshold);
        if (evict_one(frame_table, swap) < 0) return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Resumo dos acontecimentos                                         */
/* ------------------------------------------------------------------ */

/* Nº de caracteres visíveis de uma string UTF-8 (para alinhar colunas com ✓, á, ã, ...). */
static int utf8_len(const char *s) {
    int n = 0;
    for (; *s; s++) if (((unsigned char)*s & 0xC0) != 0x80) n++;
    return n;
}

/* Imprime s centrado numa coluna de largura w. */
static void cell(const char *s, int w, const char *color) {
    int len = utf8_len(s);
    int left = (w - len) / 2, right = w - len - left;
    if (left < 0) left = 0;
    if (right < 0) right = 0;
    printf("%*s%s%s%s%*s", left, "", color, s, C_RST, right, "");
}

#define W_ACC 8
#define W_PAG 10
#define W_RES 11
#define W_EXP 12
#define W_SWP 10

/* Tabela com todos os acessos do processo pid e a linha de totais. */
void vm_print_summary(int32_t pid) {
    int acc = 0, faults = 0, souts = 0, sins = 0, multi = 0;
    for (int i = 0; i < nevents; i++) {
        if (events[i].pid != pid) continue;
        for (int k = 0; k < events[i].nevict; k++) if (events[i].ev_pid[k] != pid) multi = 1;
    }

    printf("\n%sResumo dos acontecimentos (pid %d, %s)%s\n", C_HEAD, pid, get_eviction_algo_str(), C_RST);
    cell("Acesso", W_ACC, ""); printf("|"); cell("Página", W_PAG, ""); printf("|");
    cell("Resultado", W_RES, ""); printf("|"); cell("Expulsão", W_EXP, ""); printf("|");
    cell("Swap out", W_SWP, ""); printf("|"); cell("Swap in", W_SWP, ""); printf("\n");
    printf("--------+----------+-----------+------------+----------+----------\n");

    for (int i = 0; i < nevents; i++) {
        vm_event_t *ev = &events[i];
        if (ev->pid != pid) continue;
        char buf[64], expb[64] = "", outb[32] = "";
        acc++;
        if (ev->result == 'F') faults++;
        if (ev->swapin) sins++;

        for (int k = 0; k < ev->nevict; k++) {
            char one[24];
            if (multi && ev->ev_pid[k] != pid) snprintf(one, sizeof one, "%sp%d:%d", k ? "," : "", ev->ev_pid[k], ev->ev_vpn[k]);
            else snprintf(one, sizeof one, "%s%d", k ? "," : "", ev->ev_vpn[k]);
            strncat(expb, one, sizeof expb - strlen(expb) - 1);
            if (ev->ev_swapout[k]) {
                souts++;
                strncat(outb, "✓", sizeof outb - strlen(outb) - 1);
            }
        }

        snprintf(buf, sizeof buf, "%d", ev->n);
        cell(buf, W_ACC, ""); printf("|");
        snprintf(buf, sizeof buf, ev->write ? "%d (E)" : "%d", ev->vpn);
        cell(buf, W_PAG, ""); printf("|");
        cell(ev->result == 'H' ? "Hit" : ev->result == 'F' ? "Fault" : "Erro", W_RES,
             ev->result == 'H' ? C_HIT : C_FAULT);
        printf("|");
        cell(ev->nevict ? expb : "-", W_EXP, ev->nevict ? C_EVICT : ""); printf("|");
        cell(outb[0] ? outb : "-", W_SWP, outb[0] ? C_SWAP : ""); printf("|");
        cell(ev->swapin ? "✓" : "-", W_SWP, ev->swapin ? C_SWAP : ""); printf("\n");
    }
    printf("Total: %d acessos | %d faults | %d swap-outs | %d swap-ins\n", acc, faults, souts, sins);
    printf("(Página \"N (E)\" = escrita; Expulsão = página que saiu da RAM nesse acesso)\n\n");
}

/* ------------------------------------------------------------------ */
/* Libertação de páginas quando o processo termina                   */
/* ------------------------------------------------------------------ */

int free_frames_from_memory(frame_table_t *frame_table, int32_t pid) {
    int count = 0;
    for (int i = 0; i < frame_table->num_pframes; i++) {
        frame_desc_t *fd = &frame_table->frames[i];
        if (fd->pid == pid) {
            push_free_frame(&frame_table->free_stack, i);
            remove_from_eviction_array(&frame_table->eviction_order, i);   // B3
            if (fd->pte) fd->pte->pfn = INVALID_PFN;
            fd->pte = NULL;
            fd->pid = -1;
            fd->vpn = 0;
            count++;
        }
    }
    return count;
}

int swap_del(swap_hash_t *swap, int32_t pid, int32_t vpn) {
    uint64_t page_key = (((uint64_t)pid) << 32) | ((uint64_t)vpn);
    swapped_page_t *swapped_page = NULL;
    HASH_FIND(hh, swap->pages, &page_key, sizeof(uint64_t), swapped_page);
    if (!swapped_page) return 0;
    HASH_DEL(swap->pages, swapped_page);
    free(swapped_page);
    swap->num_swapped -= 1;
    return 1;
}

int free_frames_from_swap(swap_hash_t *swap, int32_t pid, int32_t pages) {
    int count = 0;
    // correção (TP3): as páginas válidas são 0..nvalid-1 (ver find_page); antes ia de 1 a nvalid
    // e a página 0 (usada no basico.csv) ficava esquecida no swap
    for (int i = 0; i < pages; i++) {
        count += swap_del(swap, pid, i);
    }
    return count;
}

/* ------------------------------------------------------------------ */
/* Entradas públicas (TP3): as ÚNICAS que tomam o vm_lock             */
/* ------------------------------------------------------------------ */

/**
 * core_worker: serve a lista de páginas do burst que acabou de entrar no core `core`.
 * Para cada página virtual: daemon (se --threshold > 0), pedido da página (hit ou falta,
 * com expulsão se a RAM estiver cheia) e atualização dos bits R/M. Uma página negativa = escrita.
 *
 * Com o vm_lock: só um core de cada vez mexe na RAM/swap. O flockfile(stdout) mantém o bloco
 * de traces deste burst seguido no log (as linhas dos outros cores esperam pelo funlockfile).
 */
void handle_pages(int core, pcb_t *task, frame_table_t *frame_table, swap_hash_t *swap, int threshold) {
    if (task->requested_pages.count == 0) return;    // burst sem páginas (ex.: cenários só de CPU)

    pthread_mutex_lock(&vm_lock);
    flockfile(stdout);

    if (vm_trace) {
        printf("\n%s[t=%6u] [CORE %d]  === burst do pid %d: %u acessos [", C_HEAD, now_ms(), core,
               task->pid, task->requested_pages.count);
        for (uint32_t i = 0; i < task->requested_pages.count; i++) {
            printf("%d%s", task->requested_pages.ids[i], (i + 1 < task->requested_pages.count) ? "," : "");
        }
        printf("] ===%s\n", C_RST);
    }

    // NRU: cada burst é um novo período -> o bit R de cada página passa para o histórico e é limpo
    if (eviction_algo == NRU) {
        clear_referenced_bits(frame_table);
        TRACE("   %s[NRU]%s      novo período: o bit R de cada página entra no histórico e passa a 0\n", C_EVICT, C_RST);
    }

    for (uint32_t i = 0; i < task->requested_pages.count; i++) {
        int vpn = task->requested_pages.ids[i];
        int is_write = 0;
        if (vpn < 0) { is_write = 1; vpn = -vpn; }

        vm_access_begin(task->pid, vpn, is_write);       // "[acesso n] ..." e registo para o resumo
        page_eviction(frame_table, swap, threshold);     // daemon (só com --threshold > 0)
        pte_t *pte = page_request(task, frame_table, swap, vpn);
        if (pte) {
            pte->present = 1;
            pte->referenced = 1;
            pte->last_accessed = now_ms();
            if (is_write) {
                if (pte->dirty) {
                    TRACE("   %s[DIRTY]%s    escrita na página %d: já estava suja (M=1)\n", C_DIRTY, C_RST, vpn);
                } else {
                    TRACE("   %s[DIRTY]%s    escrita na página %d: M passa de 0 para 1 (ao sair vai precisar de swap-out)\n",
                          C_DIRTY, C_RST, vpn);
                }
                pte->dirty = 1;
            }
        }
        vm_print_state(frame_table, swap);               // "Estado: RAM tem ... | Swap tem ..."
    }
    cur_event = -1;                                      // fora de um acesso

    funlockfile(stdout);
    pthread_mutex_unlock(&vm_lock);
}

/**
 * command_worker: o processo terminou (fechou o socket) → imprime o resumo e devolve as suas
 * frames e as suas páginas em swap. Com o vm_lock, porque um core pode estar a meio de um burst
 * de outro processo e a expulsar páginas.
 */
void free_pages(frame_table_t *frame_table, swap_hash_t *swap, pcb_t *pcb) {
    pthread_mutex_lock(&vm_lock);
    flockfile(stdout);

    vm_print_summary(pcb->pid);
    int mem = free_frames_from_memory(frame_table, pcb->pid);
    int sw  = free_frames_from_swap(swap, pcb->pid, pcb->page_table.nvalid);
    for (uint32_t i = 0; i < pcb->page_table.nvalid; i++) {
        pcb->page_table.ptes[i].pfn = INVALID_PFN;
        pcb->page_table.ptes[i].present = 0;
    }
    printf("Process %d terminated: freed %d pframes from RAM, %d vpages from swap\n", pcb->pid, mem, sw);
    // não mudar o formato desta linha: o run.sh e o bench.sh procuram "stats"
    // (os contadores são globais: com várias aplicações, a última linha é o total)
    printf("%s stats: accesses=%d faults=%d swap-in=%d swap-out=%d fault-rate=%.3f\n",
           get_eviction_algo_str(), npageacc, npagefaults, nswapin, nswapout,
           npageacc ? (float)npagefaults / (float)npageacc : 0.0f);
    printf("   detalhe: hits=%d | faltas = %d novas + %d swap-in | expulsões = %d swap-out + %d descartadas\n",
           npagehits, npagenew, nswapin, nswapout, ndiscarded);

    funlockfile(stdout);
    pthread_mutex_unlock(&vm_lock);
}

/* ------------------------------------------------------------------ */
/* Estrutura de ordem de evicção                                     */
/* ------------------------------------------------------------------ */

int init_eviction_arr(array_t *array, int num_pframes) {
    if (array == NULL || num_pframes <= 0) return -1;
    array->ids = malloc((size_t)num_pframes * sizeof(array_elem_t));
    if (array->ids == NULL) {
        printf("Cannot allocate memory for eviction array\n");
        return -1;
    }
    array->top = -1;
    array->max_size = num_pframes;
    array->last_index = 0;
    srand((unsigned)time(NULL));   // usado pelo RANDOM (--seed N substitui no main)
    return 0;
}

/* Retira o elemento na posição idx (shift para a esquerda) e devolve a sua pfn.
 * Todos os algoritmos acabam aqui: escolhem o índice da vítima e chamam remove_at. */
static int32_t remove_at(array_t *arr, int idx) {
    int32_t pfn = (int32_t)arr->ids[idx].pfn;
    for (int i = idx + 1; i <= arr->top; ++i) {
        arr->ids[i - 1] = arr->ids[i];
    }
    arr->top--;
    return pfn;
}

/**
 * FIFO: devolve a frame que está há mais tempo carregada (a da frente, ids[0]).
 */
int32_t fifo_eviction(array_t *fifo) {
    if (fifo == NULL || fifo->top < 0) return INVALID_PFN;
    return remove_at(fifo, 0);
}

/**
 * RANDOM: qualquer frame ocupada, escolhida ao acaso (--seed N torna a escolha reprodutível).
 */
int32_t random_eviction(array_t *arr) {
    if (arr == NULL || arr->top < 0) return INVALID_PFN;
    int idx = rand() % (arr->top + 1);
    TRACE("   %s[RANDOM]%s   sorteada a posição %d de %d\n", C_EVICT, C_RST, idx, arr->top + 1);
    return remove_at(arr, idx);
}

/**
 * LRU: a frame com o menor last_accessed (usada há mais tempo).
 * O last_accessed é o relógio lógico (nº do acesso), por isso não há empates;
 * se houvesse, ganhava a de menor índice (a que entrou primeiro).
 */
int32_t lru_eviction(array_t *arr, frame_desc_t *frames) {
    if (arr == NULL || arr->top < 0) return INVALID_PFN;
    int victim = 0;
    for (int i = 1; i <= arr->top; ++i) {
        if (arr->ids[i].last_accessed < arr->ids[victim].last_accessed) victim = i;
    }
    TRACE("   %s[LRU]%s      página %u tem o menor t (último acesso no acesso %u)\n", C_EVICT, C_RST,
          frames[arr->ids[victim].pfn].vpn, arr->ids[victim].last_accessed);
    return remove_at(arr, victim);
}

/**
 * NRU: cada frame tem o bit R (acedida neste burst) e um histórico de 8 bits (age) com os R dos
 * bursts anteriores (bit 7 = burst anterior). Vítima = menor (R, age): a que não é acedida há mais
 * bursts. Empate: limpa (M=0) antes de suja, para poupar swap-outs; depois a que entrou primeiro.
 */
int32_t nru_eviction(array_t *arr, frame_desc_t *frames) {
    if (arr == NULL || arr->top < 0) return INVALID_PFN;
    int victim = -1, best_key = 0, best_m = 0;
    for (int i = 0; i <= arr->top; ++i) {
        pte_t *pte = frames[arr->ids[i].pfn].pte;
        int key = (pte->referenced << 8) | arr->ids[i].age;
        int m = pte->dirty;
        if (victim < 0 || key < best_key || (key == best_key && m < best_m)) {
            victim = i;
            best_key = key;
            best_m = m;
        }
    }
    TRACE("   %s[NRU]%s      página %u tem o menor (R, histórico) = (%d, %02x), M=%d\n", C_EVICT, C_RST,
          frames[arr->ids[victim].pfn].vpn, best_key >> 8, best_key & 0xFF, best_m);
    return remove_at(arr, victim);
}

/**
 * CLOCK: as frames formam um círculo e last_index é o ponteiro.
 * U=1 → segunda oportunidade (U passa a 0) e o ponteiro avança; U=0 → vítima.
 * Depois de remover, o ponteiro fica a apontar para a frame seguinte.
 */
int32_t clock_eviction(array_t *arr, frame_desc_t *frames) {
    if (arr == NULL || arr->top < 0) return INVALID_PFN;
    if (arr->last_index > arr->top) arr->last_index = 0;
    while (arr->ids[arr->last_index].use_bit == 1) {
        TRACE("   %s[CLOCK]%s    página %u tem U=1 → segunda oportunidade (U passa a 0), o ponteiro avança\n",
              C_EVICT, C_RST, frames[arr->ids[arr->last_index].pfn].vpn);
        arr->ids[arr->last_index].use_bit = 0;
        arr->last_index = (arr->last_index + 1) % (arr->top + 1);
    }
    TRACE("   %s[CLOCK]%s    página %u tem U=0 → é a vítima\n", C_EVICT, C_RST,
          frames[arr->ids[arr->last_index].pfn].vpn);
    int32_t pfn = remove_at(arr, arr->last_index);
    if (arr->last_index > arr->top) arr->last_index = 0;
    return pfn;
}

/**
 * NRU: início de um novo período (cada burst que entra no CPU).
 * O bit R de cada página residente entra no histórico (age) e é limpo.
 */
void clear_referenced_bits(frame_table_t *ft) {
    for (int i = 0; i <= ft->eviction_order.top; ++i) {
        array_elem_t *e = &ft->eviction_order.ids[i];
        pte_t *pte = ft->frames[e->pfn].pte;
        if (!pte) continue;
        e->age = (uint8_t)((e->age >> 1) | (pte->referenced << 7));
        pte->referenced = 0;
    }
}

/**
 * Regista um acesso a `pfn` na estrutura de ordem de evicção.
 * Se a frame ainda não estiver registada, é acrescentada no fim (ordem FIFO).
 * Se já estiver (acerto), só atualiza o campo de acesso (last_accessed, use_bit): a posição não muda.
 */
int update_eviction_array(array_t *eviction_arr, int pfn, uint32_t current_time_ms) {
    if (eviction_arr == NULL || pfn < 0 || eviction_arr->top >= (eviction_arr->max_size - 1)) {
        // já registada? só atualizar timestamps / use bit
        if (eviction_arr) {
            for (int i = 0; i <= eviction_arr->top; i++) {
                if (eviction_arr->ids[i].pfn == (uint32_t)pfn) {
                    eviction_arr->ids[i].last_accessed = current_time_ms;
                    eviction_arr->ids[i].use_bit = 1;
                    return 1;
                }
            }
        }
        return 0;
    }
    for (int i = 0; i <= eviction_arr->top; i++) {
        if (eviction_arr->ids[i].pfn == (uint32_t)pfn) {
            eviction_arr->ids[i].last_accessed = current_time_ms;
            eviction_arr->ids[i].use_bit = 1;
            return 1;
        }
    }
    if (eviction_algo == CLOCK) {
        // CLOCK: a página nova entra imediatamente atrás do ponteiro (é a última a ser examinada)
        int pos = eviction_arr->last_index;
        if (pos > eviction_arr->top + 1) pos = eviction_arr->top + 1;
        for (int i = eviction_arr->top; i >= pos; i--) eviction_arr->ids[i + 1] = eviction_arr->ids[i];
        eviction_arr->top++;
        eviction_arr->ids[pos].pfn = pfn;
        eviction_arr->ids[pos].last_accessed = current_time_ms;
        eviction_arr->ids[pos].use_bit = 1;
        eviction_arr->ids[pos].age = 0;
        eviction_arr->last_index = pos + 1;
        return 1;
    }
    eviction_arr->top++;
    eviction_arr->ids[eviction_arr->top].pfn     = pfn;
    eviction_arr->ids[eviction_arr->top].last_accessed = current_time_ms;
    eviction_arr->ids[eviction_arr->top].use_bit       = 1;
    eviction_arr->ids[eviction_arr->top].age           = 0;
    return 1;
}

/**
 * B3: retira `pfn` da estrutura de ordem de evicção (quando a frame é
 * libertada porque o processo terminou).
 */
void remove_from_eviction_array(array_t *eviction_arr, int pfn) {
    if (eviction_arr == NULL) return;
    for (int i = 0; i <= eviction_arr->top; i++) {
        if (eviction_arr->ids[i].pfn == (uint32_t)pfn) {
            for (int j = i + 1; j <= eviction_arr->top; j++) {
                eviction_arr->ids[j - 1] = eviction_arr->ids[j];
            }
            eviction_arr->top--;
            if (i < eviction_arr->last_index) eviction_arr->last_index--;   // o ponteiro (CLOCK) fica no mesmo elemento
            if (eviction_arr->last_index > eviction_arr->top) {
                eviction_arr->last_index = 0;
            }
            return;
        }
    }
}

/* Escolhe a vítima segundo o algoritmo ativo e devolve a sua frame.
 * Recebe a frame table inteira (e não só o eviction_order) porque o NRU vai precisar
 * dos bits R e M, que estão no pte de cada frame: frame_table->frames[pfn].pte. */
int evict(frame_table_t *frame_table) {
    array_t *eviction_arr = &frame_table->eviction_order;
    switch (eviction_algo) {
        case FIFO:   return fifo_eviction(eviction_arr);
        case RANDOM: return random_eviction(eviction_arr);
        case LRU:    return lru_eviction(eviction_arr, frame_table->frames);
        case NRU:    return nru_eviction(eviction_arr, frame_table->frames);
        case CLOCK:  return clock_eviction(eviction_arr, frame_table->frames);
    }
    printf("Eviction algorithm '%s' not implemented\n", get_eviction_algo_str());
    return INVALID_PFN;
}
