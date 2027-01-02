/* SPDX-License-Identifier: MPL-2.0 */
/* bbcpu_thread_exit: threads that ran guest code and ended leave no CPU state behind (macOS;
 * tools/cpu/test_jit.sh runs it translated and interpreted). */
#include "../src/cpu/bbcpu.h"
#include <assert.h>
#include <malloc/malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

uint64_t bb_image_base;

void *runtime_low_map(size_t size, int prot) {
    void *p = mmap(NULL, size, prot, MAP_PRIVATE | MAP_ANON, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

enum { THREADS = 300, STACK = 1 << 16 };
static uint8_t *guest;

static void *worker(void *stack) {
    const uint64_t argument = 41;
    assert(bbcpu_call_on_stack((uintptr_t)guest, 1, &argument, stack, STACK) == 42);
    assert(bbcpu_guest_rip() != 0);
    bbcpu_thread_exit();
    assert(bbcpu_guest_rip() == 0);
    bbcpu_thread_exit(); /* nothing left: no effect */
    return NULL;
}

static void run(int threads, void *stack) {
    for (int i = 0; i < threads; ++i) {
        pthread_t t;
        assert(pthread_create(&t, NULL, worker, stack) == 0);
        assert(pthread_join(t, NULL) == 0);
    }
}

static size_t in_use(void) {
    malloc_statistics_t s;
    malloc_zone_statistics(NULL, &s);
    return s.size_in_use;
}

int main(void) {
    /* mov eax, edi; add eax, 1; ret */
    static const uint8_t code[] = {0x89, 0xf8, 0x83, 0xc0, 0x01, 0xc3};
    guest = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(guest != MAP_FAILED);
    memcpy(guest, code, sizeof(code));
    void *stack = mmap(NULL, STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(stack != MAP_FAILED);
    bbcpu_add_guest_code((uintptr_t)guest, sizeof(code));

    run(2, stack); /* warm up malloc and the translator */
    size_t before = in_use();
    run(THREADS, stack);
    size_t after = in_use();
    long long kept = (long long)after - (long long)before;
    printf("test_thread_exit: %d threads, %lld bytes kept\n", THREADS, kept);
    assert(kept < 64 * 1024);
    return 0;
}
