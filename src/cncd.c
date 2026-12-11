/* cncd.c - the agent on every node
 *
 *   cncd enroll ADDR TOKEN   bind this node to the controller, once, with the token "cnc enroll" printed
 *   cncd run [--once] [-d]   stay connected: report facts, answer the controller; reconnects with backoff
 *   cncd get ADDR            a value, resolved by the controller (any node's)
 *   cncd complete WORD       completion candidates for an address, from the controller
 *   cncd facts               the facts this node reports
 *
 * The controller sends finished files: confctl runs on the controller, so a
 * node needs no python. A file is written only if it is still what the
 * controller read; when a reload fails, the old files go back.
 *
 * Environment: CNCD_ROOT puts the node's /etc under another directory (tests),
 * CNCD_SYSTEMCTL is the systemctl to run (default "systemctl"), CNCD_PKG a package
 * command taking "install NAME [VERSION]" / "remove NAME" (default: apt-get, dnf or
 * apk), CNCD_NFT the nft to run (default "nft"), CNCD_HAPROXY_SOCK
 * is HAProxy's runtime socket for maintenance steps and haproxy checks (default
 * /run/haproxy/admin.sock), CNCD_MON_SUMMARY_MS how often check states are summed up
 * to the controller (default a minute; tests).
 *
 * Files in CNCD_HOME (default /var/lib/cncd):
 *   agent.key     this agent's private key, hex (0600)
 *   controller    where the controller is and its public key, written by enroll
 *   facts         optional "path = value" lines reported as facts, and over measured ones
 */
#define _GNU_SOURCE
#include "agents.h"
#include "conn.h"
#include "daemon.h"
#include "io.h"
#include "gz.h"
#include "logread.h"
#include "logwire.h"
#include "http.h"
#include "mon.h"
#include "sha256.h"
#include "util.h"
#include "../vendor/monocypher/monocypher.h"

#include <dirent.h>
#include <glob.h>
#include <poll.h>
#include <pthread.h>
#include <regex.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#define CNCD_VERSION "0.1.0"
#define CONNECT_MS 10000

static const char *usage_text =
    "usage: cncd COMMAND [ARGS]\n"
    "\n"
    "  enroll ADDR TOKEN    bind this node to the controller with the line 'cnc enroll' printed\n"
    "  run [--once] [-d]    stay connected to the controller (--once: report facts and exit;\n"
    "                       -d: in the background, logging to the systemd journal if there is\n"
    "                       one, else to /var/log/cncd.log)\n"
    "  get ADDR             a value from the controller, like 'cnc get' there\n"
    "  complete WORD        completion candidates for an address\n"
    "  facts                the facts this node reports\n"
    "  logs files SOURCE    a log source's files, oldest first, with each one's first timestamp\n"
    "  logs parse SOURCE [--format F] [--tz TZ] [--since T] [--until T] [--level L] [--grep RE] [-o json]\n"
    "                       the records cncd reads from a source: the time in milliseconds, the level, the text.\n"
    "                       SOURCE is a path (its rotated files come with it), a pattern, or journal:UNIT\n"
    "  --bash-completion    print the bash completion script\n"
    "\n"
    "Environment: CNCD_HOME (default /var/lib/cncd).\n";

static const char *home(void)
{
    const char *h = getenv("CNCD_HOME");
    return h && *h ? h : "/var/lib/cncd";
}

static char *home_file(const char *name)
{
    return xasprintf("%s/%s", home(), name);
}

/* ---- keys and the controller ---- */

static void agent_keypair(uint8_t priv[32], uint8_t pub[32], int create)
{
    char *p = home_file("agent.key"), *s = read_file(p, NULL);
    if (s) {
        if (strlen(s) < 64 || hex_decode(s, priv, 32) < 0)
            die("%s: not a key (64 hex digits)", p);
        crypto_wipe(s, strlen(s));
        free(s);
        noise_pubkey(priv, pub);
    } else if (!create) {
        die("this node is not enrolled (no %s): run 'cncd enroll' with the line 'cnc enroll' printed", p);
    } else {
        char hex[66];
        if (mkdir(home(), 0700) < 0 && errno != EEXIST)
            die("cannot create %s: %s", home(), strerror(errno));
        noise_keypair(priv, pub);
        hex_encode(priv, 32, hex);
        strcat(hex, "\n");
        if (write_file_atomic(p, hex, 65, 0600) < 0)
            die("cannot write %s: %s", p, strerror(errno));
        crypto_wipe(hex, sizeof hex);
    }
    free(p);
}

typedef struct {
    char *addr, *node, *cluster;
    uint8_t key[32];
} controller_t;

static void controller_load(controller_t *c)
{
    char *p = home_file("controller"), *s = read_file(p, NULL), *line, *save = NULL;
    int have_key = 0;
    memset(c, 0, sizeof *c);
    if (!s)
        die("this node is not enrolled (no %s): run 'cncd enroll' with the line 'cnc enroll' printed", p);
    for (line = strtok_r(s, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (!strncmp(line, "addr ", 5))
            c->addr = xstrdup(line + 5);
        else if (!strncmp(line, "key ", 4))
            have_key = hex_decode(line + 4, c->key, 32) == 0;
        else if (!strncmp(line, "node ", 5))
            c->node = xstrdup(line + 5);
        else if (!strncmp(line, "cluster ", 8))
            c->cluster = xstrdup(line + 8);
    }
    if (!c->addr || !have_key)
        die("%s: needs an addr and a key line", p);
    free(s);
    free(p);
}

static void controller_free(controller_t *c)
{
    free(c->addr);
    free(c->node);
    free(c->cluster);
    memset(c, 0, sizeof *c);
}

/* ---- connecting ---- */

static int dial(const char *spec, char **err)
{
    char *s = xstrdup(spec), *host = s, *port = NULL, def[16];
    struct addrinfo hints = {0}, *res = NULL, *ai;
    int fd = -1, r, one = 1;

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
    r = getaddrinfo(host, port && *port ? port : def, &hints, &res);
    if (r != 0) {
        *err = xasprintf("%s: %s", spec, gai_strerror(r));
        free(s);
        return -1;
    }
    *err = NULL;
    for (ai = res; ai; ai = ai->ai_next) {
        int e = 0;
        socklen_t el = sizeof e;
        fd = socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0)
            continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0 ||
            (errno == EINPROGRESS && io_wait(fd, POLLOUT, CONNECT_MS) == 0 &&
             getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) == 0 && e == 0))
            break;
        free(*err);
        *err = xasprintf("cannot connect to %s: %s", spec, strerror(e ? e : errno));
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    free(s);
    if (fd >= 0) {
        int idle = 60, intvl = 10, cnt = 3;
        free(*err);
        *err = NULL;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof intvl);
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof cnt);
    }
    return fd;
}

/* an IK connection to the controller; -1 with *err */
static int connect_controller(conn_t *c, controller_t *ctl, char **err)
{
    uint8_t priv[32], pub[32];
    int fd = dial(ctl->addr, err);
    if (fd < 0)
        return -1;
    agent_keypair(priv, pub, 0);
    if (conn_connect(c, fd, NOISE_IK, priv, ctl->key, NULL, NULL) < 0) {
        crypto_wipe(priv, sizeof priv);
        close(fd);
        *err = xasprintf("handshake with %s failed: not the controller this node enrolled with?", ctl->addr);
        return -1;
    }
    crypto_wipe(priv, sizeof priv);
    return 0;
}

static void mon_set(const msg_t *m);

/* sends a request and waits for its answer; an ERROR answer becomes *err */
static int request(conn_t *c, uint8_t type, const tlv_t *body, uint8_t want, msg_t *reply, char **err)
{
    static uint32_t stream;
    uint32_t id = ++stream;
    if (conn_send(c, type, id, body ? body->buf : NULL, body ? body->len : 0) < 0) {
        *err = xstrdup("connection to the controller lost");
        return -1;
    }
    for (;;) {
        if (conn_recv(c, reply) < 0) {
            *err = xstrdup("connection to the controller lost");
            return -1;
        }
        if (reply->type == MSG_ERROR && (reply->stream == id || reply->stream == 0)) {
            char *e = tlv_get_str(reply->body, reply->len, 1, 0);
            *err = xasprintf("controller: %s", e ? e : "error");
            free(e);
            msg_free(reply);
            return -1;
        }
        if (reply->stream == id && reply->type == want)
            return 0;
        if (reply->type == MSG_PING) /* the controller checks on us meanwhile */
            conn_send(c, MSG_PONG, reply->stream, reply->body, reply->len);
        else if (reply->type == MSG_CHECKS)
            mon_set(reply);
        msg_free(reply);
    }
}

/* ---- facts ---- */

static void fact(strv_t *p, strv_t *v, const char *path, const char *value)
{
    int i = strv_find(p, path);
    if (i >= 0) {
        free(v->v[i]);
        v->v[i] = xstrdup(value);
        return;
    }
    strv_push(p, xstrdup(path));
    strv_push(v, xstrdup(value));
}

static char *first_line(const char *path)
{
    char *s = read_file(path, NULL);
    if (s)
        s[strcspn(s, "\n")] = 0;
    return s;
}

static int have_confctl(void)
{
    const char *e = getenv("CNC_CONFCTL"), *path = getenv("PATH");
    if (e && *e && access(e, X_OK) == 0)
        return 1;
    if (access("/usr/local/lib/cnc/confctl/bin/confctl", X_OK) == 0 ||
        access("/usr/lib/cnc/confctl/bin/confctl", X_OK) == 0)
        return 1;
    if (path) {
        strv_t dirs = strv_split(path, ':');
        int found = 0;
        for (int i = 0; i < dirs.n && !found; i++) {
            char *p = xasprintf("%s/confctl", dirs.v[i]);
            found = access(p, X_OK) == 0;
            free(p);
        }
        strv_free(&dirs);
        return found;
    }
    return 0;
}

