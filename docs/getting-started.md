# Getting started

This walkthrough takes you from nothing to a small cluster with one real
agent. Every command and output below was run against this repository's build.
Read it top to bottom once; afterwards [concepts.md](concepts.md) explains
the ideas behind what you did.

- [1. Build and install](#1-build-and-install)
- [2. Try it without any servers](#2-try-it-without-any-servers)
- [3. Create a cluster](#3-create-a-cluster)
- [4. Groups, roles and nodes](#4-groups-roles-and-nodes)
- [5. Your first settings](#5-your-first-settings)
- [6. Plan and apply](#6-plan-and-apply)
- [7. Look at what happened](#7-look-at-what-happened)
- [8. Connect a real server (agent)](#8-connect-a-real-server-agent)
- [9. Bash completion](#9-bash-completion)
- [What next](#what-next)

## 1. Build and install

You need a C11 compiler, `make` and `python3` (for confctl, which edits
application config files and runs on the controller only).

```sh
make                    # builds bin/cnc (controller) and bin/cncd (agent)
sudo make install       # /usr/local/bin/cnc, /usr/local/bin/cncd, /usr/local/lib/cnc/confctl
make install PREFIX=/opt/cnc    # somewhere else
```

The tests are separate and never run on a plain `make`:

```sh
make check              # unit + end-to-end tests under AddressSanitizer/UBSan
make test               # unit, end-to-end and confctl's own tests, without sanitizers
```

Install `cnc` on the **controller** (one machine, the only place where
changes are made). Install only `cncd` on every **node** you manage. Nodes
need neither python nor confctl.

## 2. Try it without any servers

A node without an enrolled agent is **simulated**: cnc writes its files into
a directory instead of a real machine. That makes it safe to learn with. Put
the store in a scratch directory so nothing touches `/var/lib/cnc`:

```sh
export CNC_HOME=/tmp/cnc-lab      # where cnc keeps its data (default /var/lib/cnc)
```

Everything in this guide works the same with the real default; drop the
`export` when you set up production.

## 3. Create a cluster

```sh
$ cnc init prod --domain example.com
created cluster prod in /tmp/cnc-lab/prod; it is now the default
```

`init` makes `prod` the default cluster. With several clusters, switch with
`cnc use NAME`, or pass `-c NAME` / set `CNC_CLUSTER` per command.

## 4. Groups, roles and nodes

A **group** is a set of nodes that are configured alike (`app`, `cache`,
`db`). A group can declare **roles** (`master`, `slave`), and each node can
have some of them. Each node gets an **index** (0, 1, 2, ...) and has a
**host** name.

Every change is a dry run first. Read the plan, then repeat with `-i` to
write it:

```sh
$ cnc group add app --roles master,slave
add group app, roles master,slave

dry run: add -i to write this as #2

$ cnc group add app --roles master,slave -i
add group app, roles master,slave

wrote #2 (0 nodes change)

$ cnc node add app app-1 --role master -i
add node app[0] app-1, roles master

nodes that change:
  prod.app[0] app-1
    domain: (none) -> example.com

wrote #3 (1 node change)

$ cnc node add app app-2 --role slave -i
$ cnc group add cache -i
$ cnc node add cache cache-1 -i
```

`#3` is the record number in the **journal**, the history of every change.

See what you have:

```sh
$ cnc list --paths
prod
prod.app              roles: master, slave          nodes: app-1 [0] master, app-2 [1] slave
prod.cache            roles: -                      nodes: cache-1 [0]
```

## 5. Your first settings

A setting is `cnc set ADDRESS VALUE`. The address says **where** the value
lives: on the whole group, on a role, or on one node.

```sh
# on the node(s) with role master
$ cnc set app[master].net.vpc.ipv4 10.0.3.1/16 -i -m "vpc address"
set prod.app[master].net.vpc.ipv4: (none) -> 10.0.3.1/16

nodes that change:
  prod.app[0] app-1
    net.vpc.ipv4: (none) -> 10.0.3.1/16

wrote #7 (1 node change)

# on one node, by host name
$ cnc set app[app-2].net.vpc.ipv4 10.0.3.2/16 -i

# on the group: every app node inherits it
$ cnc set app.nginx.worker_processes 4 -i

# a value built from other nodes' values
$ cnc set 'cache.varnish.backend[app].host' '{{ @app[*].net.vpc.addr }}' -i
...
nodes that change:
  prod.cache[0] cache-1
    varnish.backend[app].host: (none) -> 10.0.3.1, 10.0.3.2
```

> Quote addresses with `[` `]` or `*` in single quotes in your shell, as
> above, so the shell does not try to expand them.

Read values back, and where they come from:

```sh
$ cnc get cache[0].varnish.backend[app].host --origin
10.0.3.1, 10.0.3.2  # group cache

$ cnc list app[0] --origin
prod.app[0].domain = example.com  # cluster prod
prod.app[0].net.vpc.ipv4 = 10.0.3.1/16  # role app[master]
prod.app[0].nginx.worker_processes = 4  # group app
```

## 6. Plan and apply

`cnc set -i` changes the **desired** state only. Nothing reaches a node until
you `apply`.

```sh
$ cnc status
NODE                     HOST           APPLIED    PENDING
prod.app[0]              app-1          never      3 settings
prod.app[1]              app-2          never      3 settings
prod.cache[0]            cache-1        never      2 settings

$ cnc plan            # what apply would do, per node and per layer
plan: bring nodes to record #10 (dry run)
  prod.app[0] app-1
    ...
    nginx
      nginx.worker_processes: (none) -> 4
      confctl --nginx batch:
        set 'worker_processes' '4'
...
```

The plan above says `net.vpc has neither .mac nor .dev to bind it to a NIC`.
A network purpose must be bound to a network card; do that for every app node:

```sh
$ cnc set 'app[*].net.vpc.dev' ens19 --all -i
```

(`--all` writes one value per node, because `app[*]` picks several nodes.
Setting it once on the group, `cnc set app.net.vpc.dev ens19 -i`, works too.)

Now apply:

```sh
$ cnc apply -i
applying nodes to record #13
  prod.app[0] app-1
    ...
      /etc/systemd/network/10-cnc-vpc.network (new) -> 1.0.0
      /etc/nginx/nginx.conf (new) -> 1.0.0
  ...
wrote #14: 3 nodes changed, 0 failed
```

Simulated nodes write under `$CNC_HOME/<cluster>/sim/<group>.<index>/`, so
you can look at the result:

```sh
$ cat /tmp/cnc-lab/prod/sim/app.0/etc/nginx/nginx.conf
worker_processes 4;
```

`cnc status` afterwards still shows `1 setting` pending per node. That is
`domain`, which no module writes (the plan says `domain has no module yet;
not applied`). Settings without a module stay pending; this is expected.

## 7. Look at what happened

```sh
$ cnc log                       # every change, newest first
[2026-12-11 09:45:38] [glitch] #10 changeset: set prod.cache.varnish.backend[app].host: (none) -> {{ @app[*].net.vpc.addr }}
[2026-12-11 09:45:38] [glitch] #9 changeset: set prod.app.nginx.worker_processes: (none) -> 4
...
[2026-12-11 09:45:38] [glitch] #7 changeset: set prod.app[master].net.vpc.ipv4: (none) -> 10.0.3.1/16  # vpc address

$ cnc log app[0]                # only what touches app[0]
$ cnc versions                  # the version of each config file cnc wrote
$ cnc undo 9                    # plan to take record #9 back (add -i to do it)
```

## 8. Connect a real server (agent)

On the controller, tell agents where to reach it, and start the server:

```sh
cnc set prod.cnc.controller 10.0.0.1:7531 -i    # else the agents get this host's name
cnc serve -d                                    # background; logs to journald or /var/log/cnc.log
```

Create the node (if new) and a one-time token:

```sh
$ cnc enroll app app-3 --role slave -i
add node app[2] app-3, roles slave
...
wrote #29 (1 node change)

on app-3, as root, within 15 minutes (the token works once):

  cncd enroll 10.0.0.1:7531 eaea6d990a22...
```

On `app-3`, as root:

```sh
$ cncd enroll 10.0.0.1:7531 eaea6d990a22...
enrolled as prod.app[2]; controller key 0191503dd716f19b
next: start 'cncd run' (as a service)

$ cncd run -d           # stay connected in the background
```

Back on the controller:

```sh
$ cnc agents
NODE                     HOST           KEY               STATUS     LAST CONTACT                       FACTS
prod.app[2]              app-3          effeb165cebe1154  up         2026-12-11 09:46:03 10.0.3.3:55880  13

$ cnc apply app[2] -i
applying nodes to record #35
  prod.app[2] app-3 (agent)
    nginx
      nginx.worker_processes: (none) -> 4
      -> /etc/nginx/nginx.conf
      node: wrote /etc/nginx/nginx.conf
      node: reloaded nginx
      /etc/nginx/nginx.conf (new) -> 1.0.0

wrote #36: 1 node changed, 0 failed
```

From now on, `app[2]` is changed on the real machine through its agent.
`cnc apply` needs `cnc serve` running for that. Running `cnc serve` and
`cncd run` as systemd services is covered in [routines.md](routines.md#run-cnc-serve-and-cncd-as-services).

## 9. Bash completion

```sh
source <(cnc --bash-completion)           # on the controller; add to ~/.bashrc
source <(cncd --bash-completion)          # on a node, completes from the controller
```

Completion knows your live groups, roles, host names and setting paths, so
`cnc get app[<TAB>` offers `app[0]`, `app[master]`, `app[app-1]`, ...

## What next

- [concepts.md](concepts.md): addresses, inheritance, references, facts, the journal.
- [commands.md](commands.md): every `cnc` command and option.
- [routines.md](routines.md): day-to-day tasks, step by step.
- [cheatsheet.md](cheatsheet.md): one page with every command.
