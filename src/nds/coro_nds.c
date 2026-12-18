#include "game_platform/game_prefix.h"
/* Cooperative PS1 BIOS thread coroutines for MML2-NDS (ARM9, 12 KiB stacks). */
#include "nds_port.h"
#include "main_thread_initialization.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define NDS_CORO_STACK_SIZE (12u * 1024u)
#define THREAD_COUNT (MAIN_THREAD_COUNT + 1)

extern void nds_coro_swap(void **old_sp, void *new_sp);
extern void nds_coro_trampoline(void);

typedef struct NdsThread {
    int open;
    long (*entry)(void);
    uint8_t *stack;
    void *sp;
} NdsThread;

static NdsThread s_threads[THREAD_COUNT];
static unsigned s_current = 0;

void nds_coro_init(void) {
    memset(s_threads, 0, sizeof(s_threads));
    s_threads[0].open = 1;
    s_current = 0;
}

void nds_coro_run(void *arg) {
    NdsThread *t = (NdsThread *)arg;
    if (t && t->entry) {
        t->entry();
    }
    if (t) {
        t->open = 0;
    }
    ChangeTh(MAIN_THREAD_HANDLE);
    nds_fatal("coro: returned from closed thread");
}

static void setup_thread_stack(NdsThread *t) {
    if (!t->stack) {
        t->stack = (uint8_t *)malloc(NDS_CORO_STACK_SIZE);
        if (!t->stack) {
            nds_fatal("coro: OOM allocating %uB stack", (unsigned)NDS_CORO_STACK_SIZE);
        }
    }
    uintptr_t top = ((uintptr_t)(t->stack + NDS_CORO_STACK_SIZE)) & ~(uintptr_t)15u;
    uint32_t *frame = (uint32_t *)(top - 9u * sizeof(uint32_t));
    memset(frame, 0, 9u * sizeof(uint32_t));
    frame[0] = (uint32_t)(uintptr_t)t;                 /* r4 */
    frame[8] = (uint32_t)(uintptr_t)nds_coro_trampoline; /* lr */
    t->sp = (void *)frame;
}

long OpenTh(long (*function)(), unsigned long stackPointer, unsigned long globalPointer) {
    (void)stackPointer;
    (void)globalPointer;
    s_threads[0].open = 1;
    unsigned n = 1;
    while (n < THREAD_COUNT && s_threads[n].open) n++;
    if (n >= THREAD_COUNT) return -1;
    s_threads[n].open = 1;
    s_threads[n].entry = (long (*)(void))function;
    setup_thread_stack(&s_threads[n]);
    return (long)(MAIN_THREAD_HANDLE + n);
}

int CloseTh(long handle) {
    unsigned n = (unsigned)((uint32_t)handle - MAIN_THREAD_HANDLE);
    if (n == 0 || n >= THREAD_COUNT || !s_threads[n].open) return 0;
    s_threads[n].open = 0;
    return 1;
}

int ChangeTh(long handle) {
    unsigned next = (unsigned)((uint32_t)handle - MAIN_THREAD_HANDLE);
    if (next >= THREAD_COUNT || !s_threads[next].open) return 0;
    if (next == s_current) return 1;
    unsigned prev = s_current;
    s_current = next;
    nds_coro_swap(&s_threads[prev].sp, s_threads[next].sp);
    return 1;
}

void InitializeTaskStackArena(void) {
    nds_coro_init();
}

unsigned long SwitchToFastMemoryStack(unsigned long stackPointer) {
    return stackPointer;
}

void RestoreStack(unsigned long stackPointer) {
    (void)stackPointer;
}
