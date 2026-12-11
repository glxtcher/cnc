/* main.c - the cnc command line (controller side) */
#include "agents.h"
#include "apply.h"
#include "conn.h"
#include "ctl.h"
#include "journal.h"
#include "resolve.h"
#include "serve.h"
#include "snapshot.h"
#include "backup.h"
#include "logsrc.h"
#include "logpull.h"
#include "session.h"
#include "mon.h"
#include "notify.h"

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <signal.h>
#include <regex.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CNC_VERSION "0.1.0"

static const char *usage_text =
    "usage: cnc [-c CLUSTER] COMMAND [ARGS]\n"
    "\n"
    "Changes are a dry run until you add -i. Add -m MSG to describe a change.\n"
    "\n"
    "  init NAME [--domain DOMAIN]        create a cluster store\n"
    "  use NAME                           set the default cluster\n"
    "  group add NAME [--roles A,B]       add a group (NAME may nest: lb.web)\n"
    "  node add GROUP HOST [--role A,B]   add a node; it gets the next free index\n"
    "  set ADDR VALUE [--all]             set a value at the group, role or node ADDR names\n"
    "  rm ADDR [--all]                    remove a value, so the inherited one counts again\n"
    "  batch FILE                         several 'set ADDR VALUE' / 'rm ADDR' lines as one change\n"
    "  get ADDR [--origin]                the value; one line per node when several match\n"
    "  list [ADDR] [--origin] [--paths]   stored settings; with a node selector, what nodes end up with\n"
    "  plan [NODES]                       what apply would change on each node\n"
    "  apply [NODES] [-v]                 bring nodes to the desired state: through their agent,\n"
    "                                     or on a simulated node when none is enrolled\n"
    "    --rolling N [--canary N] [--pause T] [--no-drain]\n"
    "                                     N nodes at a time (the first batch --canary), drained\n"
    "                                     from their load balancers first; stops at a failure\n"
    "  status [NODES]                     per node: last applied record, settings still to apply\n"
    "  maint NODES [--timeout T]          take nodes out of service: drained on every load balancer\n"
    "                                     front they are behind, then cnc.state = maint\n"
    "  ready NODES [--timeout T]          back into service, waiting for the health check (T: 120s)\n"
    "  versions [NODES] [-v]              the version of each config file cnc wrote (-v: all of\n"
    "                                     them): MAJOR removed or restart, MINOR added, PATCH value\n"
    "  diff NODE FILE V1 [V2]             what changed in a config file between two versions\n"
    "  drift [NODES] [-v]                 config files changed on the node outside cnc (-v: the diff)\n"
    "  drift adopt|revert NODE FILE       keep the node's file as the next version, or put\n"
    "                                     cnc's last version back and reload\n"
    "  log [ADDR]                         the change log, newest first, one line per change:\n"
    "                                     [time] [user] #record kind: change  # message\n"
    "  show ID                            one record as stored\n"
    "  undo ID [ADDR]                     a new change that takes back record ID (or part of it)\n"
    "  fsck                               check the journal's hash chain, and each snapshot against it\n"
    "  analyse sources [NODES]            each node's log sources: logs.source[NAME] settings and\n"
    "                                     the ones its layers bring (nginx, haproxy, mysql, ...)\n"
    "  analyse fetch [NODES]              pull their logs and print them merged by time, host,\n"
    "                                     service; --source NAME[,NAME] --since T --until T\n"
    "                                     --level L --grep RE --ports RANGE (else analyse.ports)\n"
    "  analyse [-s NAME]                  a shell on an analysis session (pulled logs, kept)\n"
    "  analyse pull [NODES]               pull into the session; filters as for fetch\n"
    "  analyse follow [NODES]             live, merged by time (records wait 2 s for slower\n"
    "                                     nodes); --since T for what came before; -o json: lines\n"
    "  analyse show|export [NODES]        the session merged (export: JSON); --since --until\n"
    "                                     --level --grep --source -o json\n"
    "  analyse grep RE | around TIME [SPAN] | count [by host,service,...] [per 1m]\n"
    "  analyse list | use NAME | drop NAME  sessions (capped at analyse.max, 7 days unused)\n"
    "  backup FILE|-                      the cluster's store in one file: journal, snapshot,\n"
    "                                     controller keys, agents, node states, file versions\n"
    "  restore FILE|- [-i]                check a backup and put it in place; an existing store\n"
    "                                     is moved aside, not removed\n"
    "  complete WORD                      completion candidates for an address\n"
    "\n"
    "  replace NODE --with HOST           new hardware for a node: it keeps its index, roles and\n"
    "                                     settings; the old agent key goes, a token for HOST comes\n"
    "  bind NODE.net.PURPOSE [MAC|DEV]    bind a network purpose to a NIC; without one, the NICs\n"
    "                                     the agent reports and what they are bound to\n"
    "  enroll GROUP HOST [--role A,B]     add the node if it is new, and print the one-time\n"
    "                                     'cncd enroll' line that binds its agent to it\n"
    "  revoke NODE                        forget the node's agent key; it must enroll again\n"
    "  agents [NODES]                     enrolled keys, status, last contact, number of facts:\n"
    "                                     none, maint, applying, silent, up, down (unknown\n"
    "                                     while cnc serve is not running)\n"
    "  logs [NODE|PEER] [--failed] [--since T] [-f]\n"
    "                                     what cnc serve saw: connections, enrollments, facts,\n"
    "                                     failed handshakes (kept apart from the change log)\n"
    "  mon [NODES] [--failed]             each node's checks as cnc serve last saw them, the bad\n"
    "                                     ones first: mon.check[NAME] settings, and node-silent\n"
    "                                     and skew from the controller\n"
    "  mon test NOTIFY [NODES]            post a test alert to mon.notify[NOTIFY] now\n"
    "  alerts                             alerts waiting to be posted (and why), then the last\n"
    "                                     ones posted or given up\n"
    "  secret set NAME | list | rm NAME   values for @secret:NAME (set reads stdin), kept in\n"
    "                                     $store/secrets, never in the journal\n"
    "  serve [--listen ADDR] [-d]         serve agents (default :7531, or the port of the\n"
    "                                     cluster setting cnc.controller); -d runs it in the\n"
    "                                     background, logging to the systemd journal if there\n"
    "                                     is one, else to /var/log/cnc.log\n"
    "  --bash-completion                  print the bash completion script\n"
    "\n"
    "-o json gives get, list, log, status, versions, drift, logs, agents, mon and alerts as JSON.\n"
    "Output is colored on a terminal; --color=always|never|auto, or NO_COLOR=1, changes that.\n"
    "Environment: CNC_HOME (default /var/lib/cnc), CNC_CLUSTER, CNC_USER, NO_COLOR.\n";

/* ---- options ---- */

typedef struct {
    int write;      /* -i */
    int all;        /* --all */
    int origin;     /* --origin */
    int paths;      /* --paths */
    int force;      /* --force */
    int verbose;    /* -v */
    const char *msg;
    const char *domain;
    const char *roles;
    const char *cluster;
    const char *listen;
    const char *timeout;
    const char *with;  /* --with HOST */
    const char *color; /* --color[=WHEN] */
    const char *since; /* --since T */
    const char *until; /* --until T */
    const char *level; /* --level L */
    const char *grep;  /* --grep RE */
    const char *source; /* --source NAME[,NAME] */
    const char *ports; /* --ports RANGE */
    const char *session; /* -s NAME */
    int failed;        /* --failed */
    int follow;        /* -f */
    int json;          /* -o json */
    int rolling;    /* --rolling N */
    int canary;     /* --canary N */
    const char *pause;
    int no_drain;   /* --no-drain */
    int daemon;     /* -d, serve in the background */
    strv_t args;    /* positional arguments, not owned */
} opts_t;

static void parse_opts(int argc, char **argv, opts_t *o)
{
    memset(o, 0, sizeof *o);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-i"))
            o->write = 1;
        else if (!strcmp(a, "--all"))
            o->all = 1;
        else if (!strcmp(a, "--origin"))
            o->origin = 1;
        else if (!strcmp(a, "--paths"))
            o->paths = 1;
        else if (!strcmp(a, "--force"))
            o->force = 1;
        else if (!strcmp(a, "-v") || !strcmp(a, "--verbose"))
            o->verbose = 1;
        else if ((!strcmp(a, "-m") || !strcmp(a, "--message")) && i + 1 < argc)
            o->msg = argv[++i];
        else if (!strcmp(a, "--domain") && i + 1 < argc)
            o->domain = argv[++i];
        else if ((!strcmp(a, "--roles") || !strcmp(a, "--role")) && i + 1 < argc)
            o->roles = argv[++i];
        else if (!strcmp(a, "--listen") && i + 1 < argc)
            o->listen = argv[++i];
        else if (!strcmp(a, "--timeout") && i + 1 < argc)
            o->timeout = argv[++i];
        else if (!strcmp(a, "--rolling") && i + 1 < argc) {
            if ((o->rolling = atoi(argv[++i])) < 1)
                die("--rolling N: the number of nodes at a time, 1 or more");
        } else if (!strcmp(a, "--canary") && i + 1 < argc) {
            if ((o->canary = atoi(argv[++i])) < 1)
                die("--canary N: the number of nodes in the first batch, 1 or more");
        } else if (!strcmp(a, "--pause") && i + 1 < argc)
            o->pause = argv[++i];
        else if (!strcmp(a, "--no-drain"))
            o->no_drain = 1;
        else if (!strcmp(a, "-d") || !strcmp(a, "--daemon"))
            o->daemon = 1;
        else if (!strcmp(a, "--with") && i + 1 < argc)
            o->with = argv[++i];
        else if ((!strcmp(a, "-o") || !strcmp(a, "--output")) && i + 1 < argc) {
            if (strcmp(argv[++i], "json") && strcmp(argv[i], "text"))
                die("-o %s: json or text", argv[i]);
            o->json = !strcmp(argv[i], "json");
        } else if (!strncmp(a, "--output=", 9)) {
            if (strcmp(a + 9, "json") && strcmp(a + 9, "text"))
                die("%s: json or text", a);
            o->json = !strcmp(a + 9, "json");
        } else if (!strcmp(a, "--since") && i + 1 < argc)
            o->since = argv[++i];
        else if (!strcmp(a, "--until") && i + 1 < argc)
            o->until = argv[++i];
        else if (!strcmp(a, "--level") && i + 1 < argc)
            o->level = argv[++i];
        else if (!strcmp(a, "--grep") && i + 1 < argc)
            o->grep = argv[++i];
        else if (!strcmp(a, "--source") && i + 1 < argc)
            o->source = argv[++i];
        else if (!strcmp(a, "--ports") && i + 1 < argc)
            o->ports = argv[++i];
        else if ((!strcmp(a, "-s") || !strcmp(a, "--session")) && i + 1 < argc)
            o->session = argv[++i];
        else if (!strcmp(a, "--failed"))
            o->failed = 1;
        else if (!strcmp(a, "-f") || !strcmp(a, "--follow"))
            o->follow = 1;
        else if (!strncmp(a, "--color=", 8))
            o->color = a + 8;
        else if (!strcmp(a, "--color"))
            o->color = "always";
        else if ((!strcmp(a, "-c") || !strcmp(a, "--cluster")) && i + 1 < argc)
            o->cluster = argv[++i];
        else if (!strcmp(a, "--"))
            for (i++; i < argc; i++)
                strv_push(&o->args, argv[i]);
        else if (a[0] == '-' && a[1] && !(a[1] >= '0' && a[1] <= '9'))
            die("unknown option %s (see cnc --help)", a);
        else
            strv_push(&o->args, argv[i]);
    }
}

/* ---- the store ---- */

static const char *home(void)
{
    const char *h = getenv("CNC_HOME");
    return h && *h ? h : "/var/lib/cnc";
}

static char *current_cluster(const opts_t *o)
{
    const char *e;
    char *path, buf[256];
    FILE *f;

    if (o->cluster)
        return xstrdup(o->cluster);
    e = getenv("CNC_CLUSTER");
    if (e && *e)
        return xstrdup(e);
    path = xasprintf("%s/current", home());
    f = fopen(path, "r");
    free(path);
    if (f && fgets(buf, sizeof buf, f)) {
        fclose(f);
        return xstrdup(trim(buf));
    }
    if (f)
        fclose(f);
    die("no cluster chosen: run 'cnc use NAME' or pass -c NAME");
}

static const char *author(void)
{
    const char *a = getenv("CNC_USER");
    if (!a || !*a)
        a = getenv("USER");
    return a && *a ? a : "unknown";
}

typedef struct {
    char *dir, *journal_path;
    journal_t j;
    cluster_t c;
    int lockfd;
} store_t;

static void store_open(store_t *s, const char *name, int lock)
{
    char *err = NULL;
    struct stat st;

    memset(s, 0, sizeof *s);
    s->lockfd = -1;
    s->dir = xasprintf("%s/%s", home(), name);
    s->journal_path = xasprintf("%s/journal", s->dir);
    if (stat(s->dir, &st) < 0)
        die("no cluster '%s' in %s (cnc init %s)", name, home(), name);
    if (lock) {
        char *lp = xasprintf("%s/lock", s->dir);
        s->lockfd = open(lp, O_RDWR | O_CREAT, 0640);
        if (s->lockfd < 0 || flock(s->lockfd, LOCK_EX | LOCK_NB) < 0)
            die("%s is locked by another cnc", lp);
        free(lp);
    }
    if (journal_load(s->journal_path, &s->j, &err) < 0)
        die("%s", err);
    if (s->j.torn)
        fprintf(stderr, "cnc: warning: %s ends in an incomplete record; it is ignored (cnc fsck)\n",
                s->journal_path);
    if (s->j.bad)
        die("journal is damaged: %s (cnc fsck)", s->j.bad_why);
    cluster_init(&s->c, name);
    if (cluster_load(s->dir, &s->j, &s->c, &err) < 0)
        die("%s", err);
    facts_attach(&s->c, s->dir);
}

static void store_close(store_t *s)
{
    if (s->lockfd >= 0) {
        /* still under the lock: a snapshot when enough records came since the last */
        snapshot_maybe(s->dir, &s->j, s->c.name);
        close(s->lockfd);
    }
    journal_free(&s->j);
    cluster_free(&s->c);
    free(s->dir);
    free(s->journal_path);
}

/* ---- planning a change: settings that change, and what each node ends up with ---- */

typedef struct {
    kvlist_t *st; /* one per node */
    int n;
} states_t;

static int all_states(cluster_t *c, states_t *out, char **err)
{
    out->n = c->nnodes;
    out->st = xcalloc((size_t)(c->nnodes ? c->nnodes : 1), sizeof(kvlist_t));
    for (int i = 0; i < c->nnodes; i++)
        if (node_state(c, &c->nodes[i], &out->st[i], err) < 0)
            return -1;
    return 0;
}

static void states_free(states_t *s)
{
    for (int i = 0; i < s->n; i++)
        kvlist_free(&s->st[i]);
    free(s->st);
}

static const kv_t *kv_find(const kvlist_t *l, const char *path)
{
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->v[i].path, path))
            return &l->v[i];
    return NULL;
}

static const kvlist_t *state_of(cluster_t *c, const states_t *s, const node_t *n)
{
    for (int i = 0; i < c->nnodes && i < s->n; i++)
        if (c->nodes[i].index == n->index && !strcmp(c->nodes[i].group, n->group))
            return &s->st[i];
    return NULL;
}

/* one journal op as text, colored when colors are on */
static char *op_text(const op_t *o)
{
    sb_t b = {0};
    if (!strcmp(o->verb, "set"))
        sb_addf(&b, "set %s%s%s: %s%s%s -> %s%s%s", col(C_ADDR), o->f[0], col(C_RESET), o->f[1] ? col(C_OLD) : "",
                o->f[1] ? o->f[1] : "(none)", o->f[1] ? col(C_RESET) : "", col(C_NEW), o->f[2], col(C_RESET));
    else if (!strcmp(o->verb, "rm"))
        sb_addf(&b, "rm  %s%s%s (was %s%s%s)", col(C_ADDR), o->f[0], col(C_RESET), col(C_OLD),
                o->f[1] ? o->f[1] : "(none)", col(C_RESET));
    else if (!strcmp(o->verb, "group"))
        sb_addf(&b, "add group %s%s%s%s%s", col(C_ADDR), o->f[0], col(C_RESET), *o->f[1] ? ", roles " : "", o->f[1]);
    else if (!strcmp(o->verb, "node"))
        sb_addf(&b, "add node %s%s[%s]%s %s%s%s", col(C_ADDR), o->f[0], o->f[1], col(C_RESET), o->f[2],
                *o->f[3] ? ", roles " : "", o->f[3]);
    else if (!strcmp(o->verb, "init"))
        sb_addf(&b, "create cluster %s%s%s", col(C_ADDR), o->f[0], col(C_RESET));
    else if (!strcmp(o->verb, "res")) {
        int c = !strcmp(o->f[1], "ok") ? C_OK : !strcmp(o->f[1], "failed") ? C_FAIL
                                              : !strcmp(o->f[1], "partial") ? C_WARN : -1;
        sb_addf(&b, "%s%s%s %s%s%s: %s", col(C_ADDR), o->f[0], col(C_RESET), col(c), o->f[1], col(C_RESET),
                o->f[2] ? o->f[2] : "");
    } else if (!strcmp(o->verb, "host"))
        sb_addf(&b, "host %s%s%s: %s%s%s -> %s%s%s", col(C_ADDR), o->f[0], col(C_RESET), col(C_OLD), o->f[1],
                col(C_RESET), col(C_NEW), o->f[2], col(C_RESET));
    else
        sb_addf(&b, "%s", o->verb);
    return sb_take(&b);
}

static void print_op(const op_t *o)
{
    char *t = op_text(o);
    printf("%s\n", t);
    free(t);
}

/* prints the plan, checks it, and writes it with -i; returns an exit code */
static int commit(store_t *s, const opts_t *o, const char *kind, op_t *ops, int nops)
{
    cluster_t after;
    states_t before = {0}, aft = {0};
    char *err = NULL;
    int changed_nodes = 0, rc = 0;

    if (!nops) {
        printf("nothing to change\n");
        return 0;
    }
    if (all_states(&s->c, &before, &err) < 0)
        die("%s", err);

    cluster_init(&after, s->c.name);
    if (cluster_load(s->dir, &s->j, &after, &err) < 0)
        die("%s", err);
    facts_attach(&after, s->dir);
    for (int i = 0; i < nops; i++)
        if (op_apply(&after, &ops[i], &err) < 0)
            die("%s", err);
    if (all_states(&after, &aft, &err) < 0)
        die("%s", err);
    /* values on groups and the cluster must resolve too, even with no nodes yet */
    for (int i = 0; i < nops; i++) {
        addr_t a;
        char *e2 = NULL, *v = NULL, *orig = NULL;
        if (strcmp(ops[i].verb, "set") || addr_parse(&after, ops[i].f[0], &a, &e2) < 0) {
            free(e2);
            continue;
        }
        if (a.sel == SEL_NONE && level_value(&after, a.group, a.path, &v, &orig, &err) < 0)
            die("%s", err);
        free(v);
        free(orig);
        addr_free(&a);
    }

    for (int i = 0; i < nops; i++)
        print_op(&ops[i]);

    for (int i = 0; i < after.nnodes; i++) {
        node_t *n = &after.nodes[i];
        const kvlist_t *b = state_of(&s->c, &before, n);
        const kvlist_t *a = &aft.st[i];
        kvlist_t empty = {0};
        sb_t lines = {0};
        if (!b)
            b = &empty;
        for (int k = 0; k < a->n; k++) {
            const kv_t *old = kv_find(b, a->v[k].path);
            if (!old)
                sb_addf(&lines, "    %s%s%s: (none) -> %s%s%s\n", col(C_ADDR), a->v[k].path, col(C_RESET),
                        col(C_NEW), a->v[k].value, col(C_RESET));
            else if (strcmp(old->value, a->v[k].value))
                sb_addf(&lines, "    %s%s%s: %s%s%s -> %s%s%s\n", col(C_ADDR), a->v[k].path, col(C_RESET),
                        col(C_OLD), old->value, col(C_RESET), col(C_NEW), a->v[k].value, col(C_RESET));
        }
        for (int k = 0; k < b->n; k++)
            if (!kv_find(a, b->v[k].path))
                sb_addf(&lines, "    %s%s%s: %s%s%s -> (none)\n", col(C_ADDR), b->v[k].path, col(C_RESET),
                        col(C_OLD), b->v[k].value, col(C_RESET));
        if (lines.len) {
            if (!changed_nodes)
                printf("\nnodes that change:\n");
            printf("  %s.%s[%d] %s\n%s", after.name, n->group, n->index, n->host, lines.s);
            changed_nodes++;
        }
        sb_free(&lines);
    }

    if (o->write) {
        int id = journal_append(s->journal_path, &s->j, author(), kind, o->msg, ops, nops, &err);
        if (id < 0)
            die("%s", err);
        printf("\nwrote %s#%d%s (%d node%s change)\n", col(C_ID), id, col(C_RESET), changed_nodes,
               changed_nodes == 1 ? "" : "s");
    } else {
        printf("\ndry run: add -i to write this as #%d\n", s->j.n + 1);
    }
    states_free(&before);
    states_free(&aft);
    cluster_free(&after);
    return rc;
}

/* ---- JSON output: one array per command, built as it goes ---- */

static void json_sep(sb_t *js)
{
    sb_add(js, js->len ? ",\n  " : "[\n  ");
}

static void json_end(sb_t *js)
{
    if (!js->len)
        printf("[]\n");
    else
        printf("%s\n]\n", js->s);
    sb_free(js);
}

/* {"key": "value", ...} from pairs; a NULL value gives null, a value starting with \001 is raw */
static void json_objv(sb_t *js, int npairs, va_list ap)
{
    sb_addc(js, '{');
    for (int i = 0; i < npairs; i++) {
        const char *k = va_arg(ap, const char *), *v = va_arg(ap, const char *);
        if (i)
            sb_add(js, ", ");
        json_str(js, k);
        sb_add(js, ": ");
        if (v && v[0] == '\001')
            sb_add(js, v + 1);
        else
            json_str(js, v);
    }
    sb_addc(js, '}');
}

static void json_obj(sb_t *js, int npairs, ...)
{
    va_list ap;
    json_sep(js);
    va_start(ap, npairs);
    json_objv(js, npairs, ap);
    va_end(ap);
}

/* one object on a line of its own (a stream, as with logs -f) */
static void json_line(int npairs, ...)
{
    va_list ap;
    sb_t js = {0};
    va_start(ap, npairs);
    json_objv(&js, npairs, ap);
    va_end(ap);
    printf("%s\n", js.s);
    sb_free(&js);
}

/* "\001"-prefixed raw JSON for json_obj: a number, or an array of strings */
static char *json_num(char buf[24], long v)
{
    snprintf(buf, 24, "\001%ld", v);
    return buf;
}

static char *json_strv(const strv_t *v)
{
    sb_t b = {0};
    sb_add(&b, "\001[");
    for (int i = 0; i < v->n; i++) {
        if (i)
            sb_add(&b, ", ");
        json_str(&b, v->v[i]);
    }
    sb_addc(&b, ']');
    return b.s;
}

/* ---- commands ---- */

static int cmd_init(const opts_t *o)
{
    const char *name;
    char *dir, *jp, *cur, *err = NULL;
    journal_t j;
    op_t ops[2];
    int nops = 0;
    FILE *f;

    if (o->args.n < 2)
        die("usage: cnc init NAME [--domain DOMAIN]");
    name = o->args.v[1];
    if (strpbrk(name, ".[]:@/ \t") || !*name)
        die("a cluster name is a plain word, without . [ ] : @ / or blanks: %s", name);
    mkdir(home(), 0750);
    dir = xasprintf("%s/%s", home(), name);
    if (mkdir(dir, 0750) < 0) {
        if (errno == EEXIST)
            die("cluster '%s' exists in %s", name, home());
        die("cannot create %s: %s", dir, strerror(errno));
    }
    jp = xasprintf("%s/journal", dir);
    memset(&j, 0, sizeof j);
    ops[nops++] = op_make("init", 1, name);
    if (o->domain) {
        char *key = xasprintf("%s.domain", name);
        ops[nops++] = op_make("set", 3, key, NULL, o->domain);
        free(key);
    }
    if (journal_append(jp, &j, author(), "init", o->msg, ops, nops, &err) < 0)
        die("%s", err);
    cur = xasprintf("%s/current", home());
    f = fopen(cur, "w");
    if (f) {
        fprintf(f, "%s\n", name);
        fclose(f);
    }
    printf("created cluster %s in %s; it is now the default\n", name, dir);
    for (int i = 0; i < nops; i++)
        op_free(&ops[i]);
    journal_free(&j);
    free(cur);
    free(jp);
    free(dir);
    return 0;
}

static int cmd_use(const opts_t *o)
{
    char *dir, *cur;
    struct stat st;
    FILE *f;

    if (o->args.n < 2)
        die("usage: cnc use NAME");
    dir = xasprintf("%s/%s", home(), o->args.v[1]);
    if (stat(dir, &st) < 0)
        die("no cluster '%s' in %s", o->args.v[1], home());
    cur = xasprintf("%s/current", home());
    f = fopen(cur, "w");
    if (!f)
        die("cannot write %s: %s", cur, strerror(errno));
    fprintf(f, "%s\n", o->args.v[1]);
    fclose(f);
    free(cur);
    free(dir);
    return 0;
}

