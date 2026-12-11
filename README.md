# cnc

Command and control for clusters of standalone servers. Every cluster, group,
node, host setting and application setting has one address, and one
controller is the only place that changes them. confctl is the component that
edits application config files.

```sh
cnc init prod --domain cluster-domain.com
cnc group add app --roles master,slave -i
cnc node add app app-1 --role master -i
cnc group add cache -i && cnc node add cache cache-1 -i
cnc set app[master].net.vpc.ipv4 10.0.3.1/16            # shows the plan
cnc set app[master].net.vpc.ipv4 10.0.3.1/16 -i         # writes it
cnc set cache.varnish.backend[app].host '{{ @app[*].net.vpc.ipv4 }}' -i
cnc get cache[0].varnish.backend[app].host               # 10.0.3.1/16
cnc log app[master].net
```

Changes are a dry run until you add `-i`. The plan lists every node whose
values change, including nodes that only reference the changed value.

`set -i` changes the desired state. `apply` brings the nodes to it:

```sh
cnc status              # per node: last applied record, settings still to apply, maintenance
cnc plan                # what apply would change, per node and layer
cnc apply -i            # do it; the result per node goes into the log
```

A node with an enrolled agent (see Agents) is changed through it. Every other
node is simulated: a directory that stands for its root,
`$CNC_HOME/<cluster>/sim/<group>.<index>/`. Layers with a module today:

| Layer | Written as |
| --- | --- |
| applications (`nginx`, `varnish`, `haproxy`, `redis`, `mysql`, `opensearch`, `elasticsearch`, `php`, `sshd`, `docker`, `gitlab`) | confctl batch on the app's own file, so comments and hand edits stay |
| `hostname` | `/etc/hostname` |
| `net.<purpose>` (`ipv4`, `ipv6`, `gw`, `dns`, bound by `mac` or `dev`) | systemd-networkd, `/etc/systemd/network/10-cnc-<purpose>.network` |
| `sysctl` | `/etc/sysctl.d/90-cnc.conf` |
| `pkg[NAME].version` (a version, `latest` or `absent`) | the node's package manager: apt-get, dnf or apk |
| `svc[UNIT].enabled` (`yes`/`no`), `svc[UNIT].state` (`running`/`stopped`) | systemctl enable/disable, start/stop |
| `fw.policy` (`accept`/`drop`), `fw.allow[NAME]`, `fw.deny[NAME]` (`443/tcp`, `8000-8100/udp from 10.0.0.0/16,fd00::/8`) | an nftables table `inet cnc` in `/etc/nftables.d/cnc.nft`, loaded with `nft -f` |

On a node with an agent, the files are written first, then the actions run in
this order: packages (apt keeps cnc's config files), host changes (hostname,
network, sysctl, firewall), services, then the reloads confctl asked for. If
one of them fails, the files go back. On a simulated node the
actions are listed in `<root>/.cnc-actions`. Other layers (`users`, `disk`,
...) are listed in the plan as having no module yet and stay pending.

`hw.*` are facts: an enrolled agent reports them
(see Agents); on simulated nodes you set them yourself
(`cnc set cache[0].hw.ram 16G -i`). Calculations such as `{{ hw.ram / 4 }}`
are worked out per node at apply time.

## Build and test

One Makefile, a C11 compiler, and python3 for confctl:

```sh
make            # bin/cnc (controller) and bin/cncd (agent)
make test       # unit tests, end-to-end tests, then confctl's own tests
make check      # the C tests under AddressSanitizer and UndefinedBehaviorSanitizer
make install    # to /usr/local, or PREFIX=...; confctl goes to PREFIX/lib/cnc/confctl
```

Vendored: confctl in `vendor/confctl`, Monocypher (X25519,
ChaCha20-Poly1305, BLAKE2b; BSD-2 or CC0) in `vendor/monocypher`, and libtp
(the thread pool `cnc serve` runs on) in `vendor/libtp`.
confctl is vendored in `vendor/confctl`; `vendor/confctl/COMMIT` names the
confctl commit it was taken from. cnc runs `$CNC_CONFCTL` if set, else the
installed or vendored copy, else `confctl` from PATH.

Bash completion knows the live tree (groups, roles, hosts, setting paths):

```sh
source <(cnc --bash-completion)
```

## Addresses

