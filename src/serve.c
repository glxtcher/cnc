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
#include "mon.h"
#include "notify.h"
#include "resolve.h"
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
static int log_levels; /* stderr is a journal stream that reads "<N>" priority prefixes */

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
    fprintf(stderr, "%s[%s] [%s] %s\n", log_levels ? (failed ? "<3>" : "<6>") : "", ts, who, line);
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
    int checks;      /* the agent runs checks */
    uint8_t *sent;   /* the CHECKS it has */
    size_t sent_len;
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

/* ---- monitoring: what each node's checks say, and what only the controller can see ----
 *
 * Agents report their checks (CHECK); the controller adds node-silent and skew,
 * and a warn for a check whose settings are bad. Every change of state goes to
 * the event log. The table is kept in $store/alerts/state, so "cnc mon" reads it
 * and a restarted server keeps each state's since.
 */
typedef struct {
    char *node, *host;
    int enrolled;
    tlv_t checks;     /* the CHECKS body for it */
    strv_t names;     /* its checks' names */
    strv_t bad;       /* "NAME\tWHY" */
    int64_t contact;  /* the last message from its agent, or when we started */
    int online, caps;
    int64_t *fors;    /* per name: how long a state must hold before it alerts */
    int64_t for_default;
    monnotify_t *notifies;
    int nnotifies;
    int maint;        /* cnc.state = maint: no alerts */
} mnode_t;

static task_mutex mon_lock = TP_MUTEX_INIT;
static monstate_t *ments;
static int nments, mon_dirty, mon_changed;
static mnode_t *mnodes;
static int nmnodes, mon_loaded;
static struct stat mon_jst;
static char *mon_path;

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int64_t env_ms(const char *name, int64_t def)
{
    const char *e = getenv(name);
    return e && atoll(e) > 0 ? atoll(e) : def;
}

static mnode_t *mnode_find(const char *name)
{
    for (int i = 0; i < nmnodes; i++)
        if (!strcmp(mnodes[i].node, name))
            return &mnodes[i];
    return NULL;
}

static monstate_t *ment_find(const char *node, const char *check)
{
    for (int i = 0; i < nments; i++)
        if (!strcmp(ments[i].node, node) && !strcmp(ments[i].check, check))
            return &ments[i];
    return NULL;
}

/* under mon_lock */
static void ment_set(const char *node, const char *check, int state, const char *value, int64_t since,
                     int64_t checked, int owner)
{
    monstate_t *e = ment_find(node, check);
    if (!e) {
        ments = xrealloc(ments, sizeof(monstate_t) * (size_t)(nments + 1));
        e = &ments[nments++];
        *e = (monstate_t){xstrdup(node), xstrdup(check), xstrdup(value), state, since, checked, owner, MON_OK, {0}};
        if (state != MON_OK)
            logfail(node, "check %s: %s (%s)", check, mon_state_name(state), value);
        mon_dirty = mon_changed = 1;
        return;
    }
    if (e->state != state) {
        if (state == MON_OK)
            logmsg(node, "check %s: %s -> ok (%s)", check, mon_state_name(e->state), value);
        else
            logfail(node, "check %s: %s -> %s (%s)", check, mon_state_name(e->state), mon_state_name(state), value);
        e->state = state;
        e->since = since;
        mon_changed = 1;
    }
    if (strcmp(e->value, value)) {
        free(e->value);
        e->value = xstrdup(value);
    }
    e->checked = checked;
    e->owner = owner;
    mon_dirty = 1;
}

static void ment_drop(int i)
{
    free(ments[i].node);
    free(ments[i].check);
    free(ments[i].value);
    strv_free(&ments[i].lines);
    ments[i] = ments[--nments];
    mon_dirty = 1;
}

static int ment_cmp(const void *a, const void *b)
{
    const monstate_t *x = a, *y = b;
    int c = strcmp(x->node, y->node);
    return c ? c : strcmp(x->check, y->check);
}

/* writes the table when it changed; under mon_lock */
static void mon_flush(void)
{
    if (!mon_dirty || !mon_path)
        return;
    qsort(ments, (size_t)nments, sizeof(monstate_t), ment_cmp);
    if (mon_state_write(mon_path, ments, nments) < 0)
        logfail("mon", "cannot write %s: %s", mon_path, strerror(errno));
    mon_dirty = mon_changed = 0;
}