static int cmd_group(const opts_t *o, const char *cluster)
{
    store_t s;
    op_t op;
    int rc;
    const char *name;

    if (o->args.n < 3 || strcmp(o->args.v[1], "add"))
        die("usage: cnc group add NAME [--roles A,B]");
    name = o->args.v[2];
    if (strpbrk(name, "[]:@/ \t") || name[0] == '.' || name[strlen(name) - 1] == '.' || strstr(name, ".."))
        die("a group name is words joined by dots: %s", name);
    store_open(&s, cluster, o->write);
    {
        char *dot = strrchr(name, '.');
        if (dot) {
            char *parent = xstrndup(name, (size_t)(dot - name));
            if (!find_group(&s.c, parent))
                die("add group %s first", parent);
            free(parent);
        }
    }
    if (find_group(&s.c, name))
        die("group %s exists", name);
    op = op_make("group", 2, name, o->roles ? o->roles : "");
    rc = commit(&s, o, "changeset", &op, 1);
    op_free(&op);
    store_close(&s);
    return rc;
}

/* the op that adds HOST to group g, after checking it */
static op_t node_add_op(store_t *s, const opts_t *o, group_t *g, const char *host)
{
    char idx[16];
    for (int i = 0; i < s->c.nnodes; i++)
        if (!strcmp(s->c.nodes[i].host, host))
            die("host %s is already %s[%d]", host, s->c.nodes[i].group, s->c.nodes[i].index);
    if (o->roles) {
        strv_t r = strv_split(o->roles, ',');
        for (int i = 0; i < r.n; i++)
            if (strv_find(&g->roles, r.v[i]) < 0)
                die("group %s has no role %s (roles: %s)", g->name, r.v[i],
                    g->roles.n ? strv_join(&g->roles, ", ") : "none");
        strv_free(&r);
    }
    if (is_int(host) || strv_find(&g->roles, host) >= 0)
        die("host name %s would read as an index or a role", host);
    snprintf(idx, sizeof idx, "%d", next_index(&s->c, g->name));
    return op_make("node", 4, g->name, idx, host, o->roles ? o->roles : "");
}

static int cmd_node(const opts_t *o, const char *cluster)
{
    store_t s;
    op_t op;
    int rc;
    group_t *g;

    if (o->args.n < 4 || strcmp(o->args.v[1], "add"))
        die("usage: cnc node add GROUP HOST [--role A,B]");
    store_open(&s, cluster, o->write);
    g = find_group(&s.c, o->args.v[2]);
    if (!g)
        die("no group %s", o->args.v[2]);
    op = node_add_op(&s, o, g, o->args.v[3]);
    rc = commit(&s, o, "changeset", &op, 1);
    op_free(&op);
    store_close(&s);
    return rc;
}

/* the keys a set/rm writes to: one, or one per node with --all */
static void target_keys(store_t *s, const char *addrs, int all, strv_t *keys)
{
    addr_t a;
    char *err = NULL;
    level_t lv;
    char *role;
    int index;

    if (addr_parse(&s->c, addrs, &a, &err) < 0)
        die("%s", err);
    if (!*a.path)
        die("%s names no setting", addrs);
    if (a.lv == LV_CLUSTER) {
        /* a typo in a group name must not become a cluster-wide setting */
        size_t n = strlen(s->c.name);
        if (!(!strncmp(addrs, s->c.name, n) && addrs[n] == '.') && addrs[0] != '[' && !strchr(addrs, ':')) {
            char *first = xstrdup(addrs);
            first[strcspn(first, ".[")] = 0;
            die("no group '%s'; a cluster-wide setting starts with the cluster: %s.%s", first, s->c.name, addrs);
        }
    }
    if (addr_level(&s->c, &a, &lv, &role, &index, &err) == 0) {
        strv_push(keys, setting_key(&s->c, lv, a.group, role, index, a.path));
    } else if (all && a.sel != SEL_NONE) {
        int *idx = NULL;
        int n;
        free(err);
        err = NULL;
        n = addr_nodes(&s->c, &a, &idx, &err);
        if (n < 0)
            die("%s", err);
        if (!n)
            die("%s matches no node", addrs);
        for (int i = 0; i < n; i++) {
            node_t *nd = &s->c.nodes[idx[i]];
            strv_push(keys, setting_key(&s->c, LV_NODE, nd->group, NULL, nd->index, a.path));
        }
        free(idx);
    } else {
        die("%s", err);
    }
    addr_free(&a);
}

static void stored_value(store_t *s, const char *key, char **out)
{
    addr_t a;
    char *err = NULL, *role;
    level_t lv;
    int index;
    setting_t *st;

    *out = NULL;
    if (addr_parse(&s->c, key, &a, &err) < 0 || addr_level(&s->c, &a, &lv, &role, &index, &err) < 0)
        die("%s", err);
    st = find_setting(&s->c, lv, a.group, role, index, a.path);
    if (st)
        *out = xstrdup(st->value);
    addr_free(&a);
}

static void add_set(store_t *s, const char *addr, const char *value, int all, op_t **ops, int *nops)
{
    strv_t keys = {0};
    target_keys(s, addr, all, &keys);
    for (int i = 0; i < keys.n; i++) {
        char *old;
        stored_value(s, keys.v[i], &old);
        if (old && !strcmp(old, value)) {
            free(old);
            continue;
        }
        *ops = xrealloc(*ops, sizeof(op_t) * (size_t)(*nops + 1));
        (*ops)[(*nops)++] = op_make("set", 3, keys.v[i], old, value);
        free(old);
    }
    strv_free(&keys);
}

static void add_rm(store_t *s, const char *addr, int all, op_t **ops, int *nops)
{
    strv_t keys = {0};
    target_keys(s, addr, all, &keys);
    for (int i = 0; i < keys.n; i++) {
        char *old;
        stored_value(s, keys.v[i], &old);
        if (!old) {
            fprintf(stderr, "cnc: %s is not set there; nothing to remove\n", keys.v[i]);
            continue;
        }
        *ops = xrealloc(*ops, sizeof(op_t) * (size_t)(*nops + 1));
        (*ops)[(*nops)++] = op_make("rm", 2, keys.v[i], old);
        free(old);
    }
    strv_free(&keys);
}

static int cmd_set_rm(const opts_t *o, const char *cluster, int is_set)
{
    store_t s;
    op_t *ops = NULL;
    int nops = 0, rc;

    if (o->args.n < (is_set ? 3 : 2))
        die(is_set ? "usage: cnc set ADDR VALUE [-i]" : "usage: cnc rm ADDR [-i]");
    store_open(&s, cluster, o->write);
    if (is_set) {
        /* several words after ADDR are one value, as in confctl */
        strv_t words = {0};
        char *value;
        for (int i = 2; i < o->args.n; i++)
            strv_push(&words, o->args.v[i]);
        value = strv_join(&words, " ");
        free(words.v);
        add_set(&s, o->args.v[1], value, o->all, &ops, &nops);
        free(value);
    } else {
        add_rm(&s, o->args.v[1], o->all, &ops, &nops);
    }
    rc = commit(&s, o, "changeset", ops, nops);
    for (int i = 0; i < nops; i++)
        op_free(&ops[i]);
    free(ops);
    store_close(&s);
    return rc;
}

static int cmd_batch(const opts_t *o, const char *cluster)
{
    store_t s;
    op_t *ops = NULL;
    int nops = 0, rc, lineno = 0;
    FILE *f;
    char line[8192];

    if (o->args.n < 2)
        die("usage: cnc batch FILE [-i]");
    f = strcmp(o->args.v[1], "-") ? fopen(o->args.v[1], "r") : stdin;
    if (!f)
        die("cannot read %s: %s", o->args.v[1], strerror(errno));
    store_open(&s, cluster, o->write);
    while (fgets(line, sizeof line, f)) {
        char *l = trim(line), *addr, *val;
        lineno++;
        if (!*l || *l == '#')
            continue;
        if (!strncmp(l, "set ", 4) || !strncmp(l, "rm ", 3)) {
            int is_set = l[0] == 's';
            char *rest = trim(l + (is_set ? 4 : 3));
            /* the address ends at the first blank outside [..] */
            int depth = 0;
            char *p = rest;
            for (; *p; p++) {
                if (*p == '[')
                    depth++;
                else if (*p == ']')
                    depth--;
                else if ((*p == ' ' || *p == '\t') && depth == 0)
                    break;
            }
            addr = xstrndup(rest, (size_t)(p - rest));
            val = trim(p);
            /* the batch is planned as a whole: later lines see earlier ones */
            if (is_set) {
                if (!*val)
                    die("%s:%d: set needs a value", o->args.v[1], lineno);
                add_set(&s, addr, val, o->all, &ops, &nops);
                {
                    char *e = NULL;
                    if (op_apply(&s.c, &ops[nops - 1], &e) < 0)
                        die("%s:%d: %s", o->args.v[1], lineno, e);
                }
            } else {
                int before = nops;
                add_rm(&s, addr, o->all, &ops, &nops);
                for (int k = before; k < nops; k++) {
                    char *e = NULL;
                    if (op_apply(&s.c, &ops[k], &e) < 0)
                        die("%s:%d: %s", o->args.v[1], lineno, e);
                }
            }
            free(addr);
        } else {
            die("%s:%d: expected 'set ADDR VALUE' or 'rm ADDR'", o->args.v[1], lineno);
        }
    }
    if (f != stdin)
        fclose(f);
    /* plan against the stored state, not the one the batch already changed */
    cluster_free(&s.c);
    cluster_init(&s.c, cluster);
    {
        char *e = NULL;
        if (cluster_load(s.dir, &s.j, &s.c, &e) < 0)
            die("%s", e);
        facts_attach(&s.c, s.dir);
    }
    rc = commit(&s, o, "changeset", ops, nops);
    for (int i = 0; i < nops; i++)
        op_free(&ops[i]);
    free(ops);
    store_close(&s);
    return rc;
}

static int path_under(const char *path, const char *prefix)
{
    size_t n = strlen(prefix);
    if (!n)
        return 1;
    return !strncmp(path, prefix, n) && (path[n] == 0 || path[n] == '.' || path[n] == '[');
}

static int cmd_get(const opts_t *o, const char *cluster)
{
    store_t s;
    addr_t a;
    char *err = NULL;
    int rc = 0;

    if (o->args.n < 2)
        die("usage: cnc get ADDR");
    store_open(&s, cluster, 0);
    if (addr_parse(&s.c, o->args.v[1], &a, &err) < 0)
        die("%s", err);
    if (!*a.path)
        die("%s names no setting", o->args.v[1]);
    if (a.sel == SEL_NONE) {
        char *v, *orig;
        int r = level_value(&s.c, a.group, a.path, &v, &orig, &err);
        if (r < 0)
            die("%s", err);
        if (r == 1) {
            fprintf(stderr, "cnc: %s is not set\n", o->args.v[1]);
            rc = 1;
        } else if (o->json) {
            sb_t js = {0};
            json_obj(&js, 3, "address", o->args.v[1], "value", v, "origin", orig);
            json_end(&js);
        } else {
            printf("%s", v);
            if (o->origin)
                printf("  %s# %s%s", col(C_DIM), orig, col(C_RESET));
            printf("\n");
        }
        free(v);
        free(orig);
    } else {
        int *idx = NULL;
        int n = addr_nodes(&s.c, &a, &idx, &err), found = 0;
        sb_t js = {0};
        if (n < 0)
            die("%s", err);
        if (!n) {
            fprintf(stderr, "cnc: %s matches no node\n", o->args.v[1]);
            rc = 1;
        }
        for (int i = 0; i < n; i++) {
            node_t *nd = &s.c.nodes[idx[i]];
            char *v, *orig;
            int r = node_value(&s.c, nd, a.path, &v, &orig, &err);
            if (r < 0)
                die("%s", err);
            if (r == 0 && o->json) {
                char *ad = xasprintf("%s.%s[%d].%s", s.c.name, nd->group, nd->index, a.path),
                     *nn = xasprintf("%s.%s[%d]", s.c.name, nd->group, nd->index);
                found++;
                json_obj(&js, 5, "address", ad, "node", nn, "host", nd->host, "value", v, "origin", orig);
                free(ad);
                free(nn);
            } else if (r == 0) {
                found++;
                if (n > 1)
                    printf("%s%s.%s[%d].%s%s = ", col(C_ADDR), s.c.name, nd->group, nd->index, a.path, col(C_RESET));
                printf("%s", v);
                if (o->origin)
                    printf("  %s# %s%s", col(C_DIM), orig, col(C_RESET));
                printf("\n");
            }
            free(v);
            free(orig);
        }
        if (n && !found) {
            fprintf(stderr, "cnc: %s is not set\n", o->args.v[1]);
            rc = 1;
        }
        if (o->json)
            json_end(&js);
        sb_free(&js);
        free(idx);
    }
    addr_free(&a);
    store_close(&s);
    return rc;
}

static int group_rank(cluster_t *c, const char *g)
{
    for (int i = 0; i < c->ngroups; i++)
        if (!strcmp(c->groups[i].name, g))
            return i;
    return c->ngroups;
}

static int role_rank(cluster_t *c, const char *g, const char *r)
{
    group_t *gr = find_group(c, g);
    int k = gr ? strv_find(&gr->roles, r) : -1;
    return k < 0 ? 999 : k;
}

static cluster_t *sort_ctx;

static int setting_cmp(const void *pa, const void *pb)
{
    const setting_t *a = *(const setting_t *const *)pa, *b = *(const setting_t *const *)pb;
    int ga = a->lv == LV_CLUSTER ? -1 : group_rank(sort_ctx, a->group);
    int gb = b->lv == LV_CLUSTER ? -1 : group_rank(sort_ctx, b->group);
    if (ga != gb)
        return ga - gb;
    if (a->lv != b->lv)
        return (int)a->lv - (int)b->lv;
    if (a->lv == LV_ROLE && strcmp(a->role, b->role))
        return role_rank(sort_ctx, a->group, a->role) - role_rank(sort_ctx, b->group, b->role);
    if (a->lv == LV_NODE && a->index != b->index)
        return a->index - b->index;
    return strcmp(a->path, b->path);
}

static void list_paths(cluster_t *c)
{
    printf("%s\n", c->name);
    for (int i = 0; i < c->ngroups; i++) {
        group_t *g = &c->groups[i];
        char *roles = strv_join(&g->roles, ", ");
        sb_t nodes = {0};
        for (int k = 0; k < c->nnodes; k++) {
            node_t *n = &c->nodes[k];
            if (strcmp(n->group, g->name))
                continue;
            if (nodes.len)
                sb_add(&nodes, ", ");
            sb_addf(&nodes, "%s [%d]", n->host, n->index);
            if (n->roles.n) {
                char *r = strv_join(&n->roles, " ");
                sb_addf(&nodes, " %s", r);
                free(r);
            }
        }
        printf("%s.%-16s roles: %-22s nodes: %s\n", c->name, g->name, *roles ? roles : "-",
               nodes.len ? nodes.s : "-");
        free(roles);
        sb_free(&nodes);
    }
}

static int cmd_list(const opts_t *o, const char *cluster)
{
    store_t s;
    addr_t a;
    char *err = NULL;

    store_open(&s, cluster, 0);
    if (o->paths) {
        list_paths(&s.c);
        store_close(&s);
        return 0;
    }
    if (o->args.n < 2) {
        memset(&a, 0, sizeof a);
        a.lv = LV_CLUSTER;
        a.sel = SEL_NONE;
        a.path = xstrdup("");
    } else if (addr_parse(&s.c, o->args.v[1], &a, &err) < 0) {
        die("%s", err);
    }

    if (a.sel == SEL_NONE) {
        /* the stored settings, as they would be typed into set */
        setting_t **v = xcalloc((size_t)(s.c.nsettings ? s.c.nsettings : 1), sizeof(setting_t *));
        int n = 0;
        size_t gl = a.group ? strlen(a.group) : 0;
        const char *prev_group = "";
        for (int i = 0; i < s.c.nsettings; i++) {
            setting_t *st = &s.c.settings[i];
            if (a.group) {
                if (st->lv == LV_CLUSTER)
                    continue;
                if (strcmp(st->group, a.group) && !(!strncmp(st->group, a.group, gl) && st->group[gl] == '.'))
                    continue;
            }
            if (!path_under(st->path, a.path))
                continue;
            v[n++] = st;
        }
        sort_ctx = &s.c;
        qsort(v, (size_t)n, sizeof *v, setting_cmp);
        if (o->json) {
            sb_t js = {0};
            for (int i = 0; i < n; i++) {
                char *key = setting_key(&s.c, v[i]->lv, v[i]->group, v[i]->role, v[i]->index, v[i]->path), *org;
                switch (v[i]->lv) {
                case LV_CLUSTER: org = xasprintf("cluster %s", s.c.name); break;
                case LV_GROUP: org = xasprintf("group %s", v[i]->group); break;
                case LV_ROLE: org = xasprintf("role %s[%s]", v[i]->group, v[i]->role); break;
                default: org = xasprintf("node %s[%d]", v[i]->group, v[i]->index); break;
                }
                json_obj(&js, 3, "address", key, "value", v[i]->value, "origin", org);
                free(org);
                free(key);
            }
            json_end(&js);
            n = 0;
        }
        for (int i = 0; i < n; i++) {
            const char *g = v[i]->lv == LV_CLUSTER ? "" : v[i]->group;
            char *key = setting_key(&s.c, v[i]->lv, v[i]->group, v[i]->role, v[i]->index, v[i]->path);
            if (i && strcmp(g, prev_group))
                printf("\n");
            prev_group = g;
            printf("%s%s%s = %s", col(C_ADDR), key, col(C_RESET), v[i]->value);
            if (o->origin) {
                printf("%s", col(C_DIM));
                switch (v[i]->lv) {
                case LV_CLUSTER: printf("  # cluster %s", s.c.name); break;
                case LV_GROUP: printf("  # group %s", v[i]->group); break;
                case LV_ROLE: printf("  # role %s[%s]", v[i]->group, v[i]->role); break;
                case LV_NODE: printf("  # node %s[%d]", v[i]->group, v[i]->index); break;
                }
                printf("%s", col(C_RESET));
            }
            printf("\n");
            free(key);
        }
        free(v);
    } else {
        /* what the selected nodes end up with */
        int *idx = NULL;
        int n = addr_nodes(&s.c, &a, &idx, &err);
        sb_t js = {0};
        if (n < 0)
            die("%s", err);
        for (int i = 0; i < n; i++) {
            node_t *nd = &s.c.nodes[idx[i]];
            kvlist_t st;
            if (node_state(&s.c, nd, &st, &err) < 0)
                die("%s", err);
            if (i && !o->json)
                printf("\n");
            for (int k = 0; k < st.n; k++) {
                if (!path_under(st.v[k].path, a.path))
                    continue;
                if (o->json) {
                    char *ad = xasprintf("%s.%s[%d].%s", s.c.name, nd->group, nd->index, st.v[k].path),
                         *nn = xasprintf("%s.%s[%d]", s.c.name, nd->group, nd->index);
                    json_obj(&js, 5, "address", ad, "node", nn, "host", nd->host, "value", st.v[k].value, "origin",
                             st.v[k].origin);
                    free(ad);
                    free(nn);
                    continue;
                }
                printf("%s%s.%s[%d].%s%s = %s", col(C_ADDR), s.c.name, nd->group, nd->index, st.v[k].path,
                       col(C_RESET), st.v[k].value);
                if (o->origin)
                    printf("  %s# %s%s", col(C_DIM), st.v[k].origin, col(C_RESET));
                printf("\n");
            }
            kvlist_free(&st);
        }
        if (o->json)
            json_end(&js);
        free(idx);
    }
    addr_free(&a);
    store_close(&s);
    return 0;
}

static int op_matches(cluster_t *c, const op_t *op, const char *filter)
{
    if (!filter)
        return 1;
    if (!strcmp(op->verb, "res") || !strcmp(op->verb, "host")) {
        const char *f = !strncmp(filter, c->name, strlen(c->name)) && filter[strlen(c->name)] == '.'
                            ? filter + strlen(c->name) + 1 : filter;
        size_t n = strlen(f);
        return !strncmp(op->f[0], f, n) && (op->f[0][n] == 0 || op->f[0][n] == '[' || op->f[0][n] == '.');
    }
    if (strcmp(op->verb, "set") && strcmp(op->verb, "rm"))
        return 0;
    {
        /* textual: the filter with the cluster name in front, or as typed */
        char *full = !strncmp(filter, c->name, strlen(c->name)) ? xstrdup(filter)
                                                                 : xasprintf("%s.%s", c->name, filter);
        size_t n = strlen(full);
        const char *k = op->f[0];
        int m = !strncmp(k, full, n) && (k[n] == 0 || k[n] == '.' || k[n] == '[');
        free(full);
        return m;
    }
}

/* "2026-12-11T01:48:22Z" in local time, "2026-12-11 02:48:22"; as stored if it does not parse */
static const char *local_time(const char *iso, char out[32])
{
    struct tm tm;
    time_t t;
    memset(&tm, 0, sizeof tm);
    if (sscanf(iso, "%d-%d-%dT%d:%d:%dZ", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min,
               &tm.tm_sec) != 6)
        return iso;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    t = timegm(&tm);
    localtime_r(&t, &tm);
    strftime(out, 32, "%Y-%m-%d %H:%M:%S", &tm);
    return out;
}

static int cmd_log(const opts_t *o, const char *cluster)
{
    char when[32];
    store_t s;
    const char *filter = o->args.n >= 2 ? o->args.v[1] : NULL;

    sb_t js = {0};

    store_open(&s, cluster, 0);
    for (int i = s.j.n - 1; i >= 0; i--) {
        record_t *r = &s.j.r[i];
        int any = !filter;
        for (int k = 0; k < r->nops && !any; k++)
            any = op_matches(&s.c, &r->ops[k], filter);
        if (!any)
            continue;
        if (o->json) {
            /* one object per record, its changes as the text of each */
            strv_t ch = {0};
            char id[24], *chs;
            for (int k = 0; k < r->nops; k++)
                if (op_matches(&s.c, &r->ops[k], filter))
                    strv_push(&ch, op_text(&r->ops[k]));
            chs = json_strv(&ch);
            json_obj(&js, 7, "id", json_num(id, r->id), "time", r->time, "author", r->author, "kind", r->kind,
                     "message", r->msg, "hash", r->hash, "changes", chs);
            free(chs);
            strv_free(&ch);
            continue;
        }
        /* one line per change: [time] [user] #id kind: change  # message */
        for (int k = r->nops - 1; k >= 0; k--) {
            char *t;
            if (!op_matches(&s.c, &r->ops[k], filter))
                continue;
            t = op_text(&r->ops[k]);
            printf("%s[%s]%s %s[%s]%s %s#%d%s %s%s%s: %s", col(C_DIM), local_time(r->time, when),
                   col(C_RESET), col(C_USER), r->author, col(C_RESET), col(C_ID), r->id, col(C_RESET), col(C_KIND),
                   r->kind, col(C_RESET), t);
            if (r->msg)
                printf("  %s# %s%s", col(C_DIM), r->msg, col(C_RESET));
            printf("\n");
            free(t);
        }
    }
    if (o->json)
        json_end(&js);
    store_close(&s);
    return 0;
}

static int cmd_show(const opts_t *o, const char *cluster)
{
    store_t s;
    int id;

    if (o->args.n < 2)
        die("usage: cnc show ID");
    id = atoi(o->args.v[1][0] == '#' ? o->args.v[1] + 1 : o->args.v[1]);
    store_open(&s, cluster, 0);
    if (id < 1 || id > s.j.n)
        die("no record #%d (there are %d)", id, s.j.n);
    fputs(s.j.r[id - 1].text, stdout);
    store_close(&s);
    return 0;
}

static int cmd_undo(const opts_t *o, const char *cluster)
{
    store_t s;
    record_t *r;
    op_t *ops = NULL;
    int nops = 0, id, rc, conflicts = 0;
    const char *filter;
    opts_t o2;
    char *msg;

    if (o->args.n < 2)
        die("usage: cnc undo ID [ADDR] [-i]");
    id = atoi(o->args.v[1][0] == '#' ? o->args.v[1] + 1 : o->args.v[1]);
    filter = o->args.n >= 3 ? o->args.v[2] : NULL;
    store_open(&s, cluster, o->write);
    if (id < 1 || id > s.j.n)
        die("no record #%d (there are %d)", id, s.j.n);
    r = &s.j.r[id - 1];
    for (int k = r->nops - 1; k >= 0; k--) {
        op_t *op = &r->ops[k];
        char *now;
        const char *was_after;
        if (!strcmp(op->verb, "res"))
            continue;
        if (!strcmp(op->verb, "host")) {
            if (!filter)
                die("#%d replaces a node's host; replace it back with cnc replace %s --with %s", id, op->f[0],
                    op->f[1]);
            continue;
        }
        if (!strcmp(op->verb, "group") || !strcmp(op->verb, "node") || !strcmp(op->verb, "init")) {
            if (!filter)
                die("#%d adds a group or node; undo of those is not supported yet", id);
            continue;
        }
        if (!op_matches(&s.c, op, filter))
            continue;
        was_after = !strcmp(op->verb, "set") ? op->f[2] : NULL;
        stored_value(&s, op->f[0], &now);
        if ((now == NULL) != (was_after == NULL) || (now && strcmp(now, was_after))) {
            fprintf(stderr, "cnc: %s changed after #%d (now %s)\n", op->f[0], id, now ? now : "(none)");
            conflicts++;
            if (!o->force) {
                free(now);
                continue;
            }
        }
        ops = xrealloc(ops, sizeof(op_t) * (size_t)(nops + 1));
        if (op->f[1])
            ops[nops++] = op_make("set", 3, op->f[0], now, op->f[1]);
        else
            ops[nops++] = op_make("rm", 2, op->f[0], now);
        free(now);
    }
    if (conflicts && !o->force)
        die("%d setting%s changed after #%d; --force undoes them anyway", conflicts, conflicts == 1 ? "" : "s", id);
    o2 = *o;
    msg = o->msg ? xstrdup(o->msg) : xasprintf("undo #%d", id);
    o2.msg = msg;
    rc = commit(&s, &o2, "changeset", ops, nops);
    free(msg);
    for (int i = 0; i < nops; i++)
        op_free(&ops[i]);
    free(ops);
    store_close(&s);
    return rc;
}