```
[CLUSTER.]GROUP[NODES].PATH

prod.app[master].net.vpc.ipv4       role
app[2].hostname                     index (0-based, -1 = last)
app[1..3].pkg[nginx].version        range
app[*].sysctl.vm.swappiness         every node
app[app-2].x   app["master"].x      hostname (quoted: always a hostname)
search[?hw.ram >= 64G].x            condition
app.nginx.worker_processes          the group itself: every app node inherits it
[cluster-domain.com].app[0].x       the domain instead of the short name
cluster-domain.com:app[0].x         the same
```

After `cnc use prod` the cluster name can be left out. Groups nest (`lb.web`),
and the longest group name wins. Everything after the node is the setting's
path; for application layers it is confctl's path syntax.

A node's value is the most specific one set: node, then role (in the order the
group declares its roles), then group, then enclosing groups, then the
cluster. `{{ rm }}` as a value removes an inherited setting on that level.

`@ADDR` as a whole value, or `{{ @ADDR }}` inside one, is another setting's
value; over several nodes it is a list joined by `, `. References are worked
out when the change is planned, and a cycle is refused. Other `{{ }}`
expressions (`{{ hw.ram / 2 }}`) are kept for the node to work out.
`net.<purpose>.addr` is `net.<purpose>.ipv4` without its prefix, for configs
that want a plain host (`{{ @app[*].net.vpc.addr }}`).

## Agents

`cncd` runs on every node. It connects to the controller over cnc's own
protocol (Noise over TCP, port 7531), never over SSH.

```sh
# on the controller
cnc set prod.cnc.controller 10.0.0.1:7531 -i   # where agents reach it (else this host's name)
cnc serve -d                                    # in the background (or as a service)
cnc enroll app app-4 --role slave -i            # adds the node if it is new, prints:
#   cncd enroll 10.0.0.1:7531 3f9a...           # a one-time token, valid 15 minutes

# on app-4
cncd enroll 10.0.0.1:7531 3f9a...               # binds this node's key to app[3]
cncd run -d                                     # stays connected, in the background; reports facts
cncd get app[master].net.vpc.addr               # any value, resolved by the controller
source <(cncd --bash-completion)                # completion on the node, from the controller
```

The token is the secret of the enrollment handshake (`Noise_XXpsk3`), so only
the node it was printed for can use it, once. After that the agent connects
with its own key (`Noise_IK`), and the controller knows the node by that key
alone. `cnc revoke app[3] -i` forgets the key; a new disk or board needs a new
`cnc enroll` for the same host, which replaces the key.

Facts the agent reports: `host`, `hw.cpus`, `hw.ram`, `hw.nic.<dev>.mac`,
`os.id`, `os.version`, `os.kernel`, `os.arch`, `agent.version`,
`agent.backends`, plus any `path = value` lines in `$CNCD_HOME/facts` (a rack,
a fixed value). A reported fact wins over a stored setting with the same path,
and `cnc get --origin` says `fact app[3]`. When facts change (more memory, a
new NIC), the change goes into the log.

```sh
cnc agents              # per node: key, status, last contact and from where, facts
cnc log app[3]          # enrollment, revocation and fact changes are records too
```

**Apply through the agent.** confctl runs on the controller, so nodes need no
python. `cnc apply` fetches the files a change touches (an app's config files
and the ones it includes, never whole directories: keys stay on the node)
into a staging root, changes them there exactly as on a simulated node, and
sends the agent what differs, each file with the hash of what was read. The
agent writes nothing if any of them changed on the node since; otherwise it
writes them and does the reloads confctl asked for (a restart where a reload
does not apply the change, such as a new port). If a reload fails, the old
files go back. Either way the result is in the log, and what did not apply
stays pending in `cnc status`. `cnc apply` needs `cnc serve` running: it hands
the agent its work over `$CNC_HOME/<cluster>/serve.sock`.

`cnc serve` logs one line per event, `[time] [who] what`, to stderr. With
`-d` it forks into the background once its port is open, and the same lines
(no colors) go to the systemd journal when there is one (`journalctl -t cnc`,
failures at priority err), else they are appended to `/var/log/cnc.log`. `cncd run -d` does the same with
its own lines: the journal as `cncd`, else `/var/log/cncd.log`.

`cnc serve` runs one libtp task per connection on a few threads. A task
waiting on its socket is suspended and its thread runs other tasks, so idle
agents cost a little memory and no thread. Reads and completion run
`cnc get` / `cnc complete` as a child process: agents see exactly what the
command line shows.

