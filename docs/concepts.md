# Core concepts

The handful of ideas cnc is built on. Once these click, every command is a
small variation on them.

- [The big picture](#the-big-picture)
- [Clusters, groups, roles, nodes](#clusters-groups-roles-nodes)
- [Addresses](#addresses)
- [Inheritance: which value wins](#inheritance-which-value-wins)
- [Values: plain, references, expressions](#values-plain-references-expressions)
- [Dry run and `-i`](#dry-run-and--i)
- [Desired state vs applied state](#desired-state-vs-applied-state)
- [Layers: what gets written where](#layers-what-gets-written-where)
- [Networks: `net.<purpose>` and binding](#networks-netpurpose-and-binding)
- [Facts vs settings](#facts-vs-settings)
- [Simulated nodes vs agents](#simulated-nodes-vs-agents)
- [The journal, undo and fsck](#the-journal-undo-and-fsck)
- [Snapshots](#snapshots)
- [Config file versions and drift](#config-file-versions-and-drift)
- [Load balancer fronts and maintenance](#load-balancer-fronts-and-maintenance)
- [cnc's own settings](#cncs-own-settings)

## The big picture

```
                 controller                                   nodes
  +-------------------------------------+          +--------------------+
  | cnc  (CLI: set, plan, apply, ...)   |          | cncd run           |
  |  |                                  |  Noise   |  reports facts     |
  |  v                                  |  TCP     |  writes files      |
  | $CNC_HOME/<cluster>/journal  <---- cnc serve <---> runs checks       |
  | confctl (edits app configs)         |  :7531   |  reads logs        |
  +-------------------------------------+          +--------------------+
```

- **One controller** holds the whole truth in an append-only journal. You
  only ever change things there, with `cnc`.
- **`cnc serve`** on the controller keeps the connections to the agents.
- **`cncd`** on each node connects out to the controller (never SSH). It
  reports facts, writes the files the controller sends, reloads services,
  runs monitoring checks and reads logs.
- **confctl** runs on the controller and edits each application's real
  config file, so comments and hand edits elsewhere in the file survive.

## Clusters, groups, roles, nodes

| Thing | What it is | Created with |
|-------|------------|--------------|
| cluster | one store, one journal, one set of agents | `cnc init NAME [--domain D]` |
| group | nodes configured alike (`app`, `db`). Groups nest: `lb.web` lives inside `lb` | `cnc group add NAME [--roles A,B]` |
| role | a named subset inside a group (`master`, `slave`) | `--roles` on `group add` |
| node | one server: a group, an index, a host name, maybe roles | `cnc node add GROUP HOST [--role A]` or `cnc enroll` |

Rules the code enforces:

- A cluster name is a plain word: no `. [ ] : @ /` or blanks.
- A group name is words joined by dots. For `lb.web`, add `lb` first.
- A node gets the next free index in its group, starting at 0.
- A host name may not look like an index (`3`) or a role of its group.
- A host belongs to one node only.

There is no command to delete a group or a node, or to undo adding one.
Plan names before you add them. To give a node new hardware, use
[`cnc replace`](commands.md#replace).

## Addresses

Every value has exactly one address:

```
[CLUSTER.]GROUP[NODES].PATH
```

| Example | Means |
|---------|-------|
| `prod.app.nginx.worker_processes` | the group `app` itself; every app node inherits it |
| `app.nginx.worker_processes` | the same, with the default cluster |
| `app[master].net.vpc.ipv4` | the role `master` |
| `app[2].hostname` | the node with index 2 (0-based) |
| `app[-1].hostname` | the last node |
| `app[1..3].pkg[nginx].version` | nodes 1 to 3 |
| `app[*].sysctl.vm.swappiness` | every node of the group |
| `app[app-2].x` | the node whose host is `app-2` |
| `app["master"].x` | quoted: always a host name, never a role |
| `search[?hw.ram >= 64G].x` | every node where the condition holds |
| `prod.mon.check[root].disk` | a cluster-wide setting (starts with the cluster name) |
| `[example.com].app[0].x` / `example.com:app[0].x` | the cluster by its domain |

After the node part, everything is the **setting path**. For application
layers (`nginx`, `redis`, ...) the path is confctl's path syntax, e.g.
`nginx.http.server[example.com].listen`.

**Conditions** `[?PATH OP VALUE]` take `>=`, `<=`, `==`, `!=`, `>`, `<`
(numbers with units such as `16G` compare as quantities, anything else as
text) and `=~` (the value *contains* the text; it is not a regex).
`[?PATH]` alone picks nodes where PATH has any value.

**Nested groups:** `lb.web[0].x` means group `lb.web`. The longest group name
that matches wins.

**A cluster-wide setting must start with the cluster name.** This protects
you from typos:

```sh
$ cnc set 'mon.check[root].disk' / -i
cnc: no group 'mon'; a cluster-wide setting starts with the cluster: prod.mon.check[root].disk
```

**Selectors that pick several nodes** (`[*]`, ranges, conditions) are fine
for reading. To write one value per selected node, add `--all`; otherwise
cnc asks you to set it on the group or role instead.

## Inheritance: which value wins

A node's value is the most specific one that is set, searched in this order:

1. the node itself (`app[2].x`)
2. its roles, in the order the **group** declared them (`app[master].x`)
3. its group (`app.x`)
4. enclosing groups (`lb` for a node in `lb.web`)
5. the cluster (`prod.x`)

`cnc get ADDR --origin` and `cnc list NODE --origin` show which level won:

```sh
$ cnc list app[0] --origin
prod.app[0].domain = example.com  # cluster prod
prod.app[0].net.vpc.ipv4 = 10.0.3.1/16  # role app[master]
prod.app[0].nginx.worker_processes = 4  # group app
```

**Removing vs blocking.** `cnc rm ADDR` deletes the value at that level, so
the inherited one counts again. To *block* an inherited value on one level
(so the node has no value at all), set it to `{{ rm }}`:

```sh
$ cnc set app[1].nginx.worker_processes '{{ rm }}' -i
...
  prod.app[1] app-2
    nginx.worker_processes: 4 -> (none)
```

## Values: plain, references, expressions

Several words after the address are joined into one value with spaces:
`cnc set web.fw.allow[ssh] 22/tcp from 10.0.0.0/16` stores
`22/tcp from 10.0.0.0/16`.

**References** use `@`. As the whole value, `@ADDR` copies another
setting's value. Inside text, write `{{ @ADDR }}`. A reference to several
nodes becomes a list joined by `, `:

```sh
cnc set web.nginx.worker_processes @web[0].hw.cpus -i
cnc set 'cache.varnish.backend[app].host' '{{ @app[*].net.vpc.addr }}' -i
```

References are resolved when the change is **planned**, so the plan shows
every node that changes, including nodes that only *reference* the changed
value. A reference to a value that is not set is refused
(`reference @web[0].hw.cpus: not set`), and so is a cycle.

`net.<purpose>.addr` is a derived value: `net.<purpose>.ipv4` without the
`/prefix`, handy for configs that want a plain host.

**Expressions** are other `{{ ... }}` contents, e.g.
`{{ hw.ram / 4 }}`. They are kept as written and worked out **per node at
apply time**, so `cnc get` shows the expression, and the plan/apply show the
result (`redis.maxmemory: (none) -> 4G` on a node with `hw.ram = 16G`).

**Secrets** are referenced as `@secret:NAME` and stored outside the journal
with `cnc secret set NAME` (see [monitoring.md](monitoring.md#secrets)).

## Dry run and `-i`

Every command that changes something prints its plan and stops, unless you
add `-i`. This includes `set`, `rm`, `batch`, `undo`, `group add`,
`node add`, `apply`, `maint`, `ready`, `enroll`, `revoke`, `replace`, `bind`,
`drift adopt/revert` and `restore`.

```
dry run: add -i to write this as #11
```

`-m "text"` attaches a message to the record; it appears after `#` in
`cnc log`.

## Desired state vs applied state

- `cnc set -i` changes the **desired state** (a journal record).
- `cnc apply -i` brings nodes to it and writes an **apply record** with the
  result per node.
- `cnc status` shows, per node, the last record applied and how many
  settings are still **pending**.

A setting stays pending when its layer has no module (e.g. `domain`, `users`,
`disk`; the plan says `has no module yet; not applied`), or when an apply
failed. That is normal; pending is not an error by itself.

## Layers: what gets written where

The first word of a setting path is its **layer**. Layers with a module:

| Layer | Written as |
|-------|------------|
| `nginx`, `varnish`, `haproxy`, `redis`, `mysql`, `opensearch`, `elasticsearch`, `php`, `sshd`, `docker`, `gitlab` | confctl edits the application's own file, so comments and hand edits stay |
| `hostname` | `/etc/hostname` |
| `net.<purpose>` (`ipv4`, `ipv6`, `gw`, `dns`, bound with `mac` or `dev`) | systemd-networkd, `/etc/systemd/network/10-cnc-<purpose>.network` |
| `sysctl` | `/etc/sysctl.d/90-cnc.conf` |
| `pkg[NAME].version` (a version, `latest` or `absent`) | apt-get, dnf or apk |
| `svc[UNIT].enabled` (`yes`/`no`), `svc[UNIT].state` (`running`/`stopped`) | systemctl enable/disable, start/stop |
| `fw.policy` (`accept`/`drop`), `fw.allow[NAME]`, `fw.deny[NAME]` | nftables table `inet cnc` in `/etc/nftables.d/cnc.nft`, loaded with `nft -f` |
| `front[NAME]` | HAProxy config through confctl (see below) |

Firewall rules are `PORT/PROTO` or `LOW-HIGH/PROTO`, optionally
`from NET[,NET]`: `443/tcp`, `8000-8100/udp from 10.0.0.0/16,fd00::/8`.

**Order on a node with an agent:** files are written first, then actions run:
packages, host changes (hostname, network, sysctl, firewall), services, then
the reloads confctl asked for. If one fails, the files go back. On a
simulated node the actions are listed in `<root>/.cnc-actions`.

Example (from a real run):

```sh
cnc set web.pkg[nginx].version latest -i
cnc set web.svc[nginx].enabled yes -i
cnc set web.svc[nginx].state running -i
cnc set web.fw.policy drop -i
cnc set web.fw.allow[https] 443/tcp -i
cnc set web.fw.allow[ssh] 22/tcp from 10.0.0.0/16 -i
cnc set web.sysctl.vm.swappiness 10 -i
```

## Networks: `net.<purpose>` and binding

Networks are named by **purpose** (`vpc`, `public`, `storage`), not by
interface name, because interface names differ between machines.

```sh
cnc set app[0].net.vpc.ipv4 10.0.3.1/16 -i
cnc set app[0].net.vpc.gw 10.0.0.1 -i
cnc set app.net.vpc.dns 10.0.0.2 -i
```

A purpose must be **bound** to a NIC, by device name (`.dev`) or MAC
(`.mac`), or the plan says `net.vpc has neither .mac nor .dev to bind it to a
NIC`. `cnc bind` does this safely using what the agent reports:

```sh
$ cnc bind app[2].net.vpc            # list NICs the agent reports
prod.app[2] app-3, net.vpc:
  eth0         02:fc:00:00:00:01  unbound
  ifb0         f6:b8:ad:14:fc:10  unbound
$ cnc bind app[2].net.vpc eth0 -i    # by name; or a MAC address
```

## Facts vs settings

**Settings** are what you decide. **Facts** are what a node *is*. An
enrolled agent reports facts: `host`, `hw.cpus`, `hw.ram`,
`hw.nic.<dev>.mac`, `os.id`, `os.version`, `os.kernel`, `os.arch`,
`agent.version`, `agent.backends`, plus any `path = value` lines you put in
`/var/lib/cncd/facts` on the node (a rack, a location).

- A reported fact wins over a stored setting with the same path.
  `--origin` shows `fact app[2]`.
- When facts change (more RAM, a new NIC), the change is a journal record,
  and expressions using them are re-planned.
- On simulated nodes, set "facts" yourself: `cnc set cache[0].hw.ram 16G -i`.

## Simulated nodes vs agents

| | simulated node | node with an agent |
|---|---|---|
| when | no agent enrolled | after `cnc enroll` + `cncd enroll` |
| files go to | `$CNC_HOME/<cluster>/sim/<group>.<index>/` | the real `/` on the node |
| actions (pkg, svc, nft, reloads) | listed in `<root>/.cnc-actions` | executed |
| needs `cnc serve` | no | yes |

Simulated nodes make it safe to try a change end-to-end before you enroll
anything.

How an apply through the agent works: cnc fetches only the files the change
touches (never whole directories) into a staging root, changes them with
confctl, and sends the agent what differs, each file with the hash of what
was read. If any file changed on the node in the meantime, the agent writes
nothing. Otherwise it writes them and reloads; a failed reload puts the old
files back. Either way the result is a journal record.

## The journal, undo and fsck

`$CNC_HOME/<cluster>/journal` is an append-only text file. Each record has a
number (`#7`), time, user (`CNC_USER`, else `USER`), kind (`init`,
`changeset`, `apply`, `enroll`, `facts`, ...), optional message, its
SHA-256 and the hash of the record before it.

```sh
$ cnc show 3
#3 2026-12-11T09:45:38Z glitch changeset sha256=284cec... prev=d4a1eb...
node	app	0	app-1	master
end #3
```

- `cnc log [ADDR]` lists changes, newest first.
- `cnc undo ID [ADDR]` writes a **new** record that takes back record `ID`
  (or only the part under ADDR). If a value changed again after `ID`, undo
  refuses that value unless you add `--force`. Adding groups/nodes and host
  replacements cannot be undone with `undo`.
- `cnc fsck` checks the whole hash chain and every snapshot, and exits 1 on
  any damage.

Only one `cnc` writes at a time: a writer takes `$CNC_HOME/<cluster>/lock`,
and a second one fails with `... is locked by another cnc`.

## Snapshots

Every 500 records (`CNC_SNAPSHOT_EVERY`), cnc saves the state to
`snapshots/<record id>` so loading replays only newer records. The newest
three are kept. The journal stays the truth: a damaged or foreign snapshot is
skipped with a warning. You never manage snapshots by hand.

## Config file versions and drift

Each config file cnc writes gets a version `MAJOR.MINOR.PATCH`, starting at
`1.0.0`: a removed setting or a change that needs a restart bumps MAJOR, an
added setting MINOR, a changed value PATCH. Every version's content is kept
(`$CNC_HOME/<cluster>/blobs/`), so `cnc diff` can compare any two.

**Drift** is a file changed on the node outside cnc. `cnc drift` finds it;
`drift revert` puts cnc's version back, `drift adopt` keeps the node's file
as the next version. See [routines.md](routines.md#find-and-fix-drift).

## Load balancer fronts and maintenance

A **front** is a load balancer entry point, named by use, with the nodes
behind it given as a selector (no `@`):

| Setting | Meaning |
|---------|---------|
| `front[NAME].listen` | port to listen on |
| `front[NAME].back` | the nodes behind it, e.g. `cache[*]` |
| `front[NAME].back_port` | their port (default: the listen port) |
| `front[NAME].back_net` | which `net.<purpose>.addr` to use (default `vpc`) |
| `front[NAME].proto` | `http` (default) or `tcp` |
| `front[NAME].balance` | passed to HAProxy |
| `front[NAME].tls` / `.crt` | TLS on, and the certificate |

For each node behind it, cnc derives `front[NAME].server[HOST]`:

```sh
$ cnc get lb[0].front[http].server[cache-1]
10.0.4.1:80 check
```

`cnc maint NODES -i` sets `cnc.state = maint` on the nodes, drains them on
every balancer through HAProxy's runtime socket, then marks their server
lines `disabled`. `cnc ready NODES -i` reverses it and waits for the health
check. A node in maintenance sends no alerts.

## cnc's own settings

Settings under `cnc.*`, `mon.*`, `logs.*` and `analyse.*` configure cnc
itself. They take effect without `cnc apply` and `cnc plan` leaves them out.
The full list is in [settings.md](settings.md).
