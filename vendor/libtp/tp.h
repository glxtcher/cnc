/*
 * tp - a small thread pool that runs "tasks" (user-space threads with their
 * own stacks) on a fixed set of worker pthreads.
 *
 *  - Many tasks share few workers. A task that is paused does not block its
 *    worker: the worker simply runs the next queued task.
 *  - Tasks can be stopped from OUTSIDE (tp_suspend) at an arbitrary point,
 *    without any cooperation from the task function. Its registers and stack
 *    are preserved; task_resume continues it exactly where it was.
 *  - Optional time slicing: a task that runs longer than timeslice_ms is
 *    preempted so other queued tasks get the worker.
 *
 * Linux, x86_64 / aarch64, glibc. See README.md for the exact guarantees.
 */
#ifndef TP_H
#define TP_H

#include <stddef.h>
#include <stdatomic.h>

#define DEFAULT_STACK_SIZE 256 * 1024 // 256k

typedef struct threadpool threadpool_t;
typedef struct task task_t;
typedef void *(*task_fn)(void *arg);

typedef enum {
    TP_READY,      /* queued, waiting for a worker            */
    TP_RUNNING,    /* currently executing on a worker         */
    TP_BLOCKED,    /* parked in task_join() / task_sleep_ms()     */
    TP_SUSPENDED,  /* stopped by task_suspend(); state preserved */
    TP_DONE        /* function returned                       */
} task_status_t;

typedef struct threadpool_config {
    int          nworkers;      /* worker pthreads; 0 = number of CPUs          */
    size_t       stack_size;    /* per-task stack; 0 = 256 KiB (+ guard page)    */
    unsigned     timeslice_ms;  /* preempt after this long; 0 = no time slicing  */
    int          signo;         /* signal used for preemption; 0 = SIGURG        */
    /* NULL-terminated list of substrings of shared-object paths whose code may
     * be interrupted (code in the main executable always may). NULL = none.  */
    const char *const *preemptible_libs;
    /* 0 (default): runnable tasks go to any free worker, including resumed,
     * woken and preempted ones. 1: every task stays on the worker it first
     * ran on, as if spawned with TP_PINNED. */
    int          pin_tasks;
} threadpool_config_t;

typedef struct threadpool_status_t {
    unsigned long task_preemptions;  /* tasks switched out by signal              */
    unsigned long signals_deferred;     /* signals that hit unsafe code and waited   */
} threadpool_status_t;

threadpool_config_t threadpool_config_default(void);  /* 10 ms slice, CPUs workers, tasks migrate */

/* task_spawn_ex flags */
#define TP_PINNED 1u   /* keep on the worker it first runs on (thread-local
                          variables, thread identity, pthread-local state) */

threadpool_t  *threadpool_create(const threadpool_config_t *cfg);  /* cfg may be NULL              */

/* Waits until no task is runnable, running or sleeping, then stops the
 * workers. Tasks still suspended (or blocked on suspended ones) are discarded
 * and every task_task handle becomes invalid. Do not call from inside a task. */
void      threadpool_destroy(threadpool_t  *pool);
void      threadpool_status(threadpool_t  *pool, threadpool_status_t *out);

task_t  *task_enqueue(threadpool_t  *pool, task_fn fn, void *arg);
task_t  *task_run(threadpool_t  *pool, task_fn fn, void *arg, unsigned flags);

/* Pin (on=1) or unpin a task. Pinning a running task pins it to its
 * current worker; pinning a waiting one pins it to whichever worker runs
 * it next. Typical: task_pin(tp_self(), 1) before using thread-locals. */
int       task_pin(task_t *t, int on);
void     *task_join(task_t *t);      /* wait, return result, free the handle   */
void      task_detach(task_t *t);    /* free automatically when it finishes    */
task_status_t     task_status(task_t *t);

/* Stop a task wherever it is. Returns once it is off its worker (0), or -1 if
 * it already finished. Works on queued, running and blocked tasks, and on
 * the calling task itself. */
int       task_suspend(task_t *t);
int       task_suspend_nowait(task_t *t); /* request only, don't wait          */
int       task_resume(task_t *t);         /* -1 if it was not suspended         */

/* Usable inside tasks (they also work from ordinary threads). */
task_t  *task_self(void);                 /* NULL outside a task               */
/* Index of the worker running the caller (-1 outside the pool). Unlike
 * pthread_self(), which glibc declares const so the compiler may reuse a
 * stale value after a task moved, this is always read afresh. */

// TESTING, may remove
extern task_t *cur_task(void);

int       task_worker_index(void);
void      task_yield(void);
void      task_sleep_ms(unsigned ms);      /* parks the task, worker keeps going */
void      task_preempt_disable(void);      /* nestable                          */
void      task_preempt_enable(void);

/* Mutex that is safe to hold across preemption/suspension: waiters yield
 * their worker instead of blocking it. */
typedef struct { atomic_int v; } task_mutex;
#define TP_MUTEX_INIT { 0 }
void task_mutex_lock(task_mutex *m);
int  task_mutex_trylock(task_mutex *m);     /* 0 on success                      */
void task_mutex_unlock(task_mutex *m);

#endif