## Load balancers and maintenance

A load balancer front is named by its use and says which nodes are behind it,
as a node selector (no `@`):

```sh
cnc set lb.web.front[https].listen 443 -i
cnc set lb.web.front[https].tls on -i                # crt: front[https].crt
cnc set lb.web.front[https].back 'cache[*]' -i
cnc set lb.web.front[https].back_port 80 -i          # default: the listen port
cnc get lb.web[0].front[https].server[cache-1]       # 10.0.4.1:80 check
```

Each node behind it gives a derived setting `front[NAME].server[HOST]`, its
`net.vpc.addr` (or `.back_net`) and port. A node added to `cache` shows up on
the balancers in the plan. `.proto` is `http` (default) or `tcp`;
`.balance` is passed on. The `front` layer is written as HAProxy config
through confctl (`frontend NAME`, `backend NAME`, one `server` line per node).
`udp` fronts need another engine and say so in the plan.

```sh
cnc maint cache[0]            # the plan: which balancers, which server lines
cnc maint cache[0] -i         # drain, then out of service
cnc ready cache[0] -i         # back in, waiting for the health check
cnc status                    # "in maintenance"
```

`cnc maint` writes `cnc.state = maint` for the node. On every balancer the node
is behind, the agent first drains the server through HAProxy's runtime API
(`set server B/S state drain`, then `show stat` until its sessions are gone or
`--timeout`, default 120s, then `state maint`). Then the `front` layer alone is
applied, so the server line says `disabled` and a reload keeps it out. Other
pending changes on the balancer stay pending. `cnc ready` goes the other way:
config first, then `state ready`, and it waits until the check says UP. Each
step's result goes into the log. A balancer without an agent gets the config
change only. The agent finds the runtime socket at `CNCD_HAPROXY_SOCK`
(default `/run/haproxy/admin.sock`, which needs `stats socket ... level admin`).

### Rolling apply

```sh
cnc apply app --rolling 2 --canary 1 --pause 10m        # the batches, and what changes
cnc apply app --rolling 2 --canary 1 --pause 10m -i
```

The nodes with something to apply go in batches: the first `--canary` nodes,
then `--rolling N` at a time, with `--pause` between batches. Before its
batch, a node behind a load balancer front is drained there at runtime (the
same step as `cnc maint`, without changing the config). After the batch it is
made ready, which waits for HAProxy's health check: that is the gate. A failed
drain, apply or health check stops the rollout. The nodes not reached keep
their changes pending, and `cnc status` shows them. Each batch is its own record
in the log. Nodes in maintenance stay out of their balancers. `--no-drain`
skips the balancers.

### Hardware changes

```sh
cnc replace app[2] --with app-7 -i    # new hardware for app[2]
cnc bind app[2].net.vpc               # the NICs its agent reports, and what each is bound to
cnc bind app[2].net.vpc ens19 -i      # or a MAC: 52:54:00:12:34:57
```

`cnc replace` keeps the node's index, roles and settings and gives it a new
host. A `hostname` that was the old host's name follows it. The node goes
into maintenance, and its balancers get the new server line, disabled. The
old agent key, its facts and what was applied to the node are forgotten, so the
next `cnc apply` writes the full config. It prints the one-time `cncd enroll`
line for the new host, and the steps after: `cnc bind` for purposes that were
bound by MAC, `cnc apply`, `cnc ready`. `cnc bind` checks the NIC against the
agent's `hw.nic.<dev>.mac` facts (`--force` binds one it has not reported),
refuses a NIC that another purpose already uses, and removes the other kind of
binding (`.dev` for a MAC, `.mac` for a name). New disks or more memory need no
command: they arrive as fact changes in the log and re-plan what uses them.

### Config file versions

Each config file cnc writes on a node gets a version, `MAJOR.MINOR.PATCH`,
bumped by every apply that changes it. The first one is `1.0.0`. A setting
removed, or a change that needs a restart, makes it MAJOR. A setting added
makes it MINOR, and a changed value PATCH. A node with an agent gets the new
version only once the agent has written the file.

```sh
cnc versions app                                  # the current version of each file
cnc versions app[2] -v                            # every version, with its record and time
cnc diff app[2] /etc/nginx/nginx.conf 1.4.0 2.0.0 # what changed; the second defaults to the current
```

