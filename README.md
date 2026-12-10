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
cnc status              # per node: last applied record, settings still to apply
cnc plan                # what apply would change, per node and layer
cnc apply -i            # do it; the result per node goes into the log
```

Until the agent exists, nodes are simulated: each is a directory that stands
for its root, `$CNC_HOME/<cluster>/sim/<group>.<index>/`. Layers with a module
today:

| Layer | Written as |
| --- | --- |
| applications (`nginx`, `varnish`, `haproxy`, `redis`, `mysql`, `opensearch`, `elasticsearch`, `php`, `sshd`, `docker`, `gitlab`) | confctl batch on the app's own file, so comments and hand edits stay |
| `hostname` | `/etc/hostname` |
| `net.<purpose>` (`ipv4`, `ipv6`, `gw`, `dns`, bound by `mac` or `dev`) | systemd-networkd, `/etc/systemd/network/10-cnc-<purpose>.network` |
| `sysctl` | `/etc/sysctl.d/90-cnc.conf` |

Other layers (`pkg`, `svc`, `fw`, ...) are listed in the plan as having no
module yet and stay pending. `hw.*` are facts: the agent will report them; on
simulated nodes you set them yourself (`cnc set cache[0].hw.ram 16G -i`).
Calculations such as `{{ hw.ram / 4 }}` are worked out per node at apply time.

## Build and test

One Makefile, a C11 compiler, and python3 for confctl:

```sh
make            # bin/cnc
make test       # unit tests, end-to-end tests, then confctl's own tests
make check      # the C tests under AddressSanitizer and UndefinedBehaviorSanitizer
make install    # to /usr/local, or PREFIX=...; confctl goes to PREFIX/lib/cnc/confctl
```

Vendored: confctl in `vendor/confctl` and Monocypher (X25519,
ChaCha20-Poly1305, BLAKE2b; BSD-2 or CC0) in `vendor/monocypher`.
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

## The store

`$CNC_HOME/<cluster>/journal` (default `/var/lib/cnc`) is an append-only text
file. Each record carries the SHA-256 of its content and of the record before
it, so `cnc fsck` finds an edited, missing or reordered record. Every change
records the old and the new value, which is what `cnc undo` uses.

## Status

Done: addresses, groups, roles and nodes, inheritance, references, the plan
per node, the journal, `log`, `show`, `undo`, `fsck`, `batch`, shell
completion, `plan` / `apply` / `status` on simulated nodes.

The wire protocol is in place: a Noise handshake (`Noise_IK_25519_ChaChaPoly_BLAKE2b`
for enrolled agents, `Noise_XXpsk3_25519_ChaChaPoly_BLAKE2b` with a one-time
token for enrollment), then framed, typed messages with TLV bodies
(`src/conn.h`). The Noise code passes cacophony's test vectors.

Next: the agent (`cncd`, on libtp) and its Noise protocol, which also carries
completion from any node; then maintenance (drain,
rolling restarts, node replacement).