/* each snapshot in a store must be what a full replay gives at its record */
static int fsck_snapshots_in(const char *dir, const char *cluster, const journal_t *j, int *count)
{
    char *err = NULL;
    int *ids, n = snapshot_ids(dir, &ids), at = 0, bad = 0;
    cluster_t c;

    cluster_init(&c, cluster);
    for (int i = 0; i < n; i++) {
        char *sp = xasprintf("%s/snapshots/%d", dir, ids[i]), *text = read_file(sp, NULL), *want, *hash = NULL;
        cluster_t t;
        int id;
        cluster_init(&t, cluster);
        if (!text) {
            printf("%s: cannot read it\n", sp);
            bad++;
        } else if (snapshot_parse(text, &t, &id, &hash, &err) < 0) {
            printf("%s: damaged: %s\n", sp, err);
            free(err);
            err = NULL;
            bad++;
        } else if (id != ids[i] || id > j->n || strcmp(hash, j->r[id - 1].hash)) {
            printf("%s: does not fit this journal (#%d)\n", sp, id);
            bad++;
        } else if (journal_replay_range(j, at, id, &c, &err) < 0) {
            printf("%s: %s\n", sp, err);
            free(err);
            err = NULL;
            bad++;
        } else {
            at = id;
            want = snapshot_text(&c, id, j->r[id - 1].hash);
            if (strcmp(want, text)) {
                printf("%s: differs from a replay of the journal to #%d\n", sp, id);
                bad++;
            }
            free(want);
        }
        cluster_free(&t);
        free(hash);
        free(text);
        free(sp);
    }
    cluster_free(&c);
    if (n)
        free(ids);
    *count = n;
    return bad ? -1 : 0;
}

static int fsck_snapshots(const char *cluster, const journal_t *j)
{
    char *dir = xasprintf("%s/%s", home(), cluster);
    int n, rc = fsck_snapshots_in(dir, cluster, j, &n);
    if (n && !rc)
        printf("%d snapshot%s, each the same as a replay to its record\n", n, n == 1 ? "" : "s");
    else if (rc)
        printf("a snapshot that does not fit is skipped when loading; remove it and the next write makes a new one\n");
    free(dir);
    return rc;
}

static int cmd_fsck(const opts_t *o, const char *cluster)
{
    char *path = xasprintf("%s/%s/journal", home(), cluster), *err = NULL;
    journal_t j;
    int rc = 0;

    (void)o;
    if (journal_load(path, &j, &err) < 0)
        die("%s", err);
    if (j.bad) {
        printf("%s: damaged at #%d: %s\n", path, j.bad, j.bad_why);
        rc = 1;
    } else {
        printf("%s: %d records, hash chain intact\n", path, j.n);
    }
    if (j.torn) {
        printf("%s: ends in an incomplete record after #%d\n", path, j.n);
        rc = 1;
    }
    if (!j.bad && fsck_snapshots(cluster, &j) < 0)
        rc = 1;
    journal_free(&j);
    free(path);
    return rc;
}

/* nodes an optional ADDR picks: all nodes without one */
static int pick_nodes(store_t *s, const opts_t *o, int **idx)
{
    char *err = NULL;
    addr_t a;
    int n;
    if (o->args.n < 2) {
        *idx = xcalloc((size_t)(s->c.nnodes + 1), sizeof(int));
        for (int i = 0; i < s->c.nnodes; i++)
            (*idx)[i] = i;
        return s->c.nnodes;
    }
    if (addr_parse(&s->c, o->args.v[1], &a, &err) < 0)
        die("%s", err);
    if (*a.path)
        die("%s: give a group or nodes, without a setting path", o->args.v[1]);
    n = addr_nodes(&s->c, &a, idx, &err);
    if (n < 0)
        die("%s", err);
    addr_free(&a);
    return n;
}

static int cmd_rolling(const opts_t *o, const char *cluster, int plan_only);
static void rolling_quiet(store_t *s, const int *bi, int len, int on);

static int cmd_apply(const opts_t *o, const char *cluster, int plan_only)
{
    store_t s;
    int *idx = NULL, n, rc = 0;
    apply_opts_t ao;
    apply_result_t r;
    opts_t o2 = *o;

    if (o->rolling || o->canary)
        return cmd_rolling(o, cluster, plan_only);
    if (o->pause || o->no_drain)
        die("--pause and --no-drain go with --rolling N");
    if (plan_only)
        o2.write = 0;
    store_open(&s, cluster, o2.write);
    n = pick_nodes(&s, o, &idx);
    memset(&ao, 0, sizeof ao);
    ao.store_dir = s.dir;
    ao.write = o2.write;
    ao.verbose = o->verbose;
    ao.record = s.j.n;
    printf("%s nodes to record #%d%s\n", o2.write ? "applying" : "plan: bring", s.j.n,
           o2.write ? "" : " (dry run)");
    apply_nodes(&s.c, idx, n, &ao, &r);
    if (!r.nres) {
        printf("every node is up to date\n");
    } else if (o2.write) {
        char *err = NULL;
        char *msg = o->msg ? xstrdup(o->msg) : xasprintf("apply #%d", s.j.n);
        int id = journal_append(s.journal_path, &s.j, author(), "apply", msg, r.res, r.nres, &err);
        if (id < 0)
            die("%s", err);
        printf("\nwrote #%d: %d node%s changed, %d failed\n", id, r.nodes_changed,
               r.nodes_changed == 1 ? "" : "s", r.nodes_failed);
        free(msg);
    } else {
        printf("\ndry run: cnc apply -i applies it\n");
    }
    if (r.nodes_failed)
        rc = 1;
    apply_result_free(&r);
    free(idx);
    store_close(&s);
    return rc;
}

static int cmd_status(const opts_t *o, const char *cluster)
{
    store_t s;
    int *idx = NULL, n;

    sb_t js = {0};

    store_open(&s, cluster, 0);
    n = pick_nodes(&s, o, &idx);
    if (!o->json)
        printf("%-24s %-14s %-10s %s\n", "NODE", "HOST", "APPLIED", "PENDING");
    for (int i = 0; i < n; i++) {
        node_t *nd = &s.c.nodes[idx[i]];
        int rec = 0, p = node_pending(&s.c, nd, s.dir, &rec);
        char *name = xasprintf("%s.%s[%d]", s.c.name, nd->group, nd->index);
        char applied[32], *v = NULL, *orig = NULL, *e = NULL;
        const char *state = "";
        if (node_value(&s.c, nd, "cnc.state", &v, &orig, &e) == 0 && !strcmp(v, "maint"))
            state = "in maintenance";
        if (rec)
            snprintf(applied, sizeof applied, "#%d", rec);
        else
            snprintf(applied, sizeof applied, "never");
        if (o->json) {
            /* applied: the record id or null; pending: a count, or null when it cannot be planned */
            char a[24], pn[24];
            json_obj(&js, 5, "node", name, "host", nd->host, "applied", rec ? json_num(a, rec) : "\001null",
                     "pending", p < 0 ? "\001null" : json_num(pn, p), "maintenance",
                     *state ? "\001true" : "\001false");
        } else if (p < 0)
            printf("%-24s %-14s %-10s %scannot plan%s (cnc plan %s)", name, nd->host, applied, col(C_FAIL),
                   col(C_RESET), name);
        else if (p == 0)
            printf("%-24s %-14s %-10s %sup to date%s", name, nd->host, applied, col(C_OK), col(C_RESET));
        else
            printf("%-24s %-14s %-10s %s%d setting%s%s", name, nd->host, applied, col(C_WARN), p, p == 1 ? "" : "s",
                   col(C_RESET));
        if (*state && !o->json)
            printf(", %s%s%s", col(C_WARN), state, col(C_RESET));
        if (!o->json)
            printf("\n");
        free(name);
        free(v);
        free(orig);
        free(e);
    }
    if (o->json)
        json_end(&js);
    free(idx);
    store_close(&s);
    return 0;
}

/* ---- maintenance: nodes out of service and back ----
 *
 * A node is taken out of every load balancer front it is behind: on a
 * balancer with an agent the server is drained through HAProxy's runtime API
 * first, then the front's config gets the server line "disabled", so a reload
 * keeps it out. "cnc ready" goes the other way: config first, then the
 * runtime state, waiting for the health check.
 */

/* seconds from "90", "90s", "5m", "1h" */
static int parse_secs(const char *s)
{
    char *end;
    long v = strtol(s, &end, 10);
    if (end == s || v < 0)
        return -1;
    if (!strcmp(end, "") || !strcmp(end, "s"))
        return (int)v;
    if (!strcmp(end, "m"))
        return (int)(v * 60);
    if (!strcmp(end, "h"))
        return (int)(v * 3600);
    return -1;
}

typedef struct {
    int lb;           /* index of the balancer node */
    char *front, *host;
} lbstep_t;

/* every (balancer, front, server) the given nodes are behind */
static int lb_steps(cluster_t *c, const int *idx, int n, lbstep_t **out, char **err)
{
    int ns = 0;
    *out = NULL;
    for (int b = 0; b < c->nnodes; b++) {
        kvlist_t st;
        if (node_state(c, &c->nodes[b], &st, err) < 0) {
            free(*out);
            return -1;
        }
        for (int k = 0; k < st.n; k++) {
            const char *p = st.v[k].path, *e, *sv;
            if (strncmp(p, "front[", 6) || !(e = strchr(p + 6, ']')) || strncmp(e, "].server[", 9))
                continue;
            sv = e + 9;
            for (int i = 0; i < n; i++) {
                const char *h = c->nodes[idx[i]].host;
                size_t hl = strlen(h);
                if (strncmp(sv, h, hl) || strcmp(sv + hl, "]"))
                    continue;
                *out = xrealloc(*out, sizeof(lbstep_t) * (size_t)(ns + 1));
                (*out)[ns].lb = b;
                (*out)[ns].front = xstrndup(p + 6, (size_t)(e - p - 6));
                (*out)[ns].host = xstrdup(h);
                ns++;
            }
        }
        kvlist_free(&st);
    }
    return ns;
}

/* one runtime step on a balancer's agent; prints the outcome, adds a res op */
static int lb_runtime(store_t *s, const lbstep_t *st, const char *act, int timeout, apply_result_t *r)
{
    node_t *b = &s->c.nodes[st->lb];
    tlv_t t = {0};
    msg_t reply;
    char *err = NULL, *nn = xasprintf("%s[%d]", b->group, b->index), *detail = NULL, *status = NULL,
         *full = xasprintf("%s.%s", s->c.name, nn);
    uint8_t k[32];
    int ok = 0;

    if (agent_key(s->dir, b->group, b->index, k) < 0) {
        printf("  %s %s: no agent, so no runtime %s of %s/%s\n", full, b->host, act, st->front, st->host);
        free(nn);
        free(full);
        return 0;
    }
    tlv_add_str(&t, 1, act);
    tlv_add_str(&t, 2, st->front);
    tlv_add_str(&t, 3, st->host);
    tlv_add_u32(&t, 4, (uint32_t)timeout);
    printf("  %s %s: %s %s/%s\n", full, b->host, act, st->front, st->host);
    fflush(stdout);
    if (ctl_call(s->dir, b->group, b->index, MSG_STEP, &t, &reply, &err) < 0) {
        detail = err;
    } else if (reply.type != MSG_RESULT) {
        char *e = tlv_get_str(reply.body, reply.len, 1, 0);
        detail = xasprintf("the agent cannot do this: %s", e ? e : "no answer");
        free(e);
        msg_free(&reply);
    } else {
        status = tlv_get_str(reply.body, reply.len, 1, 0);
        detail = tlv_get_str(reply.body, reply.len, 2, 0);
        ok = status && !strcmp(status, "ok");
        msg_free(&reply);
    }
    tlv_free(&t);
    printf("    %s%s\n", ok ? "" : "failed: ", detail ? detail : "");
    r->res = xrealloc(r->res, sizeof(op_t) * (size_t)(r->nres + 1));
    {
        char *d = xasprintf("%s %s/%s: %s", act, st->front, st->host, detail ? detail : "");
        r->res[r->nres++] = op_make("res", 3, nn, ok ? "ok" : "failed", d);
        free(d);
    }
    if (!ok)
        r->nodes_failed++;
    free(status);
    free(detail);
    free(nn);
    free(full);
    return ok ? 0 : -1;
}

static int cmd_maint(const opts_t *o, const char *cluster, int on)
{
    store_t s;
    int *idx = NULL, n, nops = 0, ns, rc = 0, timeout = 120, *lbs = NULL, nlb = 0;
    op_t *ops = NULL;
    lbstep_t *steps = NULL;
    char *err = NULL;
    apply_result_t r, ar;

    if (o->args.n < 2)
        die(on ? "usage: cnc maint NODES [--timeout T] [-i]" : "usage: cnc ready NODES [--timeout T] [-i]");
    if (o->timeout && (timeout = parse_secs(o->timeout)) < 0)
        die("--timeout %s: seconds, or a number with s, m or h", o->timeout);
    store_open(&s, cluster, o->write);
    n = pick_nodes(&s, o, &idx);
    if (!n)
        die("%s matches no node", o->args.v[1]);

    /* the journal: cnc.state on each node */
    for (int i = 0; i < n; i++) {
        node_t *nd = &s.c.nodes[idx[i]];
        char *key = xasprintf("%s[%d].cnc.state", nd->group, nd->index), *v = NULL, *orig = NULL;
        int got = node_value(&s.c, nd, "cnc.state", &v, &orig, &err);
        if (got < 0)
            die("%s", err);
        if (on && !(got == 0 && !strcmp(v, "maint")))
            add_set(&s, key, "maint", 0, &ops, &nops);
        else if (!on && got == 0 && !strcmp(v, "maint"))
            add_rm(&s, key, 0, &ops, &nops);
        else
            printf("%s.%s[%d] %s is %s in maintenance\n", s.c.name, nd->group, nd->index, nd->host,
                   on ? "already" : "not");
        free(v);
        free(orig);
        free(key);
    }
    ns = lb_steps(&s.c, idx, n, &steps, &err);
    if (ns < 0)
        die("%s", err);
    if (nops) {
        opts_t o2 = *o;
        char *msg = o->msg ? NULL : xasprintf("%s %s", on ? "maint" : "ready", o->args.v[1]);
        if (msg)
            o2.msg = msg;
        rc = commit(&s, &o2, on ? "maint" : "ready", ops, nops);
        free(msg);
    }

    if (!o->write) {
        if (ns)
            printf("\nwith -i, on the load balancers:\n");
        for (int i = 0; i < ns; i++) {
            node_t *b = &s.c.nodes[steps[i].lb];
            uint8_t k[32];
            int agent = agent_key(s.dir, b->group, b->index, k) == 0;
            printf("  %s.%s[%d] %s: %s server %s of front[%s]%s\n", s.c.name, b->group, b->index, b->host,
                   on ? "drain, then disable" : "enable, then wait for UP:", steps[i].host, steps[i].front,
                   agent ? "" : " (no agent: config only)");
        }
        if (!ns)
            printf("no load balancer front has %s behind it\n", n == 1 ? "this node" : "these nodes");
        goto out;
    }
    for (int i = 0; i < nops; i++)
        if (op_apply(&s.c, &ops[i], &err) < 0)
            die("%s", err);

    memset(&r, 0, sizeof r);
    if (ns)
        printf("\n%s on the load balancers:\n", on ? "draining" : "back in service");
    /* maint: drain at runtime, then the config; ready: the config, then the runtime */
    if (on)
        for (int i = 0; i < ns; i++)
            lb_runtime(&s, &steps[i], "drain", timeout, &r);
    for (int i = 0; i < ns; i++) {
        int seen = 0;
        for (int k = 0; k < nlb; k++)
            seen |= lbs[k] == steps[i].lb;
        if (!seen) {
            lbs = xrealloc(lbs, sizeof(int) * (size_t)(nlb + 1));
            lbs[nlb++] = steps[i].lb;
        }
    }
    if (nlb) {
        apply_opts_t ao;
        memset(&ao, 0, sizeof ao);
        ao.store_dir = s.dir;
        ao.write = 1;
        ao.verbose = o->verbose;
        ao.record = s.j.n;
        ao.only = "front";
        apply_nodes(&s.c, lbs, nlb, &ao, &ar);
        /* after the runtime steps already in r */
        r.res = xrealloc(r.res, sizeof(op_t) * (size_t)(r.nres + ar.nres + 1));
        if (ar.nres) /* ar.res is NULL when nothing was applied */
            memcpy(r.res + r.nres, ar.res, sizeof(op_t) * (size_t)ar.nres);
        r.nres += ar.nres;
        r.nodes_changed += ar.nodes_changed;
        r.nodes_failed += ar.nodes_failed;
        free(ar.res);
    }
    if (!on)
        for (int i = 0; i < ns; i++)
            lb_runtime(&s, &steps[i], "ready", timeout, &r);
    if (r.nres) {
        char *msg = o->msg ? xstrdup(o->msg) : xasprintf("%s %s", on ? "maint" : "ready", o->args.v[1]);
        int id = journal_append(s.journal_path, &s.j, author(), "apply", msg, r.res, r.nres, &err);
        if (id < 0)
            die("%s", err);
        printf("\nwrote #%d: %d load balancer%s changed, %d step%s failed\n", id, r.nodes_changed,
               r.nodes_changed == 1 ? "" : "s", r.nodes_failed, r.nodes_failed == 1 ? "" : "s");
        free(msg);
    }
    if (r.nodes_failed)
        rc = 1;
    apply_result_free(&r);
out:
    for (int i = 0; i < ns; i++) {
        free(steps[i].front);
        free(steps[i].host);
    }
    free(steps);
    free(lbs);
    for (int i = 0; i < nops; i++)
        op_free(&ops[i]);
    free(ops);
    free(idx);
    store_close(&s);
    return rc;
}

/* ---- rolling apply ----
 *
 * The nodes with something to apply go in batches: the first --canary nodes,
 * then --rolling N at a time, with --pause T between batches. A node behind a
 * load balancer front is drained there at runtime before its batch and made
 * ready after it, which waits for the health check. A batch that fails stops
 * the rollout; the nodes not reached keep their changes pending. Each batch is
 * its own record in the log.
 */
static void result_merge(apply_result_t *into, apply_result_t *from)
{
    into->res = xrealloc(into->res, sizeof(op_t) * (size_t)(into->nres + from->nres + 1));
    memcpy(into->res + into->nres, from->res, sizeof(op_t) * (size_t)from->nres);
    into->nres += from->nres;
    into->nodes_changed += from->nodes_changed;
    into->nodes_failed += from->nodes_failed;
    free(from->res);
    memset(from, 0, sizeof *from);
}

static int in_maint(cluster_t *c, const node_t *nd)
{
    char *v = NULL, *orig = NULL, *err = NULL;
    int r = node_value(c, nd, "cnc.state", &v, &orig, &err) == 0 && !strcmp(v, "maint");
    free(v);
    free(orig);
    free(err);
    return r;
}

static int cmd_rolling(const opts_t *o, const char *cluster, int plan_only)
{
    store_t s;
    int *idx = NULL, n, *todo, nt = 0, rc = 0, pause = 0, timeout = 120, rec, nb, done = 0;
    int write = o->write && !plan_only, per = o->rolling ? o->rolling : 1;
    char *err = NULL;

    if (o->pause && (pause = parse_secs(o->pause)) < 0)
        die("--pause %s: seconds, or a number with s, m or h", o->pause);
    if (o->timeout && (timeout = parse_secs(o->timeout)) < 0)
        die("--timeout %s: seconds, or a number with s, m or h", o->timeout);
    store_open(&s, cluster, write);
    rec = s.j.n;
    n = pick_nodes(&s, o, &idx);
    todo = xcalloc((size_t)(n + 1), sizeof(int));
    for (int i = 0; i < n; i++) {
        int r0;
        if (node_pending(&s.c, &s.c.nodes[idx[i]], s.dir, &r0) != 0)
            todo[nt++] = idx[i];
    }
    if (!nt) {
        printf("every node is up to date\n");
        goto out;
    }
    /* batches: [canary], then per at a time */
    {
        int first = o->canary ? (o->canary < nt ? o->canary : nt) : (per < nt ? per : nt);
        nb = 1 + (nt - first + per - 1) / per;
        printf("%s %d node%s to record #%d in %d batch%s: %s%d at a time%s%s",
               write ? "rolling apply of" : "plan: rolling apply of", nt, nt == 1 ? "" : "s", rec, nb,
               nb == 1 ? "" : "es", o->canary ? "a canary first, then " : "", per,
               pause ? ", pausing " : "", pause ? o->pause : "");
        if (pause)
            printf(" between batches\n");
        else
            printf("\n");
        for (int b = 0, at = 0; b < nb; b++) {
            int len = b == 0 ? first : (nt - at < per ? nt - at : per);
            int *bi = todo + at;
            lbstep_t *steps = NULL;
            int ns = 0;
            apply_result_t r, part;
            apply_opts_t ao;

            memset(&r, 0, sizeof r);
            memset(&part, 0, sizeof part);
            printf("\nbatch %d/%d%s:", b + 1, nb, b == 0 && o->canary ? " (canary)" : "");
            for (int i = 0; i < len; i++)
                printf(" %s", s.c.nodes[bi[i]].host);
            printf("\n");
            if (!o->no_drain) {
                /* nodes already in maintenance stay out: no drain, no ready */
                int *live = xcalloc((size_t)(len + 1), sizeof(int)), nl = 0;
                for (int i = 0; i < len; i++)
                    if (!in_maint(&s.c, &s.c.nodes[bi[i]]))
                        live[nl++] = bi[i];
                ns = lb_steps(&s.c, live, nl, &steps, &err);
                free(live);
                if (ns < 0)
                    die("%s", err);
            }
            if (!write) {
                for (int i = 0; i < ns; i++) {
                    node_t *lb = &s.c.nodes[steps[i].lb];
                    printf("  drain %s on %s.%s[%d] %s front[%s], ready after\n", steps[i].host, s.c.name,
                           lb->group, lb->index, lb->host, steps[i].front);
                }
            }
            if (write) {
                int drained_ok = 1;
                rolling_quiet(&s, bi, len, 1);
                for (int i = 0; i < ns; i++)
                    if (lb_runtime(&s, &steps[i], "drain", timeout, &r) < 0)
                        drained_ok = 0;
                if (!drained_ok) {
                    printf("  a drain failed: this batch is not applied\n");
                    for (int i = 0; i < ns; i++)
                        lb_runtime(&s, &steps[i], "ready", timeout, &r);
                    rc = 1;
                }
                if (!rc) {
                    memset(&ao, 0, sizeof ao);
                    ao.store_dir = s.dir;
                    ao.write = 1;
                    ao.verbose = o->verbose;
                    ao.record = rec;
                    apply_nodes(&s.c, bi, len, &ao, &part);
                    result_merge(&r, &part);
                    for (int i = 0; i < ns; i++)
                        lb_runtime(&s, &steps[i], "ready", timeout, &r);
                    if (r.nodes_failed)
                        rc = 1;
                }
                if (r.nres) {
                    char *msg = o->msg ? xasprintf("%s (batch %d/%d)", o->msg, b + 1, nb)
                                       : xasprintf("rolling apply #%d, batch %d/%d", rec, b + 1, nb);
                    int id = journal_append(s.journal_path, &s.j, author(), "apply", msg, r.res, r.nres, &err);
                    if (id < 0)
                        die("%s", err);
                    printf("  wrote #%d: %d node%s changed, %d failed\n", id, r.nodes_changed,
                           r.nodes_changed == 1 ? "" : "s", r.nodes_failed);
                    free(msg);
                }
                rolling_quiet(&s, bi, len, 0);
            }
            apply_result_free(&r);
            for (int i = 0; i < ns; i++) {
                free(steps[i].front);
                free(steps[i].host);
            }
            free(steps);
            at += len;
            done = at;
            if (rc) {
                printf("\nstopped after batch %d/%d; not started:", b + 1, nb);
                for (int i = at; i < nt; i++)
                    printf(" %s", s.c.nodes[todo[i]].host);
                printf("%s\n", at < nt ? "" : " (none)");
                break;
            }
            if (write && pause && b + 1 < nb) {
                printf("  pausing %s before batch %d/%d (Ctrl-C stops here; the rest stays pending)\n", o->pause,
                       b + 2, nb);
                fflush(stdout);
                sleep((unsigned)pause);
            }
        }
    }
    if (!write) {
        apply_opts_t ao;
        apply_result_t r;
        memset(&ao, 0, sizeof ao);
        ao.store_dir = s.dir;
        ao.record = rec;
        ao.verbose = o->verbose;
        printf("\nthe changes:\n");
        apply_nodes(&s.c, todo, nt, &ao, &r);
        apply_result_free(&r);
        printf("\ndry run: add -i to roll it out\n");
    } else if (!rc) {
        printf("\nrolled out to %d node%s\n", done, done == 1 ? "" : "s");
    }
out:
    free(todo);
    free(idx);
    store_close(&s);
    return rc;
}

/* ---- agents ---- */

/* where agents reach the controller: the cluster setting cnc.controller, else this host */
static char *controller_addr(store_t *s)
{
    char *v = NULL, *orig = NULL, *err = NULL, host[256];
    if (level_value(&s->c, NULL, "cnc.controller", &v, &orig, &err) == 0) {
        free(orig);
        return v;
    }
    free(err);
    if (gethostname(host, sizeof host) < 0)
        snprintf(host, sizeof host, "localhost");
    host[sizeof host - 1] = 0;
    return xasprintf("%s:%d", host, CNC_PORT);
}

