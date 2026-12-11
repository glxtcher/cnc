# The agent: `cncd`

`cncd` runs on every managed node. It connects **out** to the controller
(`cnc serve`, TCP 7531 by default) over cnc's own Noise protocol; there is
no SSH and no listening port on the node.

```
cncd COMMAND [ARGS]
```

- [enroll](#enroll) · [run](#run) · [get](#get) · [complete](#complete) · [facts](#facts) · [logs files](#logs-files) · [logs parse](#logs-parse) · [--bash-completion](#--bash-completion)
- [Files on the node](#files-on-the-node)
- [Environment](#environment)
- [What the agent does while running](#what-the-agent-does-while-running)
- [Security model](#security-model)

## enroll

```
cncd enroll ADDR TOKEN
```

Binds this node to the controller with the line `cnc enroll -i` printed.
Run as root, within 15 minutes; the token works once. It creates
`/var/lib/cncd/agent.key` and `/var/lib/cncd/controller`.

```
$ cncd enroll 10.0.0.1:7531 eaea6d99...
enrolled as prod.app[2]; controller key 0191503dd716f19b
note: the controller knows this node as app-3, this host calls itself vm
next: start 'cncd run' (as a service)
```

The `note:` line appears when the machine's hostname differs from the host
name in cnc. It is informational; set `hostname` in cnc if you want them to
match.

## run

```
cncd run [--once] [-d]
```

Stays connected to the controller: reports facts, applies changes, runs
checks, serves log pulls. Reconnects with backoff when the connection
drops.

- `--once`: connect, report facts, exit (`reported app[2] facts to ...`).
- `-d`: go to the background, logging to the systemd journal
  (`journalctl -t cncd`) if there is one, else to `/var/log/cncd.log`
  (`CNC_LOG_FILE` overrides). `-d` and `--once` cannot be combined.

## get

```
cncd get ADDR
```

Any value, resolved by the controller exactly like `cnc get` there. Handy in
scripts on the node:

```sh
$ cncd get app[master].net.vpc.addr
10.0.3.1
```

## complete

```
cncd complete WORD
```

Completion candidates for an address, from the controller.

## facts

```
cncd facts
```

The facts this node reports, measured plus the lines of
`/var/lib/cncd/facts` (which win):

```
host = vm
hw.cpus = 4
hw.ram = 16087M
hw.nic.eth0.mac = 02:fc:00:00:00:01
os.kernel = 6.18.44
os.arch = x86_64
os.version = 24.04
os.id = ubuntu
agent.version = 0.1.0
agent.backends = none
rack = r12
```

## logs files

```
cncd logs files SOURCE
```

How a log source is found on disk: its files oldest first, compressed or
plain, size and first timestamp, and the timestamp format detected.

```
$ cncd logs files /var/log/app/app.log
format iso
/var/log/app/app.log.1.gz                        gzip          50  2026-12-10 03:20:27.000
/var/log/app/app.log                             plain         84  2026-12-11 02:20:27.123
```

## logs parse

```
cncd logs parse SOURCE [--format F] [--tz TZ] [--since T] [--until T] [--level L] [--grep RE] [-o json]
```

The records cncd reads from a source, with time, level and text. SOURCE is
a path (its rotated files come with it), a glob pattern, or
`journal:UNIT`. Use this to check a `logs.source[...]` setting before
relying on it. JSON keys: `ms`, `level`, `text`, `file`, `offset`, `seq`.

```
$ cncd logs parse /var/log/app/app.log --level warn
[2026-12-10 03:20:27.000] [warn] 2026-12-10T03:20:27Z WARN old
[2026-12-11 02:20:27.123] [error] 2026-12-11T03:20:27.123+01:00 ERROR boom
  at line 1
```

## --bash-completion

```sh
source <(cncd --bash-completion)    # completes addresses from the controller
```

## Files on the node

| Path | What |
|------|------|
| `/var/lib/cncd/agent.key` | this agent's private key (0600) |
| `/var/lib/cncd/controller` | controller address and public key (written by `enroll`) |
| `/var/lib/cncd/facts` | optional `path = value` lines reported as facts |
| `/var/log/cncd.log` | log of `cncd run -d` when there is no systemd journal |
| `/etc/...` | the files cnc manages (see [concepts.md](concepts.md#layers-what-gets-written-where)) |

## Environment

| Variable | Default | Meaning |
|----------|---------|---------|
| `CNCD_HOME` | `/var/lib/cncd` | where the key, controller and facts files are |
| `CNCD_HAPROXY_SOCK` | `/run/haproxy/admin.sock` | HAProxy runtime socket for drain/ready and `haproxy` checks (needs `stats socket ... level admin`) |
| `CNCD_SYSTEMCTL` | `systemctl` | the systemctl to run |
| `CNCD_PKG` | apt-get, dnf or apk | a package command taking `install NAME [VERSION]` / `remove NAME` |
| `CNCD_NFT` | `nft` | the nft binary |
| `CNC_LOG_FILE` | `/var/log/cncd.log` | log file for `-d` without journald |
| `CNC_CA_FILE` | system store | CA bundle for `https` checks |
| `CNCD_ROOT` | `/` | write files under another root (tests only) |

## What the agent does while running

- **Facts**: reports them on connect and when they change.
- **Applies**: receives finished files (confctl runs on the controller, so
  nodes need no python), writes them only if they are still what the
  controller read, runs packages, host changes, services and reloads in that
  order, and puts the old files back if a reload fails.
- **Checks**: runs every `mon.check[...]` that applies to it, each in its own
  thread, even while disconnected. See [monitoring.md](monitoring.md).
- **Logs**: reads only sources declared by settings, applies `redact` before
  anything leaves the node, and streams records back on a side port. See
  [logs.md](logs.md).
- **Maintenance**: drains and readies servers on HAProxy's runtime socket.

## Security model

- Enrollment uses `Noise_XXpsk3` with the one-time token as the pre-shared
  key, so only the holder of that token can enroll, once, within its TTL.
- After that, every connection is `Noise_IK` with the agent's own key; the
  controller knows the node by that key alone.
- `cnc revoke NODE -i` forgets the key. New hardware means a new key: use
  `cnc replace` or a new `cnc enroll` for the same host.
