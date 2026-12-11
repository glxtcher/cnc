/* serve.c - "cnc serve": the controller's side of the agent protocol
 *
 * One libtp task per connection, all on a few worker threads. A task reads
 * and writes as if its socket were blocking; when it would block, io_wait
 * suspends it and the worker runs another task (see io.h).
 *
 * Reads and completion run "cnc get" and "cnc complete" as a child process,
 * so agents see exactly what the command line shows, and a bad request can
 * never take the server down.
 */
#define _GNU_SOURCE
#include "serve.h"
#include "agents.h"
#include "conn.h"
#include "ctl.h"
#include "io.h"
#include "journal.h"
#include "snapshot.h"
#include "../vendor/libtp/tp.h"
#include "../vendor/monocypher/monocypher.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

typedef struct {
    const char *store, *cluster, *version;
    char *self;      /* this executable, for child commands */
    uint8_t priv[32], pub[32];
    int lfd;
} server_t;

typedef struct {
    server_t *srv;
    int fd;
    char peer[80];
    char *tok_group; /* the node the enrollment token names */
    int tok_index;
    uint8_t tok_id[8];
} client_t;

/* ---- the event log ----
 *
 * Every event goes to stderr as "[time] [who] what", and to $store/events as
 * "TIME<TAB>WHO<TAB>ok|fail<TAB>WHAT" (UTC), apart from the change log: it is
 * what happened on the wire, not what changed. "cnc logs" reads it. Past
 * CNC_EVENTS_MAX bytes (default 4 MiB) it moves to events.1, and the one
 * before that goes.
 */
static char *events_path;
static pthread_mutex_t events_lock = PTHREAD_MUTEX_INITIALIZER;

static void vlog(int failed, const char *who, const char *fmt, va_list ap)
{
    char ts[32], iso[32], line[1024];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tm);
    gmtime_r(&now, &tm);
    strftime(iso, sizeof iso, "%Y-%m-%dT%H:%M:%SZ", &tm);
    vsnprintf(line, sizeof line, fmt, ap);
    for (char *p = line; *p; p++)
        if (*p == '\t' || *p == '\n')
            *p = ' ';
    fprintf(stderr, "[%s] [%s] %s\n", ts, who, line);
    if (!events_path)
        return;
    pthread_mutex_lock(&events_lock);
    {
        struct stat st;
        const char *e = getenv("CNC_EVENTS_MAX");
        long max = e && atol(e) > 0 ? atol(e) : 4L << 20;
        if (stat(events_path, &st) == 0 && st.st_size >= max) {
            char *old = xasprintf("%s.1", events_path);
            rename(events_path, old);
            free(old);
        }
        int fd = open(events_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0640);
        if (fd >= 0) {
            char *rec = xasprintf("%s\t%s\t%s\t%s\n", iso, who, failed ? "fail" : "ok", line);
            if (write(fd, rec, strlen(rec)) < 0) {
                /* the event is on stderr still */
            }
            free(rec);
            close(fd);
        }
    }
    pthread_mutex_unlock(&events_lock);
}

