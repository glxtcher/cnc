# Files, ports and environment variables

## Controller: `$CNC_HOME` (default `/var/lib/cnc`)

```
/var/lib/cnc/
├── current                     the default cluster (cnc init / cnc use)
└── prod/                       one directory per cluster ("the store")
    ├── journal                 append-only history, hash-chained: THE truth
    ├── lock                    taken by a writing cnc
    ├── snapshots/<id>          state at record <id>; newest three kept
    ├── keys/                   controller.key, controller.pub, one-time tokens
    ├── agents/                 per node: <group>.<index>.pub (agent key), .facts, .seen
    ├── nodes/                  per node: <group>.<index>.applied, .versions
    ├── blobs/                  every config file version, by sha256
    ├── stage/                  staging roots used during apply
    ├── sim/<group>.<index>/    simulated nodes' root directories
    ├── secrets/<name>          cnc secret values (mode 600)
    ├── alerts/state            last state of every check
    ├── alerts/queue/           alerts waiting to be posted
    ├── alerts/log              posted alerts
    ├── analyse/<session>/      analysis sessions
    ├── events, events.1        what cnc serve saw (cnc logs)
    └── serve.sock              cnc serve's local socket (while running)
```

Only `journal` is authoritative for settings; never edit it by hand
(`cnc fsck` would catch it). Back up with `cnc backup`, not by copying
directories while `cnc serve` runs.

## Node: `$CNCD_HOME` (default `/var/lib/cncd`)

| File | What |
|------|------|
| `agent.key` | the agent's private key (0600) |
| `controller` | controller address and key, from `cncd enroll` |
| `facts` | optional `path = value` lines reported as facts |

## Log files

| File | When |
|------|------|
| systemd journal, `journalctl -t cnc` | `cnc serve -d` on a host with journald |
| `/var/log/cnc.log` | `cnc serve -d` without journald |
| systemd journal, `journalctl -t cncd` | `cncd run -d` with journald |
| `/var/log/cncd.log` | `cncd run -d` without journald |
| stderr | `cnc serve` / `cncd run` in the foreground (systemd units) |

Line format: `[time] [peer or node] what`.

## Files cnc writes on nodes

| File | Layer |
|------|-------|
| the app's own config (`/etc/nginx/nginx.conf`, `/etc/varnish/default.vcl`, `/etc/redis/redis.conf`, `/etc/haproxy/haproxy.cfg`, ...) | application layers, `front` |
| `/etc/hostname` | `hostname` |
| `/etc/systemd/network/10-cnc-<purpose>.network` | `net.<purpose>` |
| `/etc/sysctl.d/90-cnc.conf` | `sysctl` |
| `/etc/nftables.d/cnc.nft` | `fw` |

## Ports

| Port | Direction | Used by |
|------|-----------|---------|
| TCP 7531 | node → controller | agents to `cnc serve` (or the port of `cnc.controller`) |
| TCP 7600-7699 | node → controller | agents sending logs to `cnc analyse` (`analyse.ports`) |

Nothing listens on the nodes.

## Environment variables: `cnc`

| Variable | Default | Meaning |
|----------|---------|---------|
| `CNC_HOME` | `/var/lib/cnc` | where stores live |
| `CNC_CLUSTER` | from `$CNC_HOME/current` | default cluster for this shell |
| `CNC_USER` | `$USER` | the name written into journal records |
| `NO_COLOR` | unset | any value turns colors off |
| `CNC_CONFCTL` | installed/vendored confctl, else `confctl` on PATH | the confctl to run |
| `CNC_SNAPSHOT_EVERY` | 500 | records between snapshots |
| `CNC_EVENTS_MAX` | 4 MiB | size at which `events` rotates to `events.1` |
| `CNC_TOKEN_TTL` | 900 | enrollment token lifetime, seconds |
| `CNC_LOG_FILE` | `/var/log/cnc.log` | log file of `serve -d` without journald |
| `CNC_CA_FILE` | system store | CA bundle for https webhooks and checks |
| `TZ` | system | time zone for displayed times |

## Environment variables: `cncd`

See [agent.md](agent.md#environment).