The apply's line in the log names the new versions. Every version's content
is kept under `$CNC_HOME/<cluster>/blobs/` by its sha256.

### Drift

A config file changed on the node outside cnc is drift: its content is no
longer the newest version cnc wrote. cnc reads it through the agent, or from
the simulated root.

```sh
cnc drift                                          # every node; exits 1 if a file drifted
cnc drift app[2] -v                                # with the diff against cnc's version
cnc drift revert app[2] /etc/nginx/nginx.conf -i   # cnc's version back, then the reload
cnc drift adopt app[2] /etc/nginx/nginx.conf -i    # keep the node's file as the next version
```

Both `revert` and `adopt` show the diff first and go into the log. A revert
through the agent is refused if the file changes again in between, and a failed
reload puts the node's file back. `adopt` keeps the hand edit, because
confctl only changes what cnc sets. A value that cnc also sets is still cnc's:
change that with `cnc set`.

## Log sources

Each node's logs are named in the configuration, so cncd only ever reads what
a setting declares. The layers a node has bring their usual sources:
nginx-access and nginx-error, haproxy, mysql, redis, opensearch, and journal
sources for varnish, php-fpm, sshd and docker. A setting adds a source or
changes any field of one:

```
prod.app.logs.source[shop].path = /srv/shop/log/app-*.log
prod.app.logs.source[shop].format = iso
prod.app.logs.source[shop].tz = Europe/Berlin
prod.app.logs.source[shop].redact = card=[0-9]+
prod.db.logs.source[mysql].journal = mysql
prod.app.logs.source[nginx-error].off = yes
```

```sh
cnc analyse sources app          # each node's sources, set or from a layer; -o json
```

On a node, `cncd logs` shows how a source is read:

```sh
cncd logs files /var/log/nginx/access.log     # the rotated files, oldest first, and the format found
cncd logs parse /var/log/nginx/access.log --since 2h --level warn
cncd logs parse journal:mysql --grep deadlock -o json
```

- **Rotation order.** A path names the live file. Its siblings come first, oldest first: `access.log.3.gz`, `access.log.2.gz`, `access.log.1`, then logrotate's `dateext` names (`app.log-20261210.gz`) by date. A pattern (`app-*.log`) is ordered by mtime. Gzip files are known by their content and read as a stream, with a built-in inflate that checks each member's CRC.
- **Timestamps.** Every record gets UTC epoch milliseconds. The formats are found from the first 200 lines, or named with `format`:

  | Format | Example |
  |--------|---------|
  | `iso` | `2026-12-11T03:20:27.123+01:00`, `2026-12-11 04:20:27,123`, `2026/12/11 04:20:27`, `[2026-12-11T04:20:27,123]` |
  | `syslog` | `Dec 11 04:20:27` (the year from the file's mtime; a December line in a January file is last year's) |
  | `clf` | `[11/Dec/2026:04:20:27 +0100]`, HAProxy's `[11/Dec/2026:04:20:27.123]` |
  | `dmy` | `11 Dec 2026 04:20:27.123` (Redis) |
  | `epoch` | `1796959227.5` or `1796959227123` at the start of a line |
  | `regex:PATTERN` | the first group holds a timestamp in any of the above |

  Aliases: `nginx` and `apache` (clf, with the level from the status code), `haproxy`, `mysql`, `opensearch`, `redis`, `nginx-error`. A time written without a zone takes `tz`, or the node's zone.
- **Records.** A line without a timestamp, such as a stack trace, belongs to the record before it (up to 64 KiB). The level comes from the line (`ERROR`, `[warn]`, `WARNING:`), from the status code of an access log, or from the journal's priority. Each record carries its file, its byte offset and its sequence number in the source, which later make pulls resumable.
- **journald.** `journal:UNIT` reads the journal through libsystemd, loaded at run time: nodes without it still run cncd and only lose journal sources.

### Pulling logs

`cnc analyse fetch` asks the agents for their records and prints them merged, ordered by time, then host, then service, then the order each source wrote them in:

```sh
cnc analyse fetch app --since 2h --level warn          # every source of the app nodes
cnc analyse fetch app[1] --source nginx-access,php-fpm --since 2026-12-11T04:00 --until 30m
cnc analyse fetch --grep 'deadlock|timeout' -o json    # ms, node, host, service, source, level, text, file, offset, seq
cnc analyse fetch db -v                                # also how many records each source gave
```

