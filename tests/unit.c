/* unit.c - unit tests for the parts that need no store on disk */
#include "agents.h"
#include "apply.h"
#include "io.h"
#include "journal.h"
#include "resolve.h"
#include "sha256.h"
#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../vendor/libtp/tp.h"

static int fails, runs;

#define CHECK(cond)                                                              \
    do {                                                                         \
        runs++;                                                                  \
        if (!(cond)) {                                                           \
            fails++;                                                             \
            fprintf(stderr, "%s:%d: FAIL: %s\n", __FILE__, __LINE__, #cond);    \
        }                                                                        \
    } while (0)

#define CHECK_STR(got, want)                                                     \
    do {                                                                         \
        const char *g_ = (got), *w_ = (want);                                    \
        runs++;                                                                  \
        if (!g_ || strcmp(g_, w_)) {                                             \
            fails++;                                                             \
            fprintf(stderr, "%s:%d: FAIL: got '%s', want '%s'\n", __FILE__,     \
                    __LINE__, g_ ? g_ : "(null)", w_);                           \
        }                                                                        \
    } while (0)

static void test_sha256(void)
{
    char h[65];
    sha256_hex("", 0, h);
    CHECK_STR(h, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    sha256_hex("abc", 3, h);
    CHECK_STR(h, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    {
        const char *m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        sha256_hex(m, strlen(m), h);
        CHECK_STR(h, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    }
}

static void test_escape(void)
{
    char *e = field_escape("a\tb\nc\\d");
    char *u = field_unescape(e);
    CHECK_STR(e, "a\\tb\\nc\\\\d");
    CHECK_STR(u, "a\tb\nc\\d");
    free(e);
    free(u);
    e = field_escape(NULL);
    CHECK_STR(e, "\\-");
    CHECK(field_unescape(e) == NULL);
    free(e);
}

static void test_quantity(void)
{
    double v;
    CHECK(parse_quantity("64G", &v) && v == 64.0 * 1024 * 1024 * 1024);
    CHECK(parse_quantity("512MiB", &v) && v == 512.0 * 1024 * 1024);
    CHECK(parse_quantity("3", &v) && v == 3);
    CHECK(!parse_quantity("10.0.3.1/16", &v));
    CHECK(!parse_quantity("abc", &v));
}

static void test_split(void)
{
    segs_t s;
    const char *p = "a.b[x.y].c[\"q.]\"].d\\.e";
    CHECK(split_path(p, &s) == 0);
    CHECK(s.n == 4);
    if (s.n == 4) {
        CHECK(s.end[1] - s.start[1] == (int)strlen("b[x.y]"));
        CHECK(!strncmp(p + s.start[3], "d\\.e", 4));
    }
    segs_free(&s);
    CHECK(split_path("a[b", &s) < 0);
    segs_free(&s);
}

static cluster_t demo(void)
{
    cluster_t c;
    strv_t r;
    cluster_init(&c, "prod");
    put_setting(&c, LV_CLUSTER, NULL, NULL, 0, "domain", "cluster-domain.com");
    r = strv_split("master,slave", ',');
    add_group(&c, "app", &r);
    strv_free(&r);
    r = strv_split("active,standby", ',');
    add_group(&c, "lb", &r);
    add_group(&c, "lb.web", &r);
    strv_free(&r);
    r = strv_split("master", ',');
    add_node(&c, "app", 0, "app-1", &r);
    strv_free(&r);
    r = strv_split("slave", ',');
    add_node(&c, "app", 1, "app-2", &r);
    add_node(&c, "app", 2, "app-3", &r);
    strv_free(&r);
    r = strv_split("active", ',');
    add_node(&c, "lb.web", 0, "lb-1", &r);
    strv_free(&r);
    return c;
}

static void test_addr(void)
{
    cluster_t c = demo();
    addr_t a;
    char *err = NULL;

    CHECK(addr_parse(&c, "prod.app[master].net.vpc.ipv4", &a, &err) == 0);
    CHECK(a.lv == LV_GROUP && !strcmp(a.group, "app") && a.sel == SEL_ROLE);
    CHECK_STR(a.word, "master");
    CHECK_STR(a.path, "net.vpc.ipv4");
    addr_free(&a);

    /* without the cluster name (cnc use), with the domain in brackets, and before a colon */
    CHECK(addr_parse(&c, "app[2].hostname", &a, &err) == 0 && a.sel == SEL_INDEX && a.lo == 2);
    addr_free(&a);
    CHECK(addr_parse(&c, "[cluster-domain.com].app[1..2].x", &a, &err) == 0 && a.sel == SEL_RANGE && a.hi == 2);
    addr_free(&a);
    CHECK(addr_parse(&c, "cluster-domain.com:app[app-3].x", &a, &err) == 0 && a.sel == SEL_HOST);
    CHECK_STR(a.word, "app-3");
    addr_free(&a);

    /* the longest group wins; a nested group keeps its selector */
    CHECK(addr_parse(&c, "lb.web[0].haproxy.global.maxconn", &a, &err) == 0);
    CHECK_STR(a.group, "lb.web");
    CHECK_STR(a.path, "haproxy.global.maxconn");
    addr_free(&a);

    /* a quoted word is always a host, even if it reads as a role */
    CHECK(addr_parse(&c, "app[\"master\"].x", &a, &err) == 0 && a.sel == SEL_HOST);
    addr_free(&a);

    /* a group without a selector, the cluster itself, and a condition */
    CHECK(addr_parse(&c, "app.nginx.http.server[example.com].listen", &a, &err) == 0 && a.sel == SEL_NONE);
    CHECK_STR(a.path, "nginx.http.server[example.com].listen");
    addr_free(&a);
    CHECK(addr_parse(&c, "prod.vpc.cidr", &a, &err) == 0 && a.lv == LV_CLUSTER);
    CHECK_STR(a.path, "vpc.cidr");
    addr_free(&a);
    CHECK(addr_parse(&c, "app[?hw.ram >= 32G].x", &a, &err) == 0 && a.sel == SEL_EXPR);
    CHECK_STR(a.word, "hw.ram >= 32G");
    addr_free(&a);

    CHECK(addr_parse(&c, "[other.com].app", &a, &err) < 0);
    free(err);
    err = NULL;
    CHECK(addr_parse(&c, "app[0][1].x", &a, &err) < 0);
    free(err);
    cluster_free(&c);
}

static void test_resolve(void)
{
    cluster_t c = demo();
    char *v = NULL, *o = NULL, *err = NULL;
    node_t *n0 = find_node(&c, "app", 0), *n1 = find_node(&c, "app", 1);
    addr_t a;
    int *idx, k;

    put_setting(&c, LV_CLUSTER, NULL, NULL, 0, "time.zone", "UTC");
    put_setting(&c, LV_GROUP, "app", NULL, 0, "nginx.worker_processes", "4");
    put_setting(&c, LV_ROLE, "app", "master", 0, "nginx.worker_processes", "8");
    put_setting(&c, LV_NODE, "app", NULL, 1, "nginx.worker_processes", "2");
    put_setting(&c, LV_NODE, "app", NULL, 0, "net.vpc.ipv4", "10.0.3.1/16");
    put_setting(&c, LV_NODE, "app", NULL, 1, "net.vpc.ipv4", "10.0.3.2/16");

    /* node beats role beats group beats cluster */
    CHECK(node_value(&c, n0, "nginx.worker_processes", &v, &o, &err) == 0);
    CHECK_STR(v, "8");
    CHECK_STR(o, "role app[master]");
    free(v); free(o);
    CHECK(node_value(&c, n1, "nginx.worker_processes", &v, &o, &err) == 0);
    CHECK_STR(v, "2");
    free(v); free(o);
    CHECK(node_value(&c, n1, "time.zone", &v, &o, &err) == 0);
    CHECK_STR(o, "cluster prod");
    free(v); free(o);

    /* {{ rm }} on a node hides the group value */
    put_setting(&c, LV_NODE, "app", NULL, 2, "nginx.worker_processes", "{{ rm }}");
    CHECK(node_value(&c, find_node(&c, "app", 2), "nginx.worker_processes", &v, &o, &err) == 1);
    free(v); free(o);

    /* references: a list over nodes, one node, and a whole-value reference */
    put_setting(&c, LV_GROUP, "lb.web", NULL, 0, "back", "{{ @app[*].net.vpc.ipv4 }}");
    put_setting(&c, LV_GROUP, "lb", NULL, 0, "master", "@app[master].net.vpc.ipv4");
    put_setting(&c, LV_GROUP, "lb", NULL, 0, "heap", "{{ hw.ram / 2 }}");
    {
        node_t *lb = find_node(&c, "lb.web", 0);
        CHECK(node_value(&c, lb, "back", &v, &o, &err) == 0);
        CHECK_STR(v, "10.0.3.1/16, 10.0.3.2/16");
        free(v); free(o);
        CHECK(node_value(&c, lb, "master", &v, &o, &err) == 0);
        CHECK_STR(v, "10.0.3.1/16");
        CHECK_STR(o, "group lb");
        free(v); free(o);
        CHECK(node_value(&c, lb, "heap", &v, &o, &err) == 0);
        CHECK_STR(v, "{{ hw.ram / 2 }}"); /* worked out on the node */
        free(v); free(o);
    }

    /* net.<purpose>.addr is the ipv4 address without its prefix */
    CHECK(node_value(&c, n0, "net.vpc.addr", &v, &o, &err) == 0);
    CHECK_STR(v, "10.0.3.1");
    free(v); free(o);
    put_setting(&c, LV_GROUP, "lb", NULL, 0, "hosts", "{{ @app[*].net.vpc.addr }}");
    CHECK(node_value(&c, find_node(&c, "lb.web", 0), "hosts", &v, &o, &err) == 0);
    CHECK_STR(v, "10.0.3.1, 10.0.3.2");
    free(v); free(o);

    /* a cycle is an error, not a hang */
    put_setting(&c, LV_NODE, "app", NULL, 0, "a", "@app[1].b");
    put_setting(&c, LV_NODE, "app", NULL, 1, "b", "{{ @app[0].a }}");
    CHECK(node_value(&c, n0, "a", &v, &o, &err) < 0);
    CHECK(err && strstr(err, "cycle"));
    free(err);
    err = NULL;
    free(v); free(o);

    /* a condition picks nodes by their resolved values */
    put_setting(&c, LV_NODE, "app", NULL, 2, "hw.ram", "64G");
    put_setting(&c, LV_NODE, "app", NULL, 0, "hw.ram", "16G");
    CHECK(addr_parse(&c, "app[?hw.ram >= 32G].x", &a, &err) == 0);
    k = addr_nodes(&c, &a, &idx, &err);
    CHECK(k == 1 && c.nodes[idx[0]].index == 2);
    free(idx);
    addr_free(&a);

    cluster_free(&c);
}

static void test_calc(void)
{
    kvlist_t st = {0};
    kv_t kv[2] = {{"hw.ram", "64G", NULL}, {"hw.cpus", "8", NULL}};
    char *out = NULL, *err = NULL;
    st.v = kv;
    st.n = 2;
    CHECK(eval_calc(&st, "hw.ram / 2", &out, &err) == 0);
    CHECK_STR(out, "32G");
    free(out);
    CHECK(eval_calc(&st, "hw.ram / 3", &out, &err) == 0);
    CHECK_STR(out, "21G"); /* decimals cut off, as confctl does */
    free(out);
    CHECK(eval_calc(&st, "1G / 4", &out, &err) == 0);
    CHECK_STR(out, "256M"); /* one unit lower when nothing is left before the point */
    free(out);
    CHECK(eval_calc(&st, "hw.cpus * 1024 + 10", &out, &err) == 0);
    CHECK_STR(out, "8202"); /* * before + */
    free(out);
    CHECK(eval_calc(&st, "hw.disk / 2", &out, &err) < 0);
    CHECK(err && strstr(err, "agent reports it"));
    free(err);
    err = NULL;
    CHECK(eval_calc(&st, "hw.ram /2", &out, &err) < 0);
    free(err);
}

static void test_agents(void)
{
    uint8_t b[4] = {0x00, 0xab, 0x7f, 0xff}, back[4], id[8], psk[32], id2[8], psk2[32];
    char h[9], tok[81];
    cluster_t c;
    node_t *n;
    char *v = NULL, *o = NULL, *err = NULL;
    strv_t r = {0};

    hex_encode(b, 4, h);
    CHECK_STR(h, "00ab7fff");
    CHECK(hex_decode("00AB7fff", back, 4) == 0 && !memcmp(b, back, 4));
    CHECK(hex_decode("00ab7f", back, 4) < 0);
    CHECK(hex_decode("00ab7fffzz", back, 4) < 0);
    CHECK(hex_decode("00ab7fff\n", back, 4) == 0);

    for (int i = 0; i < 8; i++)
        id[i] = (uint8_t)i;
    for (int i = 0; i < 32; i++)
        psk[i] = (uint8_t)(255 - i);
    token_format(id, psk, tok);
    CHECK(strlen(tok) == 80);
    CHECK(token_parse(tok, id2, psk2) == 0 && !memcmp(id, id2, 8) && !memcmp(psk, psk2, 32));
    tok[79] = 0;
    CHECK(token_parse(tok, id2, psk2) < 0);

    CHECK(fact_ok("hw.nic.ens19.mac", "52:54:00:12:34:56"));
    CHECK(!fact_ok("hw.nic[x].mac", "1"));
    CHECK(!fact_ok("Hw.ram", "1"));
    CHECK(!fact_ok("hw..ram", "1"));
    CHECK(!fact_ok("hw.ram", "@app[0].x"));
    CHECK(!fact_ok("hw.ram", "{{ rm }}"));
    CHECK(!fact_ok("hw.ram", "1\n2"));

    /* a reported fact wins over a stored value, and shows where it came from */
    cluster_init(&c, "prod");
    add_group(&c, "app", &r);
    n = add_node(&c, "app", 0, "app-1", &r);
    put_setting(&c, LV_NODE, "app", NULL, 0, "hw.ram", "8G");
    put_setting(&c, LV_GROUP, "app", NULL, 0, "x", "{{ @app[0].hw.ram }}");
    strv_push(&n->fact_paths, xstrdup("hw.ram"));
    strv_push(&n->fact_values, xstrdup("16G"));
    CHECK(node_value(&c, n, "hw.ram", &v, &o, &err) == 0);
    CHECK_STR(v, "16G");
    CHECK_STR(o, "fact app[0]");
    free(v);
    free(o);
    CHECK(node_value(&c, n, "x", &v, &o, &err) == 0);
    CHECK_STR(v, "16G");
    free(v);
    free(o);
    cluster_free(&c);
}

/* tasks wait on sockets without holding their worker */
static int pipes[2];
static void *waits_forever(void *a)
{
    (void)a;
    return (void *)(long)io_wait(pipes[0], POLLIN, -1);
}
static void *times_out(void *a)
{
    int fds[2], r;
    (void)a;
    if (pipe(fds) < 0)
        return (void *)-2L;
    r = io_wait(fds[0], POLLIN, 100);
    r = r < 0 && errno == ETIMEDOUT ? 1 : 0;
    close(fds[0]);
    close(fds[1]);
    return (void *)(long)r;
}
static void *writes(void *a)
{
    (void)a;
    task_sleep_ms(50);
    return (void *)(long)write(pipes[1], "x", 1);
}

static void test_reactor(void)
{
    threadpool_config_t cfg = threadpool_config_default();
    threadpool_t *pool;
    task_t *w[8], *t, *wr;

    cfg.nworkers = 1; /* one worker: a waiting task that held it would block everything */
    CHECK(pipe(pipes) == 0);
    CHECK(io_nonblock(pipes[0]) == 0);
    CHECK(io_reactor_start() == 0);
    pool = threadpool_create(&cfg);
    for (int i = 0; i < 8; i++)
        w[i] = task_run(pool, waits_forever, NULL, 0);
    t = task_run(pool, times_out, NULL, 0);
    CHECK((long)task_join(t) == 1);
    wr = task_run(pool, writes, NULL, 0);
    CHECK((long)task_join(wr) == 1);
    for (int i = 0; i < 8; i++)
        CHECK((long)task_join(w[i]) == 0); /* all eight saw the byte */
    threadpool_destroy(pool);
    close(pipes[0]);
    close(pipes[1]);
}

int main(void)
{
    test_sha256();
    test_escape();
    test_quantity();
    test_split();
    test_addr();
    test_resolve();
    test_calc();
    test_agents();
    test_reactor();
    printf("unit: %d checks, %d failed\n", runs, fails);
    return fails ? 1 : 0;
}