/* one line per event: [time] [who] what */
static void logmsg(const char *who, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void logmsg(const char *who, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vlog(0, who, fmt, ap);
    va_end(ap);
}

/* the same, for something that went wrong: a handshake, a key, a token */
static void logfail(const char *who, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void logfail(const char *who, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vlog(1, who, fmt, ap);
    va_end(ap);
}

/* ---- the journal, shared with the command line ---- */

/* waits for the store lock without holding up a worker; the record goes in the change log */
static int record(server_t *srv, const char *author, const char *kind, const op_t *ops, int nops, char **err)
{
    char *lp = xasprintf("%s/lock", srv->store), *jp = xasprintf("%s/journal", srv->store);
    int fd = open(lp, O_RDWR | O_CREAT | O_CLOEXEC, 0640), got = 0, rc = -1;
    journal_t j;

    for (int i = 0; fd >= 0 && i < 600; i++) { /* 30 s */
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
            got = 1;
            break;
        }
        task_sleep_ms(50);
    }
    if (!got) {
        *err = xasprintf("%s stays locked", lp);
    } else if (journal_load(jp, &j, err) == 0) {
        if (j.bad)
            *err = xasprintf("journal is damaged: %s", j.bad_why);
        else
            rc = journal_append(jp, &j, author, kind, NULL, ops, nops, err) < 0 ? -1 : 0;
        if (rc == 0)
            snapshot_maybe(srv->store, &j, srv->cluster);
        journal_free(&j);
    }
    if (fd >= 0)
        close(fd);
    free(lp);
    free(jp);
    return rc;
}

static int load_cluster(server_t *srv, cluster_t *c, char **err)
{
    char *jp = xasprintf("%s/journal", srv->store);
    journal_t j;
    int rc = -1;
    cluster_init(c, srv->cluster);
    if (journal_load(jp, &j, err) == 0) {
        rc = cluster_load(srv->store, &j, c, err) < 0 ? -1 : 0;
        journal_free(&j);
    }
    free(jp);
    return rc;
}

/* ---- child commands ---- */

static void read_all_fd(int fd, sb_t *b)
{
    char buf[4096];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n > 0) {
            sb_addn(b, buf, (size_t)n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && errno == EAGAIN) {
            if (io_wait(fd, POLLIN, 30000) < 0)
                return;
        } else {
            return;
        }
    }
}

/* runs "cnc -c CLUSTER ARGS..."; returns its exit status, -1 if it did not run */
static int run_self(server_t *srv, const char *const *args, char **out, char **errout)
{
    const char *argv[16];
    int po[2] = {-1, -1}, pe[2] = {-1, -1}, n = 0, st = 0;
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    sigset_t none, def;
    pid_t pid;
    sb_t ob = {0}, eb = {0};

    argv[n++] = "cnc";
    argv[n++] = "-c";
    argv[n++] = srv->cluster;
    for (int i = 0; args[i] && n < 15; i++)
        argv[n++] = args[i];
    argv[n] = NULL;

    if (pipe2(po, O_CLOEXEC) < 0 || pipe2(pe, O_CLOEXEC) < 0)
        goto fail;
    /* only our ends: the child's must stay blocking */
    io_nonblock(po[0]);
    io_nonblock(pe[0]);
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, po[1], 1);
    posix_spawn_file_actions_adddup2(&fa, pe[1], 2);
    posix_spawnattr_init(&at);
    sigemptyset(&none);
    sigfillset(&def);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setsigdefault(&at, &def);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    st = posix_spawn(&pid, srv->self, &fa, &at, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    close(po[1]);
    close(pe[1]);
    po[1] = pe[1] = -1;
    if (st != 0)
        goto fail;
    read_all_fd(po[0], &ob);
    read_all_fd(pe[0], &eb);
    close(po[0]);
    close(pe[0]);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
        ;
    *out = sb_take(&ob);
    *errout = sb_take(&eb);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
fail:
    for (int i = 0; i < 2; i++) {
        if (po[i] >= 0)
            close(po[i]);
        if (pe[i] >= 0)
            close(pe[i]);
    }
    *out = xstrdup("");
    *errout = xasprintf("cannot run %s: %s", srv->self, strerror(errno));
    return -1;
}

static void chomp(char *s)
{
    size_t l = strlen(s);
    while (l && s[l - 1] == '\n')
        s[--l] = 0;
}