`--since` and `--until` take a time (`2026-12-11T04:00`, local unless it has a zone, or epoch seconds or milliseconds) or how long ago (`90s`, `15m`, `2h`, `3d`). Filters run on the node, so only matching records travel.

- **A port per pull.** The `cnc analyse` process binds a random free port from `analyse.ports` (default `7600-7699`, `0` for any) and asks each node through `cnc serve` to connect back to it. The agent connects to the host it already reaches the controller at, with the same Noise_IK keys as its own connection. A connection is only taken from the key of a node that was asked, with the 32-byte token made for that node, and each token works once. The port closes when every node is done. Records never pass through `cnc serve`, and its connections to the agents stay free for applies and steps.
- **Firewalls.** Nodes must be able to reach the controller on `analyse.ports`. When one cannot, it says so at once: `cannot connect to ctl:7642 (is the controller's analyse.ports range open to this node?)`.
- **On the wire.** Records go in blocks of up to 256 KiB, delta-encoded and deflated (about a quarter of their size for typical log lines), each block readable on its own. `redact` patterns are applied on the node, before a record leaves it.
- **Clocks.** Each node reports its clock as it answers. A node whose clock is more than a second off is named after the records, and its times are left as it wrote them.
- **Failures.** A node that is offline, not enrolled, or whose connection breaks is named on stderr with the reason; the others' records are still printed, and the exit status is 1.

### Analysis sessions

`cnc analyse pull` keeps what it pulls in a session, so an incident can be looked at from every side without asking the nodes again. `cnc analyse` alone opens a shell on the session, with completion of commands, nodes and sources when the system has libreadline (loaded at run time). Every shell command is also a subcommand, for scripts:

```sh
cnc analyse pull app --since 2h                     # into the current session (default: "default")
cnc analyse show --since 03:10 --until 03:20        # merged; a time of day is on the session's last day
cnc analyse show app[1] --source nginx-access --level warn
cnc analyse around 03:14:07.250 30s                 # every host, 30 s either side
cnc analyse grep 'deadlock|timeout'
cnc analyse count by host,service per 1m            # also -o json
cnc analyse export --since 03:10 > incident.json    # show as JSON
cnc analyse -s incident-42 pull db --since 1d       # a named session; it becomes the current one
cnc analyse list                                    # sessions, sizes, time spans; use NAME, drop NAME
```

Records print in local time with their host and service: `[2026-12-11 04:14:07.250] [app-2] [nginx] "GET /cart" 502`. Errors are red and warnings yellow when colors are on.

- **Storage.** A session is `$store/analyse/NAME/`, with one segment per node and source (mode 0600). A segment is a run of blocks of up to 4096 records, each sorted by time and stored as columns (time and sequence deltas, levels, offsets, lengths, then the texts) under deflate: a million access log lines of 75 MB take about 11 MB. Only the block index stays in memory, so a query reads just the blocks in its time range (`around` on a million lines takes about 10 ms).
- **Merge.** `show` and the others merge the segments with a heap, decoding one block per segment at a time, so memory does not grow with the session. Lines a service writes slightly out of order are sorted as they are written; a block that still overlaps the one before it starts a new run, and the merge reads every run.
- **Pulling again.** A pull replaces what the session holds for each node and source it pulls. A node or source that fails keeps what the session had of it.
- **Size and age.** A session is capped at `analyse.max` (default `2G`); past it the oldest blocks are dropped. Sessions not used for 7 days are removed.

### Following

```sh
cnc analyse follow app                          # what is written from now on, every source, merged
cnc analyse follow db --source mysql --level warn
cnc analyse follow lb --since 10m -o json       # what came before too; one JSON object a line
```

- **On the node.** The agent reads the source as a pull does, then keeps the newest file open at its end and is woken by inotify. A file renamed away (logrotate) is read to its end, then the new one from its start; a file cut shorter while open (`copytruncate`) is read again from its start; for a pattern, the newest file is followed; a journal source follows the journal. A record at the end waits until its file has been quiet for a second, as the lines after it may still belong to it.
- **Heartbeats.** Every 500 ms the agent sends what is new and its clock: everything written before then has been sent. A node that sends nothing for 60 s is given up, and an agent that stops ends its streams.
- **Order.** A record is printed once every node still followed has reported at least 2 s past it, so a slower node's lines land in their place and the output never stalls. A node that goes away is named on stderr and the others go on. `^C` stops.

