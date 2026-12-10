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

## Build and test

One Makefile, a C11 compiler and nothing else:

```sh
make            # bin/cnc
make test       # unit tests and end-to-end tests
make check      # the tests under AddressSanitizer and UndefinedBehaviorSanitizer
make install    # to /usr/local, or PREFIX=...
```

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

## The store

`$CNC_HOME/<cluster>/journal` (default `/var/lib/cnc`) is an append-only text
file. Each record carries the SHA-256 of its content and of the record before
it, so `cnc fsck` finds an edited, missing or reordered record. Every change
records the old and the new value, which is what `cnc undo` uses.

## Status

Done: addresses, groups, roles and nodes, inheritance, references, the plan
per node, the journal, `log`, `show`, `undo`, `fsck`, `batch`, shell completion.

Next: application files through confctl and apply to simulated nodes; then
the agent (`cncd`, on libtp) and its Noise protocol, which also carries
completion from any node; then maintenance (drain,
rolling restarts, node replacement).
