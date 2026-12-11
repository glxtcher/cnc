/* unit.c - unit tests for the parts that need no store on disk */
#include "agents.h"
#include "apply.h"
#include "io.h"
#include "journal.h"
#include "gz.h"
#include "logparse.h"
#include "logwire.h"
#include "http.h"
#include "mon.h"
#include "notify.h"
#include "session.h"
#include "apply.h"
#include "resolve.h"
#include "sha256.h"
#include "util.h"

#include <errno.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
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


/* one line through a parser: the epoch ms, or 0 for no timestamp */
static int64_t ts_of(const char *format, const char *tz, time_t year_ref, const char *line)
{
    logparser_t p;
    char *err = NULL;
    int64_t ms = 0;
    if (logparser_init(&p, format, tz, &err) < 0) {
        fprintf(stderr, "%s\n", err);
        free(err);
        return -1;
    }
    p.year_ref = year_ref;
    if (!log_time(&p, line, strlen(line), &ms))
        ms = 0;
    logparser_free(&p);
    return ms;
}

static int level_of(const char *format, const char *line)
{
    logparser_t p;
    char *err = NULL;
    int lv;
    logparser_init(&p, format, "UTC", &err);
    lv = log_level(&p, line, strlen(line));
    logparser_free(&p);
    return lv;
}

static void test_logparse(void)
{
    /* real lines from each service, and what they mean in UTC */
    static const struct {
        const char *format, *tz, *line;
        int64_t ms;
    } cases[] = {
        {"auto", "UTC", "2026-12-11T03:20:27.123+01:00 with a zone", 1796955627123LL},
        {"auto", "UTC", "2026-12-11 04:20:27,123 ERROR [main] Something failed", 1796962827123LL},
        {"nginx-error", "UTC", "2026/12/11 04:20:27 [error] 123#123: *1 connect() failed", 1796962827000LL},
        {"opensearch", "UTC", "[2026-12-11T04:20:27,123][WARN ][o.o.c.r.a.DiskThresholdMonitor] high disk", 1796962827123LL},
        {"mysql", "UTC", "2026-12-11T03:20:27.123456Z 0 [ERROR] [MY-010119] [Server] Aborting", 1796959227123LL},
        {"nginx", "UTC", "10.0.4.1 - - [11/Dec/2026:04:20:27 +0100] \"GET / HTTP/1.1\" 502 0 \"-\" \"curl\"", 1796959227000LL},
        {"haproxy", "UTC", "Dec 11 04:20:27 lb-1 haproxy[1]: 10.0.0.1:5555 [11/Dec/2026:04:20:27.123] web web/app-1", 1796962827123LL},
        {"redis", "UTC", "1234:M 11 Dec 2026 04:20:27.123 * Ready to accept connections", 1796962827123LL},
        {"epoch", "UTC", "1796959227.5 seconds with a fraction", 1796959227500LL},
        {"epoch", "UTC", "1796959227123 milliseconds", 1796959227123LL},
        {"auto", "UTC", "    at com.shop.Cart.add(Cart.java:42)", 0},
        {"iso", "UTC", "2026-13-11 04:20:27 no such month", 0},
        {"iso", "+05:30", "2026-12-11 04:20:27 a fixed offset", 1796943027000LL},
        {"iso", "Europe/Berlin", "2026-07-01 12:00:00 summer time", 1782900000000LL},
        {"iso", "Europe/Berlin", "2026-01-01 12:00:00 winter time", 1767265200000LL},
        {"regex:at (.*)$", "UTC", "<<11.12.2026>> started at 2026-12-11 04:20:27.123", 1796962827123LL},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        int64_t got = ts_of(cases[i].format, cases[i].tz, 0, cases[i].line);
        runs++;
        if (got != cases[i].ms) {
            fails++;
            fprintf(stderr, "%s:%d: FAIL: %s: got %lld, want %lld\n", __FILE__, __LINE__, cases[i].line,
                    (long long)got, (long long)cases[i].ms);
        }
    }
    /* syslog has no year: it comes from the file, and a December line read in January is last year's */
    CHECK(ts_of("syslog", "UTC", 1796965200, "Dec 11 04:20:27 host cron[1]: x") == 1796962827000LL);
    CHECK(ts_of("syslog", "UTC", 1798761605, "Dec 31 23:59:59 host cron[1]: x") == 1798761599000LL);
    CHECK(ts_of("syslog", "UTC", 1798761605, "Jan  1 00:00:01 host cron[1]: x") == 1798761601000LL);

    /* format detection from a sample */
    {
        const char *clf[] = {"1.2.3.4 - - [11/Dec/2026:04:20:27 +0100] \"GET / HTTP/1.1\" 200 1",
                             "1.2.3.4 - - [11/Dec/2026:04:20:28 +0100] \"GET / HTTP/1.1\" 200 1"};
        const char *iso[] = {"2026-12-11 04:20:27,123 INFO a", "  continued", "2026-12-11 04:20:28,000 INFO b"};
        const char *sys[] = {"Dec 11 04:20:27 h a: x", "Dec 11 04:20:28 h a: y"};
        const char *dmy[] = {"1:M 11 Dec 2026 04:20:27.123 * a"};
        /* HAProxy through syslog: both match, CLF has the milliseconds */
        const char *hap[] = {"Dec 11 04:20:27 lb haproxy[1]: 1.2.3.4:5 [11/Dec/2026:04:20:27.123] web"};
        CHECK(logfmt_detect(clf, 2) == LF_CLF);
        CHECK(logfmt_detect(iso, 3) == LF_ISO);
        CHECK(logfmt_detect(sys, 2) == LF_SYSLOG);
        CHECK(logfmt_detect(dmy, 1) == LF_DMY);
        CHECK(logfmt_detect(hap, 1) == LF_CLF);
    }

    /* levels */
    CHECK(level_of("auto", "2026-12-11 04:20:27 WARNING: disk almost full") == LL_WARN);
    CHECK(level_of("auto", "2026/12/11 04:20:27 [notice] 1#1: start") == LL_NOTICE);
    CHECK(level_of("auto", "2026-12-11 04:20:27 FATAL out of memory") == LL_CRIT);
    CHECK(level_of("auto", "2026-12-11 04:20:27 Errors and information") == LL_NONE);
    CHECK(level_of("nginx", "1.2.3.4 - - [11/Dec/2026:04:20:27 +0100] \"GET / HTTP/1.1\" 502 0") == LL_ERROR);
    CHECK(level_of("nginx", "1.2.3.4 - - [11/Dec/2026:04:20:27 +0100] \"GET /x HTTP/1.1\" 404 0") == LL_WARN);
    CHECK(level_of("nginx", "1.2.3.4 - - [11/Dec/2026:04:20:27 +0100] \"GET /error HTTP/1.1\" 200 5") == LL_INFO);
    CHECK(log_level_parse("warning") == LL_WARN);
    CHECK(log_level_parse("loud") == -1);

    /* times typed on the command line */
    {
        int64_t ms;
        char *old = getenv("TZ") ? strdup(getenv("TZ")) : NULL;
        setenv("TZ", "UTC", 1);
        tzset();
        CHECK(log_when("2026-12-11 04:20", &ms) == 0 && ms == 1796962800000LL);
        CHECK(log_when("1796959227", &ms) == 0 && ms == 1796959227000LL);
        CHECK(log_when("2h", &ms) == 0 && ms <= (int64_t)time(NULL) * 1000 - 7200000 + 1000);
        CHECK(log_when("soon", &ms) < 0);
        {
            char out[32];
            CHECK_STR(log_fmt_time(1796962827123LL, out), "2026-12-11 04:20:27.123");
        }
        if (old) {
            setenv("TZ", old, 1);
            free(old);
        } else {
            unsetenv("TZ");
        }
        tzset();
    }
    {
        char *err = NULL;
        logparser_t p;
        CHECK(logparser_init(&p, "nonsense", NULL, &err) < 0 && err && strstr(err, "unknown log format"));
        free(err);
        err = NULL;
        CHECK(logparser_init(&p, "regex:no group", NULL, &err) < 0 && err && strstr(err, "group"));
        free(err);
    }
    CHECK(crc32_update(0, "123456789", 9) == 0xCBF43926u);
}