static void send_error(conn_t *c, uint32_t stream, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void send_error(conn_t *c, uint32_t stream, const char *fmt, ...)
{
    char buf[1024];
    tlv_t t = {0};
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    tlv_add_str(&t, 1, buf);
    conn_send(c, MSG_ERROR, stream, t.buf, t.len);
    tlv_free(&t);
}

/* ---- enrollment ---- */

static int psk_lookup(const uint8_t id[8], uint8_t psk[32], void *ctx)
{
    client_t *cl = ctx;
    memcpy(cl->tok_id, id, 8);
    free(cl->tok_group);
    cl->tok_group = NULL;
    return token_lookup(cl->srv->store, id, psk, &cl->tok_group, &cl->tok_index);
}

static void enroll(client_t *cl, conn_t *c)
{
    server_t *srv = cl->srv;
    msg_t m;
    cluster_t cs;
    char *err = NULL, *host = NULL, *name = NULL, *detail = NULL, keyhex[65];
    node_t *nd;
    op_t op;
    tlv_t t = {0};

    c->timeout_ms = CONN_HANDSHAKE_MS;
    if (conn_recv(c, &m) < 0 || m.type != MSG_ENROLL) {
        if (m.type)
            send_error(c, m.stream, "expected an enrollment request");
        logfail(cl->peer, "enrollment broke off");
        msg_free(&m);
        return;
    }
    host = tlv_get_str(m.body, m.len, 1, 0);
    if (load_cluster(srv, &cs, &err) < 0) {
        send_error(c, m.stream, "controller: %s", err);
        logfail(cl->peer, "%s", err);
        goto out;
    }
    name = xasprintf("%s[%d]", cl->tok_group, cl->tok_index);
    nd = find_node(&cs, cl->tok_group, cl->tok_index);
    if (!nd) {
        send_error(c, m.stream, "node %s.%s was removed after the token was made", srv->cluster, name);
        goto out_c;
    }
    if (token_claim(srv->store, cl->tok_id) < 0) {
        send_error(c, m.stream, "this token was already used");
        logfail(cl->peer, "token for %s used twice", name);
        goto out_c;
    }
    if (agent_key_save(srv->store, nd->group, nd->index, c->peer, &err) < 0) {
        send_error(c, m.stream, "controller: %s", err);
        logfail(cl->peer, "%s", err);
        goto out_c;
    }
    hex_encode(c->peer, 32, keyhex);
    detail = xasprintf("key %.16s from %s%s%s", keyhex, cl->peer,
                       host && strcmp(host, nd->host) ? ", calls itself " : "",
                       host && strcmp(host, nd->host) ? host : "");
    op = op_make("res", 3, name, "enrolled", detail);
    {
        char *author = xasprintf("agent:%s", name);
        if (record(srv, author, "enroll", &op, 1, &err) < 0)
            logmsg(name, "enrolled, but the change log: %s", err);
        free(author);
    }
    op_free(&op);
    tlv_add_str(&t, 1, name);
    tlv_add_str(&t, 2, srv->cluster);
    tlv_add_str(&t, 3, nd->host);
    conn_send(c, MSG_ENROLL, m.stream, t.buf, t.len);
    tlv_free(&t);
    logmsg(cl->peer, "enrolled as %s.%s (%s)", srv->cluster, name, detail);
out_c:
    cluster_free(&cs);
out:
    free(err);
    free(host);
    free(name);
    free(detail);
    msg_free(&m);
}

static threadpool_t *pool;

/* ---- live agent sessions, for requests the command line sends through us ---- */

/* a request to an agent that waits for its answer */
typedef struct pending {
    struct pending *next;
    uint32_t stream;
    task_t *task;
    msg_t reply;
    int failed;
    atomic_int done;
} pending_t;

typedef struct session {
    struct session *next;
    char *group;
    int index;
    conn_t *c;
    task_mutex lock; /* pend, closed */
    pending_t *pend;
    int closed;
    int refs;        /* under reg_lock */
} session_t;

static task_mutex reg_lock = TP_MUTEX_INIT;
static session_t *sessions;
static atomic_uint next_stream;

/* the task may not have suspended itself yet: try until it has. Yield, not
 * spin: with one worker it needs ours to get there. */
static void wake_pending(pending_t *p)
{
    while (task_resume(p->task) != 0)
        task_yield();
}

static session_t *session_get(const char *group, int index)
{
    session_t *s, *found = NULL;
    task_mutex_lock(&reg_lock);
    for (s = sessions; s; s = s->next) /* the newest first: a reconnect wins */
        if (!s->closed && s->index == index && !strcmp(s->group, group)) {
            found = s;
            found->refs++;
            break;
        }
    task_mutex_unlock(&reg_lock);
    return found;
}

static void session_put(session_t *s)
{
    task_mutex_lock(&reg_lock);
    s->refs--;
    task_mutex_unlock(&reg_lock);
}

/* sends a request to the agent and waits for the answer; -1 with *err */
static int session_call(session_t *s, uint8_t type, const uint8_t *body, size_t len, msg_t *reply, char **err)
{
    pending_t p;
    memset(&p, 0, sizeof p);
    p.stream = 0x80000000u | (atomic_fetch_add(&next_stream, 1) & 0x7fffffffu);
    p.task = task_self();
    atomic_init(&p.done, 0);

    task_mutex_lock(&s->lock);
    if (s->closed) {
        task_mutex_unlock(&s->lock);
        *err = xstrdup("the agent disconnected");
        return -1;
    }
    p.next = s->pend;
    s->pend = &p;
    task_mutex_unlock(&s->lock);

    if (conn_send(s->c, type, p.stream, body, len) < 0) {
        if (!atomic_exchange(&p.done, 1))
            p.failed = 1;
        else
            task_suspend(p.task); /* someone claimed it and is resuming us */
    } else {
        task_suspend(p.task); /* the session's reader resumes us */
    }

    task_mutex_lock(&s->lock);
    for (pending_t **pp = &s->pend; *pp; pp = &(*pp)->next)
        if (*pp == &p) {
            *pp = p.next;
            break;
        }
    task_mutex_unlock(&s->lock);
    if (p.failed) {
        *err = xstrdup("the agent disconnected");
        msg_free(&p.reply);
        return -1;
    }
    if (p.reply.type == MSG_ERROR) {
        char *e = tlv_get_str(p.reply.body, p.reply.len, 1, 0);
        *err = xasprintf("agent: %s", e ? e : "error");
        free(e);
        msg_free(&p.reply);
        return -1;
    }
    *reply = p.reply;
    return 0;
}

/* an answer to one of our requests: 1 if it was one */
static int session_deliver(session_t *s, msg_t *m)
{
    pending_t *p;
    if (!(m->stream & 0x80000000u))
        return 0;
    task_mutex_lock(&s->lock);
    for (p = s->pend; p; p = p->next)
        if (p->stream == m->stream && !atomic_exchange(&p->done, 1))
            break;
    if (p) {
        p->reply = *m;
        memset(m, 0, sizeof *m);
    }
    task_mutex_unlock(&s->lock);
    if (p)
        wake_pending(p);
    return 1; /* an answer nobody waits for any more is dropped */
}

static void session_end(session_t *s)
{
    pending_t *wake[64];
    int n;
    task_mutex_lock(&reg_lock);
    for (session_t **pp = &sessions; *pp; pp = &(*pp)->next)
        if (*pp == s) {
            *pp = s->next;
            break;
        }
    task_mutex_unlock(&reg_lock);
    do {
        n = 0;
        task_mutex_lock(&s->lock);
        s->closed = 1;
        for (pending_t *p = s->pend; p && n < 64; p = p->next)
            if (!atomic_exchange(&p->done, 1)) {
                p->failed = 1;
                wake[n++] = p;
            }
        task_mutex_unlock(&s->lock);
        for (int i = 0; i < n; i++)
            wake_pending(wake[i]);
    } while (n == 64);
    /* callers still holding it finish first: they live on our stack */
    for (;;) {
        int refs;
        task_mutex_lock(&reg_lock);
        refs = s->refs;
        task_mutex_unlock(&reg_lock);
        if (!refs)
            break;
        task_sleep_ms(10);
    }
}

/* ---- an enrolled agent ---- */

static void facts(client_t *cl, const char *name, const char *group, int index, msg_t *m, conn_t *c)
{
    server_t *srv = cl->srv;
    strv_t np = {0}, nv = {0}, op_ = {0}, ov = {0};
    char *path = agent_file(srv->store, group, index, "facts"), *text, *err = NULL;
    int first, nops = 0;
    op_t *ops = NULL;

    for (int i = 0;; i++) {
        char *k = tlv_get_str(m->body, m->len, 1, i), *v = tlv_get_str(m->body, m->len, 2, i);
        if (!k || !v) {
            free(k);
            free(v);
            break;
        }
        if (!fact_ok(k, v) || strv_find(&np, k) >= 0) {
            logfail(name, "fact %s dropped (not a plain path and value)", k);
            free(k);
            free(v);
            continue;
        }
        strv_push(&np, k);
        strv_push(&nv, v);
    }
    first = facts_read(path, &op_, &ov) < 0;
    text = facts_format(&np, &nv);
    if (write_file_atomic(path, text, strlen(text), 0644) < 0) {
        send_error(c, m->stream, "controller: cannot write %s: %s", path, strerror(errno));
        goto out;
    }
    /* what changed goes in the change log: a new disk or more memory is a change to the host */
    ops = xcalloc((size_t)(np.n + op_.n + 1), sizeof(op_t));
    if (first) {
        char *d = xasprintf("first report, %d facts", np.n);
        ops[nops++] = op_make("res", 3, name, "facts", d);
        free(d);
    } else {
        for (int i = 0; i < np.n; i++) {
            int o = strv_find(&op_, np.v[i]);
            if (o < 0 || strcmp(ov.v[o], nv.v[i])) {
                char *d = xasprintf("%s: %s -> %s", np.v[i], o < 0 ? "(none)" : ov.v[o], nv.v[i]);
                ops[nops++] = op_make("res", 3, name, "fact", d);
                free(d);
            }
        }
        for (int i = 0; i < op_.n; i++)
            if (strv_find(&np, op_.v[i]) < 0) {
                char *d = xasprintf("%s: %s -> (none)", op_.v[i], ov.v[i]);
                ops[nops++] = op_make("res", 3, name, "fact", d);
                free(d);
            }
    }
    if (nops) {
        char *author = xasprintf("agent:%s", name);
        if (record(srv, author, "facts", ops, nops, &err) < 0)
            logmsg(name, "facts stored, but the change log: %s", err);
        else if (first)
            logmsg(name, "first report, %d facts", np.n);
        else
            logmsg(name, "%d fact%s changed", nops, nops == 1 ? "" : "s");
        free(author);
    }
out:
    for (int i = 0; i < nops; i++)
        op_free(&ops[i]);
    free(ops);
    free(text);
    free(path);
    free(err);
    strv_free(&np);
    strv_free(&nv);
    strv_free(&op_);
    strv_free(&ov);
}

static void child_reply(client_t *cl, conn_t *c, msg_t *m, int is_read)
{
    char *arg = tlv_get_str(m->body, m->len, 1, 0), *out = NULL, *err = NULL;
    const char *args[4] = {is_read ? "get" : "complete", "--", arg ? arg : "", NULL};
    int st = run_self(cl->srv, args, &out, &err);
    tlv_t t = {0};

    if (st != 0) {
        chomp(err);
        /* "cnc: ..." from the child: the agent adds its own name */
        send_error(c, m->stream, "%s", !strncmp(err, "cnc: ", 5) ? err + 5 : err);
    } else if (is_read) {
        chomp(out);
        tlv_add_str(&t, 1, out);
        conn_send(c, MSG_VALUE, m->stream, t.buf, t.len);
    } else {
        char *save = NULL;
        for (char *l = strtok_r(out, "\n", &save); l; l = strtok_r(NULL, "\n", &save))
            tlv_add_str(&t, 1, l);
        conn_send(c, MSG_CANDIDATES, m->stream, t.buf, t.len);
    }
    tlv_free(&t);
    free(arg);
    free(out);
    free(err);
}

static void agent_session(client_t *cl, conn_t *c)
{
    server_t *srv = cl->srv;
    char *group = NULL, *name, *seen, *line;
    int index;
    msg_t m;
    session_t sess;

    if (agent_find(srv->store, c->peer, &group, &index) < 0) {
        char kh[65];
        hex_encode(c->peer, 32, kh);
        send_error(c, 0, "unknown agent key %.16s: enroll this node first (cnc enroll)", kh);
        logfail(cl->peer, "unknown agent key %.16s, closed", kh);
        return;
    }
    name = xasprintf("%s[%d]", group, index);
    seen = agent_file(srv->store, group, index, "seen");
    line = xasprintf("%ld %s\n", (long)time(NULL), cl->peer);
    write_file_atomic(seen, line, strlen(line), 0644);
    free(line);
    logmsg(cl->peer, "%s connected", name);

    memset(&sess, 0, sizeof sess);
    sess.group = group;
    sess.index = index;
    sess.c = c;
    task_mutex_lock(&reg_lock);
    sess.next = sessions;
    sessions = &sess;
    task_mutex_unlock(&reg_lock);

    while (conn_recv(c, &m) == 0) {
        tlv_t t = {0};
        if (session_deliver(&sess, &m)) {
            msg_free(&m);
            continue;
        }
        switch (m.type) {
        case MSG_HELLO:
            tlv_add_str(&t, 1, srv->version);
            tlv_add_str(&t, 2, name);
            tlv_add_str(&t, 3, srv->cluster);
            conn_send(c, MSG_HELLO, m.stream, t.buf, t.len);
            break;
        case MSG_FACTS:
            facts(cl, name, group, index, &m, c);
            break;
        case MSG_PING:
            conn_send(c, MSG_PONG, m.stream, m.body, m.len);
            break;
        case MSG_READ:
            child_reply(cl, c, &m, 1);
            break;
        case MSG_COMPLETE:
            child_reply(cl, c, &m, 0);
            break;
        default:
            send_error(c, m.stream, "message type %d is not something an agent sends", m.type);
        }
        tlv_free(&t);
        msg_free(&m);
    }
    session_end(&sess);
    logmsg(cl->peer, "%s disconnected", name);
    free(seen);
    free(name);
    free(group);
}

static void *client_task(void *arg)
{
    client_t *cl = arg;
    conn_t c;

    if (conn_accept_any(&c, cl->fd, cl->srv->priv, psk_lookup, cl) < 0) {
        logfail(cl->peer, "handshake failed (wrong or expired token, or not a cnc agent)");
        close(cl->fd);
    } else {
        if (c.pattern == NOISE_XXPSK3)
            enroll(cl, &c);
        else
            agent_session(cl, &c);
        conn_close(&c);
    }
    free(cl->tok_group);
    free(cl);
    return NULL;
}

/* ---- the command line's socket ---- */

static void ctl_answer_error(int fd, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void ctl_answer_error(int fd, const char *fmt, ...)
{
    char buf[1024];
    tlv_t t = {0};
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    tlv_add_str(&t, 1, "error");
    tlv_add_str(&t, 3, buf);
    ctl_write(fd, t.buf, t.len);
    tlv_free(&t);
}

static void *ctl_client(void *arg)
{
    int fd = (int)(intptr_t)arg;
    uint8_t *req;
    size_t len;

    while (ctl_read(fd, &req, &len) == 0) {
        char *op = tlv_get_str(req, len, 1, 0);
        tlv_t t = {0};
        if (op && !strcmp(op, "online")) {
            tlv_add_str(&t, 1, "ok");
            task_mutex_lock(&reg_lock);
            for (session_t *s = sessions; s; s = s->next) {
                char *n = xasprintf("%s[%d]", s->group, s->index);
                tlv_add_str(&t, 4, n);
                free(n);
            }
            task_mutex_unlock(&reg_lock);
            ctl_write(fd, t.buf, t.len);
        } else if (op && !strcmp(op, "call")) {
            char *group = tlv_get_str(req, len, 2, 0), *err = NULL;
            int index = (int)tlv_get_u32(req, len, 3, 0);
            uint8_t type = (uint8_t)tlv_get_u32(req, len, 4, 0);
            const uint8_t *body = NULL;
            size_t bl = 0;
            session_t *s = group ? session_get(group, index) : NULL;
            msg_t reply;
            tlv_get(req, len, 5, 0, &body, &bl);
            if (!s) {
                ctl_answer_error(fd, "the agent of %s[%d] is not connected", group ? group : "?", index);
            } else {
                if (session_call(s, type, body, bl, &reply, &err) < 0) {
                    ctl_answer_error(fd, "%s", err);
                } else {
                    tlv_add_str(&t, 1, "ok");
                    tlv_add_u32(&t, 2, reply.type);
                    tlv_add(&t, 3, reply.body, reply.len);
                    ctl_write(fd, t.buf, t.len);
                    msg_free(&reply);
                }
                session_put(s);
            }
            free(err);
            free(group);
        } else {
            ctl_answer_error(fd, "unknown request");
        }
        tlv_free(&t);
        free(op);
        free(req);
    }
    close(fd);
    return NULL;
}

static void *ctl_acceptor(void *arg)
{
    int lfd = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept4(lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        task_t *t;
        if (fd < 0) {
            if (errno == EAGAIN || errno == EINTR || errno == ECONNABORTED)
                io_wait(lfd, POLLIN, -1);
            else
                task_sleep_ms(100);
            continue;
        }
        t = task_run(pool, ctl_client, (void *)(intptr_t)fd, 0);
        if (t)
            task_detach(t);
        else
            close(fd);
    }
    return NULL;
}

/* only the owner of the store may use it: the socket is 0600 */
static int ctl_listen(const char *store, char **err)
{
    struct sockaddr_un a;
    char *p = ctl_path(store);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    mode_t old;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    if (fd < 0 || strlen(p) >= sizeof a.sun_path) {
        *err = xasprintf("%s: cannot make a unix socket there", p);
        goto fail;
    }
    strcpy(a.sun_path, p);
    unlink(p); /* one left by a server that was killed; the store lock is not ours to take */
    old = umask(077);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(fd, 64) < 0) {
        umask(old);
        *err = xasprintf("%s: %s", p, strerror(errno));
        goto fail;
    }
    umask(old);
    free(p);
    return fd;
fail:
    if (fd >= 0)
        close(fd);
    free(p);
    return -1;
}

static void peer_name(const struct sockaddr_storage *ss, char *out, size_t n)
{
    char h[64] = "?";
    int port = 0;
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in *a = (const void *)ss;
        inet_ntop(AF_INET, &a->sin_addr, h, sizeof h);
        port = ntohs(a->sin_port);
        snprintf(out, n, "%s:%d", h, port);
    } else if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *a = (const void *)ss;
        inet_ntop(AF_INET6, &a->sin6_addr, h, sizeof h);
        port = ntohs(a->sin6_port);
        snprintf(out, n, "[%s]:%d", h, port);
    } else {
        snprintf(out, n, "?");
    }
}