static int controller_check(const char *check)
{
    return !strcmp(check, "node-silent") || !strcmp(check, "skew");
}

static void mnodes_free(mnode_t *v, int n)
{
    for (int i = 0; i < n; i++) {
        free(v[i].node);
        free(v[i].host);
        tlv_free(&v[i].checks);
        strv_free(&v[i].names);
        strv_free(&v[i].bad);
        free(v[i].fors);
        mon_notifies_free(v[i].notifies, v[i].nnotifies);
        free(v[i].notifies);
    }
    free(v);
}

/* the nodes and their checks again, when the journal changed */
static void mon_reload(server_t *srv)
{
    char *jp = xasprintf("%s/journal", srv->store), *err = NULL;
    struct stat st;
    cluster_t cs;
    mnode_t *nv;
    int nn, same;
    strv_t logged = {0};

    if (stat(jp, &st) < 0)
        memset(&st, 0, sizeof st);
    free(jp);
    task_mutex_lock(&mon_lock);
    same = mon_loaded && st.st_ino == mon_jst.st_ino && st.st_size == mon_jst.st_size &&
           st.st_mtim.tv_sec == mon_jst.st_mtim.tv_sec && st.st_mtim.tv_nsec == mon_jst.st_mtim.tv_nsec;
    task_mutex_unlock(&mon_lock);
    if (same)
        return;
    if (load_cluster(srv, &cs, &err) < 0) {
        logfail("mon", "cannot load the cluster: %s", err);
        free(err);
        cluster_free(&cs);
        return;
    }
    nn = cs.nnodes;
    nv = xcalloc((size_t)(nn ? nn : 1), sizeof(mnode_t));
    for (int i = 0; i < nn; i++) {
        node_t *nd = &cs.nodes[i];
        uint8_t k[32];
        kvlist_t kv = {0};
        moncheck_t *defs = NULL;
        int nd_ = 0;
        nv[i].node = node_name(nd);
        nv[i].host = xstrdup(nd->host);
        nv[i].enrolled = agent_key(srv->store, nd->group, nd->index, k) == 0;
        nv[i].for_default = MON_FOR_MS;
        nv[i].fors = xcalloc(1, sizeof(int64_t));
        if (node_state(&cs, nd, &kv, &err) < 0) {
            strv_push(&nv[i].bad, xasprintf("settings\t%s", err));
            free(err);
            err = NULL;
        } else {
            strv_t nbad = {0};
            nd_ = mon_checks(&kv, &defs, &nv[i].bad);
            mon_checks_encode(defs, nd_, &nv[i].checks);
            nv[i].for_default = mon_for_default(&kv);
            free(nv[i].fors);
            nv[i].fors = xcalloc((size_t)(nd_ + nv[i].bad.n + 1), sizeof(int64_t));
            for (int j = 0; j < nd_; j++) {
                strv_push(&nv[i].names, xstrdup(defs[j].name));
                nv[i].fors[j] = defs[j].for_ms >= 0 ? defs[j].for_ms : nv[i].for_default;
            }
            mon_checks_free(defs, nd_);
            free(defs);
            nv[i].nnotifies = mon_notifies(&kv, &nv[i].notifies, &nbad);
            for (int j = 0; j < nbad.n; j++)
                if (strv_find(&logged, nbad.v[j]) < 0) {
                    char *tab = strchr(nbad.v[j], '\t');
                    if (tab)
                        logfail("mon", "notifier %.*s: %s", (int)(tab - nbad.v[j]), nbad.v[j], tab + 1);
                    strv_push(&logged, xstrdup(nbad.v[j]));
                }
            strv_free(&nbad);
            for (int j = 0; j < kv.n; j++)
                if (!strcmp(kv.v[j].path, "cnc.state") && kv.v[j].value && !strcmp(kv.v[j].value, "maint"))
                    nv[i].maint = 1;
        }
        for (int j = 0; j < nv[i].bad.n; j++) { /* a bad check is still one of its checks */
            char *tab = strchr(nv[i].bad.v[j], '\t');
            nv[i].fors[nv[i].names.n] = nv[i].for_default;
            strv_push(&nv[i].names, xstrndup(nv[i].bad.v[j], tab ? (size_t)(tab - nv[i].bad.v[j]) : 0));
        }
        kvlist_free(&kv);
    }
    cluster_free(&cs);
    strv_free(&logged);

    task_mutex_lock(&mon_lock);
    {
        int64_t now = now_ms();
        for (int i = 0; i < nn; i++) {
            mnode_t *old = mnode_find(nv[i].node);
            nv[i].contact = old ? old->contact : now;
            nv[i].online = old ? old->online : 0;
            nv[i].caps = old ? old->caps : 0;
        }
        mnodes_free(mnodes, nmnodes);
        mnodes = nv;
        nmnodes = nn;
        mon_jst = st;
        mon_loaded = 1;
        /* gone nodes, revoked agents, removed checks; bad settings again */
        for (int i = 0; i < nments;) {
            mnode_t *m = mnode_find(ments[i].node);
            int keep = m && m->enrolled && (controller_check(ments[i].check) || strv_find(&m->names, ments[i].check) >= 0);
            if (keep && ments[i].owner == MON_SERVE && !controller_check(ments[i].check)) {
                keep = 0;
                for (int j = 0; j < m->bad.n; j++) {
                    size_t l = strlen(ments[i].check);
                    if (!strncmp(m->bad.v[j], ments[i].check, l) && m->bad.v[j][l] == '\t')
                        keep = 1;
                }
            }
            if (keep)
                i++;
            else
                ment_drop(i);
        }
        for (int i = 0; i < nn; i++) {
            if (!nv[i].enrolled)
                continue;
            for (int j = 0; j < nv[i].bad.n; j++) {
                char *name = xstrdup(nv[i].bad.v[j]), *tab = strchr(name, '\t'), *why;
                if (!tab) {
                    free(name);
                    continue;
                }
                *tab = 0;
                why = xasprintf("bad setting: %s", tab + 1);
                {
                    monstate_t *e = ment_find(nv[i].node, name);
                    ment_set(nv[i].node, name, MON_WARN, why, e && e->state == MON_WARN ? e->since : now, now, MON_SERVE);
                }
                free(why);
                free(name);
            }
        }
        mon_flush();
    }
    task_mutex_unlock(&mon_lock);
}