static int collect_rec(void *ctx, const logrec_t *r)
{
    logrec_t *out = ctx;
    int i = 0;
    while (out[i].text)
        i++;
    out[i] = *r;
    out[i].text = xstrndup(r->text, r->len);
    return 0;
}

static void test_logwire(void)
{
    /* deflate and back: empty, one byte, runs, text, noise, a long log */
    sb_t big = {0};
    uint32_t x = 12345;
    char noise[5000];
    for (int i = 0; i < 20000; i++)
        sb_addf(&big, "2026-12-11T04:%02d:%02d.%03dZ INFO GET /item/%d 200 %d\n", i / 60000 % 60, i / 1000 % 60, i % 1000,
                i * 7, i % 13);
    for (size_t i = 0; i < sizeof noise; i++) {
        x = x * 1103515245u + 12345u;
        noise[i] = (char)(x >> 16);
    }
    {
        char run[300];
        const char *in[] = {"", "a", run, "abcabcabcabcabd hello hello hello", noise, big.s};
        size_t len[] = {0, 1, sizeof run, 33, sizeof noise, big.len};
        memset(run, 'a', sizeof run);
        for (int i = 0; i < 6; i++) {
            char *z, *back = NULL, *err = NULL;
            size_t zl, bl = 0;
            deflate_raw(in[i], len[i], &z, &zl);
            CHECK(inflate_raw(z, zl, len[i] + 1, &back, &bl, &err) == 0);
            CHECK(bl == len[i] && (!len[i] || (back && !memcmp(back, in[i], len[i]))));
            if (i == 5)
                CHECK(zl * 4 < len[i]); /* log lines shrink well, even with the fixed codes */
            free(back);
            free(err);
            err = NULL;
            if (len[i] > 10) { /* longer than allowed, and cut short */
                CHECK(inflate_raw(z, zl, len[i] - 1, &back, &bl, &err) < 0);
                free(err);
                err = NULL;
                CHECK(inflate_raw(z, zl / 2, len[i], &back, &bl, &err) < 0);
                free(err);
            }
            free(z);
        }
    }
    sb_free(&big);

    /* a block of records: times going back, the journal, empty text */
    {
        logrec_t in[4] = {
            {.ms = 1796962827123, .level = LL_INFO, .text = "one", .len = 3, .file = 0, .offset = 0, .seq = 0},
            {.ms = 1796962827001, .level = LL_ERROR, .text = "two\n  more", .len = 10, .file = 1, .offset = 99, .seq = 1},
            {.ms = 1796962900000, .level = LL_NONE, .text = "", .len = 0, .file = -1, .offset = 0, .seq = 7},
            {.ms = -5, .level = LL_CRIT, .text = "neg", .len = 3, .file = 2, .offset = 1ull << 40, .seq = 8},
        };
        logrec_t out[5];
        logblock_t b = {0};
        tlv_t t = {0};
        char *err = NULL;
        memset(out, 0, sizeof out);
        for (int i = 0; i < 4; i++)
            logblock_add(&b, &in[i]);
        logblock_take(&b, &t);
        CHECK(b.n == 0 && b.raw.len == 0);
        CHECK(logblock_read(t.buf, t.len, collect_rec, out, &err) == 0);
        for (int i = 0; i < 4; i++) {
            CHECK(out[i].ms == in[i].ms && out[i].level == in[i].level && out[i].len == in[i].len &&
                  out[i].file == in[i].file && out[i].offset == in[i].offset && out[i].seq == in[i].seq);
            CHECK(!memcmp(out[i].text, in[i].text, in[i].len));
            free((char *)out[i].text);
        }
        /* a body that lies about its count */
        {
            tlv_t bad = {0};
            const uint8_t *z;
            size_t zl;
            tlv_get(t.buf, t.len, 1, 0, &z, &zl);
            tlv_add(&bad, 1, z, zl);
            tlv_add_u32(&bad, 2, tlv_get_u32(t.buf, t.len, 2, 0));
            tlv_add_u32(&bad, 3, 5);
            memset(out, 0, sizeof out);
            CHECK(logblock_read(bad.buf, bad.len, collect_rec, out, &err) < 0);
            for (int i = 0; i < 5; i++)
                free((char *)out[i].text);
            free(err);
            tlv_free(&bad);
        }
        tlv_free(&t);
        logblock_free(&b);
    }

    /* the request, there and back */
    {
        logsrc_t src[2] = {{.name = "app", .path = "/var/log/app.log", .redact = "pw=\\S+", .service = "app"},
                           {.name = "ssh", .journal = "ssh.service", .format = "journal"}};
        logq_t q = {.port = 7601, .src = src, .nsrc = 2, .since = 1796955627123, .until = -1, .min_level = LL_WARN,
                    .grep = "GET"},
               r;
        tlv_t t = {0};
        char *err = NULL;
        memset(q.token, 0xab, sizeof q.token);
        logq_encode(&q, &t);
        CHECK(logq_decode(t.buf, t.len, &r, &err) == 0);
        CHECK(r.port == 7601 && r.nsrc == 2 && r.since == 1796955627123 && r.until == -1 && r.min_level == LL_WARN);
        CHECK(!memcmp(r.token, q.token, sizeof q.token));
        CHECK_STR(r.grep, "GET");
        CHECK_STR(r.src[0].path, "/var/log/app.log");
        CHECK_STR(r.src[0].redact, "pw=\\S+");
        CHECK(r.src[0].journal == NULL && r.src[1].path == NULL);
        CHECK_STR(r.src[1].journal, "ssh.service");
        logq_free(&r);
        tlv_free(&t);
        tlv_add_u32(&t, 1, 7601); /* no token */
        CHECK(logq_decode(t.buf, t.len, &r, &err) < 0);
        free(err);
        tlv_free(&t);
    }
}

