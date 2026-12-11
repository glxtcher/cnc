/* logpull.c - pulling logs from nodes: the controller's side of logwire.h
 *
 * Plain threads: one per node to ask it (cnc serve answers once the node has
 * connected back), one to accept, one per accepted connection. io_wait is
 * poll() outside libtp tasks, so the connection code is the same as in serve.
 */
#define _GNU_SOURCE
#include "logpull.h"
#include "agents.h"
#include "conn.h"
#include "ctl.h"
#include "io.h"
#include "logwire.h"
#include "../vendor/monocypher/monocypher.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define CLAIM_MS 30000 /* a node that said yes must have connected by then */

typedef struct pull {
    const char *store;
    pullnode_t *nodes;
    int n;
    const logquery_t *q;
    pull_rec_fn fn;
    pull_beat_fn beat;
    int follow;
    void *ctx;
    uint8_t priv[32];
    uint32_t port;
    int lfd;
    volatile int stop;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    pthread_t *conns;
    int nconns, active;
} pull_t;

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void node_fail(pull_t *p, pullnode_t *nd, char *why) /* takes why; under the lock */
{
    int was = nd->done;
    if (!nd->err && !nd->done)
        nd->err = why;
    else
        free(why);
    nd->done = 1;
    if (!was && p->beat)
        p->beat(p->ctx, nd, -1);
    pthread_cond_broadcast(&p->cond);
}

/* ---- the port ---- */

static int bind_one(uint32_t port, char **err)
{
    int one = 1, zero = 0, fd = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in6 a6 = {0};
    struct sockaddr_in a4 = {0};
    if (fd >= 0) {
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof zero);
        a6.sin6_family = AF_INET6;
        a6.sin6_port = htons((uint16_t)port);
        a6.sin6_addr = in6addr_any;
        if (bind(fd, (struct sockaddr *)&a6, sizeof a6) == 0 && listen(fd, 64) == 0)
            return fd;
        close(fd);
    }
    /* no IPv6 here */
    fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        *err = xasprintf("socket: %s", strerror(errno));
        return -1;
    }
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    a4.sin_family = AF_INET;
    a4.sin_port = htons((uint16_t)port);
    a4.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&a4, sizeof a4) == 0 && listen(fd, 64) == 0)
        return fd;
    *err = xasprintf("port %u: %s", port, strerror(errno));
    close(fd);
    return -1;
}

/* "7600-7699", "7600" or "0"; a random port of the range that is free */
static int bind_range(const char *ports, uint32_t *port, char **err)
{
    unsigned long lo, hi;
    char *end;
    uint32_t r = 0;
    lo = strtoul(ports, &end, 10);
    hi = lo;
    if (*end == '-')
        hi = strtoul(end + 1, &end, 10);
    if (*end || end == ports || hi < lo || hi > 65535 || (lo == 0 && hi != 0)) {
        *err = xasprintf("analyse.ports %s: a port, a range like 7600-7699, or 0 for any", ports);
        return -1;
    }
    if (getrandom(&r, sizeof r, 0) != sizeof r)
        r = (uint32_t)getpid();
    for (unsigned long k = 0; k <= hi - lo; k++) {
        uint32_t pt = (uint32_t)(lo + (r + k) % (hi - lo + 1));
        char *e = NULL;
        int fd = bind_one(pt, &e);
        if (fd >= 0) {
            struct sockaddr_storage ss;
            socklen_t sl = sizeof ss;
            getsockname(fd, (struct sockaddr *)&ss, &sl);
            *port = ntohs(ss.ss_family == AF_INET6 ? ((struct sockaddr_in6 *)&ss)->sin6_port
                                                   : ((struct sockaddr_in *)&ss)->sin_port);
            free(e);
            return fd;
        }
        if (k == hi - lo) {
            *err = lo == hi ? e : xasprintf("no free port in analyse.ports %s (the last: %s)", ports, e);
            if (lo != hi)
                free(e);
            return -1;
        }
        free(e);
    }
    return -1;
}

/* ---- a connection from an agent ---- */

typedef struct {
    pull_t *p;
    pullnode_t *nd;
    int src;
} recctx_t;

static int one_rec(void *ctx, const logrec_t *r)
{
    recctx_t *x = ctx;
    return x->p->fn(x->p->ctx, x->nd, x->src, r);
}