## Checks

A check is a setting, so it is set once on a group and every node gets it.
The agent runs it on the node; `cnc serve` keeps what each check says.

```sh
cnc set 'prod.mon.check[root].disk' / -i
cnc set 'prod.mon.check[root].crit' 95% -i
cnc set 'prod.app.mon.check[health].http' http://127.0.0.1/health -i
cnc set 'prod.app.mon.check[health].every' 30s -i
cnc set 'prod.db.mon.check[mysql].svc' mysql -i
cnc set 'prod.lb.mon.check[backends].haproxy' 'down > 0' -i
cnc set 'prod.mon.check[raid].cmd' /usr/lib/nagios/plugins/check_raid -i
cnc set 'prod.app.mon.check[errors].log' 'error > 20 / 5m' -i
cnc set 'prod.app.mon.check[errors].source' nginx-error -i

cnc mon                  # every node's checks, the bad ones first
cnc mon app --failed     # only warn and crit
cnc mon -o json
```

| kind | target | ok, warn, crit |
|------|--------|----------------|
| `disk` | a mount point | used space or inodes, whichever is higher: warn 80%, crit 90% |
| `mem` | `yes` | memory in use (from MemAvailable): warn 90%, crit 95% |
| `load` | `1m`, `5m` or `15m` | load average per CPU: warn 2.0, crit 4.0 |
| `svc` | a unit | `systemctl is-active`: active ok, activating or reloading warn, else crit |
| `http` | `http://HOST[:PORT]/PATH` | a GET within the timeout with an `expect`ed status (`200`, `2xx`, `200-399`; default below 400), else crit; `warn`/`crit` on the time (`500ms`, `2s`) |
| `tcp` | `HOST:PORT` | a connect within the timeout, else crit; `warn`/`crit` on the time |
| `haproxy` | `[BACKEND] down > N` | crit when more servers than that are DOWN on HAProxy's runtime socket |
| `cmd` | a shell command | exit 0 ok, 1 warn, 2 crit, as Nagios plugins; its first line is the value |
| `log` | `[LEVEL] [/PATTERN/] > N / WINDOW` | crit when more records than N match within the window (`error > 20 / 5m`, `/timed out/ >= 3 / 1m`); `warn` is a count; `source = NAME[,NAME]` (default: all of the node's) |

Each check also takes `every` (default `60s`, at least `1s`) and `timeout`
(default `10s`). `warn` and `crit` override the thresholds. A check whose
settings do not make sense shows as `warn` with the reason, so a typo does not
pass quietly.

- **On the node.** Every check runs in a thread of its own, so a slow one does not hold up the rest; a command is killed with its children at the timeout. The agent sends a check's state when it changes, and a summary of all of them every minute. Checks go on while the agent is disconnected, and the controller gets a summary as soon as it is back.
- **Log checks.** The agent tails the check's sources the way `cnc analyse follow` does (through rotation and copytruncate), counting records at the level or matching the pattern within a sliding window; what was written in the window before the check started counts too. The sources come from the settings with the check, so the check reads only what `logs.source` declares, and the last matching records go with an alert as `lines`, after the source's `redact`. A log check runs every 10 s unless `every` says otherwise.
- **On the controller.** `cnc serve` sends each agent its checks when it connects and when a setting changes (within 10 s). It adds two checks for every enrolled node: `node-silent` goes crit when the agent has sent nothing for 3 minutes, and `skew` goes warn when the node's clock is more than 1 s off the controller's.
- **Where it is kept.** `$store/alerts/state` holds each check's state, since when, when it last ran, and its value, so `cnc mon` works without the server, and a restarted server keeps each state's since. Every change of state goes to the event log too (`cnc logs --failed`).
- **Not applied.** `mon.*`, `logs.*` and `analyse.*` are cnc's own settings, like `cnc.*`: they take effect without `cnc apply`, and `cnc plan` leaves them out.

### Alerts

A change of state goes to webhooks, as a JSON POST:

```sh
echo "$HOOK_SECRET" | cnc secret set ops-hook          # kept in $store/secrets, mode 600
cnc set 'prod.mon.notify[ops].webhook' https://hooks.example.com/cnc -i
cnc set 'prod.mon.notify[ops].on' crit,recover -i       # default: warn, crit, recover
cnc set 'prod.mon.notify[ops].secret' @secret:ops-hook -i
cnc mon test ops                                        # post a test alert now
cnc alerts                                              # waiting to be posted, then the last ones posted
```

```json
{"cluster": "prod", "time": 1796967444323, "text": "prod: web[0] root ok -> crit (93% used, ...)",
 "alerts": [{"node": "prod.web[0]", "host": "web-1", "check": "root", "from": "ok", "to": "crit",
             "value": "93% used, 2% of inodes, 3.1 GiB free", "since": 1796967443067, "time": 1796967443230}]}
```

- **Signed.** With a secret, `X-Cnc-Timestamp` is the time of the post in ms and `X-Cnc-Signature` is `sha256=` and the hex HMAC-SHA256 of `TIMESTAMP.BODY`, keyed with the secret. The receiver checks both, and refuses an old timestamp. A secret must be `@secret:NAME`: a value in a setting would be in the journal, in backups and in every plan, so a notifier with one is refused (and the refusal logged).
- **Held, then grouped.** A state must hold for `for` (default `2m`; `mon.for` for a group or the cluster, `mon.check[NAME].for` for one check) before it alerts, so a flapping check stays quiet. Alerts within 30 s of each other go out as one post per notifier.
- **Never lost.** Each alert is a file in `$store/alerts/queue/` until it is posted. A failed post is tried again after 10 s, 20 s, 40 s, ... up to every hour, across restarts of `cnc serve`; after a day it is given up and logged. `cnc alerts` shows what waits and why.
- **Quiet in maintenance.** A node in `cnc maint`, or in the batch a rolling apply is working on, alerts nothing. Once it is ready, a state that still differs from the last one posted is posted.
- **Logged.** Every alert, post and failure goes to the event log (`cnc logs`, `cnc logs ops`), and posts to `$store/alerts/log`. Logs name only the hook's site (`https://hooks.example.com`), as a path may hold a token.
- **Log lines.** An alert of a log check carries `"lines"`: its last 5 matching records, redacted on the node.
- **https** goes through OpenSSL's libssl, opened when first needed, so neither cnc nor cncd needs it to build. The certificate is checked against the system's store (`CNC_CA_FILE` names another) and against the host in the URL. `http` checks take `https://` the same way.

## Output

`cnc log` prints one line per change, newest first, in local time, and always
with the user:

```
[2026-12-11 02:48:22] [root] #7 changeset: add node app[1] app-2, roles slave
[2026-12-11 02:47:29] [root] #6 changeset: set prod.cnc.controller: (none) -> 10.0.255.1:7531
[2026-12-11 02:39:10] [root] #5 changeset: set prod.app.nginx.worker_processes: 4 -> 8  # more workers
```

A record's message comes last, after `#`. `cnc serve` logs its events the same
way: `[time] [peer or node] what`, including failed handshakes.

Those events are kept apart from the change log, in `$CNC_HOME/<cluster>/events`
(moved to `events.1` past 4 MiB, or `CNC_EVENTS_MAX` bytes):

```sh
cnc logs                      # connections, enrollments, fact reports, failures
cnc logs app[2]               # one node, by address or host name; or a peer address
cnc logs --failed --since 1h  # failed handshakes, unknown keys, used tokens; then a count per peer
cnc logs -f                   # follow
```

On a terminal, output is colored: addresses blue, old values red, new values
green, users cyan, record ids yellow, origins and messages dim, and ok, pending
and failed states green, yellow and red. `--color=always|never|auto` or
`NO_COLOR=1` changes that. Piped output has no colors.

### JSON

`-o json` (or `--output=json`) gives the read commands as a JSON array of
objects, without colors. Times are UTC as stored, nodes are full addresses:

| command    | one object per | keys |
|------------|----------------|------|
| `get`      | node (or the one group value) | `address`, `node`, `host`, `value`, `origin` |
| `list`     | setting        | `address`, `value`, `origin` (with a node selector also `node`, `host`) |
| `log`      | record         | `id`, `time`, `author`, `kind`, `message`, `hash`, `changes` (texts) |
| `status`   | node           | `node`, `host`, `applied` (record id or null), `pending` (count, or null when it cannot be planned), `maintenance` |
| `versions` | file version   | `node`, `host`, `path`, `version`, `sha256` (null when removed), `record`, `time` |
| `drift`    | file cnc wrote | `node`, `host`, `path`, `version`, `state` (`ok`, `changed`, `missing`, or `unknown` with `error`) |
| `logs`     | event          | `time`, `who`, `status` (`ok` or `failed`), `event` |
| `agents`   | node           | `node`, `host`, `key` (whole), `status` (`none`, `maint`, `applying`, `silent`, `up`, `down`, or `unknown` while `cnc serve` is not running), `last_contact` (Unix time), `from`, `facts` |
| `mon`      | check          | `node`, `host`, `check`, `state` (`ok`, `warn`, `crit`), `since` and `checked` (epoch ms), `value` |
| `alerts`   | queued post or logged one | `status` (`queued`, `posted`, `failed`, `gave-up`), `notify`; queued: `site`, `created`, `attempts`, `next` (epoch ms), `error`, `alerts` (texts); logged: `time`, `detail` |

```sh
cnc status -o json | jq -r '.[] | select(.pending > 0) | .node'
cnc logs -f -o json    # following, one object per line
```

`cnc drift -o json` exits 1 on drift, like the text form.

## The store

`$CNC_HOME/<cluster>/journal` (default `/var/lib/cnc`) is an append-only text
file. Each record carries the SHA-256 of its content and of the record before
it, so `cnc fsck` finds an edited, missing or reordered record. Every change
records the old and the new value, which is what `cnc undo` uses.

### Snapshots

Every 500 records (`CNC_SNAPSHOT_EVERY`), cnc writes the groups, nodes and
stored settings to `snapshots/<record id>`, with that record's hash and a
checksum of its own. Loading the cluster then replays only the records after
the newest snapshot. The newest three are kept. The journal stays the truth: a
snapshot from another journal, or a damaged one, is skipped with a warning and
an older one or a full replay is used. `cnc fsck` checks each snapshot against
a full replay to its record.

### Backup and restore

```sh
cnc backup /safe/prod.cnc-backup       # or: cnc backup - | gpg -e ... | ssh ...
cnc restore /safe/prod.cnc-backup      # what it holds, and what it would do
cnc restore /safe/prod.cnc-backup -i   # put it in place
```

A backup is one file: the journal, a snapshot at its last record, the
controller's keys, the enrolled agents (keys, facts, last contact), what each
node had applied with its file versions and their contents, and the event log.
It is written with mode 600, since it holds the controller's private key.

`cnc restore` checks the file's checksum and each file's, refuses any path
that is not one cnc keeps, then checks the journal's hash chain, replays it,
and compares the snapshot with that replay, all before it touches the store.
An existing store is moved aside to `<cluster>.before-restore-<time>`, not
removed. Stop `cnc serve` first: restore refuses while it runs. Since the
controller's keys come back too, enrolled agents reconnect without enrolling
again, once the address they were enrolled with (in each agent's `controller`
file) reaches the new machine, for example by moving the IP or the DNS name.

## Status

Done: addresses, groups, roles and nodes, inheritance, references, the plan
per node, the journal, `log`, `show`, `undo`, `fsck`, `batch`, shell
completion, `plan` / `apply` / `status` on simulated nodes.

The wire protocol is in place: a Noise handshake (`Noise_IK_25519_ChaChaPoly_BLAKE2b`
for enrolled agents, `Noise_XXpsk3_25519_ChaChaPoly_BLAKE2b` with a one-time
token for enrollment), then framed, typed messages with TLV bodies
(`src/conn.h`). The Noise code passes cacophony's test vectors.

The agent enrolls, reports facts, reads values, completes addresses and
applies changes over it (`cnc serve`, `cncd`). Load balancer fronts become
HAProxy config, and `cnc maint` / `cnc ready` drain nodes through HAProxy's
runtime API. `cnc apply --rolling N` rolls changes out in batches, draining
each batch from its balancers and gating on their health checks.
`cnc replace` and `cnc bind` handle new hardware and swapped NICs.

Logs: sources per node with the defaults of its layers, pulls and live
follows over a side port, and analysis sessions (`cnc analyse`). Checks:
`mon.check[NAME]` settings run by the agent, `node-silent` and `skew` from
the controller, and `cnc mon`. Alerts: signed JSON posts to webhooks from a
queue that survives restarts, and log checks that count matching records
on the node and send the last ones with the alert.
