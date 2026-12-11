#define _GNU_SOURCE
#include "tp.h"

#include <dlfcn.h>
#include <errno.h>
#include <link.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

/* initial-exec TLS: no lazy allocation, so it is safe to read in a signal handler */
#define TLS __thread __attribute__((tls_model("initial-exec")))

/* ---------- intrusive circular doubly linked list ---------- */
typedef struct qnode { struct qnode *prev, *next; } qnode;
static void  q_init(qnode *h)            { h->next = h->prev = h; }
static int   q_empty(const qnode *h)     { return h->next == h; }
static int   q_linked(const qnode *n)    { return n->next != n; }
static void  q_push(qnode *h, qnode *n)  { n->prev = h->prev; n->next = h; h->prev->next = n; h->prev = n; }
static void  q_del(qnode *n)             { n->prev->next = n->next; n->next->prev = n->prev; q_init(n); }
static qnode *q_pop(qnode *h)            { qnode *n = h->next; if (n == h) return NULL; q_del(n); return n; }
#define CONTAINER(p, T, m) ((T *)((char *)(p) - offsetof(T, m)))

enum reason { R_YIELD, R_PREEMPT, R_PARK, R_EXIT };

typedef struct task {
    qnode         rq;          /* run queue link            (pool lock) */
    qnode         sq;          /* sleepers link             (pool lock) */
    qnode         aq;          /* all-tasks link            (pool lock) */
    ucontext_t    ctx;         /* saved execution state when off-CPU    */
    struct threadpool    *pool;
    struct worker *worker;     /* worker it runs / last ran on          */
    struct worker *home;       /* pinned tasks: the only worker it uses */
    int           pinned;
    task_fn         fn;
    void         *arg, *result;
    void         *stack_map;
    size_t        stack_len;
    enum reason   reason;      /* why it last switched out              */
    atomic_int    want_off;    /* suspend requested while running       */
    uint64_t      wake_at;
    struct task      *joiner;
    int           refs;        /* suspend waiters keeping it alive      */
    /* state, protected by the pool lock */
    int queued, running, blocked, suspended, done, detached, wake_token;
} task_t;

typedef struct worker {
    struct threadpool     *pool;
    pthread_t       th;
    qnode           runq;          /* pinned tasks whose home is here   */
    pthread_cond_t  cv;
    int             idle;
    ucontext_t      sched_ctx;     /* the scheduler loop                */
    task_t        *cur;           /* written by worker, read by monitor under lock */
    atomic_ulong    seq;           /* bumped on each dispatch           */
    atomic_ulong    preempt_seq;   /* monitor: preempt dispatch #seq    */
    atomic_int      deferred;      /* handler hit unsafe code           */
    /* monitor-private */
    unsigned long   seen_seq;
    unsigned        same_ticks, backoff, hold;
} worker;

typedef struct { uintptr_t lo, hi; } range;

typedef struct threadpool {
    pthread_mutex_t lock;
    pthread_cond_t  state_cv;
    qnode           globalq;       /* every runnable unpinned task      */
    qnode           sleepers;
    qnode           all;
    worker         *w;
    int             nw;
    unsigned        rr;
    size_t          stack_size;
    unsigned        slice_ticks;
    int             signo;
    sigset_t        task_mask;
    int             nqueued, nrunning, stopping;
    int             pin_tasks;     /* pin every new task                */
    atomic_int      monitor_stop;
    pthread_t       monitor;
    pthread_cond_t  monitor_cv;    /* wakes an idle monitor (monotonic clock) */
    int             monitor_idle;  /* the monitor waits on monitor_cv     */
    range          *safe;
    int             nsafe;
    atomic_ulong    n_preempt, n_deferred;
} threadpool_t;

static TLS worker              *tl_w;
static TLS task_t             *tl_cur;
static TLS volatile sig_atomic_t tl_np;       /* >0: no async preemption now */
static TLS volatile sig_atomic_t tl_pending;  /* preemption was deferred     */