static void *conn_task(void *arg)
{
    pull_t *p = ((void **)arg)[0];
    int fd = (int)(intptr_t)((void **)arg)[1], ends = 0;
    pullnode_t *nd = NULL;
    conn_t c;
    msg_t m;
    const uint8_t *tok;
    size_t tl;
    char *why = NULL;

    free(arg);
    memset(&m, 0, sizeof m);
    if (conn_accept(&c, fd, NOISE_IK, p->priv, NULL) < 0) {
        close(fd);
        goto out;
    }
    pthread_mutex_lock(&p->lock);
    for (int i = 0; i < p->n; i++)
        if (p->nodes[i].asked && !p->nodes[i].claimed && !memcmp(p->nodes[i].pub, c.peer, 32)) {
            nd = &p->nodes[i];
            break;
        }
    pthread_mutex_unlock(&p->lock);
    if (!nd) { /* not a node of this pull, or one that already has its connection */
        conn_close(&c);
        goto out;
    }
    c.timeout_ms = CONN_HANDSHAKE_MS;
    if (conn_recv(&c, &m) < 0 || m.type != MSG_HELLO || tlv_get(m.body, m.len, 1, 0, &tok, &tl) < 0 ||
        tl != LOG_TOKEN || crypto_verify32(tok, nd->token) != 0) {
        msg_free(&m);
        conn_close(&c);
        goto out;
    }
    msg_free(&m);
    pthread_mutex_lock(&p->lock);
    if (nd->claimed) { /* the token works once */
        pthread_mutex_unlock(&p->lock);
        conn_close(&c);
        goto out;
    }
    nd->claimed = 1;
    crypto_wipe(nd->token, sizeof nd->token);
    pthread_mutex_unlock(&p->lock);

    c.timeout_ms = LOGPULL_IDLE_MS; /* a following agent beats every 500 ms */
    while (p->follow || ends < nd->nsrc) {
        int src;
        if (conn_recv(&c, &m) < 0) {
            why = p->follow ? xstrdup("its log stream stopped (the agent stopped, or the connection broke)")
                  : ends    ? xasprintf("the connection broke after %d of %d sources", ends, nd->nsrc)
                            : xstrdup("the connection broke (or sent nothing for 60s)");
            break;
        }
        if (m.type == MSG_PING && p->follow) {
            char *v = tlv_get_str(m.body, m.len, 1, 0);
            if (v) {
                pthread_mutex_lock(&p->lock);
                if (p->beat)
                    p->beat(p->ctx, nd, strtoll(v, NULL, 10));
                pthread_mutex_unlock(&p->lock);
            }
            free(v);
            msg_free(&m);
            continue;
        }
        src = (int)m.stream;
        if (src < 0 || src >= nd->nsrc || (m.type != MSG_LOGBLOCK && m.type != MSG_LOGEND)) {
            why = xasprintf("unexpected message %d on the log connection", m.type);
            msg_free(&m);
            break;
        }
        if (m.type == MSG_LOGBLOCK) {
            recctx_t x = {p, nd, src};
            char *e = NULL;
            int rc;
            pthread_mutex_lock(&p->lock);
            rc = logblock_read(m.body, m.len, one_rec, &x, &e);
            pthread_mutex_unlock(&p->lock);
            if (rc < 0) {
                why = e;
                msg_free(&m);
                break;
            }
        } else {
            char *cnt = tlv_get_str(m.body, m.len, 1, 0), *f;
            pthread_mutex_lock(&p->lock);
            nd->count[src] = cnt ? strtol(cnt, NULL, 10) : 0;
            free(cnt);
            free(nd->fmt[src]);
            nd->fmt[src] = tlv_get_str(m.body, m.len, 2, 0);
            free(nd->serr[src]);
            nd->serr[src] = tlv_get_str(m.body, m.len, 3, 0);
            strv_free(&nd->files[src]);
            for (int k = 0; (f = tlv_get_str(m.body, m.len, 4, k)); k++)
                strv_push(&nd->files[src], f);
            pthread_mutex_unlock(&p->lock);
            ends++;
        }
        msg_free(&m);
    }
    conn_close(&c);
    pthread_mutex_lock(&p->lock);
    if (why)
        node_fail(p, nd, why);
    else if (!nd->done) {
        nd->done = 1;
        if (p->beat)
            p->beat(p->ctx, nd, -1);
    }
    pthread_cond_broadcast(&p->cond);
    pthread_mutex_unlock(&p->lock);
out:
    pthread_mutex_lock(&p->lock);
    p->active--;
    pthread_cond_broadcast(&p->cond);
    pthread_mutex_unlock(&p->lock);
    return NULL;
}

