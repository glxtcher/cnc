/* mon.h - checks: mon.check[NAME] settings, their wire form, and the state cnc serve keeps
 *
 * A check is a setting, so it is set once on a group and every node gets it:
 *
 *   mon.check[NAME].KIND = TARGET      one of
 *       disk = /           used space and inodes of a mount, in %   (warn 80%, crit 90%)
 *       mem = yes          memory in use (MemAvailable), in %        (warn 90%, crit 95%)
 *       load = 1m|5m|15m   load average per CPU                      (warn 2.0, crit 4.0)
 *       svc = UNIT         the unit is active (systemctl is-active)
 *       http = URL         a GET answers with an expected status (expect = 200, 2xx, 200-399)
 *       tcp = HOST:PORT    a connect works
 *       haproxy = [BACKEND] down > N    backend servers HAProxy has DOWN
 *       cmd = COMMAND      exit 0 ok, 1 warn, 2 crit (Nagios plugins); its first line is the value
 *       log = [LEVEL] [/RE/] > N / WINDOW   crit when more records match in the window
 *                          (error > 20 / 5m); .source = NAME[,NAME] (default: every one);
 *                          warn = a count; the last matching lines go with the alert
 *   mon.check[NAME].every = 60s        how often (at least 1s)
 *   mon.check[NAME].timeout = 10s
 *   mon.check[NAME].warn / .crit       thresholds: 80%, 2.0, or a time for http and tcp (500ms, 2s)
 *
 * The controller adds two checks per enrolled node: node-silent (crit when the
 * agent has sent nothing for 3 summaries) and skew (warn when the node's clock
 * is more than 1 s off).
 *
 * Wire form, controller to agent, CHECKS: repeated tag 1, nested: 1 name, 2 kind,
 * 3 target, 4 every ms, 5 timeout ms, 6 warn, 7 crit, 8 expect, 9 for a log check: a
 * LOGQ body (logwire.h) with its sources, level and pattern, and the window in ms as
 * its since. It replaces the
 * agent's checks; ones that did not change keep running and keep their state.
 *
 * Agent to controller, CHECK: on a change of state, and a summary of every
 * check once a minute. Repeated tag 1, nested: 1 name, 2 state (0 ok, 1 warn,
 * 2 crit), 3 value, 4 since (ms), 5 last run (ms), 6 a line (repeated: a log check's last
 * matching records, redacted); tag 9 the node's clock (ms),
 * tag 10 "change" or "summary". A summary lists every check the agent has.
 */
#ifndef CNC_MON_H
#define CNC_MON_H

#include "conn.h"
#include "resolve.h"
#include "util.h"

#include <stdint.h>

enum { MON_OK, MON_WARN, MON_CRIT };

#define MON_EVERY_MS 60000
#define MON_TIMEOUT_MS 10000
#define MON_SUMMARY_MS 60000 /* the agent's summary */
#define MON_SKEW_MS 1000

typedef struct {
    char *name, *kind, *target;
    char *warn, *crit, *expect; /* "" when not set and the kind has no default */
    int every_ms, timeout_ms;
    int64_t for_ms;             /* how long a state must hold before it alerts; -1: mon.for's (not sent) */
    uint8_t *logq;              /* log: a LOGQ body with its sources, level and pattern */
    size_t logq_len;
} moncheck_t;

#define MON_LOG_EVERY_MS 10000
#define MON_LOG_LINES 5

/* "[LEVEL] [/RE/] > N / WINDOW" (or >= N): 0 ok, -1 bad. *level 0 when not given, *re NULL */
int mon_log_parse(const char *expr, int *level, char **re, int *at_least, int64_t *window_ms);

/* mon.notify[NAME]: where alerts go
 *   webhook = URL        http:// or https://, a POST of JSON
 *   on = warn, crit, recover   which changes it gets (default all three)
 *   secret = @secret:NAME      signs each post (X-Cnc-Signature); the value is in $store/secrets/NAME
 *   format = json        the only one yet
 * mon.for = 2m           how long a state must hold before it alerts (a check's own "for" wins)
 */
enum { MON_ON_WARN = 1, MON_ON_CRIT = 2, MON_ON_RECOVER = 4 };

typedef struct {
    char *name, *url, *secret, *format; /* secret: the NAME of @secret:NAME, or "" */
    int on;
} monnotify_t;

#define MON_FOR_MS 120000

int mon_notifies(const kvlist_t *st, monnotify_t **out, strv_t *bad);
void mon_notifies_free(monnotify_t *v, int n);
/* mon.for of a node: MON_FOR_MS when not set or bad */
int64_t mon_for_default(const kvlist_t *st);
/* does a change from one state to another go to this notifier */
int mon_notify_wants(const monnotify_t *n, int from, int to);
int mon_secret_name_ok(const char *s);

/* a node's checks from its settings, by name; each bad one goes to *bad as "NAME\tWHY" */
int mon_checks(const kvlist_t *st, moncheck_t **out, strv_t *bad);
void mon_checks_free(moncheck_t *v, int n);
void mon_checks_encode(const moncheck_t *v, int n, tlv_t *t);
int mon_checks_decode(const uint8_t *b, size_t len, moncheck_t **out);
int mon_check_eq(const moncheck_t *a, const moncheck_t *b);

/* "60s", "1m", "500ms", "2h"; a bare number is seconds. -1 if bad */
int64_t mon_dur_ms(const char *s);
/* a threshold in the kind's unit (%, load, or ms for http and tcp); -1 if bad */
int mon_threshold(const char *kind, const char *s, double *v);
/* ok, warn or crit for a measured value; an empty threshold never fires */
int mon_grade(const moncheck_t *k, double v);
/* expect = "200", "200,204", "2xx", "200-399"; empty: below 400 */
int mon_expect_ok(const char *expect, int status);
/* "[BACKEND] down > N" or ">= N"; 0 ok, -1 bad */
int mon_haproxy_parse(const char *target, char **backend, int *at_least);

const char *mon_state_name(int s);
int mon_state_parse(const char *s); /* -1 if not one */

/* what cnc serve keeps in $store/alerts/state:
 * node TAB check TAB state TAB since TAB checked TAB value [TAB notified] */
typedef struct {
    char *node, *check, *value;
    int state;
    int64_t since, checked; /* epoch ms */
    int owner;              /* serve only: who sets it (MON_AGENT, MON_SERVE) */
    int notified;           /* the state the notifiers last heard of */
    strv_t lines;           /* serve only, not kept: a log check's last matching lines */
} monstate_t;

enum { MON_AGENT, MON_SERVE };

int mon_state_read(const char *path, monstate_t **out, int *n); /* a missing file is none */
int mon_state_write(const char *path, const monstate_t *v, int n);
void mon_state_free(monstate_t *v, int n);
char *mon_state_path(const char *store);

#endif
