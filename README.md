# cnc

Command and control for clusters of standalone servers. Every cluster, group,
node, host setting and application setting has one address, and one
controller is the only place that changes them. `cncd`, the agent on each
node, applies the changes, runs checks and reads logs. confctl is the
component that edits application config files.

```sh
cnc init prod --domain cluster-domain.com
cnc group add app --roles master,slave -i
cnc node add app app-1 --role master -i
cnc group add cache -i && cnc node add cache cache-1 -i
cnc set app[master].net.vpc.ipv4 10.0.3.1/16            # shows the plan
cnc set app[master].net.vpc.ipv4 10.0.3.1/16 -i         # writes it
cnc set cache.varnish.backend[app].host '{{ @app[*].net.vpc.addr }}' -i
cnc get cache[0].varnish.backend[app].host               # 10.0.3.1
cnc plan                                                 # what apply would change
cnc apply -i                                             # bring the nodes to it
cnc log app[master].net
```

Changes are a dry run until you add `-i`. `set -i` changes the desired
state; `apply -i` brings the nodes to it.

## Documentation

The full documentation is in [docs/](docs/README.md):

- [Getting started](docs/getting-started.md): install, a lab cluster, first apply, first agent
- [Core concepts](docs/concepts.md): addresses, inheritance, references, facts, journal, layers
- [Command reference](docs/commands.md) and [agent reference](docs/agent.md)
- [Settings reference](docs/settings.md)
- [Routines](docs/routines.md): daily loop, rolling apply, maintenance, hardware, drift, backup/restore
- [Logs](docs/logs.md) and [monitoring](docs/monitoring.md)
- [Files, ports and environment](docs/files-and-environment.md)
- [Troubleshooting](docs/troubleshooting.md)
- [Cheat sheet](docs/cheatsheet.md): every command on one page

## Build and test

One Makefile, a C11 compiler, and python3 for confctl:

```sh
make            # bin/cnc (controller) and bin/cncd (agent)
make test       # unit tests, end-to-end tests, then confctl's own tests
make check      # the C tests under AddressSanitizer and UndefinedBehaviorSanitizer
make install    # to /usr/local, or PREFIX=...; confctl goes to PREFIX/lib/cnc/confctl
```

Vendored: confctl in `vendor/confctl` (`vendor/confctl/COMMIT` names the
confctl commit it was taken from), Monocypher (X25519, ChaCha20-Poly1305,
BLAKE2b; BSD-2 or CC0) in `vendor/monocypher`, and libtp (the thread pool
`cnc serve` runs on) in `vendor/libtp`. cnc runs `$CNC_CONFCTL` if set, else
the installed or vendored copy, else `confctl` from PATH.

## Status

Done: addresses, groups, roles and nodes, inheritance, references, the plan
per node, the journal, `log`, `show`, `undo`, `fsck`, `batch`, snapshots,
backup and restore, shell completion, `plan` / `apply` / `status` on
simulated nodes and through agents.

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