static void gather_facts(strv_t *p, strv_t *v)
{
    char buf[256], *s, *line, *save = NULL;
    struct sysinfo si;
    struct utsname u;
    DIR *d;
    sb_t backends = {0};

    if (gethostname(buf, sizeof buf) == 0) {
        buf[sizeof buf - 1] = 0;
        fact(p, v, "host", buf);
    }
    snprintf(buf, sizeof buf, "%ld", sysconf(_SC_NPROCESSORS_ONLN));
    fact(p, v, "hw.cpus", buf);
    if (sysinfo(&si) == 0) {
        unsigned long long b = (unsigned long long)si.totalram * si.mem_unit;
        if (b % (1ULL << 30) == 0)
            snprintf(buf, sizeof buf, "%lluG", b >> 30);
        else
            snprintf(buf, sizeof buf, "%lluM", b >> 20);
        fact(p, v, "hw.ram", buf);
    }
    /* network interfaces by name, with their MAC: what net.<purpose>.mac settings match */
    d = opendir("/sys/class/net");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            char *ap, *mac, *path;
            if (e->d_name[0] == '.' || !strcmp(e->d_name, "lo"))
                continue;
            ap = xasprintf("/sys/class/net/%s/address", e->d_name);
            mac = first_line(ap);
            path = xasprintf("hw.nic.%s.mac", e->d_name);
            if (mac && *mac && strcmp(mac, "00:00:00:00:00:00") && fact_ok(path, mac))
                fact(p, v, path, mac);
            free(path);
            free(mac);
            free(ap);
        }
        closedir(d);
    }
    if (uname(&u) == 0) {
        fact(p, v, "os.kernel", u.release);
        fact(p, v, "os.arch", u.machine);
    }
    s = read_file("/etc/os-release", NULL);
    for (line = s ? strtok_r(s, "\n", &save) : NULL; line; line = strtok_r(NULL, "\n", &save)) {
        const char *key = !strncmp(line, "ID=", 3) ? "os.id" : !strncmp(line, "VERSION_ID=", 11) ? "os.version" : NULL;
        char *val;
        size_t l;
        if (!key)
            continue;
        val = strchr(line, '=') + 1;
        l = strlen(val);
        if (l >= 2 && (val[0] == '"' || val[0] == '\'') && val[l - 1] == val[0]) {
            val[l - 1] = 0;
            val++;
        }
        fact(p, v, key, val);
    }
    free(s);
    fact(p, v, "agent.version", CNCD_VERSION);
    /* the backends this agent can drive: one interface over several subsystems */
    if (have_confctl())
        sb_add(&backends, "confctl");
    if (access("/run/systemd/system", F_OK) == 0)
        sb_addf(&backends, "%ssystemd", backends.len ? "," : "");
    sb_add(&backends, "");
    fact(p, v, "agent.backends", backends.len ? backends.s : "none");
    sb_free(&backends);
    /* facts the admin wrote down: the rack, a disk the kernel cannot name, or a fixed value */
    {
        char *fp = home_file("facts");
        strv_t sp = {0}, sv = {0};
        if (facts_read(fp, &sp, &sv) == 0)
            for (int i = 0; i < sp.n; i++)
                fact(p, v, sp.v[i], sv.v[i]);
        strv_free(&sp);
        strv_free(&sv);
        free(fp);
    }
}

/* ---- files and actions the controller sends ---- */

#define FETCH_MAX_FILE (4u << 20)
#define FETCH_MAX_ALL (32u << 20)

static const char *node_root(void)
{
    const char *r = getenv("CNCD_ROOT");
    return r ? r : "";
}

/* the agent touches files under /etc only, by plain absolute paths */
static int path_ok(const char *p, int glob_ok)
{
    if (strncmp(p, "/etc/", 5) || strstr(p, "/../") || strstr(p, "/./") || strstr(p, "//") ||
        p[strlen(p) - 1] == '/' || strlen(p) > 1024)
        return 0;
    if (!glob_ok && strpbrk(p, "*?["))
        return 0;
    return 1;
}

static void handle_fetch(conn_t *c, msg_t *m)
{
    tlv_t t = {0};
    size_t total = 0, rl = strlen(node_root());
    for (int i = 0;; i++) {
        char *pat = tlv_get_str(m->body, m->len, 1, i), *full;
        glob_t g;
        if (!pat)
            break;
        if (!path_ok(pat, 1)) {
            free(pat);
            continue;
        }
        full = xasprintf("%s%s", node_root(), pat);
        if (glob(full, 0, NULL, &g) == 0) {
            for (size_t k = 0; k < g.gl_pathc; k++) {
                struct stat st;
                char *data;
                size_t len;
                if (stat(g.gl_pathv[k], &st) < 0 || !S_ISREG(st.st_mode) || (size_t)st.st_size > FETCH_MAX_FILE ||
                    total + (size_t)st.st_size > FETCH_MAX_ALL)
                    continue;
                data = read_file(g.gl_pathv[k], &len);
                if (!data)
                    continue;
                tlv_add_str(&t, 1, g.gl_pathv[k] + rl);
                tlv_add(&t, 2, (const uint8_t *)data, len);
                tlv_add_u32(&t, 3, (uint32_t)(st.st_mode & 07777));
                total += len;
                free(data);
            }
            globfree(&g);
        }
        free(full);
        free(pat);
    }
    conn_send(c, MSG_FILE, m->stream, t.buf, t.len);
    tlv_free(&t);
}

/* runs CNCD_SYSTEMCTL with two arguments; output in *out */
/* runs argv (consumed), output and errors in *out; the exit status, -1 if it did not run */
static int run_argv(strv_t argv, char **out)
{
    int p[2], st = 0;
    pid_t pid;
    sb_t b = {0};
    char buf[1024];
    ssize_t n;

    strv_push(&argv, NULL);
    /* close-on-exec: a check's child started meanwhile must not hold our pipe open */
    if (pipe2(p, O_CLOEXEC) < 0) {
        strv_free(&argv);
        *out = xstrdup(strerror(errno));
        return -1;
    }
    pid = fork();
    if (pid == 0) {
        int nul = open("/dev/null", O_RDONLY);
        dup2(nul, 0);
        dup2(p[1], 1);
        dup2(p[1], 2);
        close(p[0]);
        execvp(argv.v[0], argv.v);
        fprintf(stderr, "cannot run %s: %s\n", argv.v[0], strerror(errno));
        _exit(127);
    }
    close(p[1]);
    while ((n = read(p[0], buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR))
        if (n > 0)
            sb_addn(&b, buf, (size_t)n);
    close(p[0]);
    while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR)
        ;
    argv.n--; /* the NULL */
    strv_free(&argv);
    *out = sb_take(&b);
    return pid > 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int systemctl(const char *a1, const char *a2, const char *a3, char **out)
{
    const char *e = getenv("CNCD_SYSTEMCTL");
    strv_t argv = strv_split(e && *e ? e : "systemctl", ' ');
    strv_push(&argv, xstrdup(a1));
    strv_push(&argv, xstrdup(a2));
    if (a3)
        strv_push(&argv, xstrdup(a3));
    return run_argv(argv, out);
}

static int exists_in_path(const char *prog)
{
    const char *path = getenv("PATH");
    strv_t dirs = strv_split(path ? path : "/usr/sbin:/usr/bin:/sbin:/bin", ':');
    int found = 0;
    for (int i = 0; i < dirs.n && !found; i++) {
        char *p = xasprintf("%s/%s", dirs.v[i], prog);
        found = access(p, X_OK) == 0;
        free(p);
    }
    strv_free(&dirs);
    return found;
}

/* "pkg install NAME [VERSION]" / "pkg remove NAME": CNCD_PKG gets these words as they are;
 * otherwise apt-get, dnf or apk, whichever the node has */
static int pkg_run(const char *verb, const char *name, const char *version, char **out)
{
    const char *e = getenv("CNCD_PKG");
    strv_t argv = {0};
    int install = !strcmp(verb, "install");
    if (e && *e) {
        argv = strv_split(e, ' ');
        strv_push(&argv, xstrdup(verb));
        strv_push(&argv, xstrdup(name));
        if (version)
            strv_push(&argv, xstrdup(version));
    } else if (exists_in_path("apt-get")) {
        setenv("DEBIAN_FRONTEND", "noninteractive", 1);
        argv = strv_split(install ? "apt-get install -y -o Dpkg::Options::=--force-confold" : "apt-get remove -y", ' ');
        strv_push(&argv, version ? xasprintf("%s=%s", name, version) : xstrdup(name));
    } else if (exists_in_path("dnf")) {
        argv = strv_split(install ? "dnf install -y" : "dnf remove -y", ' ');
        strv_push(&argv, version ? xasprintf("%s-%s", name, version) : xstrdup(name));
    } else if (exists_in_path("apk")) {
        argv = strv_split(install ? "apk add" : "apk del", ' ');
        strv_push(&argv, version && install ? xasprintf("%s=%s", name, version) : xstrdup(name));
    } else {
        *out = xstrdup("no package manager found (apt-get, dnf or apk; or set CNCD_PKG)");
        return -1;
    }
    return run_argv(argv, out);
}

static int action_ok(const char *a)
{
    const char *u;
    if (!strncmp(a, "nft /etc/", 9))
        return path_ok(a + 4, 0);
    if (!strncmp(a, "pkg install ", 12) || !strncmp(a, "pkg remove ", 11)) {
        strv_t w = strv_split(a, ' ');
        int ok = w.n == (strcmp(w.v[1], "install") ? 3 : w.n) && (w.n == 3 || w.n == 4);
        for (int i = 2; ok && i < w.n; i++)
            for (const char *c = w.v[i]; *c; c++)
                if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
                      strchr("@._+:~-", *c)))
                    ok = 0;
        strv_free(&w);
        return ok;
    }
    if (!strncmp(a, "svc enable ", 11) || !strncmp(a, "svc disable ", 12) || !strncmp(a, "svc start ", 10) ||
        !strncmp(a, "svc stop ", 9))
        u = strchr(a + 4, ' ') + 1;
    else if (!strncmp(a, "reload ", 7) || !strncmp(a, "restart ", 8))
        u = strchr(a, ' ') + 1;
    else if (!strncmp(a, "hostname ", 9))
        u = a + 9;
    else
        return 0;
    if (!*u)
        return 0;
    for (; *u; u++)
        if (!((*u >= 'a' && *u <= 'z') || (*u >= 'A' && *u <= 'Z') || (*u >= '0' && *u <= '9') ||
              strchr("@._-", *u)))
            return 0;
    return 1;
}

typedef struct {
    char *path;     /* as the controller names it: /etc/... */
    char *target;   /* where it is written: under CNCD_ROOT, a symlink followed */
    char *old;      /* content before, NULL if there was none */
    size_t old_len;
    struct stat st; /* of the old one */
    int written;
} change_t;

static void put_back(change_t *ch, int n)
{
    for (int i = 0; i < n; i++) {
        if (!ch[i].written)
            continue;
        if (ch[i].old) {
            write_file_atomic(ch[i].target, ch[i].old, ch[i].old_len, (int)(ch[i].st.st_mode & 07777));
            if (chown(ch[i].target, ch[i].st.st_uid, ch[i].st.st_gid) < 0) {
                /* not root (tests): the owner stays ours */
            }
        } else {
            unlink(ch[i].target);
        }
    }
}

static void mkparents(const char *path)
{
    char *p = xstrdup(path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(p, 0755);
            *s = '/';
        }
    free(p);
}