/* Tasks may move between worker pthreads at any switch. GCC treats the
 * thread pointer as constant within a function, so code that runs after a
 * possible switch must not touch thread-locals directly: it calls these
 * out-of-line helpers, which read the thread pointer afresh. */
#if defined(__clang__)
#define FRESH static __attribute__((noinline))
#else
#define FRESH static __attribute__((noinline, noipa))
#endif
task_t *cur_task(void)       { return tl_cur; }
FRESH void     np_set(int v)        { tl_np = v; }
FRESH void     np_add(int d)        { tl_np += d; }
FRESH void     after_resume(int np, int err)
{
    tl_np = np;
    tl_pending = 0;
    errno = err;
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* Library code that runs on a task must not be preempted (it takes locks). */
FRESH void np_enter(void) { tl_np++; }
FRESH void np_leave(void)
{
    if (--tl_np == 0 && tl_pending && tl_cur)
        task_yield();
}

/* ---------- context switching ---------- */

/* Called on a task with tl_np >= 1. Returns when the task is resumed. */
FRESH void switch_out(enum reason r)
{
    task_t *t = tl_cur;
    int e = errno, np = tl_np;
    t->reason = r;
    swapcontext(&t->ctx, &tl_w->sched_ctx);
    /* possibly on another pthread now; scheduler side runs with tl_np == 1 */
    after_resume(np, e);
}

FRESH void task_exit(task_t *t)
{
    tl_np = 1;
    t->reason = R_EXIT;
    setcontext(&tl_w->sched_ctx);
}

static void trampoline(void)
{
    task_t *t = cur_task();
    np_set(0);
    t->result = t->fn(t->arg);
    task_exit(t);       /* fresh TLS: fn may have moved us to another worker */
}

static int pc_preemptible(const threadpool_t*p, void *ucv)
{
    const ucontext_t *uc = ucv;
#if defined(__x86_64__)
    uintptr_t pc = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
#elif defined(__aarch64__)
    uintptr_t pc = (uintptr_t)uc->uc_mcontext.pc;
#else
    (void)uc; (void)p;
    return 0;   /* unknown arch: only cooperative/safe-point switching */
#endif
    for (int i = 0; i < p->nsafe; i++)
        if (pc >= p->safe[i].lo && pc < p->safe[i].hi)
            return 1;
    return 0;
}

/* The heart of external stopping. The kernel has already saved every
 * register (incl. FP/SIMD) in the signal frame on the task's stack. We
 * leave that frame in place and switch to the scheduler; resuming the task
 * returns here and sigreturn restores the exact interrupted state. */
static void on_signal(int sig, siginfo_t *si, void *ucv)
{
    (void)sig; (void)si;
    worker  *w = tl_w;
    task_t *t = tl_cur;
    if (!w || !t)
        return;
    int want = atomic_load(&t->want_off) ||
               atomic_load(&w->preempt_seq) == atomic_load(&w->seq);
    if (!want)
        return;
    if (tl_np > 0) {                 /* in library / scheduler / disabled */
        tl_pending = 1;
        return;
    }
    if (!pc_preemptible(w->pool, ucv)) {   /* e.g. inside libc (malloc locks) */
        atomic_store(&w->deferred, 1);
        atomic_fetch_add(&w->pool->n_deferred, 1);
        return;
    }
    int e = errno;
    atomic_fetch_add(&w->pool->n_preempt, 1);
    tl_np = 1;
    t->reason = R_PREEMPT;
    swapcontext(&t->ctx, &w->sched_ctx);
    after_resume(0, e);   /* may resume on a different worker pthread */
}

/* ---------- scheduling (pool lock held) ---------- */

static void make_runnable(task_t *t)
{
    threadpool_t*p = t->pool;
    if (t->queued || t->running || t->blocked || t->suspended || t->done)
        return;
    t->queued = 1;
    p->nqueued++;
    if (t->pinned && t->home) {
        q_push(&t->home->runq, &t->rq);
        t->home->idle = 0;
        pthread_cond_signal(&t->home->cv);
        return;
    }
    q_push(&p->globalq, &t->rq);
    for (int i = 0; i < p->nw; i++) {
        worker *w = &p->w[(p->rr + i) % p->nw];
        if (w->idle) {
            w->idle = 0;
            pthread_cond_signal(&w->cv);
            p->rr += i + 1;
            break;
        }
    }
}

static void wake_locked(task_t *t)
{
    if (t->blocked) {
        t->blocked = 0;
        make_runnable(t);
    } else {
        t->wake_token = 1;
    }
}

/* Called on a task with the lock held; returns with the lock held. */
FRESH void park_locked(threadpool_t*p)
{
    task_t *self = tl_cur;
    if (self->wake_token) {
        self->wake_token = 0;
        return;
    }
    pthread_mutex_unlock(&p->lock);
    switch_out(R_PARK);
    pthread_mutex_lock(&p->lock);
}

static void free_task(task_t *t)
{
    q_del(&t->aq);
    munmap(t->stack_map, t->stack_len);
    free(t);
}

static void after_switch(task_t *t)
{
    threadpool_t*p = t->pool;
    t->running = 0;
    p->nrunning--;
    atomic_store(&t->want_off, 0);
    switch (t->reason) {
    case R_EXIT:
        t->done = 1;
        if (t->joiner)
            wake_locked(t->joiner);
        pthread_cond_broadcast(&p->state_cv);
        if (t->detached && t->refs == 0)
            free_task(t);
        return;
    case R_PARK:
        if (t->wake_token)
            t->wake_token = 0;
        else
            t->blocked = 1;
        break;
    default:
        break;
    }
    make_runnable(t);    /* no-op if suspended or blocked */
    pthread_cond_broadcast(&p->state_cv);
}

static void *worker_main(void *arg)
{
    worker  *w = arg;
    threadpool_t*p = w->pool;
    unsigned flip = 0;

    tl_np = 1;
    tl_cur = NULL;
    tl_w = w;
    pthread_sigmask(SIG_SETMASK, &p->task_mask, NULL);

    pthread_mutex_lock(&p->lock);
    for (;;) {
        int lq = !q_empty(&w->runq), gq = !q_empty(&p->globalq);
        qnode *n = NULL;
        if (lq && (!gq || (flip++ & 1)))
            n = q_pop(&w->runq);
        else if (gq)
            n = q_pop(&p->globalq);
        if (!n) {
            if (p->stopping)
                break;
            w->idle = 1;
            pthread_cond_wait(&w->cv, &p->lock);
            w->idle = 0;
            continue;
        }
        task_t *t = CONTAINER(n, task_t, rq);
        t->queued = 0;
        p->nqueued--;
        t->worker = w;
        if (t->pinned && !t->home)
            t->home = w;
        t->running = 1;
        p->nrunning++;
        w->cur = t;
        if (p->monitor_idle)                    /* time slicing and deferred stops need it */
            pthread_cond_signal(&p->monitor_cv);
        pthread_mutex_unlock(&p->lock);

        tl_cur = t;
        tl_pending = 0;
        atomic_fetch_add(&w->seq, 1);
        swapcontext(&w->sched_ctx, &t->ctx);    /* run until it switches out */
        tl_cur = NULL;
        tl_np = 1;

        pthread_mutex_lock(&p->lock);
        w->cur = NULL;
        after_switch(t);
    }
    pthread_mutex_unlock(&p->lock);
    return NULL;
}

/* Timer thread: wakes sleepers, time-slices, and re-sends suspend requests
 * that were deferred because the task was in non-preemptible code. */
/* With no task running there is nothing to slice or stop: the monitor then
 * waits on monitor_cv until a worker picks up a task, or until the earliest
 * sleeper is due, instead of ticking every millisecond. */
static void monitor_idle_wait(threadpool_t *p)
{
    uint64_t first = 0;
    for (qnode *n = p->sleepers.next; n != &p->sleepers; n = n->next) {
        task_t *t = CONTAINER(n, task_t, sq);
        if (!first || t->wake_at < first)
            first = t->wake_at;
    }
    p->monitor_idle = 1;
    if (!first) {
        pthread_cond_wait(&p->monitor_cv, &p->lock);
    } else if (first > now_ns()) {
        struct timespec ts = { (time_t)(first / 1000000000ull), (long)(first % 1000000000ull) };
        pthread_cond_timedwait(&p->monitor_cv, &p->lock, &ts);
    }
    p->monitor_idle = 0;
}

static void *monitor_main(void *arg)
{
    threadpool_t*p = arg;
    struct timespec tick = { 0, 1000000 };   /* 1 ms */

    pthread_mutex_lock(&p->lock);
    while (!atomic_load(&p->monitor_stop)) {
        if (p->nrunning == 0) {
            monitor_idle_wait(p);
        } else {
            pthread_mutex_unlock(&p->lock);
            nanosleep(&tick, NULL);
            pthread_mutex_lock(&p->lock);
        }

        uint64_t now = now_ns();
        int woke = 0;
        for (qnode *n = p->sleepers.next, *nx; n != &p->sleepers; n = nx) {
            nx = n->next;
            task_t *t = CONTAINER(n, task_t, sq);
            if (t->wake_at <= now) {
                q_del(n);
                wake_locked(t);
                woke = 1;
            }
        }
        if (woke)
            pthread_cond_broadcast(&p->state_cv);

        for (int i = 0; i < p->nw; i++) {
            worker  *w = &p->w[i];
            task_t *c = w->cur;      /* can't be freed while we hold the lock */
            if (!c) {
                w->same_ticks = 0;
                continue;
            }
            unsigned long s = atomic_load(&w->seq);
            if (s != w->seen_seq) {
                w->seen_seq = s;
                w->same_ticks = 0;
                w->backoff = 1;
                w->hold = 0;
            } else {
                w->same_ticks++;
            }
            int off = atomic_load(&c->want_off);
            /* Only time-slice when another task is waiting for this worker:
             * a signal can make blocking calls (poll, sleep...) return EINTR,
             * so never send one without a reason. */
            int others = !q_empty(&w->runq) || !q_empty(&p->globalq);
            int slice = others && p->slice_ticks && w->same_ticks >= p->slice_ticks;
            if (!off && !slice)
                continue;
            if (w->hold) {
                w->hold--;
                continue;
            }
            /* Back off while the task sits in a blocking libc call, so we
             * don't interrupt it with EINTR every millisecond. */
            if (atomic_exchange(&w->deferred, 0) && w->backoff < 64)
                w->backoff *= 2;
            w->hold = w->backoff - 1;
            if (slice)
                atomic_store(&w->preempt_seq, s);
            pthread_kill(w->th, p->signo);
        }
    }
    pthread_mutex_unlock(&p->lock);
    return NULL;
}

/* ---------- setup ---------- */

struct scan { threadpool_t*p; int idx; const char *const *libs; };

static int phdr_cb(struct dl_phdr_info *info, size_t sz, void *arg)
{
    (void)sz;
    struct scan *s = arg;
    int ok = (s->idx++ == 0);     /* first object is the main executable */
    if (!ok && s->libs && info->dlpi_name)
        for (const char *const *l = s->libs; *l; l++)
            if (strstr(info->dlpi_name, *l))
                ok = 1;
    if (!ok)
        return 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD || !(ph->p_flags & PF_X))
            continue;
        range *r = realloc(s->p->safe, sizeof(range) * (s->p->nsafe + 1));
        if (!r)
            return 1;
        s->p->safe = r;
        r[s->p->nsafe].lo = info->dlpi_addr + ph->p_vaddr;
        r[s->p->nsafe].hi = info->dlpi_addr + ph->p_vaddr + ph->p_memsz;
        s->p->nsafe++;
    }
    return 0;
}