/* a one-time enrollment token for node G[I], and the line to run on HOST */
static void print_token(store_t *s, const char *group, int index, const char *host)
{
    char *err = NULL, *addr, tok[81];
    uint8_t priv[32], pub[32], id[8], psk[32];
    int ttl = TOKEN_TTL;
    const char *e = getenv("CNC_TOKEN_TTL");

    if (e && is_int(e) && atoi(e) > 0)
        ttl = atoi(e);
    if (controller_key(s->dir, priv, pub, 1, &err) < 0 || token_create(s->dir, group, index, ttl, id, psk, &err) < 0)
        die("%s", err);
    token_format(id, psk, tok);
    addr = controller_addr(s);
    printf("\non %s, as root, within %d minute%s (the token works once):\n\n  cncd enroll %s %s\n", host,
           (ttl + 59) / 60, (ttl + 59) / 60 == 1 ? "" : "s", addr, tok);
    memset(tok, 0, sizeof tok);
    memset(psk, 0, sizeof psk);
    memset(priv, 0, sizeof priv);
    free(addr);
}

static int cmd_enroll(const opts_t *o, const char *cluster)
{
    store_t s;
    group_t *g;
    node_t *nd = NULL;
    const char *host;
    uint8_t old[32];
    int index;

    if (o->args.n < 3)
        die("usage: cnc enroll GROUP HOST [--role A,B] [-i]");
    store_open(&s, cluster, o->write);
    g = find_group(&s.c, o->args.v[1]);
    host = o->args.v[2];
    if (!g)
        die("no group %s", o->args.v[1]);
    for (int i = 0; i < s.c.nnodes; i++)
        if (!strcmp(s.c.nodes[i].host, host)) {
            nd = &s.c.nodes[i];
            if (strcmp(nd->group, g->name))
                die("host %s is %s[%d], not in group %s", host, nd->group, nd->index, g->name);
        }
    if (nd) {
        index = nd->index;
        printf("%s.%s[%d] %s is already a node\n", s.c.name, nd->group, nd->index, nd->host);
        if (agent_key(s.dir, nd->group, nd->index, old) == 0)
            printf("its agent is enrolled; enrolling again replaces that key (new hardware, reinstall)\n");
        if (!o->write) {
            printf("\ndry run: add -i to make a one-time enrollment token\n");
            store_close(&s);
            return 0;
        }
    } else {
        op_t op = node_add_op(&s, o, g, host);
        index = atoi(op.f[1]);
        commit(&s, o, "changeset", &op, 1);
        op_free(&op);
        if (!o->write) {
            printf("with -i, also a one-time enrollment token for it\n");
            store_close(&s);
            return 0;
        }
    }
    print_token(&s, g->name, index, host);
    store_close(&s);
    return 0;
}

static node_t *one_node(store_t *s, const char *spec)
{
    addr_t a;
    int *idx = NULL, n;
    char *err = NULL;
    node_t *nd;
    if (addr_parse(&s->c, spec, &a, &err) < 0)
        die("%s", err);
    n = addr_nodes(&s->c, &a, &idx, &err);
    if (n < 0)
        die("%s", err);
    if (n != 1 || *a.path)
        die("%s: name one node, like app[2] or app[host1]", spec);
    nd = &s->c.nodes[idx[0]];
    addr_free(&a);
    free(idx);
    return nd;
}

static int cmd_revoke(const opts_t *o, const char *cluster)
{
    store_t s;
    node_t *nd;
    uint8_t k[32];
    char kh[65], *name, *detail, *path;
    op_t op;
    int rc;

    if (o->args.n < 2)
        die("usage: cnc revoke NODE [-i]");
    store_open(&s, cluster, o->write);
    nd = one_node(&s, o->args.v[1]);
    if (agent_key(s.dir, nd->group, nd->index, k) < 0)
        die("%s[%d] has no enrolled agent", nd->group, nd->index);
    hex_encode(k, 32, kh);
    name = xasprintf("%s[%d]", nd->group, nd->index);
    detail = xasprintf("key %.16s", kh);
    op = op_make("res", 3, name, "revoked", detail);
    rc = commit(&s, o, "revoke", &op, 1);
    if (o->write) {
        path = agent_file(s.dir, nd->group, nd->index, "pub");
        if (unlink(path) < 0)
            die("cannot remove %s: %s", path, strerror(errno));
        free(path);
    }
    op_free(&op);
    free(name);
    free(detail);
    store_close(&s);
    return rc;
}

/* ---- hardware changes ---- */

/* the node-level value stored at G[I].PATH, or NULL */
static char *node_stored(store_t *s, const node_t *nd, const char *path)
{
    char *key = xasprintf("%s[%d].%s", nd->group, nd->index, path), *v;
    stored_value(s, key, &v);
    free(key);
    return v;
}

static int cmd_replace(const opts_t *o, const char *cluster)
{
    store_t s;
    node_t *nd;
    group_t *g;
    op_t *ops = NULL;
    int nops = 0, rc;
    char *name, *msg, *hn, *v = NULL, *orig = NULL, *err = NULL, *oldhost;
    opts_t o2 = *o;
    strv_t bound = {0};

    if (o->args.n < 2 || !o->with)
        die("usage: cnc replace NODE --with HOST [-i]");
    store_open(&s, cluster, o->write);
    nd = one_node(&s, o->args.v[1]);
    g = find_group(&s.c, nd->group);
    if (!strcmp(nd->host, o->with))
        die("%s[%d] is already %s", nd->group, nd->index, o->with);
    for (int i = 0; i < s.c.nnodes; i++)
        if (!strcmp(s.c.nodes[i].host, o->with))
            die("host %s is already %s[%d]", o->with, s.c.nodes[i].group, s.c.nodes[i].index);
    if (is_int(o->with) || (g && strv_find(&g->roles, o->with) >= 0) || strpbrk(o->with, " \t[].=\"'"))
        die("%s cannot be a host name here (an index, a role, or a character addresses use)", o->with);
    name = xasprintf("%s[%d]", nd->group, nd->index);
    oldhost = xstrdup(nd->host);

    ops = xrealloc(ops, sizeof(op_t) * 3);
    ops[nops++] = op_make("host", 3, name, nd->host, o->with);
    /* a hostname that was the old host's name follows it */
    hn = node_stored(&s, nd, "hostname");
    if (hn && !strcmp(hn, nd->host)) {
        char *key = xasprintf("%s.hostname", name);
        add_set(&s, key, o->with, 0, &ops, &nops);
        free(key);
    }
    free(hn);
    /* out of its load balancers until it is set up: cnc ready brings it back */
    if (!(node_value(&s.c, nd, "cnc.state", &v, &orig, &err) == 0 && !strcmp(v, "maint"))) {
        char *key = xasprintf("%s.cnc.state", name);
        add_set(&s, key, "maint", 0, &ops, &nops);
        free(key);
    }
    free(v);
    free(orig);
    free(err);
    err = NULL;
    /* purposes bound by MAC: the new hardware has other NICs */
    {
        kvlist_t st;
        if (node_state(&s.c, nd, &st, &err) < 0)
            die("%s", err);
        for (int i = 0; i < st.n; i++) {
            const char *p = st.v[i].path;
            size_t pl = strlen(p);
            if (!strncmp(p, "net.", 4) && pl > 8 && !strcmp(p + pl - 4, ".mac"))
                strv_push(&bound, xstrndup(p, pl - 4));
        }
        kvlist_free(&st);
    }

    msg = xasprintf("replace %s %s with %s", name, nd->host, o->with);
    if (!o->msg)
        o2.msg = msg;
    rc = commit(&s, &o2, "replace", ops, nops);
    if (!o->write) {
        printf("with -i, also: forget %s's agent key, facts and what was applied to it,\n"
               "and print a one-time enrollment token for %s\n", oldhost, o->with);
    } else {
        const char *ext[] = {"pub", "facts", "seen"};
        char *p;
        for (int i = 0; i < 3; i++) {
            p = agent_file(s.dir, nd->group, nd->index, ext[i]);
            if (unlink(p) < 0 && errno != ENOENT)
                die("cannot remove %s: %s", p, strerror(errno));
            free(p);
        }
        /* nothing is applied to the new host yet: the next apply writes the full config,
         * and its files start their versions over */
        p = xasprintf("%s/nodes/%s.%d.applied", s.dir, nd->group, nd->index);
        if (unlink(p) < 0 && errno != ENOENT)
            die("cannot remove %s: %s", p, strerror(errno));
        free(p);
        p = xasprintf("%s/nodes/%s.%d.versions", s.dir, nd->group, nd->index);
        if (unlink(p) < 0 && errno != ENOENT)
            die("cannot remove %s: %s", p, strerror(errno));
        free(p);
        /* the balancers drop the old server line and get the new one, disabled */
        {
            lbstep_t *steps = NULL;
            int ns, *lbs = NULL, nlb = 0, self = (int)(nd - s.c.nodes);
            for (int i = 0; i < nops; i++)
                if (op_apply(&s.c, &ops[i], &err) < 0)
                    die("%s", err);
            ns = lb_steps(&s.c, &self, 1, &steps, &err);
            if (ns < 0)
                die("%s", err);
            for (int i = 0; i < ns; i++) {
                int seen = 0;
                for (int k = 0; k < nlb; k++)
                    seen |= lbs[k] == steps[i].lb;
                if (!seen) {
                    lbs = xrealloc(lbs, sizeof(int) * (size_t)(nlb + 1));
                    lbs[nlb++] = steps[i].lb;
                }
                free(steps[i].front);
                free(steps[i].host);
            }
            free(steps);
            if (nlb) {
                apply_opts_t ao;
                apply_result_t r;
                memset(&ao, 0, sizeof ao);
                ao.store_dir = s.dir;
                ao.write = 1;
                ao.record = s.j.n;
                ao.only = "front";
                printf("\non the load balancers:\n");
                apply_nodes(&s.c, lbs, nlb, &ao, &r);
                if (r.nres) {
                    int id = journal_append(s.journal_path, &s.j, author(), "apply", msg, r.res, r.nres, &err);
                    if (id < 0)
                        die("%s", err);
                    printf("wrote #%d\n", id);
                }
                if (r.nodes_failed)
                    rc = 1;
                apply_result_free(&r);
            }
            free(lbs);
        }
        print_token(&s, nd->group, nd->index, o->with);
        printf("\nthen:\n");
        for (int i = 0; i < bound.n; i++)
            printf("  cnc bind %s.%s          bound to the old NIC's MAC: lists the new NICs, then bind one\n",
                   name, bound.v[i]);
        printf("  cnc apply %s -i         the full config\n", name);
        printf("  cnc ready %s -i         back into its load balancers\n", name);
    }
    for (int i = 0; i < nops; i++)
        op_free(&ops[i]);
    free(ops);
    strv_free(&bound);
    free(msg);
    free(name);
    free(oldhost);
    store_close(&s);
    return rc;
}

static int is_mac(const char *s)
{
    if (strlen(s) != 17)
        return 0;
    for (int i = 0; i < 17; i++)
        if (i % 3 == 2 ? s[i] != ':' : !strchr("0123456789abcdefABCDEF", s[i]))
            return 0;
    return 1;
}

static int cmd_bind(const opts_t *o, const char *cluster)
{
    store_t s;
    addr_t a;
    node_t *nd;
    int *idx = NULL, n, rc = 0, nops = 0;
    char *err = NULL, *purpose, *name;
    kvlist_t st;
    strv_t devs = {0}, macs = {0};
    op_t *ops = NULL;

    if (o->args.n < 2)
        die("usage: cnc bind NODE.net.PURPOSE [MAC|DEV] [-i]");
    store_open(&s, cluster, o->write);
    if (addr_parse(&s.c, o->args.v[1], &a, &err) < 0)
        die("%s", err);
    if (strncmp(a.path, "net.", 4) || !a.path[4] || strchr(a.path + 4, '.'))
        die("%s: name a node's network purpose, like app[2].net.vpc", o->args.v[1]);
    n = addr_nodes(&s.c, &a, &idx, &err);
    if (n < 0)
        die("%s", err);
    if (n != 1)
        die("%s: name one node", o->args.v[1]);
    nd = &s.c.nodes[idx[0]];
    purpose = xstrdup(a.path + 4);
    name = xasprintf("%s[%d]", nd->group, nd->index);
    addr_free(&a);
    free(idx);

    /* the NICs the agent reported: hw.nic.<dev>.mac */
    if (node_state(&s.c, nd, &st, &err) < 0)
        die("%s", err);
    for (int i = 0; i < st.n; i++) {
        const char *p = st.v[i].path;
        size_t pl = strlen(p);
        if (!strncmp(p, "hw.nic.", 7) && pl > 11 && !strcmp(p + pl - 4, ".mac")) {
            strv_push(&devs, xstrndup(p + 7, pl - 11));
            strv_push(&macs, xstrdup(st.v[i].value));
        }
    }

    if (o->args.n < 3) {
        /* the NICs, and which purpose each is bound to */
        printf("%s.%s %s, net.%s:\n", s.c.name, name, nd->host, purpose);
        if (!devs.n)
            printf("  no NICs reported (the agent reports hw.nic.<dev>.mac once it is enrolled)\n");
        for (int i = 0; i < devs.n; i++) {
            sb_t b = {0};
            for (int k = 0; k < st.n; k++) {
                const char *p = st.v[k].path;
                size_t pl = strlen(p);
                if (strncmp(p, "net.", 4))
                    continue;
                if ((pl > 4 && !strcmp(p + pl - 4, ".mac") && !strcasecmp(st.v[k].value, macs.v[i])) ||
                    (pl > 4 && !strcmp(p + pl - 4, ".dev") && !strcmp(st.v[k].value, devs.v[i])))
                    sb_addf(&b, "%s%.*s", b.len ? ", " : "", (int)(pl - 4), p);
            }
            printf("  %-12s %s  %s\n", devs.v[i], macs.v[i], b.len ? b.s : "unbound");
            sb_free(&b);
        }
        goto out;
    }

    {
        const char *val = o->args.v[2];
        int mac = is_mac(val), known = 0;
        char *key, *old;
        for (int i = 0; i < devs.n; i++)
            if (mac ? !strcasecmp(macs.v[i], val) : !strcmp(devs.v[i], val))
                known = 1;
        if (devs.n && !known && !o->force)
            die("%s reported no NIC %s (cnc bind %s.net.%s lists them; --force binds it anyway)", name, val, name,
                purpose);
        if (!devs.n)
            fprintf(stderr, "cnc: %s reported no NICs yet; %s is not checked\n", name, val);
        /* one NIC, one purpose: by its name or its MAC */
        {
            const char *vdev = mac ? NULL : val, *vmac = mac ? val : NULL;
            for (int i = 0; i < devs.n; i++)
                if (mac ? !strcasecmp(macs.v[i], val) : !strcmp(devs.v[i], val)) {
                    vdev = devs.v[i];
                    vmac = macs.v[i];
                }
            for (int k = 0; k < st.n; k++) {
                const char *p = st.v[k].path;
                size_t pl = strlen(p), ppl = strlen(purpose);
                if (strncmp(p, "net.", 4) || pl < 8 || (!strncmp(p + 4, purpose, ppl) && p[4 + ppl] == '.'))
                    continue;
                if ((vmac && !strcmp(p + pl - 4, ".mac") && !strcasecmp(st.v[k].value, vmac)) ||
                    (vdev && !strcmp(p + pl - 4, ".dev") && !strcmp(st.v[k].value, vdev)))
                    die("%s is already bound to %.*s on %s", val, (int)(pl - 4), p, name);
            }
        }
        key = xasprintf("%s.net.%s.%s", name, purpose, mac ? "mac" : "dev");
        add_set(&s, key, val, 0, &ops, &nops);
        free(key);
        /* the other way of binding goes, so only one says which NIC */
        key = xasprintf("net.%s.%s", purpose, mac ? "dev" : "mac");
        old = node_stored(&s, nd, key);
        free(key);
        if (old) {
            key = xasprintf("%s.net.%s.%s", name, purpose, mac ? "dev" : "mac");
            add_rm(&s, key, 0, &ops, &nops);
            free(key);
            free(old);
        }
        if (!nops) {
            printf("%s.net.%s is already bound to %s\n", name, purpose, val);
        } else {
            opts_t o2 = *o;
            char *msg = xasprintf("bind %s.net.%s to %s", name, purpose, val);
            if (!o->msg)
                o2.msg = msg;
            rc = commit(&s, &o2, "changeset", ops, nops);
            free(msg);
            if (o->write)
                printf("cnc apply %s -i writes the network config for it\n", name);
        }
    }
out:
    for (int i = 0; i < nops; i++)
        op_free(&ops[i]);
    free(ops);
    kvlist_free(&st);
    strv_free(&devs);
    strv_free(&macs);
    free(purpose);
    free(name);
    store_close(&s);
    return rc;
}

/* ---- the event log: what cnc serve saw ---- */

typedef struct {
    const char *filter; /* node G[I], peer address, or NULL */
    int failed;
    time_t since;
    strv_t peers;       /* failed: addresses, without the port */
    int *counts;
    int json;           /* -o json: into js, or a line per event when following */
    sb_t js;
} logs_t;

static int logs_line(logs_t *l, char *line, int print)
{
    char *f[4], *p = line, when[32];
    int n = 0;
    while (n < 4) {
        f[n++] = p;
        p = n < 4 ? strchr(p, '\t') : NULL;
        if (!p)
            break;
        *p++ = 0;
    }
    if (n < 4)
        return 0;
    f[3][strcspn(f[3], "\n")] = 0;
    if (l->failed && strcmp(f[2], "fail"))
        return 0;
    if (l->filter) {
        /* by who it was (peer or node), or a node named in what happened */
        size_t fl = strlen(l->filter);
        const char *m = strstr(f[3], l->filter);
        int who = !strncmp(f[1], l->filter, fl) && (!f[1][fl] || strchr(":[.", f[1][fl]));
        int what = m && (m == f[3] || !isalnum((unsigned char)m[-1])) && !isalnum((unsigned char)m[fl]) &&
                   m[fl] != '[';
        if (!who && !what)
            return 0;
    }
    if (l->since) {
        struct tm tm;
        memset(&tm, 0, sizeof tm);
        if (sscanf(f[0], "%d-%d-%dT%d:%d:%dZ", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min,
                   &tm.tm_sec) == 6) {
            tm.tm_year -= 1900;
            tm.tm_mon -= 1;
            if (timegm(&tm) < l->since)
                return 0;
        }
    }
    if (print && l->json) {
        const char *st = !strcmp(f[2], "fail") ? "failed" : "ok";
        if (l->json == 2)
            json_line(4, "time", f[0], "who", f[1], "status", st, "event", f[3]);
        else
            json_obj(&l->js, 4, "time", f[0], "who", f[1], "status", st, "event", f[3]);
    } else if (print) {
        int bad = !strcmp(f[2], "fail");
        printf("%s[%s]%s %s[%s]%s %s%s%s\n", col(C_DIM), local_time(f[0], when), col(C_RESET), col(C_USER), f[1],
               col(C_RESET), bad ? col(C_FAIL) : "", f[3], bad ? col(C_RESET) : "");
    }
    if (!strcmp(f[2], "fail")) {
        char *addr = xstrndup(f[1], strcspn(f[1], strchr(f[1], '[') ? "" : ":"));
        int k = strv_find(&l->peers, addr);
        if (k < 0) {
            strv_push(&l->peers, addr);
            l->counts = xrealloc(l->counts, sizeof(int) * (size_t)l->peers.n);
            l->counts[l->peers.n - 1] = 1;
        } else {
            free(addr);
            l->counts[k]++;
        }
    }
    return 1;
}

static void logs_file(logs_t *l, const char *path)
{
    FILE *f = fopen(path, "r");
    char *line = NULL;
    size_t cap = 0;
    if (!f)
        return;
    while (getline(&line, &cap, f) > 0)
        logs_line(l, line, 1);
    free(line);
    fclose(f);
}

static int cmd_logs(const opts_t *o, const char *cluster)
{
    store_t s;
    logs_t l;
    char *path, *old;

    memset(&l, 0, sizeof l);
    store_open(&s, cluster, 0);
    if (o->args.n >= 2) {
        /* a node by any of its names gives G[I]; anything else is a peer address */
        addr_t a;
        int *idx = NULL, n;
        char *err = NULL;
        l.filter = o->args.v[1];
        for (int i = 0; i < s.c.nnodes; i++)
            if (!strcmp(s.c.nodes[i].host, o->args.v[1]))
                l.filter = xasprintf("%s[%d]", s.c.nodes[i].group, s.c.nodes[i].index);
        if (l.filter == o->args.v[1] && addr_parse(&s.c, o->args.v[1], &a, &err) == 0) {
            if (!*a.path && (n = addr_nodes(&s.c, &a, &idx, &err)) == 1) {
                node_t *nd = &s.c.nodes[idx[0]];
                l.filter = xasprintf("%s[%d]", nd->group, nd->index);
            }
            addr_free(&a);
            free(idx);
        }
        free(err);
    }
    l.failed = o->failed;
    if (o->since) {
        int secs = parse_secs(o->since);
        if (secs < 0)
            die("--since %s: seconds, or a number with s, m or h", o->since);
        l.since = time(NULL) - secs;
    }
    path = xasprintf("%s/events", s.dir);
    old = xasprintf("%s.1", path);
    /* following, JSON is a stream: one object per line */
    l.json = o->json ? (o->follow ? 2 : 1) : 0;
    logs_file(&l, old);
    logs_file(&l, path);
    if (l.json == 1)
        json_end(&l.js);
    if (o->follow) {
        /* what comes after, across a move to events.1 */
        struct stat st;
        FILE *f = fopen(path, "r");
        ino_t ino = 0;
        char *line = NULL;
        size_t cap = 0;
        if (f) {
            fseek(f, 0, SEEK_END);
            fstat(fileno(f), &st);
            ino = st.st_ino;
        }
        fflush(stdout);
        for (;;) {
            if (f) {
                clearerr(f);
                while (getline(&line, &cap, f) > 0)
                    logs_line(&l, line, 1);
                fflush(stdout);
            }
            usleep(300 * 1000);
            if (stat(path, &st) == 0 && (!f || st.st_ino != ino)) {
                if (f) {
                    clearerr(f);
                    while (getline(&line, &cap, f) > 0)
                        logs_line(&l, line, 1);
                    fclose(f);
                }
                f = fopen(path, "r");
                ino = st.st_ino;
            }
        }
    }
    if (l.failed && l.peers.n && !l.json) {
        printf("\nfailed, by peer:\n");
        for (int pass = 0; pass < l.peers.n; pass++) {
            int best = -1;
            for (int k = 0; k < l.peers.n; k++)
                if (l.counts[k] >= 0 && (best < 0 || l.counts[k] > l.counts[best]))
                    best = k;
            printf("  %-40s %d\n", l.peers.v[best], l.counts[best]);
            l.counts[best] = -1;
        }
    }
    if (l.filter && l.filter != o->args.v[1])
        free((char *)l.filter);
    strv_free(&l.peers);
    free(l.counts);
    free(path);
    free(old);
    store_close(&s);
    return 0;
}

/* ---- config file versions ---- */

static int cmd_versions(const opts_t *o, const char *cluster)
{
    store_t s;
    int *idx = NULL, n;
    char when[32];

    sb_t js = {0};

    store_open(&s, cluster, 0);
    n = pick_nodes(&s, o, &idx);
    for (int i = 0; i < n; i++) {
        node_t *nd = &s.c.nodes[idx[i]];
        fver_t *v;
        int nv = versions_load(s.dir, nd, &v);
        strv_t seen = {0};
        char *nn;
        if (!nv)
            continue;
        nn = xasprintf("%s.%s[%d]", s.c.name, nd->group, nd->index);
        if (!o->json)
            printf("%s%s%s %s\n", col(C_ADDR), nn, col(C_RESET), nd->host);
        /* the current version of each file; with -v every version */
        for (int k = nv - 1; k >= 0; k--) {
            int first = strv_find(&seen, v[k].path) < 0;
            if (!first && !o->verbose)
                continue;
            if (first)
                strv_push(&seen, xstrdup(v[k].path));
        }
        for (int f = 0; f < seen.n; f++)
            for (int k = nv - 1; k >= 0; k--) {
                if (strcmp(v[k].path, seen.v[f]))
                    continue;
                if (o->json) {
                    char rec[24];
                    json_obj(&js, 7, "node", nn, "host", nd->host, "path", v[k].path, "version", v[k].version,
                             "sha256", strcmp(v[k].sha, "-") ? v[k].sha : NULL, "record", json_num(rec, v[k].record),
                             "time", v[k].time);
                } else
                printf("  %-40s %s%-8s%s #%-5d %s%s%s%s\n", v[k].path, col(C_NEW), v[k].version, col(C_RESET),
                       v[k].record, col(C_DIM), local_time(v[k].time, when), col(C_RESET),
                       strcmp(v[k].sha, "-") ? "" : "  removed");
                if (!o->verbose)
                    break;
            }
        strv_free(&seen);
        versions_free(v, nv);
        free(nn);
    }
    if (o->json)
        json_end(&js);
    free(idx);
    store_close(&s);
    return 0;
}