static void test_session(void)
{
    char tmpl[] = "/tmp/cnc-unit-XXXXXX", *store = mkdtemp(tmpl), *err = NULL;
    asession_t s;
    strv_t files = {0};
    char text[64];
    int64_t base = 1796962827000;
    CHECK(store != NULL);
    if (!store)
        return;
    CHECK(asession_open(store, "../x", 1, &s, &err) < 0);
    free(err);
    err = NULL;
    CHECK(asession_open(store, "t1", 0, &s, &err) < 0); /* not there, not made */
    free(err);
    err = NULL;
    CHECK(asession_open(store, "t1", 1, &s, &err) == 0 && s.nseg == 0);
    asession_close(&s);

    /* two nodes; a's records a little out of order and once far back (a new run) */
    strv_push(&files, xstrdup("/var/log/app.log"));
    for (int node = 0; node < 2; node++) {
        segw_t *w;
        int bad = 0;
        {
            char *dir = xasprintf("%s/analyse/t1", store);
            segmeta_t m = {node ? "farm.b[0]" : "farm.a[0]", node ? "b-1" : "a-1", "app", "app", node ? "b" : "a",
                           "iso", 0, &files, 0, 0};
            w = segw_open(dir, m.node, "app", &err);
            CHECK(w != NULL);
            for (int i = 0; w && i < 20000; i++) {
                logrec_t r = {0};
                int64_t ms = base + i * 10 + node * 5;
                if (!node && i % 7 == 3)
                    ms -= 25; /* written late */
                if (!node && i == 15000)
                    ms = base; /* far back: after two blocks were written */
                snprintf(text, sizeof text, "n%d i%d", node, i);
                r.ms = ms;
                r.level = i % 100 == 0 ? LL_ERROR : LL_INFO;
                r.text = text;
                r.len = strlen(text);
                r.seq = (uint64_t)i;
                r.offset = (uint64_t)i * 40;
                bad |= segw_add(w, &r) != 0;
            }
            CHECK(!bad);
            if (w)
                CHECK(segw_close(w, &m, &err) == 0);
            free(dir);
        }
    }
    CHECK(asession_open(store, "t1", 0, &s, &err) == 0 && s.nseg == 2);
    if (s.nseg == 2) {
        aquery_t q = {0};
        amerge_t *m;
        logrec_t r;
        int seg, n = 0, sorted = 1, errors = 0;
        int64_t prev = 0;
        uint32_t prevseg = 0;
        CHECK(s.seg[0].records == 20000 && !strcmp(s.seg[0].host, "a-1") && s.seg[0].files.n == 1);
        CHECK(s.seg[0].nruns == 2 && s.seg[1].nruns == 1);
        m = amerge_open(&s, &q, &err);
        CHECK(m != NULL);
        while (m && amerge_next(m, &seg, &r, &err) == 1) {
            if (r.ms < prev || (r.ms == prev && (uint32_t)seg < prevseg))
                sorted = 0;
            prev = r.ms;
            prevseg = (uint32_t)seg;
            n++;
        }
        amerge_close(m);
        CHECK(n == 40000 && sorted);

        q.since = base + 1000;
        q.until = base + 1999;
        q.min_level = LL_ERROR;
        m = amerge_open(&s, &q, &err);
        n = 0;
        while (m && amerge_next(m, &seg, &r, &err) == 1) {
            errors += r.level == LL_ERROR && r.ms >= q.since && r.ms <= q.until;
            n++;
        }
        amerge_close(m);
        CHECK(n == 2 && errors == 2); /* i = 100 on each node */
        {
            regex_t re;
            unsigned char pick[2] = {0, 1};
            regcomp(&re, "^n1 i1999[0-9]$", REG_EXTENDED | REG_NOSUB);
            memset(&q, 0, sizeof q);
            q.grep = &re;
            q.pick = pick;
            m = amerge_open(&s, &q, &err);
            n = 0;
            while (m && amerge_next(m, &seg, &r, &err) == 1)
                n += seg == 1;
            amerge_close(m);
            CHECK(n == 10);
            regfree(&re);
        }
        /* trim to about half: the oldest blocks go */
        {
            off_t before = s.seg[0].size + s.seg[1].size;
            long d = asession_trim(&s, (uint64_t)before / 2, &err);
            CHECK(d > 0 && s.nseg >= 1);
            CHECK((uint64_t)(s.seg[0].size + (s.nseg > 1 ? s.seg[1].size : 0)) <= (uint64_t)before / 2);
        }
    }
    asession_close(&s);
    {
        asession_info_t *v;
        int n = asession_list(store, &v);
        CHECK(n == 1 && !strcmp(v[0].name, "t1") && v[0].segments >= 1);
        asession_info_free(v, n);
    }
    CHECK(asession_expire(store, 7) == 0);
    CHECK(asession_drop(store, "t1", &err) == 0);
    CHECK(asession_drop(store, "t1", &err) < 0);
    free(err);
    strv_free(&files);
    rmtree(store);
}