static int install_handler(int signo)
{
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static unsigned char installed[_NSIG];
    int rc = 0;
    pthread_mutex_lock(&mu);
    if (!installed[signo]) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = on_signal;
        sa.sa_flags = SA_SIGINFO | SA_RESTART;
        sigemptyset(&sa.sa_mask);
        rc = sigaction(signo, &sa, NULL);
        if (rc == 0)
            installed[signo] = 1;
    }
    pthread_mutex_unlock(&mu);
    return rc;
}

threadpool_config_t threadpool_config_default(void)
{
    threadpool_config_t c = { 0, 0, 10, 0, NULL, 0 };
    return c;
}

threadpool_t*threadpool_create(const threadpool_config_t *cfg)
{
    threadpool_config_t c = cfg ? *cfg : threadpool_config_default();
    if (c.nworkers <= 0) {
        long n = sysconf(_SC_NPROCESSORS_ONLN);
        c.nworkers = n > 0 ? (int)n : 1;
    }
    if (!c.stack_size)
        c.stack_size = DEFAULT_STACK_SIZE;
    if (!c.signo)
        c.signo = SIGURG;
    if (c.signo <= 0 || c.signo >= _NSIG)
        return NULL;

    threadpool_t*p = calloc(1, sizeof *p);
    if (!p)
        return NULL;
    pthread_mutex_init(&p->lock, NULL);
    pthread_cond_init(&p->state_cv, NULL);
    {
        pthread_condattr_t ca;
        pthread_condattr_init(&ca);
        pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);   /* sleepers' wake_at is monotonic */
        pthread_cond_init(&p->monitor_cv, &ca);
        pthread_condattr_destroy(&ca);
    }
    q_init(&p->globalq);
    q_init(&p->sleepers);
    q_init(&p->all);
    p->stack_size  = c.stack_size;
    p->slice_ticks = c.timeslice_ms;
    p->signo       = c.signo;
    p->pin_tasks   = c.pin_tasks ? 1 : 0;
    pthread_sigmask(SIG_SETMASK, NULL, &p->task_mask);
    sigdelset(&p->task_mask, c.signo);

    struct scan s = { p, 0, c.preemptible_libs };
    dl_iterate_phdr(phdr_cb, &s);

    if (install_handler(c.signo) != 0)
        goto fail;

    p->nw = c.nworkers;
    p->w = calloc((size_t)p->nw, sizeof(worker));
    if (!p->w)
        goto fail;
    for (int i = 0; i < p->nw; i++) {
        worker *w = &p->w[i];
        w->pool = p;
        q_init(&w->runq);
        pthread_cond_init(&w->cv, NULL);
        atomic_init(&w->preempt_seq, (unsigned long)-1);
        w->backoff = 1;
    }
    for (int i = 0; i < p->nw; i++)
        if (pthread_create(&p->w[i].th, NULL, worker_main, &p->w[i]) != 0) {
            /* stop the ones already started */
            pthread_mutex_lock(&p->lock);
            p->stopping = 1;
            for (int j = 0; j < i; j++)
                pthread_cond_signal(&p->w[j].cv);
            pthread_mutex_unlock(&p->lock);
            for (int j = 0; j < i; j++)
                pthread_join(p->w[j].th, NULL);
            goto fail;
        }
    if (pthread_create(&p->monitor, NULL, monitor_main, p) != 0) {
        threadpool_destroy(p);
        return NULL;
    }
    return p;

