/* threads (WP-195, Stage 3): exercises clone(CLONE_THREAD|...), futex-backed
 * pthread_mutex/pthread_cond, pthread_join (set_tid_address/clear_child_tid
 * + FUTEX_WAIT), and __thread TLS (CLONE_SETTLS/fs_base per thread).
 * Built with: gcc -static -O2 -pthread -o threads threads.c
 * Installed at /linux/bin/threads by the Makefile. */
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

#define NTHREADS 8
#define NINCR    100000
#define NPING    1000

static long counter = 0;
static pthread_mutex_t counter_lock = PTHREAD_MUTEX_INITIALIZER;

static __thread int my_slot = -1;

static void *counter_worker(void *arg)
{
    int slot = (int)(long)arg;
    my_slot = slot * 1000 + slot;   /* a value unique to this thread */
    for (int i = 0; i < NINCR; i++) {
        pthread_mutex_lock(&counter_lock);
        counter++;
        pthread_mutex_unlock(&counter_lock);
    }
    /* Each thread's __thread copy must still hold what it set: no other
     * thread's clone(CLONE_SETTLS) could have clobbered fs_base here. */
    if (my_slot != slot * 1000 + slot) {
        printf("threads: FAIL __thread TLS corrupted in worker %d (got %d)\n", slot, my_slot);
        return (void *)1;
    }
    return (void *)0;
}

/* Ping-pong a turn variable between two threads NPING times using a condvar,
 * exercising FUTEX_WAIT/WAKE via pthread_cond_wait/signal repeatedly. */
static pthread_mutex_t pp_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pp_cond = PTHREAD_COND_INITIALIZER;
static int pp_turn = 0;   /* 0 = thread A's turn, 1 = thread B's */
static int pp_count = 0;

static void *pingpong(void *arg)
{
    int me = (int)(long)arg;
    pthread_mutex_lock(&pp_lock);
    while (pp_count < 2 * NPING) {
        while (pp_turn != me && pp_count < 2 * NPING)
            pthread_cond_wait(&pp_cond, &pp_lock);
        if (pp_count >= 2 * NPING)
            break;
        pp_count++;
        pp_turn = 1 - me;
        pthread_cond_broadcast(&pp_cond);
    }
    pthread_mutex_unlock(&pp_lock);
    return NULL;
}

int main(void)
{
    pthread_t th[NTHREADS];
    int fail = 0;

    for (long i = 0; i < NTHREADS; i++) {
        if (pthread_create(&th[i], NULL, counter_worker, (void *)i) != 0) {
            printf("threads: FAIL pthread_create %ld\n", i);
            return 1;
        }
    }
    for (int i = 0; i < NTHREADS; i++) {
        void *ret = NULL;
        if (pthread_join(th[i], &ret) != 0) {
            printf("threads: FAIL pthread_join %d\n", i);
            return 1;
        }
        if (ret != NULL)
            fail = 1;
    }
    if (counter != (long)NTHREADS * NINCR) {
        printf("threads: FAIL counter = %ld, expected %ld\n", counter, (long)NTHREADS * NINCR);
        fail = 1;
    }

    pthread_t a, b;
    pthread_create(&a, NULL, pingpong, (void *)0);
    pthread_create(&b, NULL, pingpong, (void *)1);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    if (pp_count != 2 * NPING) {
        printf("threads: FAIL pingpong count = %d, expected %d\n", pp_count, 2 * NPING);
        fail = 1;
    }

    if (fail) {
        printf("threads: FAILED\n");
        return 1;
    }
    printf("threads ok %ld\n", counter);
    return 0;
}