static void kv_add(kvlist_t *l, const char *path, const char *value)
{
    l->v = xrealloc(l->v, sizeof(kv_t) * (size_t)(l->n + 1));
    l->v[l->n].path = xstrdup(path);
    l->v[l->n].value = xstrdup(value);
    l->v[l->n].origin = xstrdup("group web");
    l->n++;
}

static void test_mon(void)
{
    kvlist_t kv = {0};
    strv_t bad = {0};
    moncheck_t *v = NULL, *d = NULL, k = {0};
    tlv_t t = {0};
    double x;
    char *be = NULL;
    int n, at;

    CHECK(mon_dur_ms("30s") == 30000 && mon_dur_ms("2m") == 120000 && mon_dur_ms("500ms") == 500);
    CHECK(mon_dur_ms("5") == 5000 && mon_dur_ms("1h") == 3600000);
    CHECK(mon_dur_ms("") < 0 && mon_dur_ms("x") < 0 && mon_dur_ms("-1s") < 0 && mon_dur_ms("3d") < 0);
    CHECK(mon_threshold("disk", "80%", &x) == 0 && x == 80);
    CHECK(mon_threshold("load", "2.5", &x) == 0 && x == 2.5);
    CHECK(mon_threshold("load", "2%", &x) < 0);
    CHECK(mon_threshold("http", "2s", &x) == 0 && x == 2000);
    CHECK(mon_threshold("http", "250", &x) == 0 && x == 250);
    CHECK(mon_threshold("tcp", "fast", &x) < 0);

    k.kind = "disk";
    k.warn = "80%";
    k.crit = "90%";
    CHECK(mon_grade(&k, 79.9) == MON_OK && mon_grade(&k, 80) == MON_WARN && mon_grade(&k, 95) == MON_CRIT);
    k.warn = "";
    CHECK(mon_grade(&k, 85) == MON_OK);

    CHECK(mon_expect_ok("", 200) && mon_expect_ok("", 302) && !mon_expect_ok("", 404));
    CHECK(mon_expect_ok("200", 200) && !mon_expect_ok("200", 201));
    CHECK(mon_expect_ok("2xx", 204) && !mon_expect_ok("2xx", 301));
    CHECK(mon_expect_ok("200-399", 302) && mon_expect_ok("200, 404", 404) && !mon_expect_ok("200,204", 500));

    CHECK(mon_haproxy_parse("down > 0", &be, &at) == 0 && !be && at == 1);
    CHECK(mon_haproxy_parse("app down >= 2", &be, &at) == 0 && be && !strcmp(be, "app") && at == 2);
    free(be);
    CHECK(mon_haproxy_parse("down", &be, &at) < 0);
    CHECK(mon_haproxy_parse("down < 3", &be, &at) < 0);
    CHECK(mon_haproxy_parse("down > 1 x", &be, &at) < 0);

    CHECK_STR(mon_state_name(MON_WARN), "warn");
    CHECK(mon_state_parse("crit") == MON_CRIT && mon_state_parse("bad") < 0);

    /* settings: sorted by path, as node_state gives them */
    kv_add(&kv, "mon.check[a-ftp].http", "ftp://example.com/");
    kv_add(&kv, "mon.check[health].every", "30s");
    kv_add(&kv, "mon.check[health].expect", "2xx");
    kv_add(&kv, "mon.check[health].http", "http://127.0.0.1/health");
    kv_add(&kv, "mon.check[health].warn", "500ms");
    kv_add(&kv, "mon.check[node-silent].cmd", "true");
    kv_add(&kv, "mon.check[raid].cmd", "/usr/lib/check_raid");
    kv_add(&kv, "mon.check[raid].warn", "1");
    kv_add(&kv, "mon.check[root].disk", "/");
    kv_add(&kv, "mon.check[two].disk", "/");
    kv_add(&kv, "mon.check[two].mem", "yes");
    kv_add(&kv, "mon.check[x].every", "0.1s");
    kv_add(&kv, "mon.check[x].load", "1m");
    kv_add(&kv, "nginx.worker_processes", "4");
    n = mon_checks(&kv, &v, &bad);
    CHECK(n == 2);
    CHECK(n == 2 && !strcmp(v[0].name, "health") && v[0].every_ms == 30000 && v[0].timeout_ms == MON_TIMEOUT_MS &&
          !strcmp(v[0].warn, "500ms") && !strcmp(v[0].crit, "") && !strcmp(v[0].expect, "2xx"));
    CHECK(n == 2 && !strcmp(v[1].name, "root") && !strcmp(v[1].warn, "80%") && !strcmp(v[1].crit, "90%"));
    CHECK(bad.n == 5);
    if (bad.n == 5) {
        CHECK(!strncmp(bad.v[0], "a-ftp\thttp takes a URL", 22));
        CHECK(!strncmp(bad.v[1], "node-silent\t", 12));
        CHECK(!strncmp(bad.v[2], "raid\tcmd takes no warn or crit", 30));
        CHECK(!strncmp(bad.v[3], "two\tboth disk and mem", 21));
        CHECK(!strncmp(bad.v[4], "x\tevery = 0.1s", 14));
    }

    mon_checks_encode(v, n, &t);
    CHECK(mon_checks_decode(t.buf, t.len, &d) == 2);
    CHECK(d && mon_check_eq(&v[0], &d[0]) && mon_check_eq(&v[1], &d[1]) && !mon_check_eq(&v[0], &d[1]));
    mon_checks_free(d, 2);
    free(d);
    mon_checks_free(v, n);
    free(v);
    tlv_free(&t);
    strv_free(&bad);
    kvlist_free(&kv);

    {
        char tmpl[] = "/tmp/cnc-unit-XXXXXX", *dir = mkdtemp(tmpl), *p;
        monstate_t w[2] = {{"web[0]", "root", "91%\tused", MON_CRIT, 1000, 2000, MON_AGENT, MON_WARN, {0}},
                           {"web[1]", "skew", "", MON_OK, 3, 4, MON_SERVE, MON_OK, {0}}}, *r = NULL;
        int nr = -1;
        CHECK(dir != NULL);
        if (!dir)
            return;
        p = xasprintf("%s/state", dir);
        CHECK(mon_state_read(p, &r, &nr) == 0 && nr == 0);
        CHECK(mon_state_write(p, w, 2) == 0);
        CHECK(mon_state_read(p, &r, &nr) == 0 && nr == 2);
        CHECK(nr == 2 && !strcmp(r[0].value, "91% used") && r[0].state == MON_CRIT && r[0].since == 1000 &&
              r[0].checked == 2000 && r[0].notified == MON_WARN && !strcmp(r[1].check, "skew") && !strcmp(r[1].value, ""));
        mon_state_free(r, nr);
        unlink(p);
        rmdir(dir);
        free(p);
    }
}

