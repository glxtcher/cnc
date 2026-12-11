/* cncd.c - the agent on every node
 *
 *   cncd enroll ADDR TOKEN   bind this node to the controller, once, with the token "cnc enroll" printed
 *   cncd run [--once]        stay connected: report facts, answer the controller; reconnects with backoff
 *   cncd get ADDR            a value, resolved by the controller (any node's)
 *   cncd complete WORD       completion candidates for an address, from the controller
 *   cncd facts               the facts this node reports
 *
 * Files in CNCD_HOME (default /var/lib/cncd):
 *   agent.key     this agent's private key, hex (0600)
 *   controller    where the controller is and its public key, written by enroll
 *   facts         optional "path = value" lines reported as facts, and over measured ones
 */
#define _GNU_SOURCE
#include "agents.h"
#include "conn.h"
#include "io.h"
#include "util.h"
#include "../vendor/monocypher/monocypher.h"

#include <dirent.h>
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
    "  run [--once]         stay connected to the controller (--once: report facts and exit)\n"
    "  get ADDR             a value from the controller, like 'cnc get' there\n"
    "  complete WORD        completion candidates for an address\n"
    "  facts                the facts this node reports\n"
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

/* one connection: hello, facts; then answer until it drops. 0 ok, -1 failed */
static int session(controller_t *ctl, int once, char **err)
{
    conn_t c;
    msg_t m;
    tlv_t t = {0};
    strv_t fp = {0}, fv = {0};

    if (connect_controller(&c, ctl, err) < 0)
        return -1;
    tlv_add_str(&t, 1, "cncd " CNCD_VERSION);
    if (request(&c, MSG_HELLO, &t, MSG_HELLO, &m, err) < 0)
        goto fail;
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
    while (conn_recv(&c, &m) == 0) {
        if (m.type == MSG_PING) {
            conn_send(&c, MSG_PONG, m.stream, m.body, m.len);
        } else if (m.type == MSG_ERROR) {
            char *e = tlv_get_str(m.body, m.len, 1, 0);
            fprintf(stderr, "cncd: controller: %s\n", e ? e : "error");
            free(e);
        } else {
            t.len = 0;
            tlv_add_str(&t, 1, "this agent does not handle that message yet");
            conn_send(&c, MSG_ERROR, m.stream, t.buf, t.len);
        }
        msg_free(&m);
    }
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
    int once = argc > 2 && !strcmp(argv[2], "--once");
    unsigned backoff = 1;

    controller_load(&ctl);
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

static const char *bash_completion =
    "# bash completion for cncd: source <(cncd --bash-completion)\n"
    "_cncd() {\n"
    "    local cur=${COMP_WORDS[COMP_CWORD]}\n"
    "    if ((COMP_CWORD == 1)); then\n"
    "        COMPREPLY=($(compgen -W 'enroll run get complete facts' -- \"$cur\"))\n"
    "        return\n"
    "    fi\n"
    "    case ${COMP_WORDS[1]} in\n"
    "        get|complete)\n"
    "            local IFS=$'\\n'\n"
    "            COMPREPLY=($(timeout 1 cncd complete \"$cur\" 2>/dev/null))\n"
    "            [[ ${#COMPREPLY[@]} -eq 1 && ${COMPREPLY[0]} == *[.[] ]] && compopt -o nospace ;;\n"
    "        run) COMPREPLY=($(compgen -W '--once' -- \"$cur\")) ;;\n"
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
    die("unknown command '%s' (see cncd --help)", cmd);
}
