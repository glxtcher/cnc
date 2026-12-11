# Cheat sheet

Every command on one page. `-i` makes a change real; without it you get the
plan. Details: [commands.md](commands.md), [agent.md](agent.md).

## Addresses

```
[CLUSTER.]GROUP[NODES].PATH
app.x            group            app[master].x    role
app[0].x         index (0-based)  app[-1].x        last node
app[1..3].x      range            app[*].x         every node
app[app-2].x     host name        app["master"].x  host name, quoted
app[?hw.ram >= 64G].x   condition (>= <= == != > <, =~ contains)
prod.x           cluster-wide (needs the cluster name)
```

Wins: node > role (group's order) > group > enclosing group > cluster.

Values: `@ADDR` · `{{ @ADDR }}` · `{{ hw.ram / 4 }}` (per node, at apply) ·
`{{ rm }}` (block inherited) · `@secret:NAME`

## Cluster and model

| Command | Does |
|---------|------|
| `cnc init NAME [--domain D]` | new cluster, becomes default |
| `cnc use NAME` | switch default cluster |
| `cnc group add NAME [--roles A,B] -i` | new group (may nest: `lb.web`) |
| `cnc node add GROUP HOST [--role A] -i` | new node, next index |
| `cnc list --paths` | the tree |

## Settings

| Command | Does |
|---------|------|
| `cnc set ADDR VALUE [--all] -i [-m MSG]` | store a value |
| `cnc rm ADDR [--all] -i` | remove it (inherit again) |
| `cnc batch FILE\|- -i` | many `set`/`rm` lines as one record |
| `cnc get ADDR [--origin]` | resolved value(s) |
| `cnc list [ADDR] [--origin]` | stored settings; with a node: what it ends up with |

## Rollout

| Command | Does |
|---------|------|
| `cnc plan [NODES]` | what apply would do |
| `cnc apply [NODES] [-v] -i` | do it |
| `cnc apply NODES --rolling N [--canary N] [--pause T] [--no-drain] [--timeout T] -i` | in batches, gated on health checks |
| `cnc status [NODES]` | last applied record, pending count, maintenance |
| `cnc maint NODES [--timeout T] -i` | drain, out of service |
| `cnc ready NODES [--timeout T] -i` | back in, wait for health check |

## History

| Command | Does |
|---------|------|
| `cnc log [ADDR]` | change log, newest first |
| `cnc show ID` | one raw record |
| `cnc undo ID [ADDR] [--force] -i` | new record that reverts ID |
| `cnc fsck` | verify journal and snapshots |

## Config files

| Command | Does |
|---------|------|
| `cnc versions [NODES] [-v]` | file versions |
| `cnc diff NODE FILE V1 [V2]` | diff between versions |
| `cnc drift [NODES] [-v]` | hand edits on nodes (exit 1 if any) |
| `cnc drift revert NODE FILE -i` | put cnc's version back |
| `cnc drift adopt NODE FILE -i` | keep the node's version |

## Hardware and agents

| Command | Does |
|---------|------|
| `cnc enroll GROUP HOST [--role A] -i` | add node if new, print one-time `cncd enroll` line |
| `cnc revoke NODE -i` | forget its agent key |
| `cnc replace NODE --with HOST -i` | new hardware, same node |
| `cnc bind NODE.net.P [MAC\|DEV] [--force] [-i]` | list NICs / bind a purpose |
| `cnc agents [NODES]` | key, status, last contact, facts |
| `cnc serve [--listen ADDR] [-d]` | serve agents (:7531) |
| `cnc logs [NODE\|PEER] [--failed] [--since T] [-f]` | what cnc serve saw |

## Monitoring

| Command | Does |
|---------|------|
| `cnc mon [NODES] [--failed]` | check states, worst first |
| `cnc mon test NOTIFY [NODES]` | test post to a webhook |
| `cnc alerts` | queued and recent alerts |
| `cnc secret set NAME` / `list` / `rm NAME` | secrets for `@secret:NAME` |

## Logs

| Command | Does |
|---------|------|
| `cnc analyse sources [NODES]` | log sources per node |
| `cnc analyse fetch [NODES] [filters]` | pull and print |
| `cnc analyse [-s NAME]` | interactive shell |
| `cnc analyse pull [NODES] [filters]` | into a session |
| `cnc analyse follow [NODES] [filters]` | live |
| `cnc analyse show\|export [NODES] [filters]` | read the session |
| `cnc analyse grep RE` · `around TIME [SPAN]` · `count [by host,service] [per 1m]` | query the session |
| `cnc analyse list` · `use NAME` · `drop NAME` | sessions |

Filters: `--since T --until T --level L --grep RE --source A,B --ports RANGE`

## Store

| Command | Does |
|---------|------|
| `cnc backup FILE\|-` | whole store in one file (holds keys!) |
| `cnc restore FILE\|- [-i]` | check, then put in place (stop `cnc serve` first) |

## Global options

`-c CLUSTER` · `-i` · `-m MSG` · `-o json` · `--color=always|never|auto` · `-v` · `--` · `--version` · `--bash-completion`

## Agent (`cncd`, on nodes)

| Command | Does |
|---------|------|
| `cncd enroll ADDR TOKEN` | bind to the controller (once) |
| `cncd run [--once] [-d]` | stay connected |
| `cncd get ADDR` | a value from the controller |
| `cncd facts` | facts this node reports |
| `cncd logs files SOURCE` | how a source's files are found |
| `cncd logs parse SOURCE [--format F] [--tz TZ] [filters] [-o json]` | how a source is parsed |
| `cncd complete WORD` / `--bash-completion` | completion |

## Environment

`CNC_HOME` (/var/lib/cnc) · `CNC_CLUSTER` · `CNC_USER` · `NO_COLOR` ·
`CNCD_HOME` (/var/lib/cncd) · full list in
[files-and-environment.md](files-and-environment.md)