static int tls;
#define http_parse_url_t(u, h, p, pa, e) http_parse_url(u, &tls, h, p, pa, e)

static void test_http(void)
{
    char *host, *port, *path, *err = NULL;
    http_resp_t r;
    const char *raw;

    CHECK(http_parse_url_t("http://example.com", &host, &port, &path, &err) == 0 && tls == 0);
    CHECK_STR(host, "example.com");
    CHECK_STR(port, "80");
    CHECK_STR(path, "/");
    free(host), free(port), free(path);
    CHECK(http_parse_url_t("http://[::1]:8080/a/b?c=d#frag", &host, &port, &path, &err) == 0);
    CHECK_STR(host, "::1");
    CHECK_STR(port, "8080");
    CHECK_STR(path, "/a/b?c=d");
    free(host), free(port), free(path);
    CHECK(http_parse_url_t("http://h?x=1", &host, &port, &path, &err) == 0);
    CHECK_STR(path, "/?x=1");
    free(host), free(port), free(path);
    CHECK(http_parse_url_t("https://h/", &host, &port, &path, &err) == 0 && tls == 1);
    CHECK_STR(port, "443");
    free(host), free(port), free(path);
    CHECK(http_parse_url_t("ftp://h/", &host, &port, &path, &err) < 0);
    free(err);
    CHECK(http_parse_url_t("http://u:p@h/", &host, &port, &path, &err) < 0);
    free(err);
    CHECK(http_parse_url_t("http://h:99999999/", &host, &port, &path, &err) < 0);
    free(err);
    CHECK(http_parse_url_t("http://h/a b", &host, &port, &path, &err) < 0);
    free(err);
    err = NULL;

    raw = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nX: y\r\n\r\nhello, and more";
    CHECK(http_parse_response(raw, strlen(raw), &r, &err) == 0 && r.status == 200 && r.len == 5 &&
          !strcmp(r.body, "hello"));
    http_resp_free(&r);
    raw = "HTTP/1.1 201 Created\r\ntransfer-encoding: chunked\r\n\r\n4\r\nWiki\r\n5;x=y\r\npedia\r\n0\r\n\r\n";
    CHECK(http_parse_response(raw, strlen(raw), &r, &err) == 0 && r.status == 201 && !strcmp(r.body, "Wikipedia"));
    http_resp_free(&r);
    raw = "HTTP/1.0 503 Service Unavailable\r\n\r\ndown";
    CHECK(http_parse_response(raw, strlen(raw), &r, &err) == 0 && r.status == 503 && !strcmp(r.body, "down"));
    http_resp_free(&r);
    raw = "HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\nshort";
    CHECK(http_parse_response(raw, strlen(raw), &r, &err) < 0);
    free(err);
    raw = "SSH-2.0-OpenSSH\r\n\r\n";
    CHECK(http_parse_response(raw, strlen(raw), &r, &err) < 0);
    free(err);
    err = NULL;
    CHECK(http_request("GET", "http://127.0.0.1:1/", NULL, NULL, 0, 2000, &r, &err) < 0 && err &&
          strstr(err, "cannot connect"));
    free(err);
}