static void *acceptor(void *arg)
{
    server_t *srv = arg;
    for (;;) {
        struct sockaddr_storage ss;
        socklen_t sl = sizeof ss;
        int fd = accept4(srv->lfd, (struct sockaddr *)&ss, &sl, SOCK_NONBLOCK | SOCK_CLOEXEC), one = 1;
        client_t *cl;
        task_t *t;
        if (fd < 0) {
            if (errno == EAGAIN || errno == EINTR || errno == ECONNABORTED)
                io_wait(srv->lfd, POLLIN, -1);
            else
                task_sleep_ms(100); /* out of fds: try again soon */
            continue;
        }
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
        {
            int idle = 60, intvl = 10, cnt = 3;
            setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
            setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof intvl);
            setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof cnt);
        }
        cl = xcalloc(1, sizeof *cl);
        cl->srv = srv;
        cl->fd = fd;
        peer_name(&ss, cl->peer, sizeof cl->peer);
        t = task_run(pool, client_task, cl, 0);
        if (t) {
            task_detach(t);
        } else {
            close(fd);
            free(cl);
        }
    }
    return NULL;
}

/* "HOST:PORT", ":PORT", "[V6]:PORT" or "HOST" */
static int listen_on(const char *spec, char **err, char *shown, size_t shown_n)
{
    char *s = xstrdup(spec), *host = s, *port = NULL;
    struct addrinfo hints = {0}, *res = NULL, *ai;
    int fd = -1, one = 1, r;
    char def[16];

    if (s[0] == '[') {
        char *rb = strchr(s, ']');
        host = s + 1;
        if (rb) {
            *rb = 0;
            if (rb[1] == ':')
                port = rb + 2;
        }
    } else {
        char *colon = strrchr(s, ':');
        if (colon) {
            *colon = 0;
            port = colon + 1;
        }
    }
    snprintf(def, sizeof def, "%d", CNC_PORT);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    r = getaddrinfo(*host ? host : NULL, port && *port ? port : def, &hints, &res);
    if (r != 0) {
        *err = xasprintf("cannot listen on %s: %s", spec, gai_strerror(r));
        free(s);
        return -1;
    }
    for (ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0)
            continue;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(fd, ai->ai_addr, ai->ai_addrlen) == 0 && listen(fd, 128) == 0)
            break;
        close(fd);
        fd = -1;
    }
    if (fd < 0) {
        *err = xasprintf("cannot listen on %s: %s", spec, strerror(errno));
    } else {
        struct sockaddr_storage ss;
        socklen_t sl = sizeof ss;
        getsockname(fd, (struct sockaddr *)&ss, &sl);
        peer_name(&ss, shown, shown_n);
    }
    freeaddrinfo(res);
    free(s);
    return fd;
}

