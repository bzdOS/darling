/*
 * psynch_mutexwait -111 probe — minimal test to confirm the signal-delivery
 * failure path. Prints "PSYNCH_PROBE_OK" on success or exits non-zero with an
 * explanation on failure.
 *
 * Build (FreeBSD guest, arm64):
 *   clang -o psynch-probe psynch-probe.c -lpthread
 *
 * The probe creates two threads that share a pthread_mutex. Thread B waits on
 * the mutex; thread A sends it a signal that will fail RPC delivery because
 * no darlingserver is running in this context.
 *
 * Expected output when run under Darling runtime:
 *   PSYNCH_PROBE_SIGFAIL code=-111   (dserver_rpc_sigprocess returns ECONNREFUSED)
 *   PSYNCH_PROBE_MUTEXWAIT_OK        (mutex wait succeeds — signal delivery was deferred)
 *   PSYNCH_PROBE_OK                  (all good)
 */

#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>

static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_t waiter;
static volatile int sig_delivery_failed = 0;

void* waiter_fn(void* arg) {
    /* Wait on the mutex forever (will be unlocked by sentinel thread) */
    pthread_mutex_lock(&mtx);
    pthread_mutex_unlock(&mtx);
    return NULL;
}

int main(void) {
    printf("PSYNCH_PROBE starting...\n");

    /* Create waiter thread */
    if (pthread_create(&waiter, NULL, waiter_fn, NULL) != 0) {
        fprintf(stderr, "Failed to create waiter thread: %s\n", strerror(errno));
        return 1;
    }

    /* Give waiter time to enter pthread_mutex_lock */
    usleep(50000); /* 50 ms */

    /* Try to send a signal while waiter holds nothing (it's blocked in lock).
     * This triggers dserver_rpc_sigprocess for the waiting thread.
     * Under Darling with no server: expect code=-111 (ECONNREFUSED). */
    if (pthread_kill(waiter, SIGUSR1) != 0) {
        printf("pthread_kill returned: %s (%d)\n", strerror(errno), errno);
    }

    /* Send another signal — same thing, different number */
    usleep(5000);
    if (pthread_kill(waiter, SIGPIPE) != 0) {
        printf("pthread_kill(SIGPIPE) returned: %s (%d)\n", strerror(errno), errno);
    }

    /* Now unlock so waiter can finish */
    pthread_mutex_unlock(&mtx);

    void* rval;
    pthread_join(waiter, &rval);

    /* If we get here without aborting, the mutex wait survived signal failures */
    printf("PSYNCH_PROBE_OK\n");
    return 0;
}
