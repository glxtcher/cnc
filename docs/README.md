# cnc documentation

cnc is a command-and-control tool for clusters of standalone servers. One
controller holds every setting in a journal; agents (`cncd`) on the nodes
apply them, run checks and read logs.

## Where to start

New to cnc? Read these in order:

1. [Getting started](getting-started.md): build, a lab cluster without servers, your first apply, your first real agent.
2. [Core concepts](concepts.md): addresses, inheritance, references, facts, the journal, layers.
3. [Routines](routines.md): the everyday tasks, step by step.

Keep the [cheat sheet](cheatsheet.md) open while you work.

## All documents

| Document | What is in it |
|----------|---------------|
| [getting-started.md](getting-started.md) | install, first cluster, first apply, enroll an agent, completion |
| [concepts.md](concepts.md) | the mental model: addresses, inheritance, `@` references, `{{ }}`, dry run, layers, `net.<purpose>`, facts, simulated nodes, journal, undo, snapshots, versions, drift, load balancers |
| [commands.md](commands.md) | every `cnc` command, argument and option, with output |
| [agent.md](agent.md) | every `cncd` command, the node's files and environment, security model |
| [settings.md](settings.md) | every setting with a special meaning: host layers, fronts, `cnc.*`, `mon.*`, `logs.*`, `analyse.*`, facts |
| [routines.md](routines.md) | recipes: daily loop, services, add/replace/re-enroll nodes, rolling apply, maintenance, undo, drift, monitoring, incidents, backup/restore, scripting |
| [logs.md](logs.md) | log sources, `analyse fetch/pull/follow`, sessions, filters, firewall |
| [monitoring.md](monitoring.md) | checks, `cnc mon`, webhooks, secrets, alert behaviour, signature verification |
| [files-and-environment.md](files-and-environment.md) | every path, port and environment variable |
| [troubleshooting.md](troubleshooting.md) | error messages and what to do |
| [cheatsheet.md](cheatsheet.md) | every command on one page |
| [internals.md](internals.md) | how serve, log pulls, sessions, follow and checks work inside |

## The five things to remember

1. **Nothing happens without `-i`.** Every change shows its plan first.
2. **`set` changes the plan, `apply` changes the servers.** `cnc status` shows what is waiting.
3. **Every value has one address**: `GROUP[NODES].PATH`. The most specific one wins.
4. **The journal is the history.** `cnc log` to look, `cnc undo` to take back.
5. **Try it on simulated nodes first**: `export CNC_HOME=/tmp/cnc-lab`.