static void handle_apply(conn_t *c, msg_t *m)
{
    uint32_t record = tlv_get_u32(m->body, m->len, 1, 0);
    change_t *ch = NULL;
    int n = 0, ok = 1;
    sb_t detail = {0};
    tlv_t t = {0};

    /* every file first: still what the controller read? */
    for (int i = 0; ok; i++) {
        char *path = tlv_get_str(m->body, m->len, 2, i), *want = tlv_get_str(m->body, m->len, 3, i), *full,
             have[65] = "";
        if (!path) {
            free(want);
            break;
        }
        ch = xrealloc(ch, sizeof(change_t) * (size_t)(n + 1));
        memset(&ch[n], 0, sizeof ch[n]);
        ch[n].path = path;
        n++;
        if (!path_ok(path, 0) || !want) {
            sb_addf(&detail, "refused: %s is not a file under /etc", path);
            ok = 0;
        } else {
            full = xasprintf("%s%s", node_root(), path);
            ch[n - 1].target = realpath(full, NULL);
            if (!ch[n - 1].target) {
                ch[n - 1].target = full;
                full = NULL;
            } else if (strncmp(ch[n - 1].target, node_root(), strlen(node_root())) ||
                       !path_ok(ch[n - 1].target + strlen(node_root()), 0)) {
                sb_addf(&detail, "refused: %s leads outside /etc", path);
                ok = 0;
            }
            free(full);
            if (ok && lstat(ch[n - 1].target, &ch[n - 1].st) == 0) {
                ch[n - 1].old = read_file(ch[n - 1].target, &ch[n - 1].old_len);
                if (ch[n - 1].old)
                    sha256_hex(ch[n - 1].old, ch[n - 1].old_len, have);
            }
            if (ok && strcmp(have, want)) {
                sb_addf(&detail, "%s changed on the node since cnc read it; nothing was written (cnc plan "
                                 "shows it again)", path);
                ok = 0;
            }
        }
        free(want);
    }
    for (int j = 0; ok; j++) {
        char *a = tlv_get_str(m->body, m->len, 6, j);
        if (!a)
            break;
        if (!action_ok(a)) {
            sb_addf(&detail, "refused: action '%s'", a);
            ok = 0;
        }
        free(a);
    }

    /* then write them all */
    for (int i = 0; ok && i < n; i++) {
        char *op = tlv_get_str(m->body, m->len, 4, i);
        const uint8_t *data = NULL;
        size_t len = 0;
        tlv_get(m->body, m->len, 5, i, &data, &len);
        if (op && !strcmp(op, "remove")) {
            if (unlink(ch[i].target) < 0 && errno != ENOENT) {
                sb_addf(&detail, "cannot remove %s: %s", ch[i].path, strerror(errno));
                ok = 0;
            } else {
                ch[i].written = 1;
                sb_addf(&detail, "removed %s\n", ch[i].path);
            }
        } else {
            int mode = ch[i].old ? (int)(ch[i].st.st_mode & 07777) : 0644;
            mkparents(ch[i].target);
            if (write_file_atomic(ch[i].target, data ? data : (const uint8_t *)"", len, mode) < 0) {
                sb_addf(&detail, "cannot write %s: %s", ch[i].path, strerror(errno));
                ok = 0;
            } else {
                ch[i].written = 1;
                if (ch[i].old && chown(ch[i].target, ch[i].st.st_uid, ch[i].st.st_gid) < 0) {
                    /* not root (tests): the owner stays ours */
                }
                sb_addf(&detail, "wrote %s\n", ch[i].path);
            }
        }
        free(op);
    }

    /* then reload: a failed reload puts the old files back */
    for (int j = 0; ok; j++) {
        char *a = tlv_get_str(m->body, m->len, 6, j), *out = NULL, *unit;
        if (!a)
            break;
        unit = strchr(a, ' ') + 1;
        if (!strncmp(a, "pkg ", 4) || !strncmp(a, "svc ", 4) || !strncmp(a, "nft ", 4)) {
            strv_t w = strv_split(a, ' ');
            int r;
            if (!strcmp(w.v[0], "pkg"))
                r = pkg_run(w.v[1], w.v[2], w.n > 3 ? w.v[3] : NULL, &out);
            else if (!strcmp(w.v[0], "svc"))
                r = systemctl(w.v[1], w.v[2], NULL, &out);
            else {
                const char *e = getenv("CNCD_NFT");
                strv_t argv = strv_split(e && *e ? e : "nft", ' ');
                strv_push(&argv, xstrdup("-f"));
                strv_push(&argv, xasprintf("%s%s", node_root(), w.v[1]));
                r = run_argv(argv, &out);
            }
            if (r != 0) {
                size_t ol = strlen(out);
                while (ol && out[ol - 1] == '\n')
                    out[--ol] = 0;
                for (char *q = out; *q; q++)
                    if (*q == '\n')
                        *q = ' ';
                sb_addf(&detail, "%s failed: %s; the files were put back", a, out);
                ok = 0;
            } else {
                sb_addf(&detail, "%s\n", a);
            }
            strv_free(&w);
        } else if (!strncmp(a, "hostname ", 9)) {
            if (!*node_root() && sethostname(unit, strlen(unit)) < 0)
                sb_addf(&detail, "hostname %s: %s (it applies at the next boot)\n", unit, strerror(errno));
            else
                sb_addf(&detail, "hostname %s\n", unit);
        } else {
            char verb[16];
            snprintf(verb, sizeof verb, "%.*s", (int)(unit - a - 1), a);
            if (systemctl("is-active", "--quiet", unit, &out) != 0) {
                sb_addf(&detail, "%s is not running: not %sed (it reads the change when it starts)\n", unit, verb);
            } else {
                free(out);
                out = NULL;
                if (systemctl(verb, unit, NULL, &out) != 0) {
                    size_t ol = strlen(out);
                    while (ol && out[ol - 1] == '\n')
                        out[--ol] = 0;
                    sb_addf(&detail, "systemctl %s %s failed: %s; the files were put back", verb, unit, out);
                    ok = 0;
                } else {
                    sb_addf(&detail, "%sed %s\n", verb, unit);
                }
            }
        }
        free(out);
        free(a);
    }
    if (!ok)
        put_back(ch, n);
    else if (record) {
        char *p = home_file("applied"), *line = xasprintf("record %u\n", record);
        write_file_atomic(p, line, strlen(line), 0644);
        free(p);
        free(line);
    }
    fprintf(stderr, "cncd: apply #%u: %s\n", record, ok ? "ok" : "failed");

    tlv_add_str(&t, 1, ok ? "ok" : "failed");
    {
        char *d = sb_take(&detail), *save = NULL;
        for (char *l = strtok_r(d, "\n", &save); l; l = strtok_r(NULL, "\n", &save))
            tlv_add_str(&t, 2, l);
        free(d);
    }
    conn_send(c, MSG_RESULT, m->stream, t.buf, t.len);
    tlv_free(&t);
    for (int i = 0; i < n; i++) {
        free(ch[i].path);
        free(ch[i].target);
        free(ch[i].old);
    }
    free(ch);
}

/* ---- maintenance steps: HAProxy's runtime API ----
 *
 * STEP body: 1 action ("drain" or "ready"), 2 backend, 3 server, 4 timeout in seconds.
 *   drain   no new sessions to the server; wait until its sessions are gone
 *           (or the timeout), then maintenance
 *   ready   back in service; wait until its health check says UP
 * The answer is a RESULT like apply's: 1 "ok" or "failed", 2 lines of detail.
 */
static const char *haproxy_sock(void)
{
    const char *s = getenv("CNCD_HAPROXY_SOCK");
    return s && *s ? s : "/run/haproxy/admin.sock";
}

/* one command, one answer: the socket closes after it in non-interactive mode */
static int haproxy_cmd(const char *cmd, char **out, char **err)
{
    struct sockaddr_un sa;
    sb_t b = {0};
    char buf[4096];
    ssize_t r;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct timeval tv = {5, 0};

    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", haproxy_sock());
    if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
        *err = xasprintf("HAProxy's runtime socket %s: %s", haproxy_sock(), strerror(errno));
        if (fd >= 0)
            close(fd);
        return -1;
    }
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (write(fd, cmd, strlen(cmd)) < 0 || write(fd, "\n", 1) < 0) {
        *err = xasprintf("HAProxy's runtime socket: %s", strerror(errno));
        close(fd);
        return -1;
    }
    while ((r = read(fd, buf, sizeof buf)) > 0)
        sb_addn(&b, buf, (size_t)r);
    close(fd);
    *out = sb_take(&b);
    return 0;
}