int serve_main(const char *store, const char *cluster, const char *listen_spec, const char *version)
{
    server_t srv = {0};
    threadpool_config_t cfg = threadpool_config_default();
    char *err = NULL, shown[96], kh[65];
    task_t *t;

    srv.store = store;
    events_path = xasprintf("%s/events", store);
    srv.cluster = cluster;
    srv.version = version;
    srv.self = realpath("/proc/self/exe", NULL);
    if (!srv.self)
        die("cannot find this executable: %s", strerror(errno));
    if (controller_key(store, srv.priv, srv.pub, 1, &err) < 0)
        die("%s", err);
    srv.lfd = listen_on(listen_spec, &err, shown, sizeof shown);
    if (srv.lfd < 0)
        die("%s", err);
    signal(SIGPIPE, SIG_IGN);
    if (io_reactor_start() < 0)
        die("cannot start: %s", strerror(errno));
    cfg.stack_size = 512 * 1024;
    pool = threadpool_create(&cfg);
    if (!pool)
        die("cannot start the thread pool");
    hex_encode(srv.pub, 32, kh);
    printf("cnc serve: cluster %s on %s, controller key %.16s\n", cluster, shown, kh);
    fflush(stdout);
    {
        int cfd = ctl_listen(store, &err);
        task_t *ct;
        if (cfd < 0)
            die("%s", err);
        ct = task_run(pool, ctl_acceptor, (void *)(intptr_t)cfd, 0);
        if (ct)
            task_detach(ct);
    }
    t = task_run(pool, acceptor, &srv, 0);
    if (!t)
        die("cannot start the thread pool");
    task_join(t); /* runs for as long as the server does */
    return 0;
}
