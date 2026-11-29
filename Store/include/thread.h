#pragma once
#include <pthread.h>
#include <stdlib.h>
#include "plat.h"

/* PS4 threads get a small default stack; curl + PolarSSL, sqlite and stb_image need more than that. */
#define THREAD_STACK (1024 * 1024)

typedef struct {
    void* (*fn)(void*);
    void* arg;
} thread_boot_t;

static void* thread_trampoline(void* p) {
    thread_boot_t b = *(thread_boot_t*)p;
    free(p);
    plat_thread_setup();
    return b.fn(b.arg);
}

static inline int thread_start(pthread_t* t, void* (*fn)(void*), void* arg) {
    thread_boot_t* b = malloc(sizeof *b);
    if (!b) return -1;
    b->fn = fn;
    b->arg = arg;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, THREAD_STACK);
    int r = pthread_create(t, &a, thread_trampoline, b);
    pthread_attr_destroy(&a);
    if (r) free(b);
    return r;
}