static int cmd_diff(const opts_t *o, const char *cluster)
{
    store_t s;
    node_t *nd;
    fver_t *v;
    int nv, a = -1, b = -1, rc = 0;
    char *pa, *pb, *cmd;
    FILE *p;
    char *line = NULL;
    size_t cap = 0;

    if (o->args.n < 4)
        die("usage: cnc diff NODE FILE VERSION [VERSION]   (the second defaults to the current one)");
    store_open(&s, cluster, 0);
    nd = one_node(&s, o->args.v[1]);
    nv = versions_load(s.dir, nd, &v);
    for (int k = 0; k < nv; k++) {
        if (strcmp(v[k].path, o->args.v[2]))
            continue;
        if (!strcmp(v[k].version, o->args.v[3]))
            a = k;
        if (o->args.n >= 5 ? !strcmp(v[k].version, o->args.v[4]) : 1)
            b = k;
    }
    if (a < 0)
        die("%s on %s[%d] has no version %s (cnc versions %s[%d] -v)", o->args.v[2], nd->group, nd->index,
            o->args.v[3], nd->group, nd->index);
    if (b < 0)
        die("%s on %s[%d] has no version %s", o->args.v[2], nd->group, nd->index, o->args.v[4]);
    pa = strcmp(v[a].sha, "-") ? blob_path(s.dir, v[a].sha) : xstrdup("/dev/null");
    pb = strcmp(v[b].sha, "-") ? blob_path(s.dir, v[b].sha) : xstrdup("/dev/null");
    cmd = xasprintf("diff -u --label '%s %s' --label '%s %s' '%s' '%s'", v[a].path, v[a].version, v[b].path,
                    v[b].version, pa, pb);
    fflush(stdout);
    p = popen(cmd, "r");
    if (!p)
        die("cannot run diff: %s", strerror(errno));
    while (getline(&line, &cap, p) > 0) {
        int c = !strncmp(line, "+++", 3) || !strncmp(line, "---", 3) ? C_BOLD
                : line[0] == '+'                                     ? C_NEW
                : line[0] == '-'                                     ? C_OLD
                : !strncmp(line, "@@", 2)                            ? C_USER
                                                                     : -1;
        line[strcspn(line, "\n")] = 0;
        printf("%s%s%s\n", col(c), line, c >= 0 ? col(C_RESET) : "");
    }
    rc = pclose(p);
    rc = WIFEXITED(rc) && WEXITSTATUS(rc) <= 1 ? 0 : 1;
    free(line);
    free(cmd);
    free(pa);
    free(pb);
    versions_free(v, nv);
    store_close(&s);
    return rc;
}

/* ---- drift ---- */

/* diff -u between a stored version and the node's content now */
static void print_drift_diff(const char *store, const drift_t *d)
{
    char *bp = blob_path(store, d->sha), tmp[] = "/tmp/cnc-drift-XXXXXX", *cmd, *line = NULL;
    int fd = mkstemp(tmp);
    size_t cap = 0;
    FILE *p;
    if (fd < 0) {
        free(bp);
        return;
    }
    if (d->now && write(fd, d->now, d->now_len) < 0) {
        /* shown as empty */
    }
    close(fd);
    cmd = xasprintf("diff -u --label '%s %s' --label '%s on the node' '%s' '%s'", d->path, d->version, d->path, bp,
                    d->now ? tmp : "/dev/null");
    fflush(stdout);
    p = popen(cmd, "r");
    while (p && getline(&line, &cap, p) > 0) {
        int c = !strncmp(line, "+++", 3) || !strncmp(line, "---", 3) ? C_BOLD
                : line[0] == '+'                                     ? C_NEW
                : line[0] == '-'                                     ? C_OLD
                : !strncmp(line, "@@", 2)                            ? C_USER
                                                                     : -1;
        line[strcspn(line, "\n")] = 0;
        printf("    %s%s%s\n", col(c), line, c >= 0 ? col(C_RESET) : "");
    }
    if (p)
        pclose(p);
    unlink(tmp);
    free(line);
    free(cmd);
    free(bp);
}

static int cmd_drift(const opts_t *o, const char *cluster)
{
    store_t s;
    int rc = 0;
    const char *sub = o->args.n >= 2 ? o->args.v[1] : "";

    if (!strcmp(sub, "adopt") || !strcmp(sub, "revert")) {
        int revert = !strcmp(sub, "revert");
        node_t *nd;
        drift_t *d;
        int n, at = -1;
        char *err = NULL, *detail = NULL;
        if (o->args.n < 4)
            die("usage: cnc drift %s NODE FILE [-i]", sub);
        store_open(&s, cluster, o->write);
        nd = one_node(&s, o->args.v[2]);
        n = drift_check(s.dir, nd, &d, &err);
        if (n < 0)
            die("%s[%d]: %s", nd->group, nd->index, err);
        for (int i = 0; i < n; i++)
            if (!strcmp(d[i].path, o->args.v[3]))
                at = i;
        if (at < 0)
            die("cnc wrote no %s on %s[%d] (cnc versions %s[%d])", o->args.v[3], nd->group, nd->index, nd->group,
                nd->index);
        if (!strcmp(d[at].state, "ok")) {
            printf("%s on %s[%d] is as cnc wrote it (%s): nothing to %s\n", d[at].path, nd->group, nd->index,
                   d[at].version, sub);
            drift_free(d, n);
            store_close(&s);
            return 0;
        }
        print_drift_diff(s.dir, &d[at]);
        if (!o->write) {
            printf("\n%s: %s\ndry run: add -i to do it\n", sub,
                   revert ? "cnc's last version goes back to the node, and what makes it take effect runs"
                          : "the node's content becomes the next version (cnc keeps it from now on)");
        } else if (drift_fix(s.dir, nd, d[at].path, revert, s.j.n, &detail) < 0) {
            fprintf(stderr, "%s: %s\n", prog_name, detail);
            rc = 1;
        } else {
            char *name = xasprintf("%s[%d]", nd->group, nd->index);
            op_t op = op_make("res", 3, name, revert ? "reverted" : "adopted", detail);
            char *msg = xasprintf("drift %s %s %s", sub, name, d[at].path);
            int id = journal_append(s.journal_path, &s.j, author(), "drift", o->msg ? o->msg : msg, &op, 1, &err);
            if (id < 0)
                die("%s", err);
            printf("\n%s %s\nwrote %s#%d%s\n", revert ? "reverted" : "adopted", detail, col(C_ID), id, col(C_RESET));
            op_free(&op);
            free(msg);
            free(name);
        }
        free(detail);
        drift_free(d, n);
        store_close(&s);
        return rc;
    }

    {
        int *idx = NULL, n, any = 0;
        opts_t o2 = *o;
        sb_t js = {0};
        store_open(&s, cluster, 0);
        n = pick_nodes(&s, &o2, &idx);
        for (int i = 0; i < n; i++) {
            node_t *nd = &s.c.nodes[idx[i]];
            drift_t *d;
            char *err = NULL;
            int nd_n = drift_check(s.dir, nd, &d, &err), shown = 0;
            if (nd_n < 0 && o->json) {
                char *nn = xasprintf("%s.%s[%d]", s.c.name, nd->group, nd->index);
                json_obj(&js, 6, "node", nn, "host", nd->host, "path", NULL, "version", NULL, "state", "unknown",
                         "error", err);
                free(nn);
                free(err);
                rc = 1;
                continue;
            }
            if (nd_n < 0) {
                printf("%s%s.%s[%d]%s %s: %scannot check: %s%s\n", col(C_ADDR), s.c.name, nd->group, nd->index,
                       col(C_RESET), nd->host, col(C_FAIL), err, col(C_RESET));
                free(err);
                rc = 1;
                continue;
            }
            for (int k = 0; k < nd_n; k++) {
                if (o->json) {
                    /* every file cnc wrote, ok ones too */
                    char *nn = xasprintf("%s.%s[%d]", s.c.name, nd->group, nd->index);
                    json_obj(&js, 5, "node", nn, "host", nd->host, "path", d[k].path, "version", d[k].version,
                             "state", d[k].state);
                    free(nn);
                    any |= strcmp(d[k].state, "ok") != 0;
                    continue;
                }
                if (!strcmp(d[k].state, "ok"))
                    continue;
                if (!shown++)
                    printf("%s%s.%s[%d]%s %s\n", col(C_ADDR), s.c.name, nd->group, nd->index, col(C_RESET), nd->host);
                printf("  %-40s %s  %s%s on the node%s\n", d[k].path, d[k].version, col(C_WARN),
                       !strcmp(d[k].state, "missing") ? "missing" : "changed", col(C_RESET));
                if (o->verbose)
                    print_drift_diff(s.dir, &d[k]);
                any = 1;
            }
            drift_free(d, nd_n);
        }
        if (o->json) {
            json_end(&js);
            if (any)
                rc = 1;
        } else if (!any && !rc)
            printf("no drift: every file cnc wrote is as it wrote it\n");
        else if (any) {
            printf("\ncnc drift adopt NODE FILE -i keeps the node's file; cnc drift revert NODE FILE -i puts cnc's back\n");
            rc = 1;
        }
        free(idx);
        store_close(&s);
        return rc;
    }
}

/* ---- log analysis ---- */

/* the log sources each node has: its logs.source settings and what its layers bring */
static int analyse_sources(const opts_t *o, const char *cluster)
{
    store_t s;
    int *idx = NULL, n;
    opts_t o2 = *o;
    sb_t js = {0};

    /* "analyse sources NODES": the nodes are the third word */
    o2.args.v = o->args.v + 1;
    o2.args.n = o->args.n - 1;
    store_open(&s, cluster, 0);
    n = pick_nodes(&s, &o2, &idx);
    for (int i = 0; i < n; i++) {
        node_t *nd = &s.c.nodes[idx[i]];
        kvlist_t st;
        logsrc_t *src;
        char *err = NULL, *name = xasprintf("%s.%s[%d]", s.c.name, nd->group, nd->index);
        int ns;
        if (node_state(&s.c, nd, &st, &err) < 0)
            die("%s", err);
        ns = logsrc_list(&st, &src);
        if (!o->json)
            printf("%s%s%s %s%s\n", col(C_ADDR), name, col(C_RESET), nd->host, ns ? "" : ": no log sources");
        for (int k = 0; k < ns; k++) {
            char *target = logsrc_target(&src[k]);
            if (o->json)
                json_obj(&js, 9, "node", name, "host", nd->host, "source", src[k].name, "read", target, "format",
                         src[k].format ? src[k].format : "auto", "service", src[k].service, "tz", src[k].tz,
                         "redact", src[k].redact, "from_layer", src[k].from_layer ? "\001true" : "\001false");
            else
                printf("  %-16s %-40s %-10s %s%s%s\n", src[k].name, target, src[k].format ? src[k].format : "auto",
                       col(C_DIM), src[k].from_layer ? "from its layer" : "set", col(C_RESET));
            free(target);
        }
        logsrc_free(src, ns);
        kvlist_free(&st);
        free(name);
    }
    if (o->json)
        json_end(&js);
    free(idx);
    store_close(&s);
    return 0;
}

/* ---- pulling logs and analysis sessions ---- */

/* 500ms, 30s, 15m, 2h, 1d */
static int parse_dur(const char *s, int64_t *ms)
{
    char *end;
    double v = strtod(s, &end);
    if (end == s || v <= 0)
        return -1;
    if (!strcmp(end, "ms"))
        *ms = (int64_t)v;
    else if (!strcmp(end, "s") || !*end)
        *ms = (int64_t)(v * 1000);
    else if (!strcmp(end, "m"))
        *ms = (int64_t)(v * 60000);
    else if (!strcmp(end, "h"))
        *ms = (int64_t)(v * 3600000);
    else if (!strcmp(end, "d"))
        *ms = (int64_t)(v * 86400000);
    else
        return -1;
    return *ms > 0 ? 0 : -1;
}

/* what log_when takes, or a time of day (03:14, 03:14:07.250) on the local day of ref (now if 0) */
static int when_at(const char *s, int64_t ref, int64_t *ms)
{
    int h, m, sec = 0, frac = 0, n = 0;
    char fr[8] = "";
    if ((sscanf(s, "%2d:%2d%n", &h, &m, &n) == 2 && !s[n]) ||
        (sscanf(s, "%2d:%2d:%2d%n", &h, &m, &sec, &n) == 3 && !s[n]) ||
        (sscanf(s, "%2d:%2d:%2d.%3[0-9]%n", &h, &m, &sec, fr, &n) == 4 && !s[n])) {
        time_t t = ref ? (time_t)(ref / 1000) : time(NULL);
        struct tm tm;
        if (h > 23 || m > 59 || sec > 60)
            return -1;
        for (int i = 0; i < 3; i++)
            frac = frac * 10 + (fr[i] ? fr[i] - '0' : 0);
        localtime_r(&t, &tm);
        tm.tm_hour = h;
        tm.tm_min = m;
        tm.tm_sec = sec;
        tm.tm_isdst = -1;
        *ms = (int64_t)mktime(&tm) * 1000 + frac;
        return 0;
    }
    return log_when(s, ms);
}

static const char *when_help = "a time (2026-12-11T04:00, 04:00:12.250, epoch seconds or ms) or how long ago (90s, 15m, 2h, 3d)";

static char *fmt_size(uint64_t b, char out[16])
{
    if (b >= 1ull << 30)
        snprintf(out, 16, "%.1f GiB", (double)b / (1ull << 30));
    else if (b >= 1ull << 20)
        snprintf(out, 16, "%.1f MiB", (double)b / (1ull << 20));
    else if (b >= 1024)
        snprintf(out, 16, "%.1f KiB", (double)b / 1024);
    else
        snprintf(out, 16, "%llu B", (unsigned long long)b);
    return out;
}

/* records out: text like the change log, or a JSON array written as it goes */
typedef struct {
    int json;
    size_t n;
} recout_t;

static void rec_print(recout_t *ro, const char *node, const char *host, const char *service, const char *source,
                      const strv_t *files, const logrec_t *r)
{
    char when[32];
    if (ro->json) {
        sb_t b = {0};
        char *t = xstrndup(r->text, r->len);
        if (ro->json == 1)
            sb_add(&b, ro->n ? ",\n  " : "[\n  ");
        sb_addf(&b, "{\"ms\": %lld, \"node\": ", (long long)r->ms);
        json_str(&b, node);
        sb_add(&b, ", \"host\": ");
        json_str(&b, host);
        sb_add(&b, ", \"service\": ");
        json_str(&b, service);
        sb_add(&b, ", \"source\": ");
        json_str(&b, source);
        sb_add(&b, ", \"level\": ");
        json_str(&b, log_level_name(r->level));
        sb_add(&b, ", \"text\": ");
        json_str(&b, t);
        sb_add(&b, ", \"file\": ");
        json_str(&b, files && r->file >= 0 && r->file < files->n ? files->v[r->file] : NULL);
        sb_addf(&b, ", \"offset\": %llu, \"seq\": %llu}%s", (unsigned long long)r->offset,
                (unsigned long long)r->seq, ro->json == 2 ? "\n" : "");
        fputs(b.s, stdout);
        sb_free(&b);
        free(t);
    } else {
        int c = r->level >= LL_ERROR ? C_FAIL : r->level == LL_WARN ? C_WARN : -1;
        printf("%s[%s]%s [%s%s%s] [%s] %s%.*s%s\n", col(C_DIM), log_fmt_time(r->ms, when), col(C_RESET), col(C_ADDR),
               host, col(C_RESET), service, c >= 0 ? col(c) : "", (int)r->len, r->text, c >= 0 ? col(C_RESET) : "");
    }
    ro->n++;
}

static void rec_end(recout_t *ro)
{
    if (ro->json == 1)
        fputs(ro->n ? "\n]\n" : "[]\n", stdout);
    fflush(stdout);
}

/* the nodes and sources of a pull, with the query */
typedef struct {
    pullnode_t *nodes;
    logsrc_t **srcs;
    int *nsrcs;
    char **names;
    int n;
    logquery_t q;
    strv_t want;
    char *ports;
} pullset_t;

static void query_opts(const opts_t *o, int64_t ref, int64_t *since, int64_t *until, int *level, regex_t *re,
                       int *has_re)
{
    if (o->since && when_at(o->since, ref, since) < 0)
        die("--since %s: %s", o->since, when_help);
    if (o->until && when_at(o->until, ref, until) < 0)
        die("--until %s: %s", o->until, when_help);
    if (o->level && (*level = log_level_parse(o->level)) < 0)
        die("--level %s: trace, debug, info, notice, warn, error or crit", o->level);
    if (o->grep) {
        regex_t tmp, *r = re ? re : &tmp;
        if (regcomp(r, o->grep, REG_EXTENDED | REG_NOSUB) != 0)
            die("--grep %s: not an extended regular expression", o->grep);
        if (!re)
            regfree(&tmp);
        else
            *has_re = 1;
    }
}

static void pullset_make(const opts_t *o, store_t *s, const char *addr, pullset_t *p)
{
    int *idx = NULL, any = 0;
    char *err = NULL, *origin = NULL;
    opts_t o2 = *o;
    char *argv2[2] = {"analyse", (char *)addr};
    strv_t online = {0};

    memset(p, 0, sizeof *p);
    query_opts(o, 0, &p->q.since, &p->q.until, &p->q.min_level, NULL, NULL);
    p->q.grep = o->grep;
    if (o->source)
        p->want = strv_split(o->source, ',');
    if (ctl_online(s->dir, &online) < 0)
        die("cnc serve is not running: logs come from the agents connected to it");
    strv_free(&online);
    o2.args.v = argv2;
    o2.args.n = addr ? 2 : 1;
    p->n = pick_nodes(s, &o2, &idx);
    p->nodes = xcalloc((size_t)p->n + 1, sizeof *p->nodes);
    p->srcs = xcalloc((size_t)p->n + 1, sizeof *p->srcs);
    p->nsrcs = xcalloc((size_t)p->n + 1, sizeof *p->nsrcs);
    p->names = xcalloc((size_t)p->n + 1, sizeof *p->names);
    for (int i = 0; i < p->n; i++) {
        node_t *nd = &s->c.nodes[idx[i]];
        kvlist_t st;
        int ns = 0, k = 0;
        if (node_state(&s->c, nd, &st, &err) < 0) {
            p->nodes[i].err = err; /* this one only */
            err = NULL;
        } else {
            ns = logsrc_list(&st, &p->srcs[i]);
            kvlist_free(&st);
        }
        for (int j = 0; j < ns; j++) {
            if (p->want.n && strv_find(&p->want, p->srcs[i][j].name) < 0)
                continue; /* stays behind the ones asked for, freed with them */
            if (k != j) {
                logsrc_t tmp = p->srcs[i][k];
                p->srcs[i][k] = p->srcs[i][j];
                p->srcs[i][j] = tmp;
            }
            k++;
        }
        p->nsrcs[i] = ns;
        p->names[i] = xasprintf("%s.%s[%d]", s->c.name, nd->group, nd->index);
        p->nodes[i].group = nd->group;
        p->nodes[i].index = nd->index;
        p->nodes[i].host = nd->host;
        p->nodes[i].src = p->srcs[i];
        p->nodes[i].nsrc = k;
        any += k > 0;
    }
    free(idx);
    if (!any)
        die(p->want.n ? "no node of these has a log source named %s (see cnc analyse sources)"
                      : "these nodes have no log sources%s (see cnc analyse sources)",
            p->want.n ? o->source : "");
    if (!o->ports && level_value(&s->c, NULL, "analyse.ports", &p->ports, &origin, &err) < 0)
        die("%s", err);
    if (o->ports) {
        free(p->ports);
        p->ports = xstrdup(o->ports);
    }
    free(origin);
}

/* how each node went, on stderr; the number of failures */
static int pullset_report(const opts_t *o, pullset_t *p, int *down)
{
    int failed = 0;
    *down = 0;
    for (int i = 0; i < p->n; i++) {
        pullnode_t *nd = &p->nodes[i];
        if (nd->err) {
            fprintf(stderr, "%s %s: %s\n", p->names[i], nd->host, nd->err);
            failed++;
            (*down)++;
            continue;
        }
        for (int k = 0; k < nd->nsrc; k++) {
            if (nd->serr[k]) {
                fprintf(stderr, "%s %s: %s: %s\n", p->names[i], nd->host, nd->src[k].name, nd->serr[k]);
                failed++;
            } else if (nd->src[k].path && !nd->files[k].n) {
                fprintf(stderr, "%s %s: %s: no files at %s\n", p->names[i], nd->host, nd->src[k].name, nd->src[k].path);
            } else if (o->verbose) {
                fprintf(stderr, "%s %s: %s: %ld records (%s), %d files\n", p->names[i], nd->host, nd->src[k].name,
                        nd->count[k], nd->fmt[k] ? nd->fmt[k] : "?", nd->files[k].n);
            }
        }
        if (nd->skew_ms)
            fprintf(stderr, "%s %s: its clock is %.1fs %s of this one; times are as the node wrote them\n", p->names[i],
                    nd->host, (double)(nd->skew_ms < 0 ? -nd->skew_ms : nd->skew_ms) / 1000,
                    nd->skew_ms > 0 ? "ahead" : "behind");
    }
    return failed;
}

static void pullset_free(pullset_t *p)
{
    for (int i = 0; i < p->n; i++) {
        pullnode_free(&p->nodes[i]);
        logsrc_free(p->srcs[i], p->nsrcs[i]);
        free(p->names[i]);
    }
    free(p->nodes);
    free(p->srcs);
    free(p->nsrcs);
    free(p->names);
    free(p->ports);
    strv_free(&p->want);
}

/* ---- fetch: pulled and printed, nothing kept ---- */

typedef struct {
    int64_t ms;
    uint64_t seq;
    uint64_t offset;
    size_t text; /* in the arena */
    uint32_t len, rank;
    int32_t file;
    uint16_t node, src;
    uint8_t level;
} frec_t;

typedef struct {
    pullnode_t *nodes;
    uint32_t **rank; /* [node][source]: the place of (host, service) among all */
    frec_t *v;
    size_t n, cap;
    sb_t arena;
} fetch_t;

static int fetch_rec(void *ctx, pullnode_t *nd, int src, const logrec_t *r)
{
    fetch_t *f = ctx;
    frec_t *x;
    if (f->n == f->cap) {
        f->cap = f->cap ? f->cap * 2 : 4096;
        f->v = xrealloc(f->v, f->cap * sizeof *f->v);
    }
    x = &f->v[f->n++];
    x->ms = r->ms;
    x->seq = r->seq;
    x->offset = r->offset;
    x->file = r->file;
    x->level = (uint8_t)r->level;
    x->node = (uint16_t)(nd - f->nodes);
    x->src = (uint16_t)src;
    x->rank = f->rank[x->node][src];
    x->text = f->arena.len;
    x->len = (uint32_t)r->len;
    sb_addn(&f->arena, r->text, r->len);
    return 0;
}

/* epoch ms, then host, then service, then the order in its source */
static int frec_cmp(const void *a, const void *b)
{
    const frec_t *x = a, *y = b;
    if (x->ms != y->ms)
        return x->ms < y->ms ? -1 : 1;
    if (x->rank != y->rank)
        return x->rank < y->rank ? -1 : 1;
    if (x->seq != y->seq)
        return x->seq < y->seq ? -1 : 1;
    return 0;
}

typedef struct {
    const char *host, *service;
    int node, src;
} rankkey_t;

static int rankkey_cmp(const void *a, const void *b)
{
    const rankkey_t *x = a, *y = b;
    int c = strcmp(x->host, y->host);
    if (!c)
        c = strcmp(x->service, y->service);
    if (!c)
        c = x->node != y->node ? x->node - y->node : x->src - y->src;
    return c;
}

static int analyse_fetch(const opts_t *o, const char *cluster)
{
    store_t s;
    pullset_t p;
    fetch_t f = {0};
    rankkey_t *keys;
    recout_t ro = {o->json, 0};
    char *err = NULL;
    int nkeys = 0, failed, down;

    store_open(&s, cluster, 0);
    pullset_make(o, &s, o->args.n >= 3 ? o->args.v[2] : NULL, &p);
    f.rank = xcalloc((size_t)p.n + 1, sizeof *f.rank);
    for (int i = 0; i < p.n; i++) {
        f.rank[i] = xcalloc((size_t)p.nodes[i].nsrc + 1, sizeof **f.rank);
        nkeys += p.nodes[i].nsrc;
    }
    keys = xcalloc((size_t)nkeys + 1, sizeof *keys);
    nkeys = 0;
    for (int i = 0; i < p.n; i++)
        for (int k = 0; k < p.nodes[i].nsrc; k++)
            keys[nkeys++] = (rankkey_t){p.nodes[i].host, p.nodes[i].src[k].service, i, k};
    qsort(keys, (size_t)nkeys, sizeof *keys, rankkey_cmp);
    for (int r = 0; r < nkeys; r++)
        f.rank[keys[r].node][keys[r].src] = (uint32_t)r;
    free(keys);

    f.nodes = p.nodes;
    if (logpull(s.dir, p.ports, p.nodes, p.n, &p.q, fetch_rec, &f, &err) < 0)
        die("%s", err);
    if (f.n) /* f.v is NULL when no record came back */
        qsort(f.v, f.n, sizeof *f.v, frec_cmp);
    for (size_t i = 0; i < f.n; i++) {
        const frec_t *x = &f.v[i];
        const pullnode_t *nd = &p.nodes[x->node];
        logrec_t r = {0};
        r.ms = x->ms;
        r.level = x->level;
        r.text = f.arena.s + x->text;
        r.len = x->len;
        r.file = x->file;
        r.offset = x->offset;
        r.seq = x->seq;
        rec_print(&ro, p.names[x->node], nd->host, nd->src[x->src].service, nd->src[x->src].name, &nd->files[x->src],
                  &r);
    }
    rec_end(&ro);
    failed = pullset_report(o, &p, &down);
    if (o->verbose)
        fprintf(stderr, "%zu records from %d of %d nodes\n", f.n, p.n - down, p.n);
    for (int i = 0; i < p.n; i++)
        free(f.rank[i]);
    free(f.rank);
    free(f.v);
    sb_free(&f.arena);
    pullset_free(&p);
    store_close(&s);
    return failed ? 1 : 0;
}

/* ---- follow: live, merged by time ---- */

#define FOLLOW_HOLD_MS 2000 /* a record waits until every node has reported this much past it */

typedef struct {
    int64_t ms;
    uint64_t seq, offset;
    uint32_t rank, len;
    int32_t file;
    uint16_t node, src;
    uint8_t level;
    char *text;
} hrec_t;

typedef struct {
    pullset_t *p;
    uint32_t **rank;
    int64_t *wm;
    unsigned char *told;
    hrec_t *h;
    size_t n, cap;
    recout_t ro;
} follow_t;