/* the server's row of "show stat": its current sessions and status */
static int haproxy_server(const char *be, const char *sv, long *scur, char *status, size_t sl, char **err)
{
    char *out = NULL, *save = NULL;
    int c_scur = -1, c_status = -1, found = 0;
    if (haproxy_cmd("show stat", &out, err) < 0)
        return -1;
    for (char *l = strtok_r(out, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        char *f[64], *s2 = NULL;
        int n = 0;
        if (l[0] == '#') {
            for (char *t = strtok_r(l + 1, ",", &s2); t && n < 64; t = strtok_r(NULL, ",", &s2), n++) {
                while (*t == ' ')
                    t++;
                if (!strcmp(t, "scur"))
                    c_scur = n;
                else if (!strcmp(t, "status"))
                    c_status = n;
            }
            continue;
        }
        /* fields may be empty: split by hand */
        f[n++] = l;
        for (char *p = l; *p && n < 64; p++)
            if (*p == ',') {
                *p = 0;
                f[n++] = p + 1;
            }
        if (c_scur < 0 || c_status < 0 || n <= c_scur || n <= c_status || n < 2)
            continue;
        if (!strcmp(f[0], be) && !strcmp(f[1], sv)) {
            *scur = atol(f[c_scur]);
            snprintf(status, sl, "%s", f[c_status]);
            found = 1;
            break;
        }
    }
    free(out);
    if (!found) {
        *err = xasprintf("HAProxy has no server %s/%s", be, sv);
        return -1;
    }
    return 0;
}

static int haproxy_state(const char *be, const char *sv, const char *state, char **err)
{
    char *cmd = xasprintf("set server %s/%s state %s", be, sv, state), *out = NULL;
    int rc = haproxy_cmd(cmd, &out, err);
    free(cmd);
    if (rc == 0 && out && *trim(out)) {
        *err = xasprintf("HAProxy: %s", trim(out));
        rc = -1;
    }
    free(out);
    return rc;
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void handle_step(conn_t *c, msg_t *m)
{
    char *act = tlv_get_str(m->body, m->len, 1, 0), *be = tlv_get_str(m->body, m->len, 2, 0),
         *sv = tlv_get_str(m->body, m->len, 3, 0), *err = NULL, status[64] = "";
    uint32_t timeout = tlv_get_u32(m->body, m->len, 4, 0);
    double until = now_s() + timeout;
    long scur = 0;
    int ok = 1;
    sb_t d = {0};
    tlv_t t = {0};

    if (!act || !be || !sv || strpbrk(be, " /\n") || strpbrk(sv, " /\n")) {
        sb_addf(&d, "refused: a step needs an action, a backend and a server");
        ok = 0;
    } else if (!strcmp(act, "drain")) {
        if (haproxy_state(be, sv, "drain", &err) < 0) {
            ok = 0;
        } else {
            for (;;) {
                if (haproxy_server(be, sv, &scur, status, sizeof status, &err) < 0) {
                    ok = 0;
                    break;
                }
                if (scur == 0 || now_s() >= until)
                    break;
                usleep(250 * 1000);
            }
            if (ok && haproxy_state(be, sv, "maint", &err) < 0)
                ok = 0;
            if (ok && scur)
                sb_addf(&d, "in maintenance; %ld session%s still open after %us", scur,
                        scur == 1 ? "" : "s", timeout);
            else if (ok)
                sb_addf(&d, "drained, in maintenance");
        }
    } else if (!strcmp(act, "ready")) {
        if (haproxy_state(be, sv, "ready", &err) < 0) {
            ok = 0;
        } else {
            for (;;) {
                if (haproxy_server(be, sv, &scur, status, sizeof status, &err) < 0) {
                    ok = 0;
                    break;
                }
                if (!strncmp(status, "UP", 2) || !strcmp(status, "no check") || now_s() >= until)
                    break;
                usleep(250 * 1000);
            }
            if (ok && (!strncmp(status, "UP", 2) || !strcmp(status, "no check")))
                sb_addf(&d, "ready, %s", status);
            else if (ok) {
                sb_addf(&d, "ready, but still %s after %us", status, timeout);
                ok = 0;
            }
        }
    } else {
        sb_addf(&d, "refused: unknown step %s", act);
        ok = 0;
    }
    if (err) {
        sb_addf(&d, "%s", err);
        free(err);
    }
    fprintf(stderr, "cncd: step %s %s/%s: %s\n", act ? act : "?", be ? be : "?", sv ? sv : "?",
            ok ? "ok" : "failed");
    tlv_add_str(&t, 1, ok ? "ok" : "failed");
    {
        char *s2 = sb_take(&d);
        tlv_add_str(&t, 2, s2);
        free(s2);
    }
    conn_send(c, MSG_RESULT, m->stream, t.buf, t.len);
    tlv_free(&t);
    free(act);
    free(be);
    free(sv);
}

/* ---- commands ---- */

static int cmd_enroll(int argc, char **argv)
{
    uint8_t id[8], psk[32], priv[32], pub[32];
    char *err = NULL, host[256], keyhex[65], *text, *p;
    conn_t c;
    msg_t m;
    tlv_t t = {0};
    int fd;

    if (argc < 4)
        die("usage: cncd enroll ADDR TOKEN");
    if (token_parse(argv[3], id, psk) < 0)
        die("not a token: copy it from the line 'cnc enroll' printed (80 hex digits)");
    agent_keypair(priv, pub, 1);
    fd = dial(argv[2], &err);
    if (fd < 0)
        die("%s", err);
    if (conn_connect(&c, fd, NOISE_XXPSK3, priv, NULL, psk, id) < 0)
        die("enrollment refused by %s: the token is wrong, expired or used (cnc enroll makes a new one)",
            argv[2]);
    crypto_wipe(priv, sizeof priv);
    crypto_wipe(psk, sizeof psk);
    if (gethostname(host, sizeof host) < 0)
        snprintf(host, sizeof host, "?");
    host[sizeof host - 1] = 0;
    tlv_add_str(&t, 1, host);
    c.timeout_ms = CONN_HANDSHAKE_MS;
    /* XXpsk3 mixes the token in at the last handshake message, which this side
     * writes: a wrong token shows as the controller hanging up right after */
    if (request(&c, MSG_ENROLL, &t, MSG_ENROLL, &m, &err) < 0) {
        if (!strncmp(err, "connection", 10))
            die("enrollment refused by %s: the token is wrong, expired or used (cnc enroll makes a new one)",
                argv[2]);
        die("%s", err);
    }
    tlv_free(&t);
    {
        char *node = tlv_get_str(m.body, m.len, 1, 0), *cluster = tlv_get_str(m.body, m.len, 2, 0);
        char *nhost = tlv_get_str(m.body, m.len, 3, 0);
        hex_encode(c.peer, 32, keyhex);
        text = xasprintf("addr %s\nkey %s\nnode %s\ncluster %s\n", argv[2], keyhex, node ? node : "?",
                         cluster ? cluster : "?");
        p = home_file("controller");
        if (write_file_atomic(p, text, strlen(text), 0644) < 0)
            die("cannot write %s: %s", p, strerror(errno));
        printf("enrolled as %s.%s; controller key %.16s\n", cluster ? cluster : "?", node ? node : "?", keyhex);
        if (nhost && strcmp(nhost, host))
            printf("note: the controller knows this node as %s, this host calls itself %s\n", nhost, host);
        printf("next: start 'cncd run' (as a service)\n");
        free(node);
        free(cluster);
        free(nhost);
        free(text);
        free(p);
    }
    msg_free(&m);
    conn_close(&c);
    return 0;
}

/* ---- logs the controller pulls ----
 *
 * The answer to a LOGQ is a second connection, to the port the controller
 * named, on the host this agent reaches it at. It is opened and the token
 * handed over before the answer, so a closed port shows as an error to the
 * one who asked; the records then come from a child process, and this loop
 * goes on answering the controller.
 */

static char *with_port(const char *addr, uint32_t port)
{
    char *s = xstrdup(addr), *r;
    if (s[0] == '[') {
        char *rb = strchr(s, ']');
        if (rb)
            rb[1] = 0;
        r = xasprintf("%s:%u", s, port);
    } else {
        char *colon = strchr(s, ':');
        if (colon && strchr(colon + 1, ':')) /* a bare IPv6 address */
            r = xasprintf("[%s]:%u", s, port);
        else {
            if (colon)
                *colon = 0;
            r = xasprintf("%s:%u", s, port);
        }
    }
    free(s);
    return r;
}

/* the text with every match of re put as *** */
static void redact_into(const regex_t *re, const char *text, size_t len, sb_t *out)
{
    char *s = xstrndup(text, len);
    const char *p = s;
    regmatch_t m;
    out->len = 0;
    while (*p && regexec(re, p, 1, &m, p == s ? 0 : REG_NOTBOL) == 0) {
        sb_addn(out, p, (size_t)m.rm_so);
        if (m.rm_eo > m.rm_so) {
            sb_add(out, "***");
            p += m.rm_eo;
        } else { /* an empty match: step over one character */
            sb_addc(out, p[m.rm_so]);
            p += m.rm_so + 1;
        }
    }
    sb_add(out, p);
    free(s);
}

typedef struct {
    conn_t *c;
    uint32_t stream;
    logblock_t b;
    regex_t re;
    int has_re, failed;
    sb_t tmp;
} pull_t;

static int pull_flush(pull_t *p)
{
    tlv_t t = {0};
    if (!p->b.n)
        return 0;
    logblock_take(&p->b, &t);
    if (conn_send(p->c, MSG_LOGBLOCK, p->stream, t.buf, t.len) < 0)
        p->failed = 1;
    tlv_free(&t);
    return p->failed;
}

static int pull_rec(void *ctx, const logrec_t *r)
{
    pull_t *p = ctx;
    logrec_t x = *r;
    if (p->has_re) {
        redact_into(&p->re, r->text, r->len, &p->tmp);
        x.text = p->tmp.s;
        x.len = p->tmp.len;
    }
    logblock_add(&p->b, &x);
    return p->b.raw.len >= LOGBLOCK_RAW ? pull_flush(p) : 0;
}

/* in the child: every source in turn, then the connection closes */
static void stream_logs(conn_t *lc, const logq_t *q)
{
    for (int i = 0; i < q->nsrc && lc->fd >= 0; i++) {
        const logsrc_t *s = &q->src[i];
        pull_t p = {0};
        logquery_t lq = {0};
        logfmt_t fmt = LF_AUTO;
        logfile_t *files = NULL;
        char *target, *err = NULL, num[32];
        long n = -1;
        int nf = 0;
        tlv_t t = {0};

        p.c = lc;
        p.stream = (uint32_t)i;
        target = s->journal ? xasprintf("journal:%s", s->journal) : xasprintf("%s%s", node_root(), s->path);
        if (s->path && (s->path[0] != '/' || strstr(s->path, "/../")))
            err = xasprintf("%s: not a plain absolute path", s->path);
        else if (s->redact && regcomp(&p.re, s->redact, REG_EXTENDED) != 0)
            err = xasprintf("redact pattern %s does not compile", s->redact);
        else {
            p.has_re = s->redact != NULL;
            lq.format = s->format;
            lq.tz = s->tz;
            lq.since = q->since;
            lq.until = q->until;
            lq.min_level = q->min_level;
            lq.grep = q->grep;
            n = log_scan(target, &lq, pull_rec, &p, &fmt, &err);
            if (n >= 0) {
                pull_flush(&p);
                if (s->path && (nf = logfiles_find(target, &files, &err)) < 0)
                    nf = 0;
            }
        }
        if (p.failed)
            break;
        snprintf(num, sizeof num, "%ld", n < 0 ? 0 : n);
        tlv_add_str(&t, 1, num);
        tlv_add_str(&t, 2, logfmt_name(fmt));
        if (err)
            tlv_add_str(&t, 3, err);
        for (int k = 0; k < nf; k++)
            tlv_add_str(&t, 4, files[k].path + strlen(node_root()));
        if (conn_send(lc, MSG_LOGEND, (uint32_t)i, t.buf, t.len) < 0)
            p.failed = 1;
        tlv_free(&t);
        if (nf > 0)
            logfiles_free(files, nf);
        if (p.has_re)
            regfree(&p.re);
        logblock_free(&p.b);
        sb_free(&p.tmp);
        free(target);
        free(err);
        if (p.failed)
            break;
    }
    conn_close(lc);
}

/* the LOGEND of a source: what was there, or why not */
static int send_end(conn_t *lc, int i, long n, logfmt_t fmt, const char *err, const char *target, int is_path)
{
    tlv_t t = {0};
    char num[32];
    logfile_t *files = NULL;
    int nf = 0, rc;
    char *e = NULL;
    if (n >= 0 && is_path && (nf = logfiles_find(target, &files, &e)) < 0)
        nf = 0;
    free(e);
    snprintf(num, sizeof num, "%ld", n < 0 ? 0 : n);
    tlv_add_str(&t, 1, num);
    tlv_add_str(&t, 2, logfmt_name(fmt));
    if (err)
        tlv_add_str(&t, 3, err);
    for (int k = 0; k < nf; k++)
        tlv_add_str(&t, 4, files[k].path + strlen(node_root()));
    rc = conn_send(lc, MSG_LOGEND, (uint32_t)i, t.buf, t.len);
    tlv_free(&t);
    if (nf > 0)
        logfiles_free(files, nf);
    return rc;
}

static int64_t wall_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* held open by the agent, read by its following children: when the agent is gone, so are they */
static int life_r = -1, life_w = -1;

/* in the child, following: what is there, then what is written, until the controller hangs up
 * or the agent that started it stops */
static void follow_logs(conn_t *lc, const logq_t *q)
{
    pull_t *p = xcalloc((size_t)q->nsrc + 1, sizeof *p);
    logtail_t **tails = xcalloc((size_t)q->nsrc + 1, sizeof *tails);
    logquery_t *lq = xcalloc((size_t)q->nsrc + 1, sizeof *lq);
    struct pollfd *pfd = xcalloc((size_t)q->nsrc + 2, sizeof *pfd);

    for (int i = 0; i < q->nsrc; i++) {
        const logsrc_t *s = &q->src[i];
        char *target = s->journal ? xasprintf("journal:%s", s->journal) : xasprintf("%s%s", node_root(), s->path),
             *err = NULL;
        logfmt_t fmt = LF_AUTO;
        long n = -1;
        p[i].c = lc;
        p[i].stream = (uint32_t)i;
        if (s->path && (s->path[0] != '/' || strstr(s->path, "/../")))
            err = xasprintf("%s: not a plain absolute path", s->path);
        else if (s->redact && regcomp(&p[i].re, s->redact, REG_EXTENDED) != 0)
            err = xasprintf("redact pattern %s does not compile", s->redact);
        else {
            p[i].has_re = s->redact != NULL;
            lq[i].format = s->format;
            lq[i].tz = s->tz;
            lq[i].since = q->since;
            lq[i].min_level = q->min_level;
            lq[i].grep = q->grep;
            tails[i] = logtail_open(target, &lq[i], pull_rec, &p[i], &fmt, &n, &err);
            if (tails[i])
                pull_flush(&p[i]);
        }
        if (p[i].failed || send_end(lc, i, n, fmt, err, target, s->path != NULL) < 0) {
            free(target);
            free(err);
            goto out;
        }
        free(target);
        free(err);
    }
    for (;;) {
        int64_t t0 = wall_ms();
        tlv_t t = {0};
        char num[32];
        int np = 0, rc;
        for (int i = 0; i < q->nsrc; i++) {
            char *err = NULL;
            if (!tails[i])
                continue;
            logtail_read(tails[i], &err);
            free(err);
            if (pull_flush(&p[i]))
                goto out;
        }
        /* every record written before t0 is out */
        snprintf(num, sizeof num, "%lld", (long long)t0);
        tlv_add_str(&t, 1, num);
        rc = conn_send(lc, MSG_PING, 0, t.buf, t.len);
        tlv_free(&t);
        if (rc < 0)
            goto out; /* the controller stopped following */
        if (life_r >= 0) {
            pfd[np].fd = life_r;
            pfd[np].events = POLLIN;
            pfd[np].revents = 0;
            np++;
        }
        for (int i = 0; i < q->nsrc; i++)
            if (tails[i] && logtail_fd(tails[i]) >= 0) {
                pfd[np].fd = logtail_fd(tails[i]);
                pfd[np].events = POLLIN;
                pfd[np].revents = 0;
                np++;
            }
        {
            /* wait for a change, but no longer than the beat; and not past it either */
            int64_t left = LOG_BEAT_MS - (wall_ms() - t0);
            if (left > 0)
                poll(pfd, (nfds_t)np, (int)left);
            if (life_r >= 0 && pfd[0].revents) /* the agent stopped: nothing writes to the pipe */
                goto out;
            if (np && wall_ms() - t0 < 100) /* a busy file: at most ten rounds a second */
                usleep(100000);
        }
    }
out:
    for (int i = 0; i < q->nsrc; i++) {
        logtail_close(tails[i]);
        if (p[i].has_re)
            regfree(&p[i].re);
        logblock_free(&p[i].b);
        sb_free(&p[i].tmp);
    }
    free(p);
    free(tails);
    free(lq);
    free(pfd);
    conn_close(lc);
}

static void handle_logq(conn_t *c, controller_t *ctl, msg_t *m)
{
    logq_t q;
    conn_t lc;
    tlv_t t = {0};
    char *err = NULL, *addr = NULL, num[32];
    uint8_t priv[32], pub[32];
    struct timespec ts;
    pid_t pid;
    int fd;

    if (logq_decode(m->body, m->len, &q, &err) < 0)
        goto fail;
    if (q.follow && life_r < 0) {
        int fds[2];
        if (pipe2(fds, O_CLOEXEC) == 0) {
            life_r = fds[0];
            life_w = fds[1];
        }
    }
    addr = with_port(ctl->addr, q.port);
    fd = dial(addr, &err);
    if (fd < 0) {
        char *e = xasprintf("%s (is the controller's analyse.ports range open to this node?)", err);
        free(err);
        err = e;
        goto fail;
    }
    agent_keypair(priv, pub, 0);
    if (conn_connect(&lc, fd, NOISE_IK, priv, ctl->key, NULL, NULL) < 0) {
        crypto_wipe(priv, sizeof priv);
        close(fd);
        err = xasprintf("handshake on %s failed", addr);
        goto fail;
    }
    crypto_wipe(priv, sizeof priv);
    tlv_add(&t, 1, q.token, LOG_TOKEN);
    if (conn_send(&lc, MSG_HELLO, 0, t.buf, t.len) < 0) {
        conn_close(&lc);
        err = xasprintf("%s closed the connection", addr);
        goto fail;
    }
    t.len = 0;
    fflush(NULL);
    pid = fork();
    if (pid == 0) {
        /* a grandchild, so that nothing waits for it; it does not keep the controller connection */
        close(c->fd);
        if (life_w >= 0)
            close(life_w); /* only the agent holds it */
        if (fork() == 0) {
            if (q.follow)
                follow_logs(&lc, &q);
            else
                stream_logs(&lc, &q);
            _exit(0);
        }
        _exit(0);
    }
    if (pid < 0) {
        conn_close(&lc);
        err = xasprintf("cannot start reading: %s", strerror(errno));
        goto fail;
    }
    waitpid(pid, NULL, 0);
    conn_close(&lc);
    clock_gettime(CLOCK_REALTIME, &ts);
    snprintf(num, sizeof num, "%lld", (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
    tlv_add_str(&t, 1, num);
    conn_send(c, MSG_VALUE, m->stream, t.buf, t.len);
    tlv_free(&t);
    logq_free(&q);
    free(addr);
    return;
fail:
    t.len = 0;
    tlv_add_str(&t, 1, err);
    conn_send(c, MSG_ERROR, m->stream, t.buf, t.len);
    tlv_free(&t);
    logq_free(&q);
    free(addr);
    free(err);
}

/* ---- monitoring: a thread per check, and one that reports to the controller ----
 *
 * Checks keep running while the agent is disconnected; a new connection gets a
 * summary at once. A CHECKS from the controller replaces the set: a check that
 * did not change keeps its thread and state, the others stop when they next wake.
 */
typedef struct mcheck {
    struct mcheck *next;
    moncheck_t def;  /* fixed while the thread runs */
    int state;       /* -1 until it ran */
    int reported;    /* what the controller last heard, -1 nothing */
    char *value;
    strv_t lines;    /* log checks: the last matching records */
    int64_t since, checked;
    int stop;        /* set (under mon_lock) when it left the list: the thread frees it */
} mcheck_t;

static pthread_mutex_t mon_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t mon_cond = PTHREAD_COND_INITIALIZER;  /* the reporter, and a session ending */
static pthread_cond_t mon_wake = PTHREAD_COND_INITIALIZER;  /* check threads: stop */
static mcheck_t *mchecks;
static conn_t *mon_conn;   /* where to report; NULL while disconnected */
static int mon_sending, mon_fresh, mon_started;

static void deadline_in(struct timespec *ts, int64_t ms)
{
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (long)(ms % 1000) * 1000000;
    if (ts->tv_nsec >= 1000000000) {
        ts->tv_sec++;
        ts->tv_nsec -= 1000000000;
    }
}

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int probe_disk(const moncheck_t *k, char **value)
{
    struct statvfs sv;
    double used, inodes = 0, v;
    int st;
    if (statvfs(k->target, &sv) < 0) {
        *value = xasprintf("%s: %s", k->target, strerror(errno));
        return MON_CRIT;
    }
    used = sv.f_blocks ? 100.0 * (double)(sv.f_blocks - sv.f_bfree) / (double)(sv.f_blocks - sv.f_bfree + sv.f_bavail)
                       : 0;
    if (sv.f_files)
        inodes = 100.0 * (double)(sv.f_files - sv.f_ffree) / (double)sv.f_files;
    v = used > inodes ? used : inodes;
    st = mon_grade(k, v);
    *value = xasprintf("%.0f%% used, %.0f%% of inodes, %.1f GiB free", used, inodes,
                       (double)sv.f_bavail * (double)sv.f_frsize / (1024.0 * 1024 * 1024));
    return st;
}

static int probe_mem(const moncheck_t *k, char **value)
{
    char *text = read_file("/proc/meminfo", NULL), *p;
    double total = 0, avail = -1, used;
    if (!text) {
        *value = xasprintf("/proc/meminfo: %s", strerror(errno));
        return MON_CRIT;
    }
    if ((p = strstr(text, "MemTotal:")))
        total = strtod(p + 9, NULL);
    if ((p = strstr(text, "MemAvailable:")))
        avail = strtod(p + 13, NULL);
    free(text);
    if (total <= 0 || avail < 0) {
        *value = xstrdup("no MemTotal or MemAvailable in /proc/meminfo");
        return MON_CRIT;
    }
    used = 100.0 * (total - avail) / total;
    *value = xasprintf("%.0f%% used of %.1f GiB", used, total / (1024.0 * 1024));
    return mon_grade(k, used);
}

static int probe_load(const moncheck_t *k, char **value)
{
    double l[3];
    int i = !strcmp(k->target, "15m") ? 2 : !strcmp(k->target, "5m") ? 1 : 0, cpus = get_nprocs();
    if (getloadavg(l, 3) < 3) {
        *value = xstrdup("no load average");
        return MON_CRIT;
    }
    if (cpus < 1)
        cpus = 1;
    *value = xasprintf("%.2f per CPU (load %.2f, %d CPU%s)", l[i] / cpus, l[i], cpus, cpus == 1 ? "" : "s");
    return mon_grade(k, l[i] / cpus);
}

static int probe_svc(const moncheck_t *k, char **value)
{
    char *out = NULL;
    int rc = systemctl("is-active", k->target, NULL, &out), st;
    char *s = trim(out);
    if (rc == 0)
        st = MON_OK;
    else if (!strcmp(s, "activating") || !strcmp(s, "reloading") || !strcmp(s, "deactivating"))
        st = MON_WARN;
    else
        st = MON_CRIT;
    *value = xstrdup(*s ? s : rc == 0 ? "active" : "not active");
    free(out);
    return st;
}

static int probe_tcp(const moncheck_t *k, char **value)
{
    char *spec = xstrdup(k->target), *colon = strrchr(spec, ':'), *host = spec;
    struct addrinfo hints = {0}, *res = NULL, *ai;
    int64_t t0 = mono_ms(), ms;
    int fd = -1, r, e = 0;
    *colon = 0;
    if (host[0] == '[') {
        host++;
        if (*host && host[strlen(host) - 1] == ']')
            host[strlen(host) - 1] = 0;
    }
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    r = getaddrinfo(host, colon + 1, &hints, &res);
    if (r != 0) {
        *value = xasprintf("%s: %s", host, gai_strerror(r));
        free(spec);
        return MON_CRIT;
    }
    for (ai = res; ai; ai = ai->ai_next) {
        socklen_t el = sizeof e;
        int wait = k->timeout_ms - (int)(mono_ms() - t0);
        e = 0;
        fd = socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            e = errno;
            continue;
        }
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0 ||
            (errno == EINPROGRESS && io_wait(fd, POLLOUT, wait > 0 ? wait : 0) == 0 &&
             getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) == 0 && e == 0))
            break;
        if (!e)
            e = errno;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    free(spec);
    ms = mono_ms() - t0;
    if (fd < 0) {
        *value = xasprintf("cannot connect: %s", e == ETIMEDOUT ? "timed out" : strerror(e));
        return MON_CRIT;
    }
    close(fd);
    *value = xasprintf("connected in %lld ms", (long long)ms);
    return mon_grade(k, (double)ms);
}

static int probe_http(const moncheck_t *k, char **value)
{
    http_resp_t r;
    char *err = NULL;
    int64_t t0 = mono_ms(), ms;
    int st;
    if (http_request("GET", k->target, NULL, NULL, 0, k->timeout_ms, &r, &err) < 0) {
        *value = err;
        return MON_CRIT;
    }
    ms = mono_ms() - t0;
    if (!mon_expect_ok(k->expect, r.status)) {
        *value = xasprintf("HTTP %d in %lld ms, expected %s", r.status, (long long)ms, *k->expect ? k->expect : "below 400");
        st = MON_CRIT;
    } else {
        *value = xasprintf("HTTP %d in %lld ms", r.status, (long long)ms);
        st = mon_grade(k, (double)ms);
    }
    http_resp_free(&r);
    return st;
}

static int probe_haproxy(const moncheck_t *k, char **value)
{
    char *be = NULL, *out = NULL, *err = NULL, *save = NULL;
    int at_least = 1, c_status = -1, down = 0;
    sb_t names = {0};
    mon_haproxy_parse(k->target, &be, &at_least);
    if (haproxy_cmd("show stat", &out, &err) < 0) {
        *value = err;
        free(be);
        return MON_CRIT;
    }
    for (char *l = strtok_r(out, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        char *f[64], *s2 = NULL;
        int n = 0;
        if (l[0] == '#') {
            for (char *t = strtok_r(l + 1, ",", &s2); t && n < 64; t = strtok_r(NULL, ",", &s2), n++) {
                while (*t == ' ')
                    t++;
                if (!strcmp(t, "status"))
                    c_status = n;
            }
            continue;
        }
        f[n++] = l;
        for (char *p = l; *p && n < 64; p++)
            if (*p == ',') {
                *p = 0;
                f[n++] = p + 1;
            }
        if (c_status < 0 || n <= c_status || !strcmp(f[1], "FRONTEND") || !strcmp(f[1], "BACKEND"))
            continue;
        if (be && strcmp(f[0], be))
            continue;
        if (!strncmp(f[c_status], "DOWN", 4)) {
            if (down++ < 5)
                sb_addf(&names, "%s%s/%s", down > 1 ? ", " : "", f[0], f[1]);
        }
    }
    free(out);
    if (c_status < 0) {
        *value = xstrdup("HAProxy's show stat has no status column");
        free(be);
        sb_free(&names);
        return MON_CRIT;
    }
    *value = down ? xasprintf("%d down: %s%s", down, names.s, down > 5 ? ", ..." : "") : xstrdup("none down");
    free(be);
    sb_free(&names);
    return down >= at_least ? MON_CRIT : MON_OK;
}

/* the command in a shell of its own process group: killed whole at the timeout */
static int probe_cmd(const moncheck_t *k, char **value)
{
    int p[2], st = 0, timed_out = 0;
    int64_t deadline = mono_ms() + k->timeout_ms;
    sb_t b = {0};
    pid_t pid;
    if (pipe2(p, O_CLOEXEC) < 0) {
        *value = xasprintf("pipe: %s", strerror(errno));
        return MON_CRIT;
    }
    pid = fork();
    if (pid == 0) {
        int nul = open("/dev/null", O_RDONLY);
        setpgid(0, 0);
        dup2(nul, 0);
        dup2(p[1], 1);
        dup2(p[1], 2);
        execl("/bin/sh", "sh", "-c", k->target, (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    if (pid < 0) {
        close(p[0]);
        *value = xasprintf("fork: %s", strerror(errno));
        return MON_CRIT;
    }
    setpgid(pid, pid);
    for (;;) {
        struct pollfd pf = {p[0], POLLIN, 0};
        int left = (int)(deadline - mono_ms()), r;
        char buf[1024];
        ssize_t n;
        if (left <= 0) {
            timed_out = 1;
            break;
        }
        r = poll(&pf, 1, left);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            timed_out = r == 0;
            break;
        }
        n = read(p[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        if (b.len < 65536)
            sb_addn(&b, buf, (size_t)n);
    }
    close(p[0]);
    if (timed_out)
        kill(-pid, SIGKILL);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
        ;
    if (timed_out) {
        sb_free(&b);
        *value = xasprintf("timed out after %d ms", k->timeout_ms);
        return MON_CRIT;
    }
    {
        char *out = sb_take(&b), *nl = strchr(out, '\n');
        int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
        if (nl)
            *nl = 0;
        trim(out);
        if (strlen(out) > 200)
            out[200] = 0;
        *value = *out ? xstrdup(out) : xasprintf("exit %d", code);
        if (code >= 3 && *out) {
            char *v = xasprintf("%s (exit %d)", *value, code);
            free(*value);
            *value = v;
        }
        free(out);
        return code == 0 ? MON_OK : code == 2 ? MON_CRIT : code == 127 ? MON_CRIT : MON_WARN;
    }
}

static int probe(const moncheck_t *k, char **value)
{
    const char *kd = k->kind;
    return !strcmp(kd, "disk")      ? probe_disk(k, value)
           : !strcmp(kd, "mem")     ? probe_mem(k, value)
           : !strcmp(kd, "load")    ? probe_load(k, value)
           : !strcmp(kd, "svc")     ? probe_svc(k, value)
           : !strcmp(kd, "tcp")     ? probe_tcp(k, value)
           : !strcmp(kd, "http")    ? probe_http(k, value)
           : !strcmp(kd, "haproxy") ? probe_haproxy(k, value)
           : !strcmp(kd, "cmd")     ? probe_cmd(k, value)
                                    : (*value = xasprintf("unknown kind %s", kd), MON_WARN);
}

static void *check_thread(void *arg)
{
    mcheck_t *k = arg;
    for (;;) {
        char *value = NULL;
        int st = probe(&k->def, &value), stop;
        struct timespec dl;
        pthread_mutex_lock(&mon_lock);
        if (k->stop) {
            pthread_mutex_unlock(&mon_lock);
            free(value);
            break;
        }
        k->checked = wall_ms();
        if (st != k->state) {
            k->state = st;
            k->since = k->checked;
            pthread_cond_broadcast(&mon_cond);
        }
        free(k->value);
        k->value = value;
        deadline_in(&dl, k->def.every_ms);
        while (!k->stop && pthread_cond_timedwait(&mon_wake, &mon_lock, &dl) != ETIMEDOUT)
            ;
        stop = k->stop;
        pthread_mutex_unlock(&mon_lock);
        if (stop)
            break;
    }
    mon_checks_free(&k->def, 1);
    free(k->value);
    free(k);
    return NULL;
}

/* ---- log checks: the sources tailed, matches counted in a sliding window ---- */

typedef struct {
    int64_t *ts;      /* times of matching records, oldest first */
    int n, cap;
    char *lines[MON_LOG_LINES]; /* the last matching records, redacted; a ring */
    int next_line;
    regex_t *re;      /* the source's redact pattern, while it reads; or NULL */
    int64_t window;
} logwin_t;

static int logwin_rec(void *ctx, const logrec_t *r)
{
    logwin_t *w = ctx;
    sb_t red = {0};
    const char *text = r->text;
    size_t len = r->len, nl;
    if (w->n == w->cap) {
        w->cap = w->cap ? w->cap * 2 : 64;
        w->ts = xrealloc(w->ts, sizeof(int64_t) * (size_t)w->cap);
    }
    w->ts[w->n++] = r->ms;
    if (w->re) {
        redact_into(w->re, r->text, r->len, &red);
        text = red.s;
        len = red.len;
    }
    nl = 0;
    while (nl < len && text[nl] != '\n')
        nl++;
    free(w->lines[w->next_line]);
    w->lines[w->next_line] = xstrndup(text, nl > 300 ? 300 : nl);
    w->next_line = (w->next_line + 1) % MON_LOG_LINES;
    sb_free(&red);
    return 0;
}

/* drops what fell out of the window; how many are left */
static int logwin_count(logwin_t *w, int64_t now)
{
    int keep = 0;
    /* records can come slightly out of order across sources: look at each */
    for (int i = 0; i < w->n; i++)
        if (w->ts[i] >= now - w->window)
            w->ts[keep++] = w->ts[i];
    w->n = keep;
    return keep;
}

static void *log_thread(void *arg)
{
    mcheck_t *k = arg;
    logq_t q;
    logtail_t **tails = NULL;
    regex_t *redact = NULL;
    int *has_redact = NULL, nt = 0, stop = 0;
    logwin_t w;
    char *err = NULL, *problem = NULL;
    int64_t next_grade = 0;

    memset(&w, 0, sizeof w);
    memset(&q, 0, sizeof q);
    if (logq_decode(k->def.logq, k->def.logq_len, &q, &err) < 0) {
        problem = xasprintf("bad log check from the controller: %s", err);
        free(err);
        err = NULL;
    } else {
        int64_t now = wall_ms();
        logquery_t lq = {0};
        w.window = q.since > 0 ? q.since : 300000;
        tails = xcalloc((size_t)q.nsrc + 1, sizeof(logtail_t *));
        redact = xcalloc((size_t)q.nsrc + 1, sizeof(regex_t));
        has_redact = xcalloc((size_t)q.nsrc + 1, sizeof(int));
        lq.min_level = q.min_level;
        lq.grep = q.grep;
        lq.since = now - w.window; /* what is in the window already counts */
        for (int i = 0; i < q.nsrc; i++) {
            /* as a pull reads it: a path under CNCD_ROOT */
            char *target = q.src[i].journal ? xasprintf("journal:%s", q.src[i].journal)
                                            : xasprintf("%s%s", node_root(), q.src[i].path);
            long passed = 0;
            logfmt_t fmt;
            lq.format = q.src[i].format;
            lq.tz = q.src[i].tz;
            if (q.src[i].redact && regcomp(&redact[i], q.src[i].redact, REG_EXTENDED) == 0)
                has_redact[i] = 1;
            w.re = has_redact[i] ? &redact[i] : NULL;
            tails[i] = logtail_open(target, &lq, logwin_rec, &w, &fmt, &passed, &err);
            if (!tails[i]) {
                free(problem);
                problem = xasprintf("%s: %s", q.src[i].name, err);
                free(err);
                err = NULL;
            }
            free(target);
        }
        nt = q.nsrc;
    }
    while (!stop) {
        int64_t now = wall_ms();
        struct pollfd pf[64];
        int np = 0;
        for (int i = 0; i < nt; i++) {
            if (!tails[i])
                continue;
            w.re = has_redact[i] ? &redact[i] : NULL;
            if (logtail_read(tails[i], &err) < 0) {
                free(problem);
                problem = xasprintf("%s: %s", q.src[i].name, err);
                free(err);
                err = NULL;
            }
        }
        if (now >= next_grade) {
            int n = logwin_count(&w, now), st;
            char *value;
            strv_t lines = {0};
            if (problem) {
                st = MON_WARN;
                value = xasprintf("cannot read: %s", problem);
            } else {
                st = mon_grade(&k->def, (double)n);
                const char *slash = strrchr(k->def.target, '/');
                value = xasprintf("%d matching record%s in %s", n, n == 1 ? "" : "s",
                                  slash ? slash + 1 + strspn(slash + 1, " ") : "the window");
            }
            for (int i = 0; i < MON_LOG_LINES; i++) {
                char *l = w.lines[(w.next_line + i) % MON_LOG_LINES];
                if (l)
                    strv_push(&lines, xstrdup(l));
            }
            pthread_mutex_lock(&mon_lock);
            if (!k->stop) {
                k->checked = now;
                if (st != k->state) {
                    k->state = st;
                    k->since = now;
                    pthread_cond_broadcast(&mon_cond);
                }
                free(k->value);
                k->value = value;
                value = NULL;
                strv_free(&k->lines);
                k->lines = lines;
                memset(&lines, 0, sizeof lines);
            }
            pthread_mutex_unlock(&mon_lock);
            free(value);
            strv_free(&lines);
            next_grade = now + k->def.every_ms;
        }
        for (int i = 0; i < nt && np < 64; i++)
            if (tails[i] && logtail_fd(tails[i]) >= 0)
                pf[np++] = (struct pollfd){logtail_fd(tails[i]), POLLIN, 0};
        if (np)
            poll(pf, (nfds_t)np, 1000);
        else
            sleep(1);
        pthread_mutex_lock(&mon_lock);
        stop = k->stop;
        pthread_mutex_unlock(&mon_lock);
    }
    for (int i = 0; i < nt; i++) {
        if (tails[i])
            logtail_close(tails[i]);
        if (has_redact[i])
            regfree(&redact[i]);
    }
    free(tails);
    free(redact);
    free(has_redact);
    for (int i = 0; i < MON_LOG_LINES; i++)
        free(w.lines[i]);
    free(w.ts);
    free(problem);
    logq_free(&q);
    mon_checks_free(&k->def, 1);
    free(k->value);
    strv_free(&k->lines);
    free(k);
    return NULL;
}

static int summary_ms(void)
{
    const char *e = getenv("CNCD_MON_SUMMARY_MS");
    return e && atoi(e) > 0 ? atoi(e) : MON_SUMMARY_MS;
}

static void add_state(tlv_t *t, mcheck_t *k)
{
    tlv_t c = {0};
    char n[24];
    tlv_add_str(&c, 1, k->def.name);
    tlv_add_u32(&c, 2, (uint32_t)k->state);
    tlv_add_str(&c, 3, k->value ? k->value : "");
    snprintf(n, sizeof n, "%lld", (long long)k->since);
    tlv_add_str(&c, 4, n);
    snprintf(n, sizeof n, "%lld", (long long)k->checked);
    tlv_add_str(&c, 5, n);
    for (int i = 0; i < k->lines.n; i++)
        tlv_add_str(&c, 6, k->lines.v[i]);
    tlv_add(t, 1, c.buf, c.len);
    tlv_free(&c);
    k->reported = k->state;
}

static void *reporter(void *arg)
{
    int64_t next_summary = 0;
    pthread_mutex_lock(&mon_lock);
    for (;;) {
        int64_t now = mono_ms();
        int changed = 0, summary;
        struct timespec dl;
        for (mcheck_t *k = mchecks; k; k = k->next)
            if (k->state >= 0 && k->state != k->reported)
                changed = 1;
        summary = mon_conn && (mon_fresh || now >= next_summary);
        if (mon_conn && (changed || summary)) {
            tlv_t t = {0};
            char clock[24];
            conn_t *c = mon_conn;
            snprintf(clock, sizeof clock, "%lld", (long long)wall_ms());
            tlv_add_str(&t, 9, clock);
            tlv_add_str(&t, 10, summary ? "summary" : "change");
            for (mcheck_t *k = mchecks; k; k = k->next)
                if (k->state >= 0 && (summary || k->state != k->reported))
                    add_state(&t, k);
            mon_fresh = 0;
            if (summary)
                next_summary = now + summary_ms();
            mon_sending = 1;
            pthread_mutex_unlock(&mon_lock);
            conn_send(c, MSG_CHECK, 0, t.buf, t.len); /* a failure ends the session; the next one gets a summary */
            tlv_free(&t);
            pthread_mutex_lock(&mon_lock);
            mon_sending = 0;
            pthread_cond_broadcast(&mon_cond);
            continue;
        }
        deadline_in(&dl, mon_conn ? (next_summary > now ? next_summary - now : 1) : 3600000);
        pthread_cond_timedwait(&mon_cond, &mon_lock, &dl);
    }
    return NULL;
}

/* the controller's CHECKS: the set this node runs from now on */
static void mon_set(const msg_t *m)
{
    moncheck_t *defs;
    int n = mon_checks_decode(m->body, m->len, &defs), *keep = xcalloc((size_t)n + 1, sizeof(int));
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 1024 * 1024); /* log checks parse and read in it */
    pthread_mutex_lock(&mon_lock);
    for (mcheck_t **pp = &mchecks; *pp;) {
        mcheck_t *k = *pp;
        int i;
        for (i = 0; i < n; i++)
            if (!keep[i] && mon_check_eq(&k->def, &defs[i]))
                break;
        if (i < n) {
            keep[i] = 1;
            pp = &k->next;
        } else {
            *pp = k->next;
            k->stop = 1;
        }
    }
    for (int i = 0; i < n; i++) {
        mcheck_t *k, **tail;
        pthread_t th;
        if (keep[i])
            continue;
        k = xcalloc(1, sizeof *k);
        k->def = defs[i];
        memset(&defs[i], 0, sizeof defs[i]);
        k->state = k->reported = -1;
        if (pthread_create(&th, &at, !strcmp(k->def.kind, "log") ? log_thread : check_thread, k) != 0) {
            fprintf(stderr, "cncd: cannot start check %s: %s\n", k->def.name, strerror(errno));
            mon_checks_free(&k->def, 1);
            free(k);
            continue;
        }
        for (tail = &mchecks; *tail; tail = &(*tail)->next) /* in the controller's order */
            ;
        *tail = k;
    }
    if (!mon_started) {
        pthread_t th;
        if (pthread_create(&th, &at, reporter, NULL) == 0)
            mon_started = 1;
    }
    mon_fresh = 1; /* the controller learns at once which checks are gone */
    pthread_cond_broadcast(&mon_wake);
    pthread_cond_broadcast(&mon_cond);
    pthread_mutex_unlock(&mon_lock);
    pthread_attr_destroy(&at);
    mon_checks_free(defs, n);
    free(defs);
    free(keep);
}

static void mon_attach(conn_t *c)
{
    pthread_mutex_lock(&mon_lock);
    mon_conn = c;
    mon_fresh = 1;
    pthread_cond_broadcast(&mon_cond);
    pthread_mutex_unlock(&mon_lock);
}

/* before the connection closes: the reporter is not sending on it */
static void mon_detach(void)
{
    pthread_mutex_lock(&mon_lock);
    mon_conn = NULL;
    while (mon_sending)
        pthread_cond_wait(&mon_cond, &mon_lock);
    pthread_mutex_unlock(&mon_lock);
}

/* one connection: hello, facts; then answer until it drops. 0 ok, -1 failed */
static int session(controller_t *ctl, int once, char **err)
{
    conn_t c;
    msg_t m;
    tlv_t t = {0};
    strv_t fp = {0}, fv = {0};
    int checks = 0;

    if (connect_controller(&c, ctl, err) < 0)
        return -1;
    tlv_add_str(&t, 1, "cncd " CNCD_VERSION);
    if (!once) { /* --once reports facts and goes: it runs no checks */
        char clock[24];
        tlv_add_str(&t, 2, "checks");
        snprintf(clock, sizeof clock, "%lld", (long long)wall_ms());
        tlv_add_str(&t, 3, clock);
    }
    if (request(&c, MSG_HELLO, &t, MSG_HELLO, &m, err) < 0)
        goto fail;
    for (int i = 0;; i++) { /* what the controller takes */
        char *cap = tlv_get_str(m.body, m.len, 4, i);
        if (!cap)
            break;
        if (!strcmp(cap, "checks"))
            checks = 1;
        free(cap);
    }
    tlv_free(&t);
    msg_free(&m);

    gather_facts(&fp, &fv);
    for (int i = 0; i < fp.n; i++) {
        tlv_add_str(&t, 1, fp.v[i]);
        tlv_add_str(&t, 2, fv.v[i]);
    }
    strv_free(&fp);
    strv_free(&fv);
    if (conn_send(&c, MSG_FACTS, 0, t.buf, t.len) < 0) {
        *err = xstrdup("connection to the controller lost");
        goto fail;
    }
    tlv_free(&t);
    /* a ping after the facts: its answer says they were taken */
    if (request(&c, MSG_PING, NULL, MSG_PONG, &m, err) < 0)
        goto fail;
    msg_free(&m);
    if (once) {
        printf("reported %s facts to %s\n", ctl->node ? ctl->node : "this node's", ctl->addr);
        conn_close(&c);
        return 0;
    }
    fprintf(stderr, "cncd: connected to %s as %s\n", ctl->addr, ctl->node ? ctl->node : "?");
    if (checks)
        mon_attach(&c);
    while (conn_recv(&c, &m) == 0) {
        if (m.type == MSG_PING) {
            conn_send(&c, MSG_PONG, m.stream, m.body, m.len);
        } else if (m.type == MSG_ERROR) {
            char *e = tlv_get_str(m.body, m.len, 1, 0);
            fprintf(stderr, "cncd: controller: %s\n", e ? e : "error");
            free(e);
        } else if (m.type == MSG_FETCH) {
            handle_fetch(&c, &m);
        } else if (m.type == MSG_APPLY) {
            handle_apply(&c, &m);
        } else if (m.type == MSG_STEP) {
            handle_step(&c, &m);
        } else if (m.type == MSG_LOGQ) {
            handle_logq(&c, ctl, &m);
        } else if (m.type == MSG_CHECKS) {
            mon_set(&m);
        } else {
            t.len = 0;
            tlv_add_str(&t, 1, "this agent does not handle that message yet");
            conn_send(&c, MSG_ERROR, m.stream, t.buf, t.len);
        }
        msg_free(&m);
    }
    mon_detach();
    tlv_free(&t);
    conn_close(&c);
    *err = xstrdup("connection to the controller lost");
    return 0;
fail:
    tlv_free(&t);
    conn_close(&c);
    return -1;
}

static int cmd_run(int argc, char **argv)
{
    controller_t ctl;
    int once = 0, bg = 0;
    unsigned backoff = 1;

    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--once"))
            once = 1;
        else if (!strcmp(argv[i], "-d") || !strcmp(argv[i], "--daemon"))
            bg = 1;
        else
            die("usage: cncd run [--once] [-d]");
    }
    if (once && bg)
        die("run: --once and -d do not go together");
    controller_load(&ctl);
    if (bg) {
        /* daemonize() moves to "/": the directories from the environment become absolute */
        const char *vars[] = {"CNCD_HOME", "CNCD_ROOT"};
        for (int i = 0; i < 2; i++) {
            const char *v = getenv(vars[i]);
            char *abs = v && *v ? realpath(v, NULL) : NULL;
            if (abs)
                setenv(vars[i], abs, 1);
            free(abs);
        }
        daemonize("cncd", "/var/log/cncd.log");
        fprintf(stderr, "cncd: started in the background, connecting to %s\n", ctl.addr);
    }
    for (;;) {
        char *err = NULL;
        time_t start = time(NULL);
        int r = session(&ctl, once, &err);
        if (once) {
            if (r < 0)
                die("%s", err);
            controller_free(&ctl);
            return 0;
        }
        if (time(NULL) - start > 60)
            backoff = 1; /* it was up for a while: this is a new problem */
        {
            /* jitter, so a restarted controller is not hit by every agent at once */
            unsigned wait = backoff + (unsigned)(rand() % (int)(backoff / 2 + 1));
            fprintf(stderr, "cncd: %s; again in %us\n", err ? err : "disconnected", wait);
            sleep(wait);
        }
        free(err);
        backoff = backoff * 2 > 60 ? 60 : backoff * 2;
    }
}

static int ask(int argc, char **argv, uint8_t type, uint8_t want)
{
    controller_t ctl;
    conn_t c;
    msg_t m;
    tlv_t t = {0};
    char *err = NULL;

    if (argc < 3 && type == MSG_READ)
        die("usage: cncd get ADDR");
    controller_load(&ctl);
    if (connect_controller(&c, &ctl, &err) < 0)
        die("%s", err);
    tlv_add_str(&t, 1, argc > 2 ? argv[2] : "");
    if (request(&c, type, &t, want, &m, &err) < 0)
        die("%s", err);
    if (type == MSG_READ) {
        char *v = tlv_get_str(m.body, m.len, 1, 0);
        printf("%s\n", v ? v : "");
        free(v);
    } else {
        for (int i = 0;; i++) {
            char *v = tlv_get_str(m.body, m.len, 1, i);
            if (!v)
                break;
            printf("%s\n", v);
            free(v);
        }
    }
    msg_free(&m);
    tlv_free(&t);
    conn_close(&c);
    controller_free(&ctl);
    return 0;
}

static int cmd_facts(void)
{
    strv_t p = {0}, v = {0};
    gather_facts(&p, &v);
    for (int i = 0; i < p.n; i++)
        printf("%s = %s\n", p.v[i], v.v[i]);
    strv_free(&p);
    strv_free(&v);
    return 0;
}

/* ---- reading logs on this node ---- */

typedef struct {
    int json, n;
    const logfile_t *files;
    int nfiles;
} parse_out_t;

static int print_record(void *ctx, const logrec_t *r)
{
    parse_out_t *o = ctx;
    char when[32];
    if (o->json) {
        sb_t b = {0};
        char *text = xstrndup(r->text, r->len);
        sb_add(&b, o->n++ ? ",\n  " : "[\n  ");
        sb_addf(&b, "{\"ms\": %lld, \"level\": ", (long long)r->ms);
        json_str(&b, log_level_name(r->level));
        sb_add(&b, ", \"text\": ");
        json_str(&b, text);
        if (r->cursor) {
            sb_add(&b, ", \"cursor\": ");
            json_str(&b, r->cursor);
        } else {
            sb_add(&b, ", \"file\": ");
            json_str(&b, r->file >= 0 && r->file < o->nfiles ? o->files[r->file].path : NULL);
            sb_addf(&b, ", \"offset\": %llu", (unsigned long long)r->offset);
        }
        sb_addf(&b, ", \"seq\": %llu}", (unsigned long long)r->seq);
        fputs(b.s, stdout);
        sb_free(&b);
        free(text);
        return 0;
    }
    {
        int c = r->level >= LL_ERROR ? C_FAIL : r->level == LL_WARN ? C_WARN : C_DIM;
        printf("%s[%s]%s %s[%s]%s %.*s\n", col(C_DIM), log_fmt_time(r->ms, when), col(C_RESET), col(c),
               log_level_name(r->level), col(C_RESET), (int)r->len, r->text);
    }
    o->n++;
    return 0;
}

static int cmd_logs(int argc, char **argv)
{
    const char *sub = argc > 2 ? argv[2] : "", *source = argc > 3 ? argv[3] : NULL, *color = NULL;
    logquery_t q;
    parse_out_t out;
    logfmt_t fmt;
    char *err = NULL;

    memset(&q, 0, sizeof q);
    memset(&out, 0, sizeof out);
    if ((strcmp(sub, "files") && strcmp(sub, "parse")) || !source)
        die("usage: cncd logs files|parse SOURCE [options] (see cncd --help)");
    for (int i = 4; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strncmp(a, "--color", 7)) {
            color = a[7] == '=' ? a + 8 : "always";
            continue;
        }
        if (!strcmp(a, "-o") && v) {
            out.json = !strcmp(v, "json");
            if (!out.json && strcmp(v, "text"))
                die("-o %s: json or text", v);
            i++;
            continue;
        }
        if (!v)
            die("%s needs a value", a);
        i++;
        if (!strcmp(a, "--format"))
            q.format = v;
        else if (!strcmp(a, "--tz"))
            q.tz = v;
        else if (!strcmp(a, "--grep"))
            q.grep = v;
        else if (!strcmp(a, "--level")) {
            if ((q.min_level = log_level_parse(v)) <= 0)
                die("--level %s: trace, debug, info, notice, warn, error or crit", v);
        } else if (!strcmp(a, "--since") || !strcmp(a, "--until")) {
            int64_t ms;
            if (log_when(v, &ms) < 0)
                die("%s %s: a time such as 2h, 30m, \"2026-12-11 04:20\" or epoch seconds", a, v);
            if (a[2] == 's')
                q.since = ms;
            else
                q.until = ms;
        } else
            die("unknown option %s", a);
    }
    color_init(out.json ? "never" : color);
    if (!strcmp(sub, "files")) {
        logfile_t *f;
        int n = log_files(source, q.format, q.tz, &f, &fmt, &err);
        if (n < 0)
            die("%s", err);
        if (!n) {
            printf("%s: no files\n", source);
            return 1;
        }
        printf("format %s\n", logfmt_name(fmt));
        for (int i = 0; i < n; i++) {
            char when[32];
            printf("%-48s %-5s %10lld  %s\n", f[i].path, f[i].gz ? "gzip" : "plain", (long long)f[i].size,
                   f[i].first_ms ? log_fmt_time(f[i].first_ms, when) : "(no timestamp)");
        }
        logfiles_free(f, n);
        return 0;
    }
    {
        /* the same list log_scan reads, to name each record's file */
        logfile_t *f = NULL;
        int n = strncmp(source, "journal:", 8) ? logfiles_find(source, &f, &err) : 0;
        long got;
        out.files = f;
        out.nfiles = n > 0 ? n : 0;
        got = log_scan(source, &q, print_record, &out, &fmt, &err);
        if (got < 0)
            die("%s", err);
        if (out.json)
            fputs(out.n ? "\n]\n" : "[]\n", stdout);
        logfiles_free(f, out.nfiles);
    }
    return 0;
}

static int to_stdout(void *ctx, const char *p, size_t n)
{
    (void)ctx;
    return fwrite(p, 1, n, stdout) != n;
}

/* the content of a gzip file, for tests */
static int cmd_gunzip(int argc, char **argv)
{
    FILE *f;
    char *err = NULL;
    if (argc < 3 || !(f = fopen(argv[2], "rb")))
        die("usage: cncd __gunzip FILE");
    if (gz_read(f, to_stdout, NULL, &err) < 0)
        die("%s", err);
    fclose(f);
    return 0;
}

static const char *bash_completion =
    "# bash completion for cncd: source <(cncd --bash-completion)\n"
    "_cncd() {\n"
    "    local cur=${COMP_WORDS[COMP_CWORD]}\n"
    "    if ((COMP_CWORD == 1)); then\n"
    "        COMPREPLY=($(compgen -W 'enroll run get complete facts logs' -- \"$cur\"))\n"
    "        return\n"
    "    fi\n"
    "    case ${COMP_WORDS[1]} in\n"
    "        get|complete)\n"
    "            local IFS=$'\\n'\n"
    "            COMPREPLY=($(timeout 1 cncd complete \"$cur\" 2>/dev/null))\n"
    "            [[ ${#COMPREPLY[@]} -eq 1 && ${COMPREPLY[0]} == *[.[] ]] && compopt -o nospace ;;\n"
    "        run) COMPREPLY=($(compgen -W '--once -d --daemon' -- \"$cur\")) ;;\n"
    "    esac\n"
    "}\n"
    "complete -F _cncd cncd\n";

int main(int argc, char **argv)
{
    const char *cmd;

    prog_name = "cncd";
    signal(SIGPIPE, SIG_IGN);
    srand((unsigned)time(NULL) ^ (unsigned)getpid());
    if (argc < 2 || !strcmp(argv[1], "-h") || !strcmp(argv[1], "--help") || !strcmp(argv[1], "help")) {
        fputs(usage_text, argc < 2 ? stderr : stdout);
        return argc < 2 ? 2 : 0;
    }
    cmd = argv[1];
    if (!strcmp(cmd, "--bash-completion")) {
        fputs(bash_completion, stdout);
        return 0;
    }
    if (!strcmp(cmd, "--version")) {
        printf("cncd %s\n", CNCD_VERSION);
        return 0;
    }
    if (!strcmp(cmd, "enroll"))
        return cmd_enroll(argc, argv);
    if (!strcmp(cmd, "run"))
        return cmd_run(argc, argv);
    if (!strcmp(cmd, "get"))
        return ask(argc, argv, MSG_READ, MSG_VALUE);
    if (!strcmp(cmd, "complete"))
        return ask(argc, argv, MSG_COMPLETE, MSG_CANDIDATES);
    if (!strcmp(cmd, "facts"))
        return cmd_facts();
    if (!strcmp(cmd, "logs"))
        return cmd_logs(argc, argv);
    if (!strcmp(cmd, "__gunzip"))
        return cmd_gunzip(argc, argv);
    die("unknown command '%s' (see cncd --help)", cmd);
}