/* sends the node's checks to its agent, when they are not what it has */
static void mon_push(session_t *s)
{
    char *name = xasprintf("%s[%d]", s->group, s->index);
    uint8_t *body = NULL;
    size_t len = 0;
    int send = 0;
    mnode_t *m;

    task_mutex_lock(&mon_lock);
    m = mnode_find(name);
    if (m) {
        len = m->checks.len;
        body = xmalloc(len + 1);
        if (len)
            memcpy(body, m->checks.buf, len);
    }
    task_mutex_unlock(&mon_lock);
    free(name);
    if (!body)
        return;
    task_mutex_lock(&s->lock);
    if (!s->closed && s->checks && (!s->sent || s->sent_len != len || memcmp(s->sent, body, len))) {
        free(s->sent);
        s->sent = xmalloc(len + 1);
        memcpy(s->sent, body, len);
        s->sent_len = len;
        send = 1;
    }
    task_mutex_unlock(&s->lock);
    if (send)
        conn_send(s->c, MSG_CHECKS, 0, body, len);
    free(body);
}

/* a node's clock against ours; under mon_lock */
static void mon_skew(const char *node, int64_t clock)
{
    int64_t now = now_ms(), d = clock - now;
    monstate_t *e = ment_find(node, "skew");
    int st = (d > MON_SKEW_MS || d < -MON_SKEW_MS) ? MON_WARN : MON_OK;
    char v[96];
    if (st == MON_OK)
        snprintf(v, sizeof v, "within %d s of the controller", MON_SKEW_MS / 1000);
    else
        snprintf(v, sizeof v, "%.1f s %s the controller", (double)(d < 0 ? -d : d) / 1000, d < 0 ? "behind" : "ahead of");
    ment_set(node, "skew", st, v, e && e->state == st ? e->since : now, now, MON_SERVE);
}

static void mon_online(const char *node, int delta)
{
    task_mutex_lock(&mon_lock);
    {
        mnode_t *m = mnode_find(node);
        if (m) {
            m->online += delta;
            m->contact = now_ms();
            if (!m->online)
                m->caps = 0;
        }
    }
    task_mutex_unlock(&mon_lock);
}