static int hrec_less(const hrec_t *x, const hrec_t *y)
{
    if (x->ms != y->ms)
        return x->ms < y->ms;
    if (x->rank != y->rank)
        return x->rank < y->rank;
    return x->seq < y->seq;
}

static void hpush(follow_t *f, hrec_t r)
{
    size_t i;
    if (f->n == f->cap) {
        f->cap = f->cap ? f->cap * 2 : 1024;
        f->h = xrealloc(f->h, sizeof *f->h * f->cap);
    }
    i = f->n++;
    while (i && hrec_less(&r, &f->h[(i - 1) / 2])) {
        f->h[i] = f->h[(i - 1) / 2];
        i = (i - 1) / 2;
    }
    f->h[i] = r;
}

static hrec_t hpop(follow_t *f)
{
    hrec_t top = f->h[0], last = f->h[--f->n];
    size_t i = 0;
    for (;;) {
        size_t l = 2 * i + 1, r = l + 1, s = i;
        const hrec_t *sv = &last;
        if (l < f->n && hrec_less(&f->h[l], sv)) {
            s = l;
            sv = &f->h[l];
        }
        if (r < f->n && hrec_less(&f->h[r], sv))
            s = r;
        if (s == i)
            break;
        f->h[i] = f->h[s];
        i = s;
    }
    if (f->n)
        f->h[i] = last;
    return top;
}

static int follow_rec(void *ctx, pullnode_t *nd, int src, const logrec_t *r)
{
    follow_t *f = ctx;
    hrec_t x;
    x.ms = r->ms;
    x.seq = r->seq;
    x.offset = r->offset;
    x.file = r->file;
    x.level = (uint8_t)r->level;
    x.node = (uint16_t)(nd - f->p->nodes);
    x.src = (uint16_t)src;
    x.rank = f->rank[x.node][src];
    x.len = (uint32_t)r->len;
    x.text = xstrndup(r->text, r->len);
    hpush(f, x);
    return 0;
}

/* prints what every node that is still there has reported past */
static void follow_release(follow_t *f, int all)
{
    int64_t low = INT64_MAX;
    int active = 0;
    for (int i = 0; i < f->p->n; i++) {
        pullnode_t *nd = &f->p->nodes[i];
        if (nd->done && nd->err && !f->told[i]) {
            fprintf(stderr, "%s %s: %s\n", f->p->names[i], nd->host, nd->err);
            f->told[i] = 1;
        }
        if (nd->done || !nd->nsrc)
            continue;
        active++;
        if (f->wm[i] < low)
            low = f->wm[i];
    }
    if (!active)
        all = 1;
    while (f->n && (all || f->h[0].ms <= low - FOLLOW_HOLD_MS)) {
        hrec_t x = hpop(f);
        pullnode_t *nd = &f->p->nodes[x.node];
        logrec_t r = {0};
        r.ms = x.ms;
        r.level = x.level;
        r.text = x.text;
        r.len = x.len;
        r.file = x.file;
        r.offset = x.offset;
        r.seq = x.seq;
        rec_print(&f->ro, f->p->names[x.node], nd->host, nd->src[x.src].service, nd->src[x.src].name,
                  &nd->files[x.src], &r);
        free(x.text);
    }
    fflush(stdout);
}

static void follow_beat(void *ctx, pullnode_t *nd, int64_t ms)
{
    follow_t *f = ctx;
    int i = (int)(nd - f->p->nodes);
    if (ms > f->wm[i])
        f->wm[i] = ms;
    follow_release(f, 0);
}

static int analyse_follow(const opts_t *o, const char *cluster)
{
    store_t s;
    pullset_t p;
    follow_t f;
    rankkey_t *keys;
    char *err = NULL;
    int nkeys = 0, down;

    memset(&f, 0, sizeof f);
    if (o->until)
        die("--until does not go with follow: it runs until you stop it (^C)");
    store_open(&s, cluster, 0);
    pullset_make(o, &s, o->args.n >= 3 ? o->args.v[2] : NULL, &p);
    if (!o->since) { /* from now on, unless asked for what came before */
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        p.q.since = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    }
    f.p = &p;
    f.ro.json = o->json;
    f.wm = xcalloc((size_t)p.n + 1, sizeof *f.wm);
    f.told = xcalloc((size_t)p.n + 1, 1);
    f.rank = xcalloc((size_t)p.n + 1, sizeof *f.rank);
    for (int i = 0; i < p.n; i++) {
        f.rank[i] = xcalloc((size_t)p.nodes[i].nsrc + 1, sizeof **f.rank);
        nkeys += p.nodes[i].nsrc;
    }
    keys = xcalloc((size_t)nkeys + 1, sizeof *keys);
    nkeys = 0;
    for (int i = 0; i < p.n; i++)
        for (int k = 0; k < p.nodes[i].nsrc; k++)
            keys[nkeys++] = (rankkey_t){p.nodes[i].host, p.nodes[i].src[k].service, i, k};
    qsort(keys, (size_t)nkeys, sizeof *keys, rankkey_cmp);
    for (int r = 0; r < nkeys; r++)
        f.rank[keys[r].node][keys[r].src] = (uint32_t)r;
    free(keys);
    if (o->json)
        f.ro.json = 2; /* one object a line */
    if (logpull_follow(s.dir, p.ports, p.nodes, p.n, &p.q, follow_rec, follow_beat, &f, &err) < 0)
        die("%s", err);
    follow_release(&f, 1);
    pullset_report(o, &p, &down); /* only failures are left to tell: every node has stopped */
    for (int i = 0; i < p.n; i++)
        free(f.rank[i]);
    free(f.rank);
    free(f.wm);
    free(f.told);
    free(f.h);
    pullset_free(&p);
    store_close(&s);
    return 1; /* following ends only when every node is gone */
}

/* ---- sessions ---- */

static void session_expire_note(const char *store)
{
    int n = asession_expire(store, ANALYSE_EXPIRE_DAYS);
    if (n)
        fprintf(stderr, "removed %d analysis session%s not used for %d days\n", n, n == 1 ? "" : "s",
                ANALYSE_EXPIRE_DAYS);
}

typedef struct {
    pullset_t *p;
    segw_t ***w;
    int failed;
    char *err;
} pullw_t;

static int pull_rec(void *ctx, pullnode_t *nd, int src, const logrec_t *r)
{
    pullw_t *x = ctx;
    segw_t *w = x->w[nd - x->p->nodes][src];
    if (w && segw_add(w, r) < 0 && !x->failed) {
        x->failed = 1;
        x->err = xasprintf("cannot write the session: %s", strerror(errno));
    }
    return 0;
}

static int analyse_pull(const opts_t *o, const char *cluster)
{
    store_t s;
    pullset_t p;
    asession_t ss;
    pullw_t x = {0};
    char *err = NULL, *name, *maxs = NULL, *origin = NULL, sz[16];
    uint64_t max = ANALYSE_MAX_DEFAULT, records = 0, total = 0;
    int failed, down, written = 0;
    long trimmed;

    store_open(&s, cluster, 0);
    session_expire_note(s.dir);
    name = asession_pick(s.dir, o->session);
    pullset_make(o, &s, o->args.n >= 3 ? o->args.v[2] : NULL, &p);
    if (level_value(&s.c, NULL, "analyse.max", &maxs, &origin, &err) < 0)
        die("%s", err);
    if (maxs) {
        double q;
        if (!parse_quantity(maxs, &q) || q < 1024 * 1024)
            die("analyse.max %s: a size like 2G or 500M, at least 1M", maxs);
        max = (uint64_t)q;
    }
    if (asession_open(s.dir, name, 1, &ss, &err) < 0)
        die("%s", err);
    asession_set_current(s.dir, name);
    x.p = &p;
    x.w = xcalloc((size_t)p.n + 1, sizeof *x.w);
    for (int i = 0; i < p.n; i++) {
        x.w[i] = xcalloc((size_t)p.nodes[i].nsrc + 1, sizeof **x.w);
        for (int k = 0; k < p.nodes[i].nsrc; k++)
            if (!(x.w[i][k] = segw_open(ss.dir, p.names[i], p.nodes[i].src[k].name, &err)))
                die("%s", err);
    }
    if (logpull(s.dir, p.ports, p.nodes, p.n, &p.q, pull_rec, &x, &err) < 0)
        die("%s", err);
    /* a node or source that failed keeps what the session had of it */
    for (int i = 0; i < p.n; i++)
        for (int k = 0; k < p.nodes[i].nsrc; k++) {
            pullnode_t *nd = &p.nodes[i];
            segw_t *w = x.w[i][k];
            if (nd->err || nd->serr[k] || x.failed) {
                segw_abort(w);
                continue;
            }
            {
                segmeta_t m = {p.names[i], nd->host, nd->src[k].service, nd->src[k].name, nd->group,
                               nd->fmt[k], nd->index, &nd->files[k], p.q.since, p.q.until};
                records += segw_records(w);
                if (segw_close(w, &m, &err) < 0)
                    die("%s", err);
                written++;
            }
        }
    if (x.failed)
        die("%s", x.err);
    asession_close(&ss);
    if (asession_open(s.dir, name, 0, &ss, &err) < 0)
        die("%s", err);
    trimmed = asession_trim(&ss, max, &err);
    if (trimmed < 0)
        die("%s", err);
    for (int i = 0; i < ss.nseg; i++)
        total += (uint64_t)ss.seg[i].size;
    failed = pullset_report(o, &p, &down);
    printf("session %s: pulled %llu records from %d of %d nodes (%d source%s); it holds %s\n", name,
           (unsigned long long)records, p.n - down, p.n, written, written == 1 ? "" : "s", fmt_size(total, sz));
    if (trimmed)
        printf("session %s: over analyse.max (%s): the oldest %ld blocks were dropped\n", name, fmt_size(max, sz),
               trimmed);
    for (int i = 0; i < p.n; i++)
        free(x.w[i]);
    free(x.w);
    asession_close(&ss);
    pullset_free(&p);
    free(maxs);
    free(origin);
    free(name);
    store_close(&s);
    return failed ? 1 : 0;
}

/* a session, and the query its show, grep, around, count and export share */
typedef struct {
    store_t st;
    asession_t s;
    aquery_t q;
    regex_t re;
    int has_re;
    unsigned char *pick;
    int64_t last; /* the session's newest record */
} sq_t;

static void sq_open(const opts_t *o, const char *cluster, const char *addr, sq_t *x)
{
    char *err = NULL, *name;
    strv_t want = {0}, nodes = {0};
    memset(x, 0, sizeof *x);
    store_open(&x->st, cluster, 0);
    session_expire_note(x->st.dir);
    name = asession_pick(x->st.dir, o->session);
    if (asession_open(x->st.dir, name, 0, &x->s, &err) < 0)
        die("%s%s", err, o->session ? "" : "; cnc analyse pull makes one");
    free(name);
    for (int i = 0; i < x->s.nseg; i++)
        for (int b = 0; b < x->s.seg[i].nblk; b++)
            if (x->s.seg[i].blk[b].last > x->last)
                x->last = x->s.seg[i].blk[b].last;
    query_opts(o, x->last, &x->q.since, &x->q.until, &x->q.min_level, &x->re, &x->has_re);
    if (x->has_re)
        x->q.grep = &x->re;
    if (o->source)
        want = strv_split(o->source, ',');
    if (addr) {
        int *idx = NULL, n;
        opts_t o2 = *o;
        char *argv2[2] = {"analyse", (char *)addr};
        o2.args.v = argv2;
        o2.args.n = 2;
        n = pick_nodes(&x->st, &o2, &idx);
        for (int i = 0; i < n; i++) {
            node_t *nd = &x->st.c.nodes[idx[i]];
            strv_push(&nodes, xasprintf("%s.%s[%d]", x->st.c.name, nd->group, nd->index));
        }
        free(idx);
    }
    if (want.n || addr) {
        x->pick = xcalloc((size_t)x->s.nseg + 1, 1);
        for (int i = 0; i < x->s.nseg; i++)
            x->pick[i] = (!want.n || strv_find(&want, x->s.seg[i].source) >= 0) &&
                         (!addr || strv_find(&nodes, x->s.seg[i].node) >= 0);
        x->q.pick = x->pick;
    }
    strv_free(&want);
    strv_free(&nodes);
}

static void sq_close(sq_t *x)
{
    if (x->has_re)
        regfree(&x->re);
    free(x->pick);
    asession_close(&x->s);
    store_close(&x->st);
}

static int sq_print(const opts_t *o, sq_t *x)
{
    recout_t ro = {o->json, 0};
    char *err = NULL;
    amerge_t *m = amerge_open(&x->s, &x->q, &err);
    logrec_t r;
    int seg, rc;
    if (!m)
        die("%s", err);
    while ((rc = amerge_next(m, &seg, &r, &err)) == 1) {
        segment_t *g = &x->s.seg[seg];
        rec_print(&ro, g->node, g->host, g->service, g->source, &g->files, &r);
    }
    amerge_close(m);
    rec_end(&ro);
    if (rc < 0)
        die("%s", err);
    if (!x->s.nseg)
        fprintf(stderr, "session %s is empty: cnc analyse pull fills it\n", x->s.name);
    return 0;
}

/* show [NODES], grep RE [NODES], export [NODES] */
static int analyse_show(const opts_t *o, const char *cluster, int argi, int json)
{
    sq_t x;
    opts_t o2 = *o;
    o2.json = json || o->json;
    sq_open(&o2, cluster, o->args.n > argi ? o->args.v[argi] : NULL, &x);
    sq_print(&o2, &x);
    sq_close(&x);
    return 0;
}

static int analyse_grep(const opts_t *o, const char *cluster)
{
    opts_t o2 = *o;
    if (o->args.n < 3)
        die("usage: cnc analyse grep RE [NODES] (an extended regular expression)");
    o2.grep = o->args.v[2];
    return analyse_show(&o2, cluster, 3, 0);
}

/* around TIME [SPAN] [NODES]: every host, SPAN (30s) either side */
static int analyse_around(const opts_t *o, const char *cluster)
{
    sq_t x;
    int64_t at, span = 30000;
    int argi = 3;
    opts_t o2 = *o;
    if (o->args.n < 3)
        die("usage: cnc analyse around TIME [SPAN] [NODES]   e.g. around 03:14:07.250 30s");
    if (o->args.n > 3 && parse_dur(o->args.v[3], &span) == 0)
        argi = 4;
    o2.since = o2.until = NULL;
    sq_open(&o2, cluster, o->args.n > argi ? o->args.v[argi] : NULL, &x);
    if (when_at(o->args.v[2], x.last, &at) < 0)
        die("%s: %s", o->args.v[2], when_help);
    x.q.since = at - span;
    x.q.until = at + span;
    sq_print(o, &x);
    sq_close(&x);
    return 0;
}

/* count [NODES] [by host,service,source,node,level] [per 1m] */
typedef struct {
    char *key;
    int64_t bucket;
    uint64_t n;
} cnt_t;

static int cnt_cmp(const void *a, const void *b)
{
    const cnt_t *x = a, *y = b;
    if (x->bucket != y->bucket)
        return x->bucket < y->bucket ? -1 : 1;
    if (x->n != y->n)
        return x->n > y->n ? -1 : 1;
    return strcmp(x->key, y->key);
}

static int analyse_count(const opts_t *o, const char *cluster)
{
    sq_t x;
    strv_t by = {0};
    const char *addr = NULL;
    int64_t per = 0;
    cnt_t *v = NULL;
    int *table = NULL;
    size_t nv = 0, tcap = 0;
    uint64_t total = 0;
    amerge_t *m;
    logrec_t r;
    int seg, rc;
    char *err = NULL;

    for (int i = 2; i < o->args.n; i++) {
        if (!strcmp(o->args.v[i], "by") && i + 1 < o->args.n) {
            strv_free(&by);
            by = strv_split(o->args.v[++i], ',');
            for (int k = 0; k < by.n; k++)
                if (strcmp(by.v[k], "host") && strcmp(by.v[k], "service") && strcmp(by.v[k], "source") &&
                    strcmp(by.v[k], "node") && strcmp(by.v[k], "level"))
                    die("count by %s: host, service, source, node or level", by.v[k]);
        } else if (!strcmp(o->args.v[i], "per") && i + 1 < o->args.n) {
            if (parse_dur(o->args.v[++i], &per) < 0)
                die("count per %s: a span like 30s, 1m, 1h or 1d", o->args.v[i]);
        } else if (!addr) {
            addr = o->args.v[i];
        } else {
            die("usage: cnc analyse count [NODES] [by host,service,source,node,level] [per 1m]");
        }
    }
    sq_open(o, cluster, addr, &x);
    m = amerge_open(&x.s, &x.q, &err);
    if (!m)
        die("%s", err);
    while ((rc = amerge_next(m, &seg, &r, &err)) == 1) {
        segment_t *g = &x.s.seg[seg];
        sb_t k = {0};
        int64_t bucket = per ? (r.ms >= 0 ? r.ms / per : (r.ms - per + 1) / per) * per : 0;
        uint32_t h = 2166136261u;
        size_t slot;
        for (int i = 0; i < by.n; i++) {
            const char *f = !strcmp(by.v[i], "host")      ? g->host
                            : !strcmp(by.v[i], "service") ? g->service
                            : !strcmp(by.v[i], "source")  ? g->source
                            : !strcmp(by.v[i], "node")    ? g->node
                                                          : log_level_name(r.level);
            if (i)
                sb_addc(&k, '\t');
            sb_add(&k, f);
        }
        if (!k.s)
            sb_add(&k, "");
        for (const char *p = k.s; *p; p++)
            h = (h ^ (uint8_t)*p) * 16777619u;
        h ^= (uint32_t)(bucket ^ (bucket >> 32));
        if (nv * 2 >= tcap) { /* grow and fill again */
            tcap = tcap ? tcap * 2 : 1024;
            free(table);
            table = xmalloc(sizeof *table * tcap);
            for (size_t i = 0; i < tcap; i++)
                table[i] = -1;
            for (size_t i = 0; i < nv; i++) {
                uint32_t h2 = 2166136261u;
                for (const char *p = v[i].key; *p; p++)
                    h2 = (h2 ^ (uint8_t)*p) * 16777619u;
                h2 ^= (uint32_t)(v[i].bucket ^ (v[i].bucket >> 32));
                for (slot = h2 & (tcap - 1); table[slot] >= 0; slot = (slot + 1) & (tcap - 1))
                    ;
                table[slot] = (int)i;
            }
        }
        for (slot = h & (tcap - 1); table[slot] >= 0; slot = (slot + 1) & (tcap - 1))
            if (v[table[slot]].bucket == bucket && !strcmp(v[table[slot]].key, k.s))
                break;
        if (table[slot] < 0) {
            v = xrealloc(v, sizeof *v * (nv + 1));
            v[nv] = (cnt_t){sb_take(&k), bucket, 0};
            table[slot] = (int)nv++;
        }
        v[table[slot]].n++;
        total++;
        sb_free(&k);
    }
    amerge_close(m);
    if (rc < 0)
        die("%s", err);
    qsort(v, nv, sizeof *v, cnt_cmp);
    if (o->json) {
        sb_t js = {0};
        for (size_t i = 0; i < nv; i++) {
            strv_t f = strv_split(v[i].key, '\t');
            char when[32];
            json_sep(&js);
            sb_addc(&js, '{');
            if (per) {
                sb_addf(&js, "\"ms\": %lld, \"time\": ", (long long)v[i].bucket);
                json_str(&js, log_fmt_time(v[i].bucket, when));
                sb_add(&js, ", ");
            }
            for (int k = 0, fi = 0; k < by.n; k++) {
                json_str(&js, by.v[k]);
                sb_add(&js, ": ");
                json_str(&js, fi < f.n ? f.v[fi++] : "");
                sb_add(&js, ", ");
            }
            sb_addf(&js, "\"count\": %llu}", (unsigned long long)v[i].n);
            strv_free(&f);
        }
        json_end(&js);
    } else {
        if (per)
            printf("%-23s  ", "TIME");
        for (int k = 0; k < by.n; k++) {
            char *u = xstrdup(by.v[k]);
            for (char *p = u; *p; p++)
                *p = (char)toupper((unsigned char)*p);
            printf("%-20s ", u);
            free(u);
        }
        printf("%10s\n", "COUNT");
        for (size_t i = 0; i < nv; i++) {
            char when[32];
            strv_t f = strv_split(v[i].key, '\t');
            if (per)
                printf("%s  ", log_fmt_time(v[i].bucket, when));
            for (int k = 0, fi = 0; k < by.n; k++)
                printf("%-20s ", fi < f.n ? f.v[fi++] : "");
            printf("%10llu\n", (unsigned long long)v[i].n);
            strv_free(&f);
        }
        if (by.n || per)
            printf("%s%llu records%s\n", col(C_DIM), (unsigned long long)total, col(C_RESET));
    }
    for (size_t i = 0; i < nv; i++)
        free(v[i].key);
    free(v);
    free(table);
    strv_free(&by);
    sq_close(&x);
    return 0;
}

static int analyse_list(const opts_t *o, const char *cluster)
{
    store_t s;
    asession_info_t *v;
    char *cur;
    int n;
    sb_t js = {0};
    store_open(&s, cluster, 0);
    session_expire_note(s.dir);
    n = asession_list(s.dir, &v);
    cur = asession_pick(s.dir, NULL);
    if (!o->json && !n)
        printf("no analysis sessions: cnc analyse pull makes one\n");
    else if (!o->json)
        printf("  %-20s %10s %10s %5s  %-23s  %-23s  %s\n", "SESSION", "SIZE", "RECORDS", "SEGS", "FROM", "TO",
               "LAST USED");
    for (int i = 0; i < n; i++) {
        char sz[16], from[32] = "-", to[32] = "-", used[32], num1[24], num2[24], num3[24], f1[32], l1[32];
        struct tm tm;
        time_t u = v[i].used;
        localtime_r(&u, &tm);
        strftime(used, sizeof used, "%Y-%m-%d %H:%M", &tm);
        if (v[i].first)
            log_fmt_time(v[i].first, from);
        if (v[i].last)
            log_fmt_time(v[i].last, to);
        if (o->json)
            json_obj(&js, 8, "session", v[i].name, "current", !strcmp(cur, v[i].name) ? "\001true" : "\001false",
                     "bytes", json_num(num1, (long)v[i].size), "records", json_num(num2, (long)v[i].records),
                     "segments", json_num(num3, v[i].segments), "first_ms",
                     v[i].first ? (snprintf(f1, sizeof f1, "\001%lld", (long long)v[i].first), f1) : NULL, "last_ms",
                     v[i].last ? (snprintf(l1, sizeof l1, "\001%lld", (long long)v[i].last), l1) : NULL, "used", used);
        else
            printf("%s %-20s %10s %10llu %5d  %-23s  %-23s  %s\n", !strcmp(cur, v[i].name) ? "*" : " ", v[i].name,
                   fmt_size((uint64_t)v[i].size, sz), (unsigned long long)v[i].records, v[i].segments, from, to, used);
    }
    if (o->json)
        json_end(&js);
    asession_info_free(v, n);
    free(cur);
    store_close(&s);
    return 0;
}

static int analyse_drop(const opts_t *o, const char *cluster)
{
    store_t s;
    char *err = NULL;
    if (o->args.n < 3)
        die("usage: cnc analyse drop NAME");
    store_open(&s, cluster, 0);
    if (asession_drop(s.dir, o->args.v[2], &err) < 0)
        die("%s", err);
    printf("dropped session %s\n", o->args.v[2]);
    store_close(&s);
    return 0;
}

static int analyse_use(const opts_t *o, const char *cluster)
{
    store_t s;
    if (o->args.n < 3)
        die("usage: cnc analyse use NAME");
    if (!asession_name_ok(o->args.v[2]))
        die("%s: a session name is letters, digits, - _ and ., up to 64", o->args.v[2]);
    store_open(&s, cluster, 0);
    asession_set_current(s.dir, o->args.v[2]);
    printf("using session %s\n", o->args.v[2]);
    store_close(&s);
    return 0;
}

/* ---- the shell ---- */

static const char *analyse_words[] = {"pull",   "follow", "show",     "grep",     "around",  "count",   "export",   "list",
                                      "drop",   "use",      "sources",  "fetch",   "help",    "exit",     "by",
                                      "per",    "host",     "service",  "source",  "node",    "level",    "--since",
                                      "--until", "--level", "--grep",   "--source", "-o",     "json",     "-v",
                                      NULL};

static strv_t shell_words;

static char *shell_gen(const char *text, int state)
{
    static int i;
    size_t n = strlen(text);
    if (!state)
        i = 0;
    while (i < shell_words.n) {
        const char *w = shell_words.v[i++];
        if (!strncmp(w, text, n))
            return strdup(w); /* readline frees it with free() */
    }
    return NULL;
}

typedef struct {
    char *(*readline)(const char *);
    void (*add_history)(const char *);
    char **(*matches)(const char *, char *(*)(const char *, int));
    char **(**attempted)(const char *, int, int);
    int *over;
} rl_t;

static rl_t rl;

static char **shell_complete(const char *text, int start, int end)
{
    *rl.over = 1; /* no file names */
    return rl.matches(text, shell_gen);
}

/* readline when the system has it, loaded at run time like libsystemd */
static int rl_load(void)
{
    const char *names[] = {"libreadline.so.8", "libreadline.so.7", "libreadline.so", NULL};
    void *h = NULL;
    for (int i = 0; names[i] && !h; i++)
        h = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
    if (!h)
        return -1;
    *(void **)&rl.readline = dlsym(h, "readline");
    *(void **)&rl.add_history = dlsym(h, "add_history");
    *(void **)&rl.matches = dlsym(h, "rl_completion_matches");
    rl.attempted = dlsym(h, "rl_attempted_completion_function");
    rl.over = dlsym(h, "rl_attempted_completion_over");
    if (!rl.readline || !rl.add_history || !rl.matches || !rl.attempted || !rl.over)
        return -1;
    *rl.attempted = shell_complete;
    return 0;
}

