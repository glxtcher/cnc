# Command reference: `cnc`

Every `cnc` command, its arguments and options, taken from `cnc --help` and
`src/main.c`. The agent's commands (`cncd`) are in [agent.md](agent.md).

```
cnc [-c CLUSTER] COMMAND [ARGS] [OPTIONS]
```

Options may come anywhere on the line. Anything after `--` is an argument,
even if it starts with `-`.

- [Global options](#global-options)
- [Exit status](#exit-status)
- [Output: colors and JSON](#output-colors-and-json)
- Cluster: [init](#init) · [use](#use)
- Model: [group add](#group-add) · [node add](#node-add)
- Settings: [set](#set) · [rm](#rm) · [batch](#batch) · [get](#get) · [list](#list)
- History: [log](#log) · [show](#show) · [undo](#undo) · [fsck](#fsck)
- Rollout: [plan](#plan) · [apply](#apply) · [status](#status) · [maint / ready](#maint--ready)
- Files: [versions](#versions) · [diff](#diff) · [drift](#drift)
- Hardware: [replace](#replace) · [bind](#bind)
- Agents: [enroll](#enroll) · [revoke](#revoke) · [agents](#agents) · [serve](#serve) · [logs](#logs)
- Monitoring: [mon](#mon) · [mon test](#mon-test) · [alerts](#alerts) · [secret](#secret)
- Log analysis: [analyse](#analyse)
- Store: [backup](#backup) · [restore](#restore)
- Shell: [complete](#complete) · [--bash-completion](#--bash-completion)

## Global options

| Option | Meaning |
|--------|---------|
| `-c NAME`, `--cluster NAME` | use this cluster instead of the default |
| `-i` | do it: write the change. Without it, every changing command is a dry run |
| `-m MSG`, `--message MSG` | a message stored with the record, shown after `#` in `cnc log` |
| `-o json`, `-o text`, `--output=json` | JSON for `get`, `list`, `log`, `status`, `versions`, `drift`, `logs`, `agents`, `mon`, `alerts`, and the `analyse` read commands |
| `--color=always\|never\|auto`, `--color` | colors (default `auto`: on a terminal only). `NO_COLOR=1` turns them off |
| `-v`, `--verbose` | more detail (`apply`, `versions`, `drift`, `analyse fetch`) |
| `-h`, `--help`, `help` | the usage text |
| `--version` | `cnc 0.1.0` |

Which cluster: `-c NAME`, else `$CNC_CLUSTER`, else the name in
`$CNC_HOME/current` (written by `init` and `use`). With none:
`no cluster chosen: run 'cnc use NAME' or pass -c NAME`.

An unknown option fails: `unknown option --foo (see cnc --help)`. A word
like `-1` is an argument (a negative index), not an option.

## Exit status

`0` success; `1` a failure the command reports (a failed apply, a value
that is not set, drift found, a damaged journal, an unreachable node in
`analyse fetch`); `2` usage errors and fatal errors (`cnc: ...` on stderr).

## Output: colors and JSON

On a terminal, output is colored: addresses blue, old values red, new values
green, users cyan, record ids yellow, origins and messages dim, and ok,
pending and failed states green, yellow and red. Piped output has no colors.
`--color=always|never|auto` or `NO_COLOR=1` changes that.

`-o json` (or `--output=json`) prints a JSON array of objects, without
colors. Times are UTC as stored (epoch ms where noted), nodes are full
addresses. `logs -f` and `analyse follow` print one object per line.

| Command | One object per | Keys |
|---------|----------------|------|
| `get` | node (or the one group value) | `address`, `node`, `host`, `value`, `origin` |
| `list` | setting | `address`, `value`, `origin` (with a node selector also `node`, `host`) |
| `log` | record | `id`, `time`, `author`, `kind`, `message`, `hash`, `changes` |
| `status` | node | `node`, `host`, `applied` (record id or null), `pending` (count or null), `maintenance` |
| `versions` | file version | `node`, `host`, `path`, `version`, `sha256` (null when removed), `record`, `time` |
| `drift` | file cnc wrote | `node`, `host`, `path`, `version`, `state` (`ok`, `changed`, `missing`, `unknown` + `error`) |
| `logs` | event | `time`, `who`, `status` (`ok`/`failed`), `event` |
| `agents` | node | `node`, `host`, `key`, `status`, `last_contact` (Unix time), `from`, `facts` |
| `mon` | check | `node`, `host`, `check`, `state`, `since`, `checked` (epoch ms), `value` |
| `alerts` | queued or logged post | `status` (`queued`, `posted`, `failed`, `gave-up`), `notify`; queued: `site`, `created`, `attempts`, `next`, `error`, `alerts`; logged: `time`, `detail` |
| `analyse fetch/show/export/follow` | record | `ms`, `node`, `host`, `service`, `source`, `level`, `text`, `file`, `offset`, `seq` |

`cnc drift -o json` still exits 1 on drift.

---

## init

```
cnc init NAME [--domain DOMAIN]
```

Creates `$CNC_HOME/NAME/` with its journal (record `#1`) and makes it the
default cluster. `--domain` also stores `NAME.domain`, so the cluster can be
addressed as `[DOMAIN].` or `DOMAIN:`. Not a dry run: it writes immediately.

```sh
$ cnc init prod --domain example.com
created cluster prod in /var/lib/cnc/prod; it is now the default
```

## use

```
cnc use NAME
```

Sets the default cluster (writes `$CNC_HOME/current`). Prints nothing.

## group add

```
cnc group add NAME [--roles A,B] [-i]
```

Adds a group. `NAME` may nest (`lb.web`); the parent must exist. `--roles`
(or `--role`) declares the roles in order; that order decides which role
wins when a node has several.

## node add

```
cnc node add GROUP HOST [--role A,B] [-i]
```

Adds a node with the next free index. Roles must be declared on the group.
To add a node and enroll its agent in one go, use [`enroll`](#enroll).

## set

```
cnc set ADDR VALUE... [--all] [-i] [-m MSG]
```

Stores VALUE at the level ADDR names (cluster, group, role or node). Several
words become one value joined by spaces. The plan lists the change, then
every node whose resolved values change.

- `--all`: ADDR picks several nodes (`app[*]`, `app[1..3]`,
  `app[?hw.ram > 8G]`); store one value per node.
- Setting the same value again is "nothing to change".
- `{{ rm }}` as the value blocks an inherited value at that level.

```sh
cnc set app[master].net.vpc.ipv4 10.0.3.1/16 -i -m "vpc address"
cnc set 'app[*].net.vpc.dev' ens19 --all -i
cnc set prod.cnc.controller 10.0.0.1:7531 -i
```

## rm

```
cnc rm ADDR [--all] [-i]
```

Removes the value stored at that level; the inherited value counts again.
If nothing is stored there: `ADDR is not set there; nothing to remove`.

## batch

```
cnc batch FILE|- [--all] [-i] [-m MSG]
```

Several changes as **one** record. Each line is `set ADDR VALUE` or
`rm ADDR`; blank lines and `#` comments are skipped. Later lines see earlier
ones (a reference may point at a value set above it).

```sh
$ cat changes.txt
# new connection limits
set app.nginx.worker_connections 1024
rm app[1].net.vpc.ipv4
$ cnc batch changes.txt          # the plan
$ cnc batch changes.txt -i -m "tuning"
$ cnc batch - -i <<'EOF'
set web.sysctl.vm.swappiness 10
EOF
```

## get

```
cnc get ADDR [--origin] [-o json]
```

The resolved value. With a group or cluster address, the value stored there.
With a node selector, one line per node (`ADDR = value`) when several match.
`--origin` adds where it came from (`# group app`, `# role app[master]`,
`# fact app[2]`, `# derived from front[web].back`). Exits 1 if not set.

```sh
$ cnc get app[*].nginx.worker_processes --origin
prod.app[0].nginx.worker_processes = 4  # group app
prod.app[1].nginx.worker_processes = 4  # group app
```

JSON keys: `address`, `node`, `host`, `value`, `origin`.

## list

```
cnc list [ADDR] [--origin] [--paths] [-o json]
```

- No ADDR: every stored setting, grouped, as you would type it into `set`.
- A group address (`app`, `app.nginx`): the stored settings under it.
- A node selector (`app[0]`): what each node **ends up with**, including
  inherited, derived and fact values.
- `--paths`: the tree of groups, roles and nodes.

## log

```
cnc log [ADDR] [-o json]
```

The change log, newest first, one line per change:

```
[2026-12-11 09:45:38] [glitch] #7 changeset: set prod.app[master].net.vpc.ipv4: (none) -> 10.0.3.1/16  # vpc address
 time (local)          user    id  kind       change                                                    message
```

With ADDR, only changes that touch it. Includes applies, enrollments,
fact changes and revocations. JSON keys: `id`, `time`, `author`, `kind`,
`message`, `hash`, `changes`.

## show

```
cnc show ID
```

One record exactly as stored in the journal (`7` or `#7`).

## undo

```
cnc undo ID [ADDR] [--force] [-i] [-m MSG]
```

A new record that takes back record ID, or only its changes under ADDR.
If a value changed again since, that value is refused
(`... changed after #15 (now ...)`) unless `--force`. Adding groups or
nodes cannot be undone; a host replacement is undone with `cnc replace`.
The default message is `undo #ID`.

## fsck

```
cnc fsck
```

Checks the journal's hash chain and every snapshot against a replay.
Exits 1 on damage.

```
/var/lib/cnc/prod/journal: 36 records, hash chain intact
1 snapshot, each the same as a replay to its record
```

## plan

```
cnc plan [NODES]
```

What `apply` would do, per node and layer, without changing anything: the
settings that differ, the confctl batch lines, files and actions, and which
settings have no module. Same as `cnc apply` without `-i`.

## apply

```
cnc apply [NODES] [-v] [-i] [-m MSG]
cnc apply [NODES] --rolling N [--canary N] [--pause T] [--no-drain] [--timeout T] [-i]
```

Brings nodes (default: all) to the latest record: through their agent, or
on the simulated root. Writes an `apply` record with each node's result.
Exits 1 if any node failed. Nodes with an agent need `cnc serve` running.

Rolling options:

| Option | Meaning |
|--------|---------|
| `--rolling N` | N nodes per batch (1 or more) |
| `--canary N` | the first batch has N nodes |
| `--pause T` | wait between batches: seconds, or `30s`, `10m`, `1h` |
| `--no-drain` | do not drain nodes on their load balancers |
| `--timeout T` | drain/health-check timeout (default 120s) |

Only nodes with something pending are in the batches. A failed drain, apply
or health check stops the rollout; the rest stay pending.
`--pause` and `--no-drain` without `--rolling`/`--canary` are refused.

## status

```
cnc status [NODES] [-o json]
```

```
NODE                     HOST           APPLIED    PENDING
prod.app[0]              app-1          #15        2 settings
prod.cache[0]            cache-1        #13        2 settings, in maintenance
```

APPLIED is the record the node was last brought to (`never` before the
first apply). JSON keys: `node`, `host`, `applied`, `pending` (null when the
node cannot be planned), `maintenance`.

## maint / ready

```
cnc maint NODES [--timeout T] [-i]
cnc ready NODES [--timeout T] [-i]
```

`maint`: stores `cnc.state = maint` on each node; on every load balancer
front the node is behind, the agent drains the server (HAProxy runtime
API), waits until its sessions are gone or the timeout (default 120s), sets
it to maint, then applies the `front` layer so the line says `disabled`.
`ready`: the reverse, waiting for the health check to report UP. A balancer
without an agent gets the config change only. Other pending changes on the
balancer stay pending.

## versions

```
cnc versions [NODES] [-v] [-o json]
```

The current version of each config file cnc wrote; `-v` lists every
version with its record and time.

```
prod.app[0] app-1
  /etc/nginx/nginx.conf                    1.0.1    #15    2026-12-11 09:45:52
```

## diff

```
cnc diff NODE FILE V1 [V2]
```

Unified diff of a config file between two versions; V2 defaults to the
current one.

```sh
$ cnc diff app[0] /etc/nginx/nginx.conf 1.0.0
--- /etc/nginx/nginx.conf 1.0.0
+++ /etc/nginx/nginx.conf 1.0.1
@@ -1 +1 @@
-worker_processes 4;
+worker_processes 6;
```

## drift

```
cnc drift [NODES] [-v] [-o json]
cnc drift revert NODE FILE [-i]
cnc drift adopt NODE FILE [-i]
```

Compares each file cnc wrote with what is on the node now (through the
agent, or in the simulated root). Exits 1 if anything drifted. `-v` shows
the diff. `revert` puts cnc's last version back and reloads; `adopt` keeps
the node's file as the next version. Both show the diff first and are
journal records. JSON `state`: `ok`, `changed`, `missing`, or `unknown`
with `error`.

## replace

```
cnc replace NODE --with HOST [-i]
```

New hardware for a node. It keeps its index, roles and settings and gets a
new host. A `hostname` equal to the old host follows. The node goes into
maintenance; its old agent key, facts and applied state are forgotten, so
the next apply writes everything. Prints the `cncd enroll` line for HOST and
the next steps (`bind`, `apply`, `ready`).

## bind

```
cnc bind NODE.net.PURPOSE                  # list
cnc bind NODE.net.PURPOSE MAC|DEV [--force] [-i]
```

Without a NIC: the NICs the agent reports and what each is bound to. With
one: sets `.dev` (a name) or `.mac` (a MAC) and removes the other kind. A
NIC the agent has not reported needs `--force`; a NIC used by another
purpose is refused.

## enroll

```
cnc enroll GROUP HOST [--role A,B] [-i]
```

Adds the node if it is new, and with `-i` prints a one-time token line to
run on the node within 15 minutes (`CNC_TOKEN_TTL` seconds):

```
on app-3, as root, within 15 minutes (the token works once):

  cncd enroll 10.0.0.1:7531 eaea6d99...
```

The address is `cnc.controller` if set, else this host's name with port 7531.
For an existing node it just makes a new token (e.g. a reinstalled node).

## revoke

```
cnc revoke NODE [-i]
```

Forgets the node's agent key. The agent is refused from then on; it must
enroll again.

## agents

```
cnc agents [NODES] [-o json]
```

```
NODE                     HOST           KEY               STATUS     LAST CONTACT                       FACTS
prod.app[2]              app-3          effeb165cebe1154  up         2026-12-11 09:46:03 127.0.0.1:55880 13
```

STATUS: `none` (no agent), `up`, `down`, `silent`, `applying`, `maint`, or
`unknown` while `cnc serve` is not running.

## serve

```
cnc serve [--listen ADDR] [-d]
```

Serves agents. Listens on `:7531`, or the port of `cnc.controller`, or
`--listen` (`127.0.0.1:7531`, `:7600`). `-d` backgrounds it once the port is
open and logs to the systemd journal (`journalctl -t cnc`) if there is one,
else to `/var/log/cnc.log` (`CNC_LOG_FILE` overrides). In the foreground it
logs to stderr. It also runs the checks bookkeeping and the alert queue, and
offers `$CNC_HOME/<cluster>/serve.sock` to `cnc apply`, `maint`, `mon` and
`analyse`.

## logs

```
cnc logs [NODE|PEER] [--failed] [--since T] [-f] [-o json]
```

What `cnc serve` saw (not the change log): connections, enrollments, fact
reports, failed handshakes, alerts. Filter by node (address or host name)
or by a peer address. `--failed` shows only failures, then a count per
peer. `-f` follows. Stored in `$CNC_HOME/<cluster>/events`, rotated to
`events.1` past 4 MiB (`CNC_EVENTS_MAX`).

```
[2026-12-11 09:46:03] [127.0.0.1:55864] enrolled as prod.app[2] (key effeb165cebe1154 from 127.0.0.1:55864, calls itself vm)
[2026-12-11 09:46:03] [app[2]] first report, 13 facts
```

## mon

```
cnc mon [NODES] [--failed] [-o json]
```

Each node's check states as `cnc serve` last saw them, worst first.
`--failed` shows only warn and crit. Works without `cnc serve` (says so on
stderr).

```
NODE                     HOST           CHECK              STATE SINCE   VALUE
prod.app[2]              app-3          root               ok    2s      13% used, 1% of inodes, 60.0 GiB free
```

## mon test

```
cnc mon test NOTIFY [NODES]
```

Posts a test alert to `mon.notify[NOTIFY]` right now.

## alerts

```
cnc alerts [-o json]
```

Alerts waiting to be posted (with attempts, next try and last error), then
the last ones posted or given up.

## secret

```
cnc secret set NAME        # value from stdin
cnc secret list
cnc secret rm NAME
```

Secrets live in `$CNC_HOME/<cluster>/secrets/` (mode 600), never in the
journal. Use them in settings as `@secret:NAME`. These write immediately (no
`-i`).

## analyse

`analyse` (also spelled `analyze`) pulls and reads logs from the nodes. See
[logs.md](logs.md) for the full story.

| Command | What |
|---------|------|
| `cnc analyse sources [NODES]` | each node's log sources and where they come from |
| `cnc analyse fetch [NODES] [filters]` | pull and print merged, keep nothing |
| `cnc analyse [-s NAME]` | interactive shell on a session |
| `cnc analyse pull [NODES] [filters]` | pull into the session |
| `cnc analyse follow [NODES] [filters]` | live, merged |
| `cnc analyse show [NODES] [filters]` | the session, merged |
| `cnc analyse export [NODES] [filters]` | the session as JSON |
| `cnc analyse grep RE` | records matching RE |
| `cnc analyse around TIME [SPAN]` | every host around a moment |
| `cnc analyse count [by host,service,...] [per 1m]` | counts |
| `cnc analyse list` / `use NAME` / `drop NAME` | sessions |

Filters: `--source NAME[,NAME]`, `--since T`, `--until T`, `--level L`,
`--grep RE`, `--ports RANGE` (fetch/pull/follow), `-o json`, `-v`.

## backup

```
cnc backup FILE|-
```

The whole cluster store in one file (mode 600): journal, a snapshot,
controller keys, agents, node states, file versions and contents, events.
`-` writes to stdout.

## restore

```
cnc restore FILE|- [-i]
```

Checks the backup (checksums, allowed paths, hash chain, snapshot vs replay)
before touching anything. An existing store is moved to
`<cluster>.before-restore-<time>`. Refused while `cnc serve` runs for that
cluster. Does not need a current cluster.

## complete

```
cnc complete WORD
```

Completion candidates for an address (used by the bash completion):
`cnc complete 'web['` prints `web[0]`, `web[web-1]`.

## --bash-completion

```sh
source <(cnc --bash-completion)
```