static void test_notify(void)
{
    kvlist_t kv = {0};
    strv_t bad = {0}, lines = {0};
    monnotify_t *nv = NULL;
    unsigned char mac[32];
    char hex[65], *line, *body, *err = NULL, *v = NULL;
    int n;

    hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, mac);
    for (int i = 0; i < 32; i++)
        snprintf(hex + 2 * i, 3, "%02x", mac[i]);
    CHECK_STR(hex, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"); /* RFC 4231, case 2 */
    {
        char key[131];
        memset(key, 0xaa, sizeof key);
        hmac_sha256(key, sizeof key, "Test Using Larger Than Block-Size Key - Hash Key First", 54, mac);
        for (int i = 0; i < 32; i++)
            snprintf(hex + 2 * i, 3, "%02x", mac[i]);
        CHECK_STR(hex, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"); /* case 6 */
    }

    kv_add(&kv, "mon.for", "30s");
    kv_add(&kv, "mon.notify[leak].secret", "hunter2");
    kv_add(&kv, "mon.notify[leak].webhook", "https://h/");
    kv_add(&kv, "mon.notify[ops].on", "crit, recover");
    kv_add(&kv, "mon.notify[ops].secret", "@secret:ops-hook");
    kv_add(&kv, "mon.notify[ops].webhook", "https://hooks.example.com/cnc?token=x");
    kv_add(&kv, "mon.notify[slack].format", "slack");
    kv_add(&kv, "mon.notify[slack].webhook", "https://h/");
    kv_add(&kv, "mon.notify[wide].webhook", "http://10.0.0.1:8080/");
    n = mon_notifies(&kv, &nv, &bad);
    CHECK(n == 2 && bad.n == 2);
    CHECK(n == 2 && !strcmp(nv[0].name, "ops") && !strcmp(nv[0].secret, "ops-hook") &&
          nv[0].on == (MON_ON_CRIT | MON_ON_RECOVER) && !strcmp(nv[1].name, "wide") && !strcmp(nv[1].secret, "") &&
          nv[1].on == (MON_ON_WARN | MON_ON_CRIT | MON_ON_RECOVER));
    CHECK(bad.n == 2 && !strncmp(bad.v[0], "leak\tsecret takes @secret:NAME", 30) && !strncmp(bad.v[1], "slack\tformat", 12));
    CHECK(n == 2 && mon_notify_wants(&nv[0], MON_OK, MON_CRIT) && !mon_notify_wants(&nv[0], MON_OK, MON_WARN) &&
          mon_notify_wants(&nv[0], MON_CRIT, MON_OK) && mon_notify_wants(&nv[0], MON_WARN, MON_CRIT) &&
          !mon_notify_wants(&nv[0], MON_CRIT, MON_WARN) && !mon_notify_wants(&nv[0], MON_OK, MON_OK));
    CHECK(mon_for_default(&kv) == 30000);
    mon_notifies_free(nv, n);
    free(nv);
    strv_free(&bad);
    kvlist_free(&kv);
    CHECK(mon_for_default(&kv) == MON_FOR_MS);

    line = alert_line("prod", "web[0]", "web-1", "root", MON_OK, MON_CRIT, "93%\tused", NULL, 1000, 2000);
    CHECK(!strncmp(line, "web[0] root ok -> crit (93% used)\t{\"node\": \"prod.web[0]\"", 52));
    strv_push(&lines, line);
    strv_push(&lines, alert_line("prod", "db[1]", "db-2", "mysql", MON_CRIT, MON_OK, "active", NULL, 3000, 4000));
    body = notify_body("prod", &lines, 5000);
    {
        const char *want = "{\"cluster\": \"prod\", \"time\": 5000, \"text\": \"prod: web[0] root ok -> crit (93% used); "
                         "db[1] mysql crit -> ok (active)\", \"alerts\": [{\"node\": \"prod.web[0]\", \"host\": \"web-1\", "
                         "\"check\": \"root\", \"from\": \"ok\", \"to\": \"crit\", \"value\": \"93% used\", \"since\": 1000, "
                         "\"time\": 2000}, {";
        CHECK(!strncmp(body, want, strlen(want)));
    }
    free(body);
    {
        char *site = url_site("https://hooks.example.com:8443/T0K3N/x?y");
        CHECK_STR(site, "https://hooks.example.com:8443");
        free(site);
    }

    {
        char tmpl[] = "/tmp/cnc-unit-XXXXXX", *store = mkdtemp(tmpl), *ad;
        monnotify_t one = {"ops", "http://127.0.0.1:1/x", "", "json", MON_ON_CRIT};
        alertq_t *q = NULL;
        int nq = -1;
        struct stat st;
        CHECK(store != NULL);
        if (!store)
            return;
        ad = xasprintf("%s/alerts", store);
        mkdir(ad, 0750);
        CHECK(alertq_list(store, &q, &nq) == 0 && nq == 0);
        CHECK(alertq_add(store, "prod", &one, lines.v[0], 100, &err) == 0);
        CHECK(alertq_add(store, "prod", &one, lines.v[1], 50, &err) == 0);
        CHECK(alertq_list(store, &q, &nq) == 0 && nq == 2);
        CHECK(nq == 2 && q[0].created == 50 && q[1].created == 100 && !strcmp(q[1].alerts.v[0], lines.v[0]) &&
              !strcmp(q[0].notify, "ops") && !strcmp(q[0].url, "http://127.0.0.1:1/x") && q[0].attempts == 0);
        if (nq == 2) {
            q[0].attempts = 3;
            q[0].next = 999;
            free(q[0].error);
            q[0].error = xstrdup("HTTP 500:\nnope");
            CHECK(alertq_save(&q[0]) == 0);
        }
        alertq_free(q, nq);
        free(q);
        CHECK(alertq_list(store, &q, &nq) == 0 && nq == 2 && q[0].attempts == 3 && q[0].next == 999 &&
              !strcmp(q[0].error, "HTTP 500: nope"));
        CHECK(nq == 2 && stat(q[0].file, &st) == 0 && (st.st_mode & 0777) == 0600);
        {
            int status = 0;
            body = notify_body("prod", &lines, 5000);
            CHECK(notify_post(store, "http://127.0.0.1:1/T0K3N", "", body, 5000, &status, &err) < 0 && err &&
                  !strstr(err, "T0K3N"));
            free(err);
            err = NULL;
            CHECK(notify_post(store, "http://127.0.0.1:1/", "nope", body, 5000, &status, &err) < 0 && err &&
                  strstr(err, "cnc secret set nope"));
            free(err);
            err = NULL;
            free(body);
        }
        alertq_free(q, nq);
        free(q);

        CHECK(secret_write(store, "../x", "v", &err) < 0);
        free(err);
        err = NULL;
        CHECK(secret_write(store, "ops", "s3cret", &err) == 0);
        CHECK(secret_read(store, "ops", &v, &err) == 0 && !strcmp(v, "s3cret"));
        free(v);
        {
            char *p = secret_path(store, "ops");
            CHECK(stat(p, &st) == 0 && (st.st_mode & 0777) == 0600);
            free(p);
        }
        free(ad);
        rmtree(store);
    }
    strv_free(&lines);
}

static void test_logcheck(void)
{
    int lv, at;
    char *re;
    int64_t win;
    kvlist_t kv = {0};
    strv_t bad = {0};
    moncheck_t *v = NULL, *d = NULL;
    tlv_t t = {0};
    logq_t q;
    char *err = NULL;
    int n;

    CHECK(mon_log_parse("error > 20 / 5m", &lv, &re, &at, &win) == 0 && lv == LL_ERROR && !re && at == 21 &&
          win == 300000);
    CHECK(mon_log_parse("/timed out|refused/ >= 3 / 1m", &lv, &re, &at, &win) == 0 && lv == 0 && re &&
          !strcmp(re, "timed out|refused") && at == 3 && win == 60000);
    free(re);
    CHECK(mon_log_parse("warn /a/b/ > 0/30s", &lv, &re, &at, &win) == 0 && lv == LL_WARN && re && !strcmp(re, "a/b") &&
          at == 1 && win == 30000);
    free(re);
    CHECK(mon_log_parse("> 5 / 1m", &lv, &re, &at, &win) < 0);         /* nothing to match */
    CHECK(mon_log_parse("loud > 5 / 1m", &lv, &re, &at, &win) < 0);    /* not a level */
    CHECK(mon_log_parse("/(/ > 5 / 1m", &lv, &re, &at, &win) < 0);     /* does not compile */
    CHECK(mon_log_parse("error > 5", &lv, &re, &at, &win) < 0);        /* no window */
    CHECK(mon_log_parse("error > 5 / 0s", &lv, &re, &at, &win) < 0);
    CHECK(mon_log_parse("error < 5 / 1m", &lv, &re, &at, &win) < 0);

    kv_add(&kv, "logs.source[app].path", "/var/log/app.log");
    kv_add(&kv, "logs.source[app].redact", "password=[^ ]*");
    kv_add(&kv, "logs.source[worker].path", "/var/log/worker.log");
    kv_add(&kv, "mon.check[errors].log", "error > 20 / 5m");
    kv_add(&kv, "mon.check[errors].source", "app");
    kv_add(&kv, "mon.check[errors].warn", "5");
    kv_add(&kv, "mon.check[gone].log", "error > 1 / 1m");
    kv_add(&kv, "mon.check[gone].source", "nope");
    kv_add(&kv, "mon.check[hard].crit", "9");
    kv_add(&kv, "mon.check[hard].log", "error > 1 / 1m");
    kv_add(&kv, "mon.check[odd].source", "app");
    kv_add(&kv, "mon.check[odd].tcp", "h:1");
    kv_add(&kv, "mon.check[slow].log", "/timeout/ > 0 / 1m");
    n = mon_checks(&kv, &v, &bad);
    CHECK(n == 2 && bad.n == 3);
    CHECK(n == 2 && !strcmp(v[0].name, "errors") && !strcmp(v[0].crit, "21") && !strcmp(v[0].warn, "5") &&
          v[0].every_ms == MON_LOG_EVERY_MS && v[0].logq);
    CHECK(bad.n == 3 && strstr(bad.v[0], "no log source nope") && strstr(bad.v[1], "crit is in its expression") &&
          strstr(bad.v[2], "source is for log checks"));
    if (n == 2) {
        CHECK(mon_grade(&v[0], 4) == MON_OK && mon_grade(&v[0], 5) == MON_WARN && mon_grade(&v[0], 21) == MON_CRIT);
        CHECK(logq_decode(v[0].logq, v[0].logq_len, &q, &err) == 0);
        CHECK(q.nsrc == 1 && !strcmp(q.src[0].name, "app") && q.src[0].redact && q.min_level == LL_ERROR &&
              q.since == 300000);
        logq_free(&q);
        CHECK(logq_decode(v[1].logq, v[1].logq_len, &q, &err) == 0);
        CHECK(q.nsrc == 2 && q.grep && !strcmp(q.grep, "timeout") && q.min_level == 0);
        logq_free(&q);
        mon_checks_encode(v, n, &t);
        CHECK(mon_checks_decode(t.buf, t.len, &d) == 2);
        CHECK(d && mon_check_eq(&v[0], &d[0]) && mon_check_eq(&v[1], &d[1]) && !mon_check_eq(&v[0], &d[1]));
        mon_checks_free(d, 2);
        free(d);
        tlv_free(&t);
    }
    mon_checks_free(v, n);
    free(v);
    strv_free(&bad);
    kvlist_free(&kv);
    {
        strv_t lines = {0};
        char *line;
        strv_push(&lines, xstrdup("ERROR \"db\" down"));
        line = alert_line("p", "a[0]", "a-1", "errors", MON_OK, MON_CRIT, "21", &lines, 1, 2);
        CHECK(strstr(line, ", \"lines\": [\"ERROR \\\"db\\\" down\"]}") != NULL);
        free(line);
        strv_free(&lines);
    }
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
    test_logparse();
    test_logwire();
    test_session();
    test_mon();
    test_http();
    test_notify();
    test_logcheck();
    printf("unit: %d checks, %d failed\n", runs, fails);
    return fails ? 1 : 0;
}