static void mon_seen(const char *node, int caps)
{
    task_mutex_lock(&mon_lock);
    {
        mnode_t *m = mnode_find(node);
        if (m) {
            m->contact = now_ms();
            if (caps)
                m->caps = 1;
        }
    }
    task_mutex_unlock(&mon_lock);
}

/* an agent's CHECK */
static void mon_check_msg(const char *node, const msg_t *m)
{
    char *kind = tlv_get_str(m->body, m->len, 10, 0), *clock = tlv_get_str(m->body, m->len, 9, 0);
    int summary = kind && !strcmp(kind, "summary");
    const uint8_t *cv;
    size_t cl;
    strv_t seen = {0};
    int64_t now = now_ms();

    task_mutex_lock(&mon_lock);
    if (clock)
        mon_skew(node, strtoll(clock, NULL, 10));
    for (int i = 0; tlv_get(m->body, m->len, 1, i, &cv, &cl) == 0; i++) {
        char *name = tlv_get_str(cv, cl, 1, 0), *value = tlv_get_str(cv, cl, 3, 0);
        char *since = tlv_get_str(cv, cl, 4, 0), *checked = tlv_get_str(cv, cl, 5, 0);
        int st = (int)tlv_get_u32(cv, cl, 2, 0);
        mnode_t *mn = mnode_find(node);
        monstate_t *e;
        if (name && mn && strv_find(&mn->names, name) >= 0 && !controller_check(name) && st >= MON_OK &&
            st <= MON_CRIT && (!(e = ment_find(node, name)) || e->owner == MON_AGENT)) {
            ment_set(node, name, st, value ? value : "", since ? strtoll(since, NULL, 10) : now,
                     checked ? strtoll(checked, NULL, 10) : now, MON_AGENT);
            strv_push(&seen, xstrdup(name));
            if ((e = ment_find(node, name))) {
                strv_free(&e->lines);
                for (int k = 0; k < MON_LOG_LINES; k++) {
                    char *l = tlv_get_str(cv, cl, 6, k);
                    if (!l)
                        break;
                    strv_push(&e->lines, l);
                }
            }
        }
        free(name);
        free(value);
        free(since);
        free(checked);
    }
    if (summary) /* the agent has no others */
        for (int i = 0; i < nments;) {
            if (!strcmp(ments[i].node, node) && ments[i].owner == MON_AGENT && strv_find(&seen, ments[i].check) < 0)
                ment_drop(i);
            else
                i++;
        }
    if (mon_changed) /* a change of state is in "cnc mon" at once; values wait for the next round */
        mon_flush();
    task_mutex_unlock(&mon_lock);
    strv_free(&seen);
    free(kind);
    free(clock);
}

/* node-silent for every enrolled node; under mon_lock */
static void mon_silence(void)
{
    int64_t now = now_ms(), limit = env_ms("CNC_MON_SILENT_MS", 3 * MON_SUMMARY_MS);
    char lim[32];
    if (limit % 60000 == 0)
        snprintf(lim, sizeof lim, "%lldm", (long long)(limit / 60000));
    else if (limit % 1000 == 0)
        snprintf(lim, sizeof lim, "%llds", (long long)(limit / 1000));
    else
        snprintf(lim, sizeof lim, "%lldms", (long long)limit);
    for (int i = 0; i < nmnodes; i++) {
        mnode_t *m = &mnodes[i];
        monstate_t *e;
        int st;
        char v[128];
        if (!m->enrolled)
            continue;
        e = ment_find(m->node, "node-silent");
        if (m->online && (!m->caps || now - m->contact <= limit)) {
            st = MON_OK;
            snprintf(v, sizeof v, m->caps ? "connected" : "connected (an agent without checks)");
        } else if (now - m->contact > limit) {
            st = MON_CRIT;
            snprintf(v, sizeof v, m->online ? "connected, but nothing for more than %s" : "no contact for more than %s", lim);
        } else {
            st = e ? e->state : MON_OK;
            snprintf(v, sizeof v, "disconnected");
        }
        ment_set(m->node, "node-silent", st, v, e && e->state == st ? e->since : now, now, MON_SERVE);
    }
}

/* a node silenced by a rolling apply: $store/alerts/quiet/NODE holds an expiry in ms */
static int quiet(server_t *srv, const char *node, int64_t now)
{
    char *p = xasprintf("%s/alerts/quiet/%s", srv->store, node), *t = read_file(p, NULL);
    int q = t && strtoll(t, NULL, 10) > now;
    free(t);
    free(p);
    return q;
}

