/* io.c - waiting for sockets, in plain threads and in libtp tasks */
#define _GNU_SOURCE
#include "io.h"
#include "../vendor/libtp/tp.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/epoll.h>
#include <time.h>
#include <unistd.h>

typedef struct waiter {
    struct waiter *prev, *next;
    task_t *task;
    int fd;                /* a dup of the caller's fd: one epoll entry per waiter */
    uint64_t deadline;     /* ms on the monotonic clock, 0: none */
    int timed_out;
    atomic_int woken;
} waiter_t;

static int epfd = -1;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static waiter_t head = {&head, &head, NULL, -1, 0, 0, 0};

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

int io_nonblock(int fd)
{
    int fl = fcntl(fd, F_GETFL);
    return fl < 0 ? -1 : fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static int linked(waiter_t *w)
{
    for (waiter_t *p = head.next; p != &head; p = p->next)
        if (p == w)
            return 1;
    return 0;
}

/* with lock held: claims the waiter for waking. Once claimed, its task stays
 * in io_wait until resumed, so the waiter stays valid after the lock is let go. */
static int claim(waiter_t *w)
{
    return !atomic_exchange(&w->woken, 1);
}

/* without the lock. The task may not have suspended itself yet: then
 * task_resume fails, and we try again until it has (it is about to). */
static void wake(waiter_t *w)
{
    while (task_resume(w->task) != 0)
        sched_yield();
}

static void *reactor(void *arg)
{
    struct epoll_event ev[64];
    waiter_t *ready[256];
    (void)arg;
    for (;;) {
        int n = epoll_wait(epfd, ev, 64, 50), nr = 0;
        uint64_t now = now_ms();
        pthread_mutex_lock(&lock);
        for (int i = 0; i < n; i++) {
            waiter_t *w = ev[i].data.ptr;
            if (linked(w) && claim(w)) /* else it timed out and left meanwhile */
                ready[nr++] = w;
        }
        for (waiter_t *w = head.next; w != &head && nr < 256; w = w->next)
            if (w->deadline && now >= w->deadline && claim(w)) {
                w->timed_out = 1;
                ready[nr++] = w;
            }
        pthread_mutex_unlock(&lock);
        for (int i = 0; i < nr; i++)
            wake(ready[i]);
    }
    return NULL;
}

int io_reactor_start(void)
{
    pthread_t th;
    if (epfd >= 0)
        return 0;
    epfd = epoll_create1(EPOLL_CLOEXEC);
    if (epfd < 0)
        return -1;
    if (pthread_create(&th, NULL, reactor, NULL) != 0) {
        close(epfd);
        epfd = -1;
        errno = EAGAIN;
        return -1;
    }
    pthread_detach(th);
    return 0;
}

static int poll_wait(int fd, short events, int timeout_ms)
{
    struct pollfd p = {fd, events, 0};
    uint64_t end = timeout_ms >= 0 ? now_ms() + (uint64_t)timeout_ms : 0;
    for (;;) {
        int left = -1, r;
        if (timeout_ms >= 0) {
            uint64_t now = now_ms();
            left = now >= end ? 0 : (int)(end - now);
        }
        r = poll(&p, 1, left);
        if (r > 0)
            return 0;
        if (r == 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        if (errno != EINTR)
            return -1;
    }
}

int io_wait(int fd, short events, int timeout_ms)
{
    waiter_t w = {0};
    struct epoll_event ev = {0};
    task_t *self = task_self();
    int failed = 0;

    if (epfd < 0 || !self)
        return poll_wait(fd, events, timeout_ms);

    w.task = self;
    w.fd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (w.fd < 0)
        return -1;
    w.deadline = timeout_ms >= 0 ? now_ms() + (uint64_t)timeout_ms : 0;
    atomic_init(&w.woken, 0);
    ev.events = (events & POLLIN ? EPOLLIN : 0) | (events & POLLOUT ? EPOLLOUT : 0) | EPOLLONESHOT;
    ev.data.ptr = &w;

    /* a pthread mutex must not be held where a task can be preempted */
    task_preempt_disable();
    pthread_mutex_lock(&lock);
    w.next = &head;
    w.prev = head.prev;
    head.prev->next = &w;
    head.prev = &w;
    pthread_mutex_unlock(&lock);
    task_preempt_enable();

    if (epoll_ctl(epfd, EPOLL_CTL_ADD, w.fd, &ev) == 0) {
        task_suspend(self); /* the reactor resumes us */
    } else {
        atomic_store(&w.woken, 1);
        failed = errno;
    }

    task_preempt_disable();
    pthread_mutex_lock(&lock);
    w.prev->next = w.next;
    w.next->prev = w.prev;
    pthread_mutex_unlock(&lock);
    task_preempt_enable();
    epoll_ctl(epfd, EPOLL_CTL_DEL, w.fd, NULL);
    close(w.fd);

    if (failed) {
        errno = failed;
        return -1;
    }
    if (w.timed_out) {
        errno = ETIMEDOUT;
        return -1;
    }
    return 0;
}