fail:
    free(p->w);
    free(p->safe);
    free(p);
    return NULL;
}

void threadpool_destroy(threadpool_t *p)
{
    pthread_mutex_lock(&p->lock);
    while (p->nqueued || p->nrunning || !q_empty(&p->sleepers))
        pthread_cond_wait(&p->state_cv, &p->lock);
    p->stopping = 1;
    for (int i = 0; i < p->nw; i++)
        pthread_cond_signal(&p->w[i].cv);
    pthread_mutex_unlock(&p->lock);

    for (int i = 0; i < p->nw; i++)
        pthread_join(p->w[i].th, NULL);
    pthread_mutex_lock(&p->lock);
    atomic_store(&p->monitor_stop, 1);
    pthread_cond_signal(&p->monitor_cv);
    pthread_mutex_unlock(&p->lock);
    if (p->monitor)
        pthread_join(p->monitor, NULL);

    for (qnode *n; (n = q_pop(&p->all)); ) {
        task_t *t = CONTAINER(n, task_t, aq);
        q_init(&t->aq);
        free_task(t);
    }
    for (int i = 0; i < p->nw; i++)
        pthread_cond_destroy(&p->w[i].cv);
    pthread_cond_destroy(&p->state_cv);
    pthread_mutex_destroy(&p->lock);
    free(p->w); 
    free(p->safe);
    free(p);
}