static int64_t check_for(const mnode_t *m, const char *check)
{
    int i;
    if (!strcmp(check, "node-silent")) /* it waited 3 summaries already */
        return 0;
    i = strv_find(&m->names, check);
    return i >= 0 ? m->fors[i] : m->for_default;
}

/* a change of state that held for long enough becomes an alert to each notifier that wants it;
 * under mon_lock */
static void mon_alerts(server_t *srv)
{
    int64_t now = now_ms();
    for (int i = 0; i < nments; i++) {
        monstate_t *e = &ments[i];
        mnode_t *m;
        int sent = 0;
        char *line;
        if (e->notified == e->state || !(m = mnode_find(e->node)))
            continue;
        if (m->maint || quiet(srv, e->node, now)) /* it alerts once it is ready, if it still has to */
            continue;
        if (now - e->since < check_for(m, e->check))
            continue;
        line = alert_line(srv->cluster, e->node, m->host, e->check, e->notified, e->state, e->value, &e->lines,
                          e->since, now);
        for (int j = 0; j < m->nnotifies; j++) {
            char *err = NULL;
            if (!mon_notify_wants(&m->notifies[j], e->notified, e->state))
                continue;
            if (alertq_add(srv->store, srv->cluster, &m->notifies[j], line, now, &err) < 0) {
                logfail("mon", "alert to %s: %s", m->notifies[j].name, err);
                free(err);
                continue;
            }
            sent++;
            if (sent == 1)
                logmsg(e->node, "alert: check %s %s -> %s, to %s", e->check, mon_state_name(e->notified),
                       mon_state_name(e->state), m->notifies[j].name);
            else
                logmsg(e->node, "alert: check %s, also to %s", e->check, m->notifies[j].name);
        }
        free(line);
        e->notified = e->state;
        mon_dirty = 1;
    }
}

/* posts what is due from the queue; alerts within the grouping window go out as one post */
static void *notify_task(void *arg)
{
    server_t *srv = arg;
    int64_t group = env_ms("CNC_MON_GROUP_MS", 30000), retry = env_ms("CNC_MON_RETRY_MS", 10000);
    int64_t giveup = env_ms("CNC_MON_GIVEUP_MS", 86400000);
    for (;;) {
        alertq_t *q = NULL;
        int n = 0;
        int64_t now = now_ms();
        alertq_list(srv->store, &q, &n);
        /* merge the fresh ones of a notifier once the oldest has waited out the window */
        for (int i = 0; i < n; i++) {
            if (q[i].attempts || !q[i].file || now - q[i].created < group)
                continue;
            for (int j = i + 1; j < n; j++)
                if (q[j].file && !q[j].attempts && !strcmp(q[j].notify, q[i].notify) && !strcmp(q[j].url, q[i].url) &&
                    !strcmp(q[j].secret, q[i].secret) && q[j].created - q[i].created <= group) {
                    for (int k = 0; k < q[j].alerts.n; k++)
                        strv_push(&q[i].alerts, xstrdup(q[j].alerts.v[k]));
                    if (alertq_save(&q[i]) == 0)
                        unlink(q[j].file);
                    free(q[j].file);
                    q[j].file = NULL;
                }
        }
        for (int i = 0; i < n; i++) {
            char *body, *err = NULL, *site;
            int status;
            if (!q[i].file || (q[i].attempts ? q[i].next > now : now - q[i].created < group))
                continue;
            site = url_site(q[i].url);
            body = notify_body(q[i].cluster, &q[i].alerts, now);
            if (notify_post(srv->store, q[i].url, q[i].secret, body, now, &status, &err) == 0) {
                char *d = xasprintf("%d alert%s to %s (HTTP %d)", q[i].alerts.n, q[i].alerts.n == 1 ? "" : "s", site,
                                    status);
                unlink(q[i].file);
                logmsg(q[i].notify, "posted %s", d);
                alerts_log(srv->store, q[i].notify, "posted", d);
                free(d);
            } else if (now - q[i].created > giveup) {
                char *d = xasprintf("%d alert%s to %s, after %d tries: %s", q[i].alerts.n, q[i].alerts.n == 1 ? "" : "s",
                                    site, q[i].attempts + 1, err);
                unlink(q[i].file);
                logfail(q[i].notify, "gave up %s", d);
                alerts_log(srv->store, q[i].notify, "gave-up", d);
                free(d);
            } else {
                int64_t wait = retry;
                for (int k = 0; k < q[i].attempts && wait < 3600000; k++)
                    wait *= 2;
                if (wait > 3600000)
                    wait = 3600000;
                q[i].attempts++;
                q[i].next = now + wait;
                free(q[i].error);
                q[i].error = xstrdup(err);
                alertq_save(&q[i]);
                logfail(q[i].notify, "post to %s failed (try %d): %s; again in %llds", site, q[i].attempts, err,
                        (long long)(wait / 1000));
                alerts_log(srv->store, q[i].notify, "failed", err);
            }
            free(err);
            free(body);
            free(site);
        }
        alertq_free(q, n);
        free(q);
        task_sleep_ms((int)env_ms("CNC_MON_QUEUE_MS", 1000));
    }
    return NULL;
}

