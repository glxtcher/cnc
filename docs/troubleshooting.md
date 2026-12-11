# Troubleshooting

Messages you may see, what they mean, and what to do. Messages from cnc and
cncd are quoted from the code.

## Choosing the cluster

| Message | Fix |
|---------|-----|
| `no cluster chosen: run 'cnc use NAME' or pass -c NAME` | `cnc use prod`, or `-c prod`, or `export CNC_CLUSTER=prod` |
| `no cluster 'x' in /var/lib/cnc (cnc init x)` | wrong name or wrong `CNC_HOME` |
| `/var/lib/cnc/prod/lock is locked by another cnc` | another `cnc` is writing; wait for it |

## Addresses and settings

| Message | Fix |
|---------|-----|
| `no group 'mon'; a cluster-wide setting starts with the cluster: prod.mon...` | cluster-wide paths need the cluster name in front |
| `this selector picks several nodes; set it on the group or a role, or use --all` | set it on `app` / `app[role]`, or add `--all` for one value per node |
| `... matches no node` | check `cnc list --paths`; indexes start at 0 |
| `... is not set` (exit 1) | nothing at that address or above; `cnc list NODE --origin` |
| `reference @web[0].hw.cpus: not set` | set the referenced value first (in a batch: earlier line) |
| `group X has no role Y (roles: ...)` | roles are declared at `group add` |
| `host name 3 would read as an index or a role` | pick another host name |
| `add group lb first` | create the parent group before `lb.web` |
| shell says `no matches found` or expands `[...]` | quote the address: `'app[*].x'` |

## Plan and apply

| Message / symptom | Meaning |
|-------------------|---------|
| `X has no module yet; not applied` | that layer is not written by cnc; it stays pending. Expected for e.g. `domain` |
| `net.vpc has neither .mac nor .dev to bind it to a NIC` | `cnc bind NODE.net.vpc DEV -i` |
| `--pause and --no-drain go with --rolling N` | add `--rolling N` |
| `status` keeps showing pending settings | `cnc plan NODE` shows which and why |
| apply fails on a node with an agent | `cnc log NODE` has the result; `cnc logs NODE` shows connection events; is `cnc serve` running? |
| apply says a file changed on the node | someone edited it since cnc read it; see `cnc drift NODE -v` |

## Agents

| Message / symptom | Fix |
|-------------------|-----|
| `cnc agents` status `unknown` | `cnc serve` is not running |
| `enrollment refused` on `cncd enroll` | the token expired (15 min) or was used. `cnc enroll GROUP HOST -i` again |
| `unknown agent key` (in `cnc logs --failed`) | the node was revoked or reinstalled; re-enroll |
| `handshake with ... failed` | the node talks to a different controller (restored elsewhere?); check `/var/lib/cncd/controller` |
| `app[2] has no enrolled agent` | `cnc revoke` / `bind` need an enrolled agent |
| `app[2] reported no NIC eth9 (... --force binds it anyway)` | check `cnc bind NODE.net.P`; use `--force` only if sure |
| agent `down` / `silent` | is `cncd run` running on the node? Can it reach the controller on 7531? `cnc logs NODE` |
| `note: the controller knows this node as app-3, this host calls itself vm` | informational; set `hostname` in cnc if you want them to match |

## Logs and analysis

| Message | Fix |
|---------|-----|
| `cnc serve is not running: logs come from the agents connected to it` | start `cnc serve` |
| `cannot connect to ctl:7642 (is the controller's analyse.ports range open to this node?)` | open `analyse.ports` (default 7600-7699) from nodes to the controller |
| `nginx-access: no files at /var/log/nginx/access.log` | the source path is wrong for that node; `cncd logs files PATH` on the node, then set `logs.source[NAME].path` |
| `no analysis session default` | `cnc analyse pull ...` first |
| journal sources fail on a node | libsystemd is missing there |

## Monitoring

| Message / symptom | Fix |
|-------------------|-----|
| `cnc serve is not running: these are the states it saw last` | states may be stale; start `cnc serve` |
| `no node has mon.notify[ops]` | set `mon.notify[ops].webhook` first |
| a check shows `warn` with a reason about its settings | a typo in the check's settings; fix them |
| alerts stuck | `cnc alerts` shows attempts, next try and the error |
| no alert for a node | it is in maintenance, or the state did not hold for `for` (default 2m) |

## Store

| Message | Fix |
|---------|-----|
| `journal ... ends in an incomplete record; it is ignored (cnc fsck)` | a write was cut off; the incomplete record is ignored |
| `journal is damaged: ... (cnc fsck)` | the file was edited or corrupted. `cnc fsck` names the record; restore from a backup |
| `cnc serve is running for prod: stop it first, then restore and start it again` | stop `cnc serve` before `cnc restore -i` |

## Getting more detail

```sh
cnc plan NODE                 # what and why, per layer
cnc apply NODE -v             # more detail while applying
cnc log NODE                  # every change and apply result for the node
cnc logs NODE                 # connections and events for the node
cnc logs --failed --since 1h  # failed handshakes, unknown keys, used tokens
journalctl -t cnc -f          # cnc serve -d (or /var/log/cnc.log)
journalctl -t cncd -f         # on a node (or /var/log/cncd.log)
```
