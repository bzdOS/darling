/* host test of the descriptor lifetime code: the block itself is cut out of memory.c by run.sh */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/queue.h>
#include <sys/wait.h>
typedef struct { int n; } os_refcnt_t;
static void os_ref_init(os_refcnt_t* r, void* g) { (void)g; r->n = 1; }
static void os_ref_retain(os_refcnt_t* r) { if (r->n <= 0) abort(); r->n++; }
static int os_ref_release(os_refcnt_t* r) { if (r->n <= 0) abort(); return --r->n; }
typedef struct { int locked; } dtape_mutex_t;
static void dtape_mutex_lock(dtape_mutex_t* m) { if (m->locked) abort(); m->locked = 1; }
static void dtape_mutex_unlock(dtape_mutex_t* m) { if (!m->locked) abort(); m->locked = 0; }
int dtape_shm_is_unmapped(int fd);
