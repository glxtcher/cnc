# tp — thread pool with suspendable, preemptible tasks

Tasks are user-space threads, each with its own stack (mmap'd, with a guard page). They run on N worker pthreads.
When a task is paused (suspended, preempted, sleeping, joining), its worker runs the next queued task instead of idling.

```c
tp_pool *p = tp_create(NULL);              /* CPUs workers, 10 ms time slice */
tp_task *t = tp_spawn(p, fn, arg);
tp_suspend(t);   /* stop it wherever it is; registers + stack kept */
tp_resume(t);    /* continues exactly where it stopped               */
void *r = tp_join(t);
tp_destroy(p);
```

Build: `make` (produces `libtp.a`, `example`, `stress`, `extra`, `migrate`). Link with `-pthread -ldl` (`-ldl` is a no-op on glibc ≥ 2.34).

## How external stopping works
1. `tp_suspend` (or the 1 ms monitor thread, for time slicing) sends a signal (default `SIGURG`) to the worker running the task.
2. The kernel saves the full CPU state (general, FP and SIMD registers) in a signal frame on the task's stack.
3. The handler switches to the worker's scheduler with `swapcontext` and leaves that frame in place. The stack stays mapped, untouched.
4. On resume the handler returns, and `sigreturn` restores the exact interrupted state.

The task function needs no cooperation.

## When a task is NOT stopped immediately (safety rules)
Interrupting code that holds a lock and then running another task on the same pthread can deadlock. So a stop is deferred while the task:
- **is executing code in a shared library** (libc, libpthread, ld.so, vdso, libstdc++, …). For example, `malloc` and `printf` hold internal locks. The monitor retries, with backoff, until execution is back in your code. Only code in the main executable is interrupted. Add trusted libs via `cfg.preemptible_libs`.
- is inside tp library code, or inside `tp_preempt_disable()` … `tp_preempt_enable()`. The task switches out as soon as the region ends.

A task stuck in a long blocking call (`read`, `poll`, `pthread_cond_wait`) stops when the call returns.
The monitor sends a time-slice signal only when another task is waiting for the same worker. Even so, calls that can't be restarted (`poll`, `select`, `epoll_wait`, …) may return `EINTR` early, as POSIX allows.

## Sleeping
Inside a task, `sleep`, `usleep`, `nanosleep` and `clock_nanosleep` (realtime, monotonic and boottime clocks) are intercepted.
They park the task for the full duration and the worker runs other tasks meanwhile, just like `tp_sleep_ms`. Outside a task they forward to libc unchanged.
Resolution is the monitor tick, 1 ms. Build with `-DTP_NO_SLEEP_INTERPOSE` to turn this off.

## Your responsibilities
- **Don't hold a `pthread_mutex_t` (or other blocking lock) where the task can be preempted.** If the holder is stopped and a task on the same worker tries to take the lock, that worker deadlocks. Use `tp_mutex`, whose waiters yield instead of block, or wrap the section in `tp_preempt_disable/enable`.
- Don't statically link libc or lock-holding libraries (e.g. a static jemalloc). Code linked into the executable is treated as interruptible.
- Thread-local state needs care in migrating tasks; see below.
- Don't call `tp_destroy` from a task. Tasks still suspended at destroy time are discarded: their stacks are freed and the resources they hold leak.
- The stack is fixed-size (`cfg.stack_size`). Overflow hits the guard page and crashes cleanly.

## Migration between workers
By default, every runnable task goes into one shared queue, and the next free worker runs it. That includes new, resumed, woken and preempted tasks.
So if a long task occupies a worker, for example one stuck in a blocking `recv()`, tasks that last ran there carry on elsewhere.
A task's `errno` value moves with it. The library's own code is written so it is safe to move.

A task can resume on a different pthread after any switch, and switches can happen almost anywhere. Pin a task when its code depends on the thread it runs on:
- `__thread`/`thread_local` variables, or pointers to them;
- `pthread_self()`, `gettid()`, thread-specific data (`pthread_getspecific`), per-thread signal masks or CPU affinity;
- libraries that keep per-thread state across calls (e.g. some OpenGL contexts, `strtok`-style APIs in some libs).

glibc declares `pthread_self()` and `__errno_location()` as `const`, so the compiler may reuse a value from before a move.
Use `tp_worker_index()` instead when you need to know where you're running.

Ways to pin:
- `tp_spawn_ex(pool, fn, arg, TP_PINNED)` keeps the task on the worker it first runs on;
- `tp_pin(tp_self(), 1)` pins the calling task from that point on; `tp_pin(t, 0)` unpins it;
- `cfg.pin_tasks = 1` pins every task in the pool (the old behaviour).

## Platform
Linux with glibc, on x86_64 or aarch64. On other architectures, async preemption is disabled; suspend then only takes effect at `tp_yield`, `tp_sleep_ms` and `tp_join`.
Switching contexts from inside a signal handler is not sanctioned by POSIX, but it is well-defined on Linux/glibc for this use (Go-style async preemption).