static void *monitor_task(void *arg)
{
    server_t *srv = arg;
    int64_t tick = env_ms("CNC_MON_TICK_MS", 10000);
    for (;;) {
        session_t *live[256];
        int n = 0;
        mon_reload(srv);
        task_mutex_lock(&reg_lock);
        for (session_t *s = sessions; s && n < 256; s = s->next)
            if (!s->closed) {
                s->refs++;
                live[n++] = s;
            }
        task_mutex_unlock(&reg_lock);
        for (int i = 0; i < n; i++) {
            mon_push(live[i]);
            session_put(live[i]);
        }
        task_mutex_lock(&mon_lock);
        mon_silence();
        mon_alerts(srv);
        mon_flush();
        task_mutex_unlock(&mon_lock);
        task_sleep_ms((int)tick);
    }
    return NULL;
}

/* the table as the last server left it: each state keeps its since */
static void mon_start(server_t *srv)
{
    char *dir = xasprintf("%s/alerts", srv->store);
    mkdir(dir, 0750);
    free(dir);
    mon_path = mon_state_path(srv->store);
    if (mon_state_read(mon_path, &ments, &nments) < 0)
        logfail("mon", "cannot read %s: %s", mon_path, strerror(errno));
    for (int i = 0; i < nments; i++)
        ments[i].owner = controller_check(ments[i].check) || !strncmp(ments[i].value, "bad setting: ", 13) ? MON_SERVE
                                                                                                            : MON_AGENT;
    mon_reload(srv);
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
    mon_reload(srv);
    mon_online(name, 1);

    while (conn_recv(c, &m) == 0) {
        tlv_t t = {0};
        mon_seen(name, 0);
        if (session_deliver(&sess, &m)) {
            msg_free(&m);
            continue;
        }
        switch (m.type) {
        case MSG_HELLO: {
            char *clock = tlv_get_str(m.body, m.len, 3, 0);
            for (int i = 0;; i++) {
                char *cap = tlv_get_str(m.body, m.len, 2, i);
                if (!cap)
                    break;
                if (!strcmp(cap, "checks"))
                    sess.checks = 1;
                free(cap);
            }
            tlv_add_str(&t, 1, srv->version);
            tlv_add_str(&t, 2, name);
            tlv_add_str(&t, 3, srv->cluster);
            tlv_add_str(&t, 4, "checks");
            conn_send(c, MSG_HELLO, m.stream, t.buf, t.len);
            if (sess.checks) {
                mon_seen(name, 1);
                if (clock) {
                    task_mutex_lock(&mon_lock);
                    mon_skew(name, strtoll(clock, NULL, 10));
                    task_mutex_unlock(&mon_lock);
                }
                mon_push(&sess);
            }
            free(clock);
            break;
        }
        case MSG_CHECK:
            if (sess.checks)
                mon_check_msg(name, &m);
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
    mon_online(name, -1);
    free(sess.sent);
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

/* ---- running in the background (serve -d) ----
 *
 * The log that goes to stderr in the foreground goes, in the background, to
 * the systemd journal when its stream socket takes a connection, else it is
 * appended to /var/log/cnc.log. Either way the descriptor is put on stdout and
 * stderr, so whatever else the process prints (die() included) lands there
 * too. CNC_JOURNAL_SOCKET and CNC_LOG_FILE change the two paths (tests).
 */
static int journal_stream(const char *ident, char **where)
{
    const char *path = getenv("CNC_JOURNAL_SOCKET");
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    int fd;
    char *hdr;
    if (!path)
        path = "/run/systemd/journal/stdout";
    if (!*path || strlen(path) >= sizeof a.sun_path)
        return -1;
    strcpy(a.sun_path, path);
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        close(fd);
        return -1;
    }
    shutdown(fd, SHUT_RD);
    /* what sd_journal_stream_fd() sends: identifier, unit, priority, level
     * prefixes on, then no forwarding to syslog, kmsg or the console */
    hdr = xasprintf("%s\n\n6\n1\n0\n0\n0\n", ident);
    if (write(fd, hdr, strlen(hdr)) != (ssize_t)strlen(hdr)) {
        free(hdr);
        close(fd);
        return -1;
    }
    free(hdr);
    *where = xstrdup("the systemd journal (journalctl -t cnc)");
    return fd;
}

static void background(void)
{
    const char *file = getenv("CNC_LOG_FILE");
    char *where = NULL;
    int fd = journal_stream("cnc", &where), null, levels = fd >= 0;
    pid_t pid;
    if (fd < 0) {
        if (!file || !*file)
            file = "/var/log/cnc.log";
        fd = open(file, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0640);
        if (fd < 0)
            die("cannot log to %s: %s", file, strerror(errno));
        where = xstrdup(file);
    }
    null = open("/dev/null", O_RDWR);
    if (null < 0)
        die("/dev/null: %s", strerror(errno));
    fflush(stdout);
    fflush(stderr);
    pid = fork();
    if (pid < 0)
        die("cannot fork: %s", strerror(errno));
    if (pid > 0) {
        printf("cnc serve: in the background, pid %ld, logging to %s\n", (long)pid, where);
        fflush(stdout);
        _exit(0);
    }
    setsid();
    umask(022);
    if (chdir("/") < 0) {
        /* the paths in use are absolute; staying put only pins a mount */
    }
    dup2(null, 0);
    dup2(fd, 1);
    dup2(fd, 2);
    if (null > 2)
        close(null);
    if (fd > 2)
        close(fd);
    setvbuf(stdout, NULL, _IOLBF, 0);
    color_init("never"); /* stdout and stderr too */
    log_levels = levels;
    free(where);
}

int serve_main(const char *store, const char *cluster, const char *listen_spec, const char *version, int bg)
{
    server_t srv = {0};
    threadpool_config_t cfg = threadpool_config_default();
    char *err = NULL, shown[96], kh[65];
    task_t *t;

    if (bg) {
        /* chdir("/") in background(): every path from here on is absolute */
        char *abs = realpath(store, NULL);
        if (!abs)
            die("%s: %s", store, strerror(errno));
        store = abs;
    }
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
    hex_encode(srv.pub, 32, kh);
    printf("cnc serve: cluster %s on %s, controller key %.16s\n", cluster, shown, kh);
    fflush(stdout);
    /* forked before any thread starts, and after what can fail at the start
     * (the key, the port) has been reported on the terminal */
    if (bg) {
        background();
        logmsg("serve", "started in the background, cluster %s on %s, controller key %.16s", cluster, shown, kh);
    }
    signal(SIGPIPE, SIG_IGN);
    if (io_reactor_start() < 0)
        die("cannot start: %s", strerror(errno));
    cfg.stack_size = 512 * 1024;
    pool = threadpool_create(&cfg);
    if (!pool)
        die("cannot start the thread pool");
    {
        int cfd = ctl_listen(store, &err);
        task_t *ct;
        if (cfd < 0)
            die("%s", err);
        ct = task_run(pool, ctl_acceptor, (void *)(intptr_t)cfd, 0);
        if (ct)
            task_detach(ct);
    }
    mon_start(&srv);
    {
        task_t *mt = task_run(pool, monitor_task, &srv, 0), *nt = task_run(pool, notify_task, &srv, 0);
        if (mt)
            task_detach(mt);
        if (nt)
            task_detach(nt);
    }
    t = task_run(pool, acceptor, &srv, 0);
    if (!t)
        die("cannot start the thread pool");
    task_join(t); /* runs for as long as the server does */
    return 0;
}