/* words, with '' and "" quotes and \ escapes */
static int shell_split(const char *line, strv_t *out)
{
    const char *p = line;
    while (*p) {
        sb_t w = {0};
        char q = 0;
        int any = 0;
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p || *p == '#')
            break;
        for (; *p && (q || (*p != ' ' && *p != '\t')); p++) {
            if (q) {
                if (*p == q)
                    q = 0;
                else if (*p == '\\' && q == '"' && p[1])
                    sb_addc(&w, *++p);
                else
                    sb_addc(&w, *p);
            } else if (*p == '\'' || *p == '"') {
                q = *p;
            } else if (*p == '\\' && p[1]) {
                sb_addc(&w, *++p);
            } else {
                sb_addc(&w, *p);
            }
            any = 1;
        }
        if (q) {
            sb_free(&w);
            return -1;
        }
        if (any)
            strv_push(out, w.s ? sb_take(&w) : xstrdup(""));
    }
    return 0;
}

static int cmd_analyse(const opts_t *o, const char *cluster);

static int analyse_shell(const opts_t *o, const char *cluster)
{
    int tty = isatty(0) && isatty(1), have_rl = tty && rl_load() == 0, last = 0;
    /* static: a command's child ends with exit(), and what it shares with the shell is still reachable */
    static char *session;
    static strv_t w;
    store_t s;

    store_open(&s, cluster, 0);
    session_expire_note(s.dir);
    session = asession_pick(s.dir, o->session);
    for (int i = 0; analyse_words[i]; i++)
        strv_push(&shell_words, xstrdup(analyse_words[i]));
    for (int i = 0; i < s.c.ngroups; i++)
        strv_push(&shell_words, xstrdup(s.c.groups[i].name));
    for (int i = 0; i < s.c.nnodes; i++) {
        kvlist_t st;
        logsrc_t *src;
        char *err = NULL;
        int ns;
        strv_push(&shell_words, xasprintf("%s[%d]", s.c.nodes[i].group, s.c.nodes[i].index));
        if (node_state(&s.c, &s.c.nodes[i], &st, &err) < 0) {
            free(err);
            continue;
        }
        ns = logsrc_list(&st, &src);
        for (int k = 0; k < ns; k++)
            if (strv_find(&shell_words, src[k].name) < 0)
                strv_push(&shell_words, xstrdup(src[k].name));
        logsrc_free(src, ns);
        kvlist_free(&st);
    }
    store_close(&s);
    if (tty)
        printf("cnc analyse on %s, session %s: help lists the commands, exit or ^D leaves\n", cluster, session);
    for (;;) {
        char *prompt = xasprintf("analyse %s> ", session), *line = NULL;
        memset(&w, 0, sizeof w);
        if (have_rl) {
            line = rl.readline(prompt);
        } else {
            size_t cap = 0;
            if (tty) {
                fputs(prompt, stdout);
                fflush(stdout);
            }
            if (getline(&line, &cap, stdin) < 0) {
                free(line);
                line = NULL;
            } else {
                line[strcspn(line, "\n")] = 0;
            }
        }
        free(prompt);
        if (!line) {
            if (tty)
                putchar('\n');
            break;
        }
        if (have_rl && *line)
            rl.add_history(line);
        if (shell_split(line, &w) < 0) {
            fprintf(stderr, "cnc: unbalanced quotes\n");
            free(line);
            last = 2;
            continue;
        }
        free(line);
        if (!w.n) {
            strv_free(&w);
            continue;
        }
        if (!strcmp(w.v[0], "exit") || !strcmp(w.v[0], "quit")) {
            strv_free(&w);
            break;
        }
        if (!strcmp(w.v[0], "help")) {
            printf("pull [NODES] [--source S,...] [--since T] [--until T] [--level L] [--grep RE]\n"
                   "follow [NODES] [--source S,...] [--since T] [--level L] [--grep RE]   (^C stops)\n"
                   "show [NODES] [--source S] [--since T] [--until T] [--level L] [--grep RE] [-o json]\n"
                   "grep RE [NODES]       around TIME [SPAN] [NODES]       export [NODES]\n"
                   "count [NODES] [by host,service,source,node,level] [per 1m]\n"
                   "list    use NAME    drop NAME    sources [NODES]    fetch [NODES]    exit\n");
            strv_free(&w);
            continue;
        }
        if (!strcmp(w.v[0], "use") && w.n == 2 && asession_name_ok(w.v[1])) {
            free(session);
            session = xstrdup(w.v[1]);
        }
        {
            /* in a child, so that a command that dies leaves the shell running */
            /* on the stack: the child ends with exit(), and nothing of it may look leaked */
            char *argv[136];
            int argc = 0, st = 0;
            pid_t pid;
            if (w.n > 128) {
                fprintf(stderr, "cnc: more than 128 words\n");
                strv_free(&w);
                last = 2;
                continue;
            }
            argv[argc++] = "cnc";
            argv[argc++] = "analyse";
            for (int i = 0; i < w.n; i++)
                argv[argc++] = w.v[i];
            argv[argc++] = "-s";
            argv[argc++] = session;
            argv[argc] = NULL;
            fflush(NULL);
            pid = fork();
            if (pid == 0) {
                opts_t o2;
                signal(SIGINT, SIG_DFL);
                parse_opts(argc, argv, &o2);
                o2.cluster = o->cluster;
                o2.color = o->color;
                exit(cmd_analyse(&o2, cluster));
            }
            if (pid > 0) {
                void (*old)(int) = signal(SIGINT, SIG_IGN); /* ^C stops the command, not the shell */
                waitpid(pid, &st, 0);
                signal(SIGINT, old);
                last = WIFEXITED(st) ? WEXITSTATUS(st) : 1;
            }
        }
        strv_free(&w);
    }
    strv_free(&shell_words);
    free(session);
    return tty ? 0 : last;
}

static int cmd_analyse(const opts_t *o, const char *cluster)
{
    const char *sub = o->args.n >= 2 ? o->args.v[1] : "";
    if (o->session && !asession_name_ok(o->session))
        die("-s %s: a session name is letters, digits, - _ and ., up to 64", o->session);
    if (!*sub)
        return analyse_shell(o, cluster);
    if (!strcmp(sub, "sources"))
        return analyse_sources(o, cluster);
    if (!strcmp(sub, "fetch"))
        return analyse_fetch(o, cluster);
    if (!strcmp(sub, "pull"))
        return analyse_pull(o, cluster);
    if (!strcmp(sub, "follow"))
        return analyse_follow(o, cluster);
    if (!strcmp(sub, "show"))
        return analyse_show(o, cluster, 2, 0);
    if (!strcmp(sub, "export"))
        return analyse_show(o, cluster, 2, 1);
    if (!strcmp(sub, "grep"))
        return analyse_grep(o, cluster);
    if (!strcmp(sub, "around"))
        return analyse_around(o, cluster);
    if (!strcmp(sub, "count"))
        return analyse_count(o, cluster);
    if (!strcmp(sub, "list"))
        return analyse_list(o, cluster);
    if (!strcmp(sub, "drop"))
        return analyse_drop(o, cluster);
    if (!strcmp(sub, "use"))
        return analyse_use(o, cluster);
    die("unknown analyse command '%s': pull, follow, show, grep, around, count, export, list, use, drop, sources, fetch "
        "(or none, for the shell)",
        sub);
}

/* ---- backup and restore ---- */

static int cmd_backup(const opts_t *o, const char *cluster)
{
    store_t s;
    char *snap, *data, *err = NULL;
    size_t len;
    int nfiles;
    const char *to = o->args.n >= 2 ? o->args.v[1] : NULL;

    if (!to)
        die("usage: cnc backup FILE (or - for stdout)");
    /* under the lock, so that no record comes in halfway */
    store_open(&s, cluster, 1);
    snap = s.j.n ? snapshot_text(&s.c, s.j.n, s.j.r[s.j.n - 1].hash) : NULL;
    data = backup_make(s.dir, &s.j, cluster, snap, &len, &nfiles, &err);
    if (!data)
        die("%s", err);
    if (!strcmp(to, "-")) {
        if (fwrite(data, 1, len, stdout) != len || fflush(stdout) != 0)
            die("cannot write the backup: %s", strerror(errno));
    } else if (write_file_atomic(to, data, len, 0600) < 0) {
        die("cannot write %s: %s", to, strerror(errno));
    }
    /* the summary goes where it does not mix with the backup */
    {
        FILE *out = strcmp(to, "-") ? stdout : stderr;
        char *kp = xasprintf("%s/keys/controller.key", s.dir);
        struct stat st;
        fprintf(out, "backup of %s: %d records up to #%d, %d files, %zu bytes%s%s\n", cluster, s.j.n, s.j.n, nfiles,
                len, strcmp(to, "-") ? ", in " : "", strcmp(to, "-") ? to : "");
        if (stat(kp, &st) == 0)
            fprintf(out, "it holds the controller's private key: keep it where only you can read it\n");
        free(kp);
    }
    free(data);
    free(snap);
    store_close(&s);
    return 0;
}

static int cmd_restore(const opts_t *o)
{
    const char *from = o->args.n >= 2 ? o->args.v[1] : NULL;
    char *data, *err = NULL, *dir, *tmp, *jp, *bak = NULL;
    size_t len = 0;
    backup_t b;
    journal_t j;
    cluster_t c;
    struct stat st;
    int exists, snaps = 0, agents = 0, versions = 0, has_key = 0;

    if (!from)
        die("usage: cnc restore FILE (or - for stdin) [-i]");
    if (!strcmp(from, "-")) {
        sb_t in = {0};
        char buf[65536];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, stdin)) > 0)
            sb_addn(&in, buf, n);
        len = in.len;
        data = sb_take(&in);
    } else if (!(data = read_file(from, &len))) {
        die("cannot read %s: %s", from, strerror(errno));
    }
    if (backup_parse(data, len, &b, &err) < 0)
        die("%s: %s", from, err);
    if (strpbrk(b.cluster, ".[]:@/ \t") || !*b.cluster)
        die("%s: the cluster name '%s' is not a plain word", from, b.cluster);

    /* unpacked next to the stores, then checked like a store before it takes the place of one */
    mkdir(home(), 0750);
    dir = xasprintf("%s/%s", home(), b.cluster);
    tmp = xasprintf("%s/.restore-%s.%d", home(), b.cluster, (int)getpid());
    if (backup_unpack(&b, tmp, &err) < 0) {
        rmtree(tmp);
        die("%s", err);
    }
    jp = xasprintf("%s/journal", tmp);
    if (journal_load(jp, &j, &err) < 0) {
        rmtree(tmp);
        die("%s: %s", from, err);
    }
    if (!j.n || j.bad || j.torn || j.n != b.records || strcmp(j.r[j.n - 1].hash, b.last)) {
        rmtree(tmp);
        die("%s: the journal in it is not the one it was made from: %s", from,
            j.bad ? j.bad_why : j.torn ? "it ends in an incomplete record" : "records or last hash differ");
    }
    /* a full replay, and every snapshot in it the same as that replay */
    cluster_init(&c, b.cluster);
    if (journal_replay(&j, &c, &err) < 0) {
        rmtree(tmp);
        die("%s: %s", from, err);
    }
    cluster_free(&c);
    if (fsck_snapshots_in(tmp, b.cluster, &j, &snaps) < 0) {
        rmtree(tmp);
        die("%s: a snapshot in it does not fit its journal", from);
    }
    for (int i = 0; i < b.n; i++) {
        size_t pl = strlen(b.f[i].path);
        if (!strcmp(b.f[i].path, "keys/controller.key"))
            has_key = 1;
        if (!strncmp(b.f[i].path, "agents/", 7) && pl > 4 && !strcmp(b.f[i].path + pl - 4, ".pub"))
            agents++;
        if (!strncmp(b.f[i].path, "nodes/", 6) && pl > 9 && !strcmp(b.f[i].path + pl - 9, ".versions"))
            versions++;
    }

    exists = stat(dir, &st) == 0;
    {
        char t1[32], t2[32];
        printf("backup of %s made %s: %d records, the last #%d at %s by %s; hash chain intact\n", b.cluster,
               local_time(b.time, t1), j.n, j.n, local_time(j.r[j.n - 1].time, t2), j.r[j.n - 1].author);
    }
    printf("  %d files: %d enrolled agent%s, file versions of %d node%s, %d snapshot%s%s\n", b.n, agents,
           agents == 1 ? "" : "s", versions, versions == 1 ? "" : "s", snaps, snaps == 1 ? "" : "s",
           has_key ? ", the controller's keys" : "");
    if (exists) {
        char when[32];
        time_t now = time(NULL);
        struct tm tm;
        strv_t online = {0};
        localtime_r(&now, &tm);
        strftime(when, sizeof when, "%Y%m%d-%H%M%S", &tm);
        bak = xasprintf("%s.before-restore-%s", dir, when);
        if (o->write && ctl_online(dir, &online) == 0) {
            strv_free(&online);
            rmtree(tmp);
            die("cnc serve is running for %s: stop it first, then restore and start it again", b.cluster);
        }
        strv_free(&online);
        printf("the store %s is there: it %s to %s\n", dir, o->write ? "moved" : "would move", bak);
    }
    if (!o->write) {
        rmtree(tmp);
        printf("restore into %s\ndry run: add -i to do it\n", dir);
    } else {
        char *lp = xasprintf("%s/lock", dir), *cur = xasprintf("%s/current", home());
        int lfd = -1;
        if (exists) {
            /* no cnc writes in between */
            lfd = open(lp, O_RDWR | O_CREAT, 0640);
            if (lfd < 0 || flock(lfd, LOCK_EX | LOCK_NB) < 0) {
                rmtree(tmp);
                die("%s is locked by another cnc", lp);
            }
            if (rename(dir, bak) < 0) {
                rmtree(tmp);
                die("cannot move %s to %s: %s", dir, bak, strerror(errno));
            }
        }
        if (rename(tmp, dir) < 0) {
            int e = errno;
            if (exists)
                rename(bak, dir);
            rmtree(tmp);
            die("cannot move the restored store into %s: %s", dir, strerror(e));
        }
        if (lfd >= 0)
            close(lfd);
        if (stat(cur, &st) < 0) {
            FILE *f = fopen(cur, "w");
            if (f) {
                fprintf(f, "%s\n", b.cluster);
                fclose(f);
            }
        }
        printf("restored %s into %s\n", b.cluster, dir);
        if (agents)
            printf("agents reconnect once cnc serve runs here and the address they were enrolled with "
                   "reaches this machine\n");
        free(lp);
        free(cur);
    }
    journal_free(&j);
    backup_free(&b);
    free(data);
    free(jp);
    free(dir);
    free(tmp);
    free(bak);
    return 0;
}

/* in the batch of a rolling apply: $store/alerts/quiet/NODE holds an expiry in ms */
static int in_rolling(const char *store, const char *nn, int64_t now)
{
    char *p = xasprintf("%s/alerts/quiet/%s", store, nn), *t = read_file(p, NULL);
    int q = t && strtoll(t, NULL, 10) > now;
    free(t);
    free(p);
    return q;
}

/* one word for an agent, the first that holds: none (no key), maint, applying (a rolling apply's
 * batch), silent (node-silent crit), up, down; unknown while cnc serve is not running */
static const char *agent_status(store_t *s, node_t *nd, const char *nn, int has_key, int serving,
                                const strv_t *online, const monstate_t *mv, int nmv, int64_t now)
{
    if (!has_key)
        return "none";
    if (in_maint(&s->c, nd))
        return "maint";
    if (in_rolling(s->dir, nn, now))
        return "applying";
    if (!serving)
        return "unknown";
    if (strv_find(online, nn) < 0)
        return "down";
    for (int i = 0; i < nmv; i++)
        if (!strcmp(mv[i].node, nn) && !strcmp(mv[i].check, "node-silent"))
            return mv[i].state == MON_CRIT ? "silent" : "up";
    return "up";
}

static int cmd_agents(const opts_t *o, const char *cluster)
{
    store_t s;
    int *idx = NULL, n;

    strv_t online = {0};
    int serving, nmv = 0;
    monstate_t *mv = NULL;
    char *mp;
    struct timespec tnow;
    int64_t now;

    store_open(&s, cluster, 0);
    n = pick_nodes(&s, o, &idx);
    sb_t js = {0};
    serving = ctl_online(s.dir, &online) == 0;
    mp = mon_state_path(s.dir);
    if (mon_state_read(mp, &mv, &nmv) < 0)
        nmv = 0, mv = NULL; /* no silent then; the rest still holds */
    free(mp);
    clock_gettime(CLOCK_REALTIME, &tnow);
    now = (int64_t)tnow.tv_sec * 1000 + tnow.tv_nsec / 1000000;
    if (!o->json)
        printf("%-24s %-14s %-17s %-10s %-34s %s\n", "NODE", "HOST", "KEY", "STATUS", "LAST CONTACT", "FACTS");
    for (int i = 0; i < n; i++) {
        node_t *nd = &s.c.nodes[idx[i]];
        uint8_t k[32];
        char kh[65] = "-", when[96] = "never", *name, *sp, *seen;
        int has_key = agent_key(s.dir, nd->group, nd->index, k) == 0;
        if (has_key) {
            hex_encode(k, 32, kh);
            if (!o->json)
                kh[16] = 0;
        }
        sp = agent_file(s.dir, nd->group, nd->index, "seen");
        seen = read_file(sp, NULL);
        if (seen) {
            time_t t = (time_t)strtol(seen, NULL, 10);
            struct tm tm;
            char ts[32], *from = strchr(seen, ' ');
            localtime_r(&t, &tm);
            strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tm);
            snprintf(when, sizeof when, "%s %s", ts, from ? trim(from) : "");
        }
        name = xasprintf("%s.%s[%d]", s.c.name, nd->group, nd->index);
        if (o->json) {
            /* the whole key; last contact as "unix-seconds peer" from the agent's seen file */
            char *nn = node_name(nd), facts[24], at[24], *from = seen ? strchr(seen, ' ') : NULL;
            json_obj(&js, 7, "node", name, "host", nd->host, "key", has_key ? kh : NULL, "status",
                     agent_status(&s, nd, nn, has_key, serving, &online, mv, nmv, now), "last_contact", seen ? json_num(at, strtol(seen, NULL, 10)) : "\001null", "from",
                     from ? trim(from) : NULL, "facts", json_num(facts, nd->fact_paths.n));
            free(nn);
        } else {
            char *nn = node_name(nd);
            printf("%-24s %-14s %-17s %-10s %-34s %d\n", name, nd->host, kh,
                   agent_status(&s, nd, nn, has_key, serving, &online, mv, nmv, now), when, nd->fact_paths.n);
            free(nn);
        }
        free(name);
        free(seen);
        free(sp);
    }
    if (o->json)
        json_end(&js);
    else if (!serving)
        printf("\n(status is unknown while cnc serve is not running)\n");
    strv_free(&online);
    mon_state_free(mv, nmv);
    free(idx);
    store_close(&s);
    return 0;
}

/* ---- alerts: secrets, the queue, a test post ---- */

/* a rolling apply silences its batch: cnc serve sends no alerts for these nodes until the files go
 * (or expire, should the apply be killed) */
