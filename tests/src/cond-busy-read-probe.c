/* cond-busy-read-probe: cond->busy must be read once, never observed torn.
 *
 * flip:   the main thread holds the mutex and calls
 *         pthread_cond_timedwait_relative_np(&c, &m, &(struct timespec){0,0})
 *         5 000 000 times; a second thread writes busy (offset 0x10 from cond)
 *         back and forth NULL <-> &m, as the library does. The timeout is
 *         already elapsed, so the call never reaches the server. Any answer
 *         but ETIMEDOUT is FAIL with the count and the code.
 * real:   8 waiting threads wait in a loop until the probe stops them; a
 *         waker signals and broadcasts for 5 seconds. Any nonzero
 *         pthread_cond_wait answer is FAIL with the code. Fewer than 1000
 *         waits means the probe checked nothing and is FAIL. No access to
 *         internals.
 * foreign: one thread waits cond with mutex A, a call with mutex B returns
 *         EINVAL (the foreign-mutex check survived).
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FLIP_ROUNDS 5000000
#define REAL_WAITERS 8
#define REAL_SECONDS 5
#define REAL_WAITS_MIN 1000

/* busy lives at offset 0x10 from the start of pthread_cond_t (libSystem). */
#define BUSY_OFFSET 0x10

static pthread_mutex_t m_a = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t m_b = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t c = PTHREAD_COND_INITIALIZER;

static volatile int flip_stop;
static volatile int holder_ready;
static int flip_wrong;
static int real_wrong;
static int real_waits;
static volatile int real_stop;
static int foreign_wrong;

static void *flip_writer(void *unused)
{
    /* volatile: without it the compiler drops the store of NULL */
    pthread_mutex_t *volatile *busy =
            (pthread_mutex_t *volatile *)((char *)&c + BUSY_OFFSET);
    while (!flip_stop) {
        *busy = NULL;
        *busy = &m_a;
    }
    return NULL;
}

static int flip_case(void)
{
    pthread_t writer;
    int wrong = 0, shown = 0;

    flip_stop = 0;
    pthread_mutex_lock(&m_a);
    if (pthread_create(&writer, NULL, flip_writer, NULL) != 0) {
        pthread_mutex_unlock(&m_a);
        return 1;
    }
    for (int i = 0; i < FLIP_ROUNDS; i++) {
        int rc = pthread_cond_timedwait_relative_np(&c, &m_a,
                &(struct timespec){ 0, 0 });
        if (rc != ETIMEDOUT) {
            wrong++;
            if (shown++ < 6)
                printf("COND-BUSY-READ flip round %d rc=%d (%s)\n", i, rc,
                       strerror(rc));
        }
    }
    flip_stop = 1;
    pthread_mutex_unlock(&m_a);
    pthread_join(writer, NULL);
    printf("COND-BUSY-READ flip wrong=%d of=%d\n", wrong, FLIP_ROUNDS);
    flip_wrong = wrong;
    return wrong != 0;
}

static void *real_waiter(void *unused)
{
    pthread_mutex_lock(&m_a);
    while (!real_stop) {
        int rc = pthread_cond_wait(&c, &m_a);
        real_waits++;
        if (rc != 0 && real_wrong++ < 6)
            printf("COND-BUSY-READ real wait %lu rc=%d (%s)\n",
                   (unsigned long)real_waits, rc, strerror(rc));
    }
    pthread_mutex_unlock(&m_a);
    return NULL;
}

static void *real_waker(void *unused)
{
    struct timespec end;
    int signal = 0;

    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_sec += REAL_SECONDS;
    for (;;) {
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        if (now.tv_sec > end.tv_sec ||
            (now.tv_sec == end.tv_sec && now.tv_nsec >= end.tv_nsec))
            break;
        pthread_mutex_lock(&m_a);
        if (signal)
            pthread_cond_broadcast(&c);
        else
            pthread_cond_signal(&c);
        signal = !signal;
        pthread_mutex_unlock(&m_a);
    }
    return NULL;
}

static int real_case(void)
{
    pthread_t waiters[REAL_WAITERS], waker;
    int i;

    real_stop = 0;
    real_waits = 0;
    real_wrong = 0;
    for (i = 0; i < REAL_WAITERS; i++)
        if (pthread_create(&waiters[i], NULL, real_waiter, NULL) != 0)
            return 1;
    pthread_create(&waker, NULL, real_waker, NULL);
    pthread_join(waker, NULL);
    pthread_mutex_lock(&m_a);
    real_stop = 1;
    pthread_cond_broadcast(&c);
    pthread_mutex_unlock(&m_a);
    for (i = 0; i < REAL_WAITERS; i++)
        pthread_join(waiters[i], NULL);
    printf("COND-BUSY-READ real wrong=%d of=%lu\n", real_wrong,
           (unsigned long)real_waits);
    if (real_waits < REAL_WAITS_MIN)
        real_wrong = 1;
    return real_wrong != 0;
}

static void *foreign_holder(void *unused)
{
    pthread_mutex_lock(&m_a);
    holder_ready = 1;
    pthread_cond_wait(&c, &m_a);
    pthread_mutex_unlock(&m_a);
    return NULL;
}

static int foreign_case(void)
{
    pthread_t holder;
    int rc;

    foreign_wrong = 0;
    holder_ready = 0;
    if (pthread_create(&holder, NULL, foreign_holder, NULL) != 0)
        return 1;
    while (!holder_ready)
        usleep(1000);
    usleep(10000);
    pthread_mutex_lock(&m_a);
    rc = pthread_cond_timedwait_relative_np(&c, &m_b,
            &(struct timespec){ 0, 0 });
    pthread_mutex_unlock(&m_a);
    pthread_cond_signal(&c);
    pthread_join(holder, NULL);
    if (rc != EINVAL) {
        printf("COND-BUSY-READ foreign rc=%d (%s), expected EINVAL\n",
               rc, strerror(rc));
        foreign_wrong = 1;
    }
    printf("COND-BUSY-READ foreign wrong=%d of=1\n", foreign_wrong);
    return foreign_wrong;
}

int main(void)
{
    int bad = 0;

    setvbuf(stdout, NULL, _IOLBF, 0);
    bad += flip_case();
    bad += real_case();
    bad += foreign_case();
    printf(bad ? "PROBE-FAIL bad=%d\n" : "PROBE-OK bad=%d\n", bad);
    return bad != 0;
}
