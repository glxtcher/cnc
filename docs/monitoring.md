# Monitoring: checks, alerts, webhooks

Checks are settings, so you set one on a group and every node in it gets
it. The agent runs them on the node; `cnc serve` keeps their states and
posts alerts to webhooks.

- [Add checks](#add-checks)
- [Check kinds](#check-kinds)
- [See the states](#see-the-states)
- [Secrets](#secrets)
- [Webhooks](#webhooks)
- [How alerts behave](#how-alerts-behave)
- [Verifying a webhook signature](#verifying-a-webhook-signature)

## Add checks

```sh
cnc set 'prod.mon.check[root].disk' / -i                 # every node in the cluster
cnc set 'prod.mon.check[root].crit' 95% -i
cnc set 'prod.app.mon.check[health].http' http://127.0.0.1/health -i
cnc set 'prod.app.mon.check[health].every' 30s -i
cnc set 'prod.db.mon.check[mysql].svc' mysql -i
cnc set 'prod.lb.mon.check[backends].haproxy' 'down > 0' -i
cnc set 'prod.mon.check[raid].cmd' /usr/lib/nagios/plugins/check_raid -i
cnc set 'prod.app.mon.check[errors].log' 'error > 20 / 5m' -i
cnc set 'prod.app.mon.check[errors].source' nginx-error -i
```

`mon.*` settings take effect without `cnc apply`: `cnc serve` sends each
agent its checks within about 10 s.

Turn a check off on one group by blocking it:

```sh
cnc set 'prod.db.mon.check[root].disk' '{{ rm }}' -i
```

## Check kinds

| Kind | Target | Default ok / warn / crit |
|------|--------|--------------------------|
| `disk` | mount point | used space or inodes, whichever is higher: warn 80%, crit 90% |
| `mem` | `yes` | memory in use: warn 90%, crit 95% |
| `load` | `1m`, `5m`, `15m` | load per CPU: warn 2.0, crit 4.0 |
| `svc` | unit | active ok, activating/reloading warn, else crit |
| `http` | `http(s)://HOST[:PORT]/PATH` | `expect`ed status (default below 400) within timeout, else crit; `warn`/`crit` on response time (`500ms`, `2s`) |
| `tcp` | `HOST:PORT` | connect within timeout, else crit; `warn`/`crit` on time |
| `haproxy` | `[BACKEND] down > N` | crit when more than N servers are DOWN |
| `cmd` | shell command | exit 0 ok, 1 warn, 2 crit (Nagios); first output line is the value |
| `log` | `[LEVEL] [/PATTERN/] > N / WINDOW` | crit when more than N matching records in the window; `warn` is a count |

Every check takes `every` (default `60s`; log checks `10s`), `timeout`
(default `10s`), `warn`, `crit` and `for`. A check whose settings do not make
sense shows as `warn` with the reason, so a typo does not pass quietly.

`cnc serve` adds two checks per enrolled node: `node-silent` (crit when the
agent sent nothing for 3 minutes) and `skew` (warn when its clock is more
than 1 s off).

## See the states

```
$ cnc mon
NODE                     HOST           CHECK              STATE SINCE   VALUE
prod.app[2]              app-3          root               ok    2s      13% used, 1% of inodes, 60.0 GiB free
prod.app[2]              app-3          skew               ok    2s      within 1 s of the controller

$ cnc mon app --failed           # only warn and crit
$ cnc mon -o json                # node, host, check, state, since, checked, value
```

States are kept in `$CNC_HOME/<cluster>/alerts/state`, so `cnc mon` works
while `cnc serve` is down (it warns that the states may be old). Every state
change is also an event in `cnc logs`.

## Secrets

A webhook signing key must not sit in a setting (it would be in the
journal, plans and backups). Store it as a secret:

```sh
$ echo "$HOOK_SECRET" | cnc secret set ops-hook
secret ops-hook set; use it as @secret:ops-hook
$ cnc secret list
ops-hook
$ cnc secret rm ops-hook
```

## Webhooks

```sh
cnc set 'prod.mon.notify[ops].webhook' https://hooks.example.com/cnc -i
cnc set 'prod.mon.notify[ops].on' crit,recover -i        # default: warn,crit,recover
cnc set 'prod.mon.notify[ops].secret' @secret:ops-hook -i
cnc mon test ops                                         # post a test alert now
cnc alerts                                               # queued, then recently posted
```

Body of a post:

```json
{"cluster": "prod", "time": 1796967444323, "text": "prod: web[0] root ok -> crit (93% used, ...)",
 "alerts": [{"node": "prod.web[0]", "host": "web-1", "check": "root", "from": "ok", "to": "crit",
             "value": "93% used, 2% of inodes, 3.1 GiB free", "since": 1796967443067, "time": 1796967443230}]}
```

Alerts from `log` checks also carry `"lines"`: the last 5 matching records,
redacted on the node.

## How alerts behave

- **Held**: a state must hold for `for` (default `2m`; `mon.for` on a group
  or cluster, `mon.check[NAME].for` per check) before it alerts.
- **Grouped**: alerts within 30 s go out as one post per notifier.
- **Never lost**: each alert waits as a file in
  `$CNC_HOME/<cluster>/alerts/queue/` until posted; retries after 10 s, 20 s,
  40 s, ... up to hourly, across restarts; given up after a day.
- **Quiet in maintenance**: nodes in `cnc maint`, or in the current batch of
  a rolling apply, alert nothing. Once ready, a state that still differs is
  posted.
- **Logged**: alerts, posts and failures go to `cnc logs`; posts also to
  `$CNC_HOME/<cluster>/alerts/log`. Only the hook's site is logged, never
  its path.
- **https** uses the system's libssl, loaded when first needed;
  certificates are checked against the system store (`CNC_CA_FILE` for
  another).

## Verifying a webhook signature

With a secret, each post has `X-Cnc-Timestamp` (ms) and
`X-Cnc-Signature: sha256=<hex>`, the HMAC-SHA256 of `TIMESTAMP.BODY` keyed
with the secret. A receiver in Python:

```python
import hmac, hashlib, time

def valid(secret: bytes, headers, body: bytes) -> bool:
    ts = headers["X-Cnc-Timestamp"]
    if abs(time.time() * 1000 - int(ts)) > 5 * 60 * 1000:
        return False                      # too old: refuse replays
    want = hmac.new(secret, ts.encode() + b"." + body, hashlib.sha256).hexdigest()
    return hmac.compare_digest("sha256=" + want, headers["X-Cnc-Signature"])
```