void threadpool_status(threadpool_t*p, threadpool_status_t *out)
{
    out->task_preemptions = atomic_load(&p->n_preempt);
    out->signals_deferred    = atomic_load(&p->n_deferred);
}

/* ---------- tasks ---------- */

static __attribute__((noinline)) void init_context(task_t *t, size_t pg)
{
    getcontext(&t->ctx);
    t->ctx.uc_stack.ss_sp   = (char *)t->stack_map + pg;
    t->ctx.uc_stack.ss_size = t->stack_len - pg;
    t->ctx.uc_link          = NULL;
    t->ctx.uc_sigmask       = t->pool->task_mask;
    makecontext(&t->ctx, trampoline, 0);
}

task_t *task_enqueue(threadpool_t*p, task_fn fn, void *arg)
{
    return task_run(p, fn, arg, 0);
}

task_t *task_run(threadpool_t*p, task_fn fn, void *arg, unsigned flags)
{
    size_t pg  = (size_t)sysconf(_SC_PAGESIZE);
    size_t len = (p->stack_size + pg - 1) / pg * pg + pg;   /* + guard page */
    task_t *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    t->stack_map = mmap(NULL, len, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    if (t->stack_map == MAP_FAILED) {
        free(t);
        return NULL;
    }
    mprotect(t->stack_map, pg, PROT_NONE);   /* overflow -> SIGSEGV, not corruption */
    t->stack_len = len;
    t->pool = p;
    t->fn = fn;
    t->arg = arg;
    t->pinned = (flags & TP_PINNED) || p->pin_tasks;
    q_init(&t->rq);
    q_init(&t->sq);
    q_init(&t->aq);
    atomic_init(&t->want_off, 0);

    init_context(t, pg);

    np_enter();
    pthread_mutex_lock(&p->lock);
    q_push(&p->all, &t->aq);
    make_runnable(t);
    pthread_mutex_unlock(&p->lock);
    np_leave();
    return t;
}

void *task_join(task_t *t)
{
    threadpool_t*p = t->pool;
    void *r;
    np_enter();
    pthread_mutex_lock(&p->lock);
    while (!t->done) {
        task_t *me = cur_task();
        if (me) {
            t->joiner = me;
            park_locked(p);
        } else {
            pthread_cond_wait(&p->state_cv, &p->lock);
        }
    }
    r = t->result;
    free_task(t);
    pthread_mutex_unlock(&p->lock);
    np_leave();
    return r;
}

void task_detach(task_t *t)
{
    threadpool_t*p = t->pool;
    np_enter();
    pthread_mutex_lock(&p->lock);
    if (t->done && t->refs == 0)
        free_task(t);
    else
        t->detached = 1;
    pthread_mutex_unlock(&p->lock);
    np_leave();
}

task_status_t task_status(task_t *t)
{
    threadpool_t*p = t->pool;
    task_status_t s;
    np_enter();
    pthread_mutex_lock(&p->lock);
    if (t->done)           s = TP_DONE;
    else if (t->running)   s = TP_RUNNING;
    else if (t->suspended) s = TP_SUSPENDED;
    else if (t->blocked)   s = TP_BLOCKED;
    else                   s = TP_READY;
    pthread_mutex_unlock(&p->lock);
    np_leave();
    return s;
}

static int suspend_impl(task_t *t, int wait)
{
    threadpool_t*p = t->pool;
    np_enter();
    pthread_mutex_lock(&p->lock);
    if (t->done) {
        pthread_mutex_unlock(&p->lock);
        np_leave();
        return -1;
    }
    t->suspended = 1;
    if (t->queued) {
        q_del(&t->rq);
        t->queued = 0;
        p->nqueued--;
        pthread_cond_broadcast(&p->state_cv);
    }
    if (t == cur_task()) {                   /* suspending myself */
        pthread_mutex_unlock(&p->lock);
        switch_out(R_YIELD);
        np_leave();
        return 0;
    }
    if (t->running) {
        atomic_store(&t->want_off, 1);
        pthread_kill(t->worker->th, p->signo);   /* monitor re-sends if deferred */
        if (wait) {
            t->refs++;
            while (t->running) {
                if (cur_task()) {                /* don't block our worker */
                    pthread_mutex_unlock(&p->lock);
                    task_yield();
                    pthread_mutex_lock(&p->lock);
                } else {
                    pthread_cond_wait(&p->state_cv, &p->lock);
                }
            }
            if (--t->refs == 0 && t->done && t->detached) {
                free_task(t);
            }
        }
    }
    pthread_mutex_unlock(&p->lock);
    np_leave();
    return 0;
}

int task_suspend(task_t *t)        { return suspend_impl(t, 1); }
int task_suspend_nowait(task_t *t) { return suspend_impl(t, 0); }

int task_resume(task_t *t)
{
    threadpool_t*p = t->pool;
    int rc = -1;
    np_enter();
    pthread_mutex_lock(&p->lock);
    if (t->suspended) {
        t->suspended = 0;
        atomic_store(&t->want_off, 0);
        make_runnable(t);
        rc = 0;
    }
    pthread_mutex_unlock(&p->lock);
    np_leave();
    return rc;
}

task_t *task_self(void) { return cur_task(); }

FRESH int worker_index(void)
{
    worker *w = tl_w;
    return w ? (int)(w - w->pool->w) : -1;
}
int task_worker_index(void) { return worker_index(); }

int task_pin(task_t *t, int on)
{
    threadpool_t*p = t->pool;
    np_enter();
    pthread_mutex_lock(&p->lock);
    if (t->done) {
        pthread_mutex_unlock(&p->lock);
        np_leave();
        return -1;
    }
    int was = t->pinned;
    t->pinned = on ? 1 : 0;
    if (on && !was)
        t->home = t->running ? t->worker : NULL;  /* NULL: next worker to run it */
    if (!on && was) {
        t->home = NULL;
        if (t->queued) {                          /* move to the shared queue */
            q_del(&t->rq);
            t->queued = 0;
            p->nqueued--;
            make_runnable(t);
        }
    }
    pthread_mutex_unlock(&p->lock);
    np_leave();
    return 0;
}

void task_yield(void)
{
    if (!cur_task()) {
        sched_yield();
        return;
    }
    np_add(1);
    switch_out(R_YIELD);
    np_add(-1);
}

/* Park the calling task until the monotonic deadline (ns). */
static void park_until(uint64_t deadline)
{
    task_t *self = cur_task();
    threadpool_t*p = self->pool;
    np_enter();
    pthread_mutex_lock(&p->lock);
    while (now_ns() < deadline) {
        self->wake_at = deadline;
        if (!q_linked(&self->sq))
            q_push(&p->sleepers, &self->sq);
        park_locked(p);
    }
    if (q_linked(&self->sq))
        q_del(&self->sq);
    pthread_mutex_unlock(&p->lock);
    np_leave();
}

void task_sleep_ms(unsigned ms)
{
    if (!tl_cur) {
        struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
        while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
            ;
        return;
    }
    park_until(now_ns() + (uint64_t)ms * 1000000ull);
}

/* ---------- sleep interposition ----------
 * Inside a task, the libc sleep functions park the task instead of blocking
 * the worker (and can't be cut short by the preemption signal). Outside a
 * task they forward to libc unchanged. Build with -DTP_NO_SLEEP_INTERPOSE
 * to turn this off. */
#ifndef TP_NO_SLEEP_INTERPOSE

#define REAL(name)                                                        \
    static __typeof__(&name) real_##name;                                 \
    if (!real_##name)                                                     \
        real_##name = (__typeof__(&name))dlsym(RTLD_NEXT, #name)

static int ts_valid(const struct timespec *ts)
{
    return ts && ts->tv_sec >= 0 && ts->tv_nsec >= 0 && ts->tv_nsec < 1000000000L;
}

static uint64_t ts_ns(const struct timespec *ts)
{
    return (uint64_t)ts->tv_sec * 1000000000ull + (uint64_t)ts->tv_nsec;
}

int nanosleep(const struct timespec *req, struct timespec *rem)
{
    if (!tl_cur) {
        REAL(nanosleep);
        return real_nanosleep(req, rem);
    }
    if (!ts_valid(req)) {
        errno = EINVAL;
        return -1;
    }
    park_until(now_ns() + ts_ns(req));
    return 0;
}

int clock_nanosleep(clockid_t clk, int flags, const struct timespec *req,
                    struct timespec *rem)
{
    int known = clk == CLOCK_REALTIME || clk == CLOCK_MONOTONIC ||
                clk == CLOCK_BOOTTIME;
    if (!tl_cur || !known) {
        REAL(clock_nanosleep);
        return real_clock_nanosleep(clk, flags, req, rem);
    }
    if (!ts_valid(req))
        return EINVAL;
    uint64_t dur = ts_ns(req);
    if (flags & TIMER_ABSTIME) {         /* convert to a relative wait */
        struct timespec now;
        clock_gettime(clk, &now);
        uint64_t n = ts_ns(&now);
        dur = dur > n ? dur - n : 0;
    }
    park_until(now_ns() + dur);
    return 0;
}

int usleep(useconds_t us)
{
    if (!tl_cur) {
        REAL(usleep);
        return real_usleep(us);
    }
    park_until(now_ns() + (uint64_t)us * 1000ull);
    return 0;
}

unsigned int sleep(unsigned int s)
{
    if (!tl_cur) {
        REAL(sleep);
        return real_sleep(s);
    }
    park_until(now_ns() + (uint64_t)s * 1000000000ull);
    return 0;
}
#endif

void task_preempt_disable(void) { np_add(1); }
void task_preempt_enable(void)  { np_leave(); }

/* ---------- task_mutex ---------- */

int task_mutex_trylock(task_mutex *m)
{
    return atomic_exchange_explicit(&m->v, 1, memory_order_acquire) ? -1 : 0;
}

void task_mutex_lock(task_mutex *m)
{
    unsigned spins = 0;
    while (atomic_exchange_explicit(&m->v, 1, memory_order_acquire)) {
        while (atomic_load_explicit(&m->v, memory_order_relaxed)) {
            if (++spins < 64)
                continue;
            task_yield();     /* let the holder (or anyone) run */
        }
    }
}

void task_mutex_unlock(task_mutex *m)
{
    atomic_store_explicit(&m->v, 0, memory_order_release);
}