static void *acceptor(void *arg)
{
    pull_t *p = arg;
    while (!p->stop) {
        struct pollfd pfd = {p->lfd, POLLIN, 0};
        int fd;
        void **a;
        if (poll(&pfd, 1, 200) <= 0)
            continue;
        fd = accept4(p->lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0)
            continue;
        a = xmalloc(2 * sizeof *a);
        a[0] = p;
        a[1] = (void *)(intptr_t)fd;
        pthread_mutex_lock(&p->lock);
        p->conns = xrealloc(p->conns, sizeof(pthread_t) * (size_t)(p->nconns + 1));
        if (pthread_create(&p->conns[p->nconns], NULL, conn_task, a) == 0) {
            p->nconns++;
            p->active++;
        } else {
            close(fd);
            free(a);
        }
        pthread_mutex_unlock(&p->lock);
    }
    return NULL;
}

/* ---- asking a node ---- */

typedef struct {
    pull_t *p;
    pullnode_t *nd;
} askctx_t;

static void *ask_task(void *arg)
{
    askctx_t *a = arg;
    pull_t *p = a->p;
    pullnode_t *nd = a->nd;
    logq_t q = {0};
    tlv_t t = {0};
    msg_t reply;
    char *err = NULL;
    int64_t t0, t1;

    q.port = p->port;
    memcpy(q.token, nd->token, LOG_TOKEN);
    q.src = (logsrc_t *)nd->src;
    q.nsrc = nd->nsrc;
    q.since = p->q->since;
    q.until = p->q->until;
    q.min_level = p->q->min_level;
    q.grep = (char *)p->q->grep;
    q.follow = p->follow;
    logq_encode(&q, &t);
    crypto_wipe(q.token, sizeof q.token);

    pthread_mutex_lock(&p->lock);
    nd->asked = 1;
    nd->asked_ms = now_ms();
    pthread_mutex_unlock(&p->lock);
    t0 = now_ms();
    if (ctl_call(p->store, nd->group, nd->index, MSG_LOGQ, &t, &reply, &err) < 0) {
        pthread_mutex_lock(&p->lock);
        node_fail(p, nd, err);
        pthread_mutex_unlock(&p->lock);
    } else {
        char *v = tlv_get_str(reply.body, reply.len, 1, 0);
        t1 = now_ms();
        if (v) {
            /* it read its clock between t0 and t1 of ours */
            int64_t theirs = strtoll(v, NULL, 10), off = theirs - (t0 + t1) / 2, slack = (t1 - t0) / 2 + 1000;
            pthread_mutex_lock(&p->lock);
            nd->skew_ms = off > slack || off < -slack ? off : 0;
            nd->asked_ms = t1; /* it has connected by now: the claim is near */
            pthread_mutex_unlock(&p->lock);
        }
        free(v);
        msg_free(&reply);
    }
    tlv_free(&t);
    return NULL;
}