static void rolling_quiet(store_t *s, const int *bi, int len, int on)
{
    char *dir = xasprintf("%s/alerts", s->dir), *qd = xasprintf("%s/quiet", dir);
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    if (on) {
        mkdir(dir, 0750);
        mkdir(qd, 0750);
    }
    for (int i = 0; i < len; i++) {
        char *nn = node_name(&s->c.nodes[bi[i]]), *p = xasprintf("%s/%s", qd, nn);
        if (on) {
            char *t = xasprintf("%lld rolling apply\n", (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000 + 3600000);
            write_file_atomic(p, t, strlen(t), 0640);
            free(t);
        } else {
            unlink(p);
        }
        free(p);
        free(nn);
    }
    free(qd);
    free(dir);
}

static int cmp_strp(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int cmd_secret(const opts_t *o, const char *cluster)
{
    store_t s;
    const char *sub = o->args.n > 1 ? o->args.v[1] : "";
    char *err = NULL;
    if (strcmp(sub, "set") && strcmp(sub, "list") && strcmp(sub, "rm"))
        die("usage: cnc secret set NAME (the value on stdin) | secret list | secret rm NAME");
    if (strcmp(sub, "list") && o->args.n != 3)
        die("usage: cnc secret %s NAME", sub);
    store_open(&s, cluster, 0);
    if (!strcmp(sub, "set")) {
        sb_t b = {0};
        char buf[4096];
        size_t n;
        if (isatty(0))
            fprintf(stderr, "the value of %s, then Enter and Ctrl-D: ", o->args.v[2]);
        while ((n = fread(buf, 1, sizeof buf, stdin)) > 0 && b.len < 65536)
            sb_addn(&b, buf, n);
        while (b.len && (b.s[b.len - 1] == '\n' || b.s[b.len - 1] == '\r'))
            b.s[--b.len] = 0;
        if (!b.len)
            die("no value on stdin");
        if (secret_write(s.dir, o->args.v[2], b.s, &err) < 0)
            die("%s", err);
        memset(b.s, 0, b.len);
        sb_free(&b);
        printf("secret %s set; use it as @secret:%s\n", o->args.v[2], o->args.v[2]);
    } else if (!strcmp(sub, "rm")) {
        char *p;
        if (!mon_secret_name_ok(o->args.v[2]))
            die("bad secret name %s", o->args.v[2]);
        p = secret_path(s.dir, o->args.v[2]);
        if (unlink(p) < 0)
            die("no secret %s", o->args.v[2]);
        printf("secret %s removed\n", o->args.v[2]);
        free(p);
    } else {
        char *dir = xasprintf("%s/secrets", s.dir);
        DIR *d = opendir(dir);
        struct dirent *e;
        strv_t names = {0};
        sb_t js = {0};
        while (d && (e = readdir(d)))
            if (e->d_name[0] != '.' && mon_secret_name_ok(e->d_name))
                strv_push(&names, xstrdup(e->d_name));
        if (d)
            closedir(d);
        if (names.n)
            qsort(names.v, (size_t)names.n, sizeof(char *), cmp_strp);
        for (int i = 0; i < names.n; i++) /* names only: values stay where they are */
            if (o->json)
                json_obj(&js, 1, "name", names.v[i]);
            else
                printf("%s\n", names.v[i]);
        if (o->json)
            json_end(&js);
        else if (!names.n)
            printf("no secrets (cnc secret set NAME)\n");
        strv_free(&names);
        free(dir);
    }
    store_close(&s);
    return 0;
}

/* the queue, then what was posted lately */
static int cmd_alerts(const opts_t *o, const char *cluster)
{
    store_t s;
    alertq_t *q = NULL;
    int n = 0;
    char *lp, *text;
    sb_t js = {0};
    struct timespec now;
    int64_t nms;

    store_open(&s, cluster, 0);
    clock_gettime(CLOCK_REALTIME, &now);
    nms = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
    alertq_list(s.dir, &q, &n);
    if (!o->json)
        printf(n ? "queued:\n" : "queued: none\n");
    for (int i = 0; i < n; i++) {
        char *site = url_site(q[i].url), created[32], next[48];
        time_t t = (time_t)(q[i].created / 1000);
        struct tm tm;
        if (o->json) {
            char a[24], b[24], c[24];
            strv_t texts = {0};
            for (int k = 0; k < q[i].alerts.n; k++) {
                char *x = xstrdup(q[i].alerts.v[k]), *tb = strchr(x, '\t');
                if (tb)
                    *tb = 0;
                strv_push(&texts, x);
            }
            {
                char *arr = json_strv(&texts);
                json_obj(&js, 8, "status", "queued", "notify", q[i].notify, "site", site, "created",
                         json_num(a, (long)q[i].created), "attempts", json_num(b, q[i].attempts), "next",
                         json_num(c, (long)q[i].next), "error", *q[i].error ? q[i].error : NULL, "alerts", arr);
                free(arr);
            }
            strv_free(&texts);
        } else {
            localtime_r(&t, &tm);
            strftime(created, sizeof created, "%Y-%m-%d %H:%M:%S", &tm);
            if (q[i].attempts)
                snprintf(next, sizeof next, "again in %llds",
                         (long long)(q[i].next > nms ? (q[i].next - nms + 999) / 1000 : 0));
            else
                snprintf(next, sizeof next, "not tried yet");
            printf("  [%s] [%s] to %s, %d alert%s, %s%s%s%s%s%s\n", created, q[i].notify, site, q[i].alerts.n,
                   q[i].alerts.n == 1 ? "" : "s", next, q[i].attempts ? ", " : "", q[i].attempts ? "last: " : "",
                   q[i].attempts ? col(C_FAIL) : "", q[i].attempts ? q[i].error : "", q[i].attempts ? col(C_RESET) : "");
            for (int k = 0; k < q[i].alerts.n; k++) {
                const char *tb = strchr(q[i].alerts.v[k], '\t');
                printf("      %s%.*s%s\n", col(C_WARN), tb ? (int)(tb - q[i].alerts.v[k]) : (int)strlen(q[i].alerts.v[k]),
                       q[i].alerts.v[k], col(C_RESET));
            }
        }
        free(site);
    }
    alertq_free(q, n);
    free(q);
    lp = xasprintf("%s/alerts/log", s.dir);
    text = read_file(lp, NULL);
    if (text) {
        strv_t lines = strv_split(text, '\n');
        int from = lines.n > 20 && !o->json ? lines.n - 20 : 0;
        if (!o->json && lines.n)
            printf("\nlately:\n");
        for (int i = from; i < lines.n; i++) {
            strv_t f = strv_split(lines.v[i], '\t');
            if (f.n == 4) {
                if (o->json) {
                    json_obj(&js, 4, "status", f.v[2], "notify", f.v[1], "time", f.v[0], "detail", f.v[3]);
                } else {
                    struct tm tm = {0};
                    char ts[32] = "";
                    if (sscanf(f.v[0], "%d-%d-%dT%d:%d:%dZ", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour,
                               &tm.tm_min, &tm.tm_sec) == 6) {
                        time_t t;
                        tm.tm_year -= 1900;
                        tm.tm_mon -= 1;
                        t = timegm(&tm);
                        localtime_r(&t, &tm);
                        strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tm);
                    }
                    printf("  [%s] [%s] %s%s%s %s\n", ts, f.v[1],
                           col(!strcmp(f.v[2], "posted") ? C_OK : C_FAIL), f.v[2], col(C_RESET), f.v[3]);
                }
            }
            strv_free(&f);
        }
        strv_free(&lines);
        free(text);
    }
    if (o->json)
        json_end(&js);
    free(lp);
    store_close(&s);
    return 0;
}

/* cnc mon test NAME [NODES]: a test alert to the notifier, posted now, from here */
static int mon_test(const opts_t *o, const char *cluster)
{
    store_t s;
    int *idx = NULL, n, rc = 1, found = 0;
    opts_t o2 = *o;
    strv_t args = {0};
    if (o->args.n < 3)
        die("usage: cnc mon test NOTIFY [NODES]   (a test alert to mon.notify[NOTIFY], posted now)");
    store_open(&s, cluster, 0);
    /* pick_nodes reads args[1]: the nodes after the name */
    strv_push(&args, xstrdup("mon"));
    for (int i = 3; i < o->args.n; i++)
        strv_push(&args, xstrdup(o->args.v[i]));
    o2.args = args;
    n = pick_nodes(&s, &o2, &idx);
    for (int i = 0; i < n && !found; i++) {
        node_t *nd = &s.c.nodes[idx[i]];
        kvlist_t st;
        monnotify_t *nv = NULL;
        strv_t bad = {0};
        char *err = NULL;
        int nn;
        if (node_state(&s.c, nd, &st, &err) < 0) {
            free(err);
            continue;
        }
        nn = mon_notifies(&st, &nv, &bad);
        for (int j = 0; j < bad.n; j++) {
            char *tab = strchr(bad.v[j], '\t');
            if (tab && (size_t)(tab - bad.v[j]) == strlen(o->args.v[2]) && !strncmp(bad.v[j], o->args.v[2], strlen(o->args.v[2])))
                die("mon.notify[%s]: %s", o->args.v[2], tab + 1);
        }
        for (int j = 0; j < nn; j++)
            if (!strcmp(nv[j].name, o->args.v[2])) {
                struct timespec now;
                int64_t ms;
                char *nm = node_name(nd), *line, *body, *site = url_site(nv[j].url);
                strv_t lines = {0};
                int status;
                found = 1;
                clock_gettime(CLOCK_REALTIME, &now);
                ms = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
                line = alert_line(s.c.name, nm, nd->host, "test", MON_OK, MON_WARN, "a test alert from cnc mon test", NULL,
                                  ms, ms);
                strv_push(&lines, line);
                body = notify_body(s.c.name, &lines, ms);
                if (notify_post(s.dir, nv[j].url, nv[j].secret, body, ms, &status, &err) == 0) {
                    printf("posted a test alert for %s.%s to %s (HTTP %d)%s\n", s.c.name, nm, site, status,
                           *nv[j].secret ? ", signed" : "");
                    rc = 0;
                } else {
                    fprintf(stderr, "cnc: mon.notify[%s]: %s\n", nv[j].name, err);
                    free(err);
                }
                strv_free(&lines);
                free(body);
                free(site);
                free(nm);
            }
        mon_notifies_free(nv, nn);
        free(nv);
        strv_free(&bad);
        kvlist_free(&st);
    }
    if (!found)
        die("no node%s has mon.notify[%s]", o->args.n > 3 ? " there" : "", o->args.v[2]);
    strv_free(&args);
    free(idx);
    store_close(&s);
    return rc;
}

/* ---- monitoring: what cnc serve last saw of each node's checks ---- */

static const char *mon_col(int st)
{
    return col(st == MON_CRIT ? C_FAIL : st == MON_WARN ? C_WARN : C_OK);
}

/* "45s", "12m", "3h12m", "2d4h" */
static void fmt_age(char *buf, size_t n, int64_t ms)
{
    long long s = ms > 0 ? ms / 1000 : 0;
    if (s < 60)
        snprintf(buf, n, "%llds", s);
    else if (s < 3600)
        snprintf(buf, n, "%lldm", s / 60);
    else if (s < 86400)
        snprintf(buf, n, "%lldh%02lldm", s / 3600, s / 60 % 60);
    else
        snprintf(buf, n, "%lldd%02lldh", s / 86400, s / 3600 % 24);
}

static int mon_rank(const void *a, const void *b)
{
    const monstate_t *x = a, *y = b;
    int c = y->state - x->state; /* the bad ones first */
    if (!c)
        c = strcmp(x->node, y->node);
    return c ? c : strcmp(x->check, y->check);
}

static int cmd_mon(const opts_t *o, const char *cluster)
{
    store_t s;
    int *idx = NULL, n, nv = 0, nsel = 0, serving;
    monstate_t *v = NULL, *sel;
    strv_t names = {0}, hosts = {0}, online = {0};
    char *path;
    sb_t js = {0};
    struct timespec now;

    if (o->args.n > 1 && !strcmp(o->args.v[1], "test"))
        return mon_test(o, cluster);
    store_open(&s, cluster, 0);
    n = pick_nodes(&s, o, &idx);
    for (int i = 0; i < n; i++) {
        strv_push(&names, node_name(&s.c.nodes[idx[i]]));
        strv_push(&hosts, xstrdup(s.c.nodes[idx[i]].host));
    }
    path = mon_state_path(s.dir);
    if (mon_state_read(path, &v, &nv) < 0)
        die("cannot read %s: %s", path, strerror(errno));
    serving = ctl_online(s.dir, &online) == 0;
    sel = xcalloc((size_t)nv + 1, sizeof(monstate_t));
    for (int i = 0; i < nv; i++)
        if (strv_find(&names, v[i].node) >= 0 && (!o->failed || v[i].state != MON_OK))
            sel[nsel++] = v[i];
    qsort(sel, (size_t)nsel, sizeof(monstate_t), mon_rank);
    clock_gettime(CLOCK_REALTIME, &now);
    if (!o->json && nsel)
        printf("%-24s %-14s %-18s %-5s %-7s %s\n", "NODE", "HOST", "CHECK", "STATE", "SINCE", "VALUE");
    for (int i = 0; i < nsel; i++) {
        monstate_t *e = &sel[i];
        const char *host = hosts.v[strv_find(&names, e->node)];
        char *full = xasprintf("%s.%s", s.c.name, e->node);
        if (o->json) {
            char a[24], b[24];
            json_obj(&js, 7, "node", full, "host", host, "check", e->check, "state", mon_state_name(e->state), "since",
                     json_num(a, (long)e->since), "checked", json_num(b, (long)e->checked), "value", e->value);
        } else {
            char age[24];
            fmt_age(age, sizeof age, (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000 - e->since);
            printf("%-24s %-14s %-18s %s%-5s%s %-7s %s\n", full, host, e->check, mon_col(e->state),
                   mon_state_name(e->state), col(C_RESET), age, e->value);
        }
        free(full);
    }
    if (o->json)
        json_end(&js);
    else if (!nsel)
        printf(o->failed ? "every check is ok\n"
                         : "no check states yet: cnc serve keeps them once agents connect (checks are "
                           "mon.check[NAME] settings)\n");
    if (!serving)
        fprintf(stderr, "cnc: cnc serve is not running: these are the states it saw last\n");
    free(sel);
    mon_state_free(v, nv);
    free(path);
    strv_free(&names);
    strv_free(&hosts);
    strv_free(&online);
    free(idx);
    store_close(&s);
    return 0;
}

static int cmd_serve(const opts_t *o, const char *cluster)
{
    store_t s;
    char *listen = NULL, *name, *dir;
    store_open(&s, cluster, 0);
    if (o->listen) {
        listen = xstrdup(o->listen);
    } else {
        char *a = controller_addr(&s), *colon = strrchr(a, ':');
        listen = colon && colon[1] != ']' ? xasprintf(":%s", colon + 1) : xasprintf(":%d", CNC_PORT);
        free(a);
    }
    name = xstrdup(s.c.name);
    dir = xstrdup(s.dir);
    store_close(&s);
    return serve_main(dir, name, listen, "cnc " CNC_VERSION, o->daemon);
}

/* ---- shell completion ---- */

static void cand_add(strv_t *out, const char *word, const char *full)
{
    size_t wl = strlen(word);
    const char *p;
    char *c;
    int depth = 0;

    if (strncmp(full, word, wl))
        return;
    /* offer up to and including the next separator after what was typed */
    for (p = full + wl; *p; p++) {
        if (*p == '[')
            depth++;
        else if (*p == ']' && depth)
            depth--;
        if (depth == 0 && (*p == '.' || (*p == '[' && p > full + wl)) )
            break;
    }
    c = xstrndup(full, (size_t)(p - full) + (*p ? 1 : 0));
    if (strv_find(out, c) < 0)
        strv_push(out, c);
    else
        free(c);
}

static void cand_paths(strv_t *out, const char *word, const char *base, const kvlist_t *st)
{
    for (int k = 0; k < st->n; k++) {
        char *f = xasprintf("%s.%s", base, st->v[k].path);
        cand_add(out, word, f);
        free(f);
    }
}

/* the settings cnc's modules know, offered even when nothing is set yet:
 * [] is a name the user picks (pkg[nginx]), * one path segment (net.vpc) */
static const char *const KNOWN[] = {
    "hostname", "sysctl.", "pkg[].version", "svc[].enabled", "svc[].state",
    "fw.policy", "fw.allow[]", "fw.deny[]", "net.backend",
    "net.*.ipv4", "net.*.ipv6", "net.*.gw", "net.*.dns", "net.*.mac", "net.*.dev",
    "hw.cpus", "hw.ram", "hw.nic.*.mac", "os.id", "os.version", "os.kernel", "os.arch",
    "mon.for", "mon.check[].disk", "mon.check[].mem", "mon.check[].load", "mon.check[].svc",
    "mon.check[].http", "mon.check[].tcp", "mon.check[].haproxy", "mon.check[].cmd", "mon.check[].log",
    "mon.check[].every", "mon.check[].timeout", "mon.check[].warn", "mon.check[].crit",
    "mon.check[].expect", "mon.check[].for", "mon.check[].source",
    "mon.notify[].webhook", "mon.notify[].on", "mon.notify[].secret",
    "logs.source[].path", "logs.source[].journal", "logs.source[].format", "logs.source[].service",
    "logs.source[].tz", "logs.source[].redact", "logs.source[].off", NULL};

/* KNOWN paths below BASE; a name or segment is filled in from what was typed,
 * and until it is, the path is offered only up to where it starts */
static void cand_known(strv_t *out, const char *word, const char *base)
{
    size_t bl = strlen(base);
    const char *rest;

    if (strncmp(word, base, bl) || word[bl] != '.')
        return;
    rest = word + bl + 1;
    for (int i = 0; KNOWN[i]; i++) {
        sb_t f = {0};
        const char *t = KNOWN[i];
        sb_addf(&f, "%s.", base);
        while (*t) {
            size_t at = f.len - bl - 1; /* how much of rest the path has used */
            const char *r = strlen(rest) >= at ? rest + at : NULL;
            const char *end;
            if (r && strncmp(rest, f.s + bl + 1, at))
                r = NULL; /* typed something else; cand_add drops it */
            if (*t == '[' && t[1] == ']') {
                if (!r || *r != '[' || !(end = strchr(r, ']'))) {
                    sb_addc(&f, '[');
                    break;
                }
                sb_addf(&f, "%.*s", (int)(end - r + 1), r);
                t += 2;
            } else if (*t == '*') {
                if (!r || !(end = strchr(r, '.')) || end == r || memchr(r, '[', (size_t)(end - r)))
                    break;
                sb_addf(&f, "%.*s", (int)(end - r), r);
                t++;
            } else
                sb_addc(&f, *t++);
        }
        if (strcmp(f.s, word)) /* "pkg[" when "pkg[" was typed says nothing new */
            cand_add(out, word, f.s);
        sb_free(&f);
    }
}

static int cand_cmp(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* candidates for an address being typed; the agent sends the same question as COMPLETE */
static int cmd_complete(const opts_t *o, const char *cluster)
{
    store_t s;
    strv_t out = {0};
    const char *word = o->args.n >= 2 ? o->args.v[1] : "";
    char *err = NULL;
    const char *prefix = "";
    size_t cl;

    store_open(&s, cluster, 0);
    cl = strlen(s.c.name);
    if (!strncmp(word, s.c.name, cl) && word[cl] == '.')
        prefix = s.c.name;
    {
        const char *w = *prefix ? word + cl + 1 : word;
        sb_t full = {0};
        for (int i = 0; i < s.c.ngroups; i++) {
            group_t *g = &s.c.groups[i];
            kvlist_t gst = {0};
            cand_add(&out, w, g->name);
            cand_known(&out, w, g->name);
            for (int r = 0; r < g->roles.n; r++) {
                char *f = xasprintf("%s[%s]", g->name, g->roles.v[r]);
                cand_add(&out, w, f);
                cand_known(&out, w, f);
                free(f);
            }
            /* group-level paths */
            for (int k = 0; k < s.c.nsettings; k++) {
                setting_t *st = &s.c.settings[k];
                if (st->lv == LV_GROUP && !strcmp(st->group, g->name)) {
                    char *f = xasprintf("%s.%s", g->name, st->path);
                    cand_add(&out, w, f);
                    free(f);
                } else if (st->lv == LV_ROLE && !strcmp(st->group, g->name)) {
                    char *f = xasprintf("%s[%s].%s", g->name, st->role, st->path);
                    cand_add(&out, w, f);
                    free(f);
                }
            }
            for (int n = 0; n < s.c.nnodes; n++) {
                node_t *nd = &s.c.nodes[n];
                char *bi, *bh;
                if (strcmp(nd->group, g->name))
                    continue;
                bi = xasprintf("%s[%d]", g->name, nd->index);
                bh = xasprintf("%s[%s]", g->name, nd->host);
                cand_add(&out, w, bi);
                cand_add(&out, w, bh);
                if (!strncmp(w, bi, strlen(bi)) || !strncmp(w, bh, strlen(bh))) {
                    if (node_state(&s.c, nd, &gst, &err) < 0)
                        die("%s", err);
                    cand_paths(&out, w, !strncmp(w, bi, strlen(bi)) ? bi : bh, &gst);
                    cand_known(&out, w, !strncmp(w, bi, strlen(bi)) ? bi : bh);
                    kvlist_free(&gst);
                }
                free(bi);
                free(bh);
            }
        }
        /* cluster-wide settings are written with the cluster name in front */
        for (int k = 0; k < s.c.nsettings; k++)
            if (s.c.settings[k].lv == LV_CLUSTER) {
                char *f = xasprintf("%s.%s", s.c.name, s.c.settings[k].path);
                cand_add(&out, word, f);
                free(f);
            }
        cand_known(&out, word, s.c.name);
        if (!*prefix) {
            char *f = xasprintf("%s.", s.c.name);
            cand_add(&out, word, f);
            free(f);
        }
        sb_free(&full);
    }
    qsort(out.v, (size_t)out.n, sizeof(char *), cand_cmp);
    for (int i = 0; i < out.n; i++) {
        const char *c = out.v[i];
        if (*prefix && strncmp(c, prefix, cl))
            printf("%s.%s\n", prefix, c);
        else
            printf("%s\n", c);
    }
    strv_free(&out);
    store_close(&s);
    return 0;
}

static const char *bash_completion =
    "# bash completion for cnc: source <(cnc --bash-completion)\n"
    "_cnc() {\n"
    "    local cur=${COMP_WORDS[COMP_CWORD]} prev=${COMP_WORDS[COMP_CWORD-1]} i w words=\"\" addr=0 cluster=\"\"\n"
    "    local -a args=()\n"
    "    for ((i = 1; i < COMP_CWORD; i++)); do\n"
    "        w=${COMP_WORDS[i]}\n"
    "        case $w in\n"
    "            -c|--cluster) cluster=${COMP_WORDS[i+1]}; ((i++)) ;;\n"
    "            -m|--message|--domain|--role|--roles|--listen|--timeout|--rolling|--canary|--pause|--with|-o|--output|--since|--until|--level|--grep|--source|--ports|-s|--session) ((i++)) ;;\n"
    "            =) ((i++)) ;;\n"
    "            -*) ;;\n"
    "            *) args+=(\"$w\") ;;\n"
    "        esac\n"
    "    done\n"
    "    case $prev in\n"
    "        -c|--cluster|use) [[ $prev != use || ${#args[@]} -eq 1 ]] && { COMPREPLY=($(compgen -W \"$(ls \"${CNC_HOME:-/var/lib/cnc}\" 2>/dev/null)\" -- \"$cur\")); return; } ;;\n"
    "        -o|--output) COMPREPLY=($(compgen -W 'json text' -- \"$cur\")); return ;;\n"
    "        -m|--message|--domain|--role|--roles|--listen|--timeout|--rolling|--canary|--pause|--with|--since|--until|--level|--grep|--source|--ports|-s|--session) return ;;\n"
    "    esac\n"
    "    # --color=X and --output=X: bash splits the word at =\n"
    "    if [[ $cur == = || $prev == = ]]; then\n"
    "        local pre=\"\"\n"
    "        [[ $cur == = ]] && pre== && cur=\"\" && w=$prev || w=${COMP_WORDS[COMP_CWORD-2]}\n"
    "        case $w in\n"
    "            --color) COMPREPLY=($(compgen -P \"$pre\" -W 'always never auto' -- \"$cur\")) ;;\n"
    "            --output) COMPREPLY=($(compgen -P \"$pre\" -W 'json text' -- \"$cur\")) ;;\n"
    "        esac\n"
    "        return\n"
    "    fi\n"
    "    case $cur in -*)\n"
    "        COMPREPLY=($(compgen -W '-i -m -c -o -s -v -d -f --all --origin --paths --force --role --roles --domain --listen --timeout --rolling --canary --pause --no-drain --daemon --with --output --color= --failed --since --until --level --grep --source --ports --session --follow --message --cluster --verbose' -- \"$cur\"))\n"
    "        [[ ${#COMPREPLY[@]} -eq 1 && ${COMPREPLY[0]} == *= ]] && compopt -o nospace\n"
    "        return ;;\n"
    "    esac\n"
    "    local n=${#args[@]} cmd=${args[0]} sub=${args[1]}\n"
    "    case $n:$cmd in\n"
    "        0:) words='init use group node set rm batch get list plan apply status maint ready replace bind versions diff drift log logs show undo fsck backup restore analyse complete enroll revoke agents mon alerts secret serve' ;;\n"
    "        1:group|1:node) words=add ;;\n"
    "        2:node) [[ $sub == add ]] && addr=1 ;;\n"
    "        1:set|1:rm|1:get|1:list|1:log|1:logs|1:replace|1:bind|1:revoke|1:enroll|1:diff) addr=1 ;;\n"
    "        *:plan|*:apply|*:status|*:maint|*:ready|*:versions|*:agents) addr=1 ;;\n"
    "        1:drift) words='adopt revert'; addr=1 ;;\n"
    "        2:drift) [[ $sub == adopt || $sub == revert ]] && addr=1 ;;\n"
    "        2:undo) addr=1 ;;\n"
    "        1:mon) words=test; addr=1 ;;\n"
    "        *:mon) [[ $sub != test || $n -eq 3 ]] && addr=1 ;;\n"
    "        1:analyse|1:analyze) words='sources fetch pull follow show export grep around count list use drop' ;;\n"
    "        *:analyse|*:analyze)\n"
    "            case $sub in sources|fetch|pull|follow|show|export) addr=1 ;; count) words='by per' ;; esac ;;\n"
    "        1:secret) words='set list rm' ;;\n"
    "        1:batch|1:backup|1:restore) COMPREPLY=($(compgen -f -- \"$cur\")); return ;;\n"
    "    esac\n"
    "    COMPREPLY=($(compgen -W \"$words\" -- \"$cur\"))\n"
    "    if ((addr)); then\n"
    "        local IFS=$'\\n' copt=()\n"
    "        [[ -n $cluster ]] && copt=(-c \"$cluster\")\n"
    "        COMPREPLY+=($(timeout 0.2 cnc \"${copt[@]}\" complete -- \"$cur\" 2>/dev/null))\n"
    "        [[ ${#COMPREPLY[@]} -eq 1 && ${COMPREPLY[0]} == *[.[] ]] && compopt -o nospace\n"
    "    fi\n"
    "}\n"
    "complete -F _cnc cnc\n";

/* confctl's systemctl while it changes a node's files in the staging root:
 * a unit counts as running (the agent checks for real), and what confctl
 * would reload or restart is noted for the agent to do */
static int record_action(int argc, char **argv)
{
    const char *file = getenv("CNC_ACTIONS");
    FILE *f;
    if (argc >= 3 && !strcmp(argv[2], "is-active"))
        return 0;
    if (argc < 4 || !file || (strcmp(argv[2], "reload") && strcmp(argv[2], "restart")))
        return 0;
    f = fopen(file, "a");
    if (!f)
        return 1;
    fprintf(f, "%s %s\n", argv[2], argv[3]);
    return fclose(f) ? 1 : 0;
}

int main(int argc, char **argv)
{
    opts_t o;
    const char *cmd;
    char *cluster = NULL;
    int rc;

    if (argc < 2 || !strcmp(argv[1], "-h") || !strcmp(argv[1], "--help") || !strcmp(argv[1], "help")) {
        fputs(usage_text, argc < 2 ? stderr : stdout);
        return argc < 2 ? 2 : 0;
    }
    if (!strcmp(argv[1], "--bash-completion")) {
        fputs(bash_completion, stdout);
        return 0;
    }
    if (!strcmp(argv[1], "__systemctl"))
        return record_action(argc, argv);
    if (!strcmp(argv[1], "--version")) {
        printf("cnc %s\n", CNC_VERSION);
        return 0;
    }
    parse_opts(argc, argv, &o);
    color_init(o.json ? "never" : o.color);
    if (!o.args.n)
        die("no command (see cnc --help)");
    cmd = o.args.v[0];

    if (!strcmp(cmd, "init"))
        rc = cmd_init(&o);
    else if (!strcmp(cmd, "use"))
        rc = cmd_use(&o);
    else if (!strcmp(cmd, "restore"))
        rc = cmd_restore(&o);
    else {
        cluster = current_cluster(&o);
        if (!strcmp(cmd, "group"))
            rc = cmd_group(&o, cluster);
        else if (!strcmp(cmd, "node"))
            rc = cmd_node(&o, cluster);
        else if (!strcmp(cmd, "set"))
            rc = cmd_set_rm(&o, cluster, 1);
        else if (!strcmp(cmd, "rm"))
            rc = cmd_set_rm(&o, cluster, 0);
        else if (!strcmp(cmd, "batch"))
            rc = cmd_batch(&o, cluster);
        else if (!strcmp(cmd, "get"))
            rc = cmd_get(&o, cluster);
        else if (!strcmp(cmd, "list"))
            rc = cmd_list(&o, cluster);
        else if (!strcmp(cmd, "log"))
            rc = cmd_log(&o, cluster);
        else if (!strcmp(cmd, "show"))
            rc = cmd_show(&o, cluster);
        else if (!strcmp(cmd, "undo"))
            rc = cmd_undo(&o, cluster);
        else if (!strcmp(cmd, "fsck"))
            rc = cmd_fsck(&o, cluster);
        else if (!strcmp(cmd, "analyse") || !strcmp(cmd, "analyze"))
            rc = cmd_analyse(&o, cluster);
        else if (!strcmp(cmd, "backup"))
            rc = cmd_backup(&o, cluster);
        else if (!strcmp(cmd, "complete"))
            rc = cmd_complete(&o, cluster);
        else if (!strcmp(cmd, "plan"))
            rc = cmd_apply(&o, cluster, 1);
        else if (!strcmp(cmd, "apply"))
            rc = cmd_apply(&o, cluster, 0);
        else if (!strcmp(cmd, "maint") || !strcmp(cmd, "ready"))
            rc = cmd_maint(&o, cluster, !strcmp(cmd, "maint"));
        else if (!strcmp(cmd, "status"))
            rc = cmd_status(&o, cluster);
        else if (!strcmp(cmd, "replace"))
            rc = cmd_replace(&o, cluster);
        else if (!strcmp(cmd, "bind"))
            rc = cmd_bind(&o, cluster);
        else if (!strcmp(cmd, "versions"))
            rc = cmd_versions(&o, cluster);
        else if (!strcmp(cmd, "diff"))
            rc = cmd_diff(&o, cluster);
        else if (!strcmp(cmd, "drift"))
            rc = cmd_drift(&o, cluster);
        else if (!strcmp(cmd, "logs"))
            rc = cmd_logs(&o, cluster);
        else if (!strcmp(cmd, "enroll"))
            rc = cmd_enroll(&o, cluster);
        else if (!strcmp(cmd, "revoke"))
            rc = cmd_revoke(&o, cluster);
        else if (!strcmp(cmd, "agents"))
            rc = cmd_agents(&o, cluster);
        else if (!strcmp(cmd, "mon"))
            rc = cmd_mon(&o, cluster);
        else if (!strcmp(cmd, "alerts"))
            rc = cmd_alerts(&o, cluster);
        else if (!strcmp(cmd, "secret"))
            rc = cmd_secret(&o, cluster);
        else if (!strcmp(cmd, "serve"))
            rc = cmd_serve(&o, cluster);
        else
            die("unknown command '%s' (see cnc --help)", cmd);
    }
    free(cluster);
    free(o.args.v);
    return rc;
}