static int pull_run(const char *store, const char *ports, pullnode_t *nodes, int n, const logquery_t *q,
                    pull_rec_fn fn, pull_beat_fn beat, int follow, void *ctx, char **err)
{
    pull_t p;
    uint8_t pub[32];
    pthread_t acc, *askers = xcalloc((size_t)n + 1, sizeof *askers);
    askctx_t *ac = xcalloc((size_t)n + 1, sizeof *ac);
    int *started = xcalloc((size_t)n + 1, sizeof *started);

    memset(&p, 0, sizeof p);
    p.store = store;
    p.nodes = nodes;
    p.n = n;
    p.q = q;
    p.fn = fn;
    p.beat = beat;
    p.follow = follow;
    p.ctx = ctx;
    pthread_mutex_init(&p.lock, NULL);
    pthread_cond_init(&p.cond, NULL);
    if (controller_key(store, p.priv, pub, 0, err) < 0)
        goto fail;
    p.lfd = bind_range(ports && *ports ? ports : LOGPULL_PORTS, &p.port, err);
    if (p.lfd < 0)
        goto fail;
    if (pthread_create(&acc, NULL, acceptor, &p) != 0) {
        *err = xstrdup("cannot start a thread");
        close(p.lfd);
        goto fail;
    }

    for (int i = 0; i < n; i++) {
        pullnode_t *nd = &nodes[i];
        nd->count = xcalloc((size_t)nd->nsrc + 1, sizeof *nd->count);
        nd->fmt = xcalloc((size_t)nd->nsrc + 1, sizeof *nd->fmt);
        nd->serr = xcalloc((size_t)nd->nsrc + 1, sizeof *nd->serr);
        nd->files = xcalloc((size_t)nd->nsrc + 1, sizeof *nd->files);
        if (!nd->nsrc) {
            nd->done = 1;
            continue;
        }
        if (agent_key(store, nd->group, nd->index, nd->pub) < 0) {
            nd->err = xstrdup("no agent is enrolled for it");
            nd->done = 1;
            continue;
        }
        if (getrandom(nd->token, sizeof nd->token, 0) != sizeof nd->token) {
            nd->err = xstrdup("no random bytes for a token");
            nd->done = 1;
            continue;
        }
        ac[i].p = &p;
        ac[i].nd = nd;
        started[i] = pthread_create(&askers[i], NULL, ask_task, &ac[i]) == 0;
        if (!started[i]) {
            nd->err = xstrdup("cannot start a thread");
            nd->done = 1;
        }
    }
    for (int i = 0; i < n; i++)
        if (started[i])
            pthread_join(askers[i], NULL);

    /* every node done, failed, or past the time it had to connect in */
    pthread_mutex_lock(&p.lock);
    for (;;) {
        int waiting = 0;
        int64_t now = now_ms();
        struct timespec ts;
        for (int i = 0; i < n; i++) {
            pullnode_t *nd = &nodes[i];
            if (nd->done)
                continue;
            if (!nd->claimed && now - nd->asked_ms > CLAIM_MS)
                node_fail(&p, nd, xstrdup("it said yes but did not connect to the log port"));
            else
                waiting++;
        }
        if (!waiting)
            break;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 1;
        pthread_cond_timedwait(&p.cond, &p.lock, &ts);
    }
    pthread_mutex_unlock(&p.lock);

    p.stop = 1;
    pthread_join(acc, NULL);
    close(p.lfd);
    for (int i = 0; i < p.nconns; i++)
        pthread_join(p.conns[i], NULL);
    free(p.conns);
    crypto_wipe(p.priv, sizeof p.priv);
    pthread_mutex_destroy(&p.lock);
    pthread_cond_destroy(&p.cond);
    free(askers);
    free(ac);
    free(started);
    return 0;
fail:
    crypto_wipe(p.priv, sizeof p.priv);
    pthread_mutex_destroy(&p.lock);
    pthread_cond_destroy(&p.cond);
    free(askers);
    free(ac);
    free(started);
    return -1;
}

int logpull(const char *store, const char *ports, pullnode_t *nodes, int n, const logquery_t *q, pull_rec_fn fn,
            void *ctx, char **err)
{
    return pull_run(store, ports, nodes, n, q, fn, NULL, 0, ctx, err);
}

int logpull_follow(const char *store, const char *ports, pullnode_t *nodes, int n, const logquery_t *q,
                   pull_rec_fn fn, pull_beat_fn beat, void *ctx, char **err)
{
    return pull_run(store, ports, nodes, n, q, fn, beat, 1, ctx, err);
}

void pullnode_free(pullnode_t *nd)
{
    for (int i = 0; nd->fmt && i < nd->nsrc; i++) {
        free(nd->fmt[i]);
        free(nd->serr[i]);
        strv_free(&nd->files[i]);
    }
    free(nd->count);
    free(nd->fmt);
    free(nd->serr);
    free(nd->files);
    free(nd->err);
    nd->count = NULL;
    nd->fmt = nd->serr = NULL;
    nd->files = NULL;
    nd->err = NULL;
}
