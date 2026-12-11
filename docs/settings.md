# Settings reference

Settings that mean something special to cnc. Everything else under an
application layer (`nginx.*`, `redis.*`, ...) is passed to confctl as a path
in that application's config file.

- [Host layers](#host-layers)
- [Load balancer fronts](#load-balancer-fronts)
- [cnc.\*](#cnc)
- [mon.\*: checks and notifiers](#mon-checks-and-notifiers)
- [logs.\*: log sources](#logs-log-sources)
- [analyse.\*](#analyse)
- [Facts](#facts)
- [Special values](#special-values)

## Host layers

| Path | Values | Effect |
|------|--------|--------|
| `hostname` | a name | `/etc/hostname` |
| `net.P.ipv4` | `10.0.3.1/16` | address of purpose P (systemd-networkd) |
| `net.P.ipv6` | an IPv6 address/prefix | |
| `net.P.gw` | an address | gateway |
| `net.P.dns` | an address | DNS server |
| `net.P.dev` | `ens19` | bind P to a NIC by name |
| `net.P.mac` | `52:54:00:12:34:57` | bind P to a NIC by MAC |
| `net.P.addr` | *derived* | `ipv4` without the prefix (read-only) |
| `sysctl.KEY` | a value | `/etc/sysctl.d/90-cnc.conf` |
| `pkg[NAME].version` | a version, `latest`, `absent` | installs/removes with the package manager |
| `svc[UNIT].enabled` | `yes` / `no` | `systemctl enable/disable` |
| `svc[UNIT].state` | `running` / `stopped` | `systemctl start/stop` |
| `fw.policy` | `accept` / `drop` | default policy of the `inet cnc` input chain |
| `fw.allow[NAME]` | `443/tcp`, `8000-8100/udp from 10.0.0.0/16,fd00::/8` | accept rule |
| `fw.deny[NAME]` | same syntax | drop rule |

## Load balancer fronts

On the balancer group (e.g. `lb.web`):

| Path | Values |
|------|--------|
| `front[NAME].listen` | port |
| `front[NAME].back` | node selector, no `@`: `cache[*]` |
| `front[NAME].back_port` | backend port (default: `listen`) |
| `front[NAME].back_net` | purpose whose `.addr` is used (default `vpc`) |
| `front[NAME].proto` | `http` (default) or `tcp` |
| `front[NAME].balance` | HAProxy balance algorithm |
| `front[NAME].tls`, `front[NAME].crt` | TLS on, and its certificate |
| `front[NAME].server[HOST]` | *derived*: `ADDR:PORT check` (+ `disabled` in maintenance) |

## cnc.*

| Path | Where | Meaning |
|------|-------|---------|
| `CLUSTER.cnc.controller` | cluster | `HOST:PORT` agents use to reach the controller; also `cnc serve`'s default port |
| `NODE.cnc.state` | node | `maint` while in maintenance (written by `maint`/`replace`, removed by `ready`) |
| `CLUSTER.domain` | cluster | the domain given to `init --domain` |

## mon.*: checks and notifiers

Checks, on any level (cluster, group, role, node):

| Path | Meaning |
|------|---------|
| `mon.check[NAME].disk` | mount point |
| `mon.check[NAME].mem` | `yes` |
| `mon.check[NAME].load` | `1m`, `5m` or `15m` |
| `mon.check[NAME].svc` | systemd unit |
| `mon.check[NAME].http` | `http(s)://HOST[:PORT]/PATH` |
| `mon.check[NAME].tcp` | `HOST:PORT` |
| `mon.check[NAME].haproxy` | `[BACKEND] down > N` |
| `mon.check[NAME].cmd` | shell command, Nagios exit codes |
| `mon.check[NAME].log` | `[LEVEL] [/PATTERN/] > N / WINDOW` |
| `mon.check[NAME].every` | interval (default `60s`, log checks `10s`, minimum `1s`) |
| `mon.check[NAME].timeout` | default `10s` |
| `mon.check[NAME].warn`, `.crit` | thresholds |
| `mon.check[NAME].expect` | `http`: status (`200`, `2xx`, `200-399`) |
| `mon.check[NAME].source` | `log`: sources (default all) |
| `mon.check[NAME].for` | how long a state must hold before alerting |
| `mon.for` | default hold time (default `2m`) |

Notifiers:

| Path | Meaning |
|------|---------|
| `mon.notify[NAME].webhook` | `https://...` URL for JSON POSTs |
| `mon.notify[NAME].on` | which changes: `warn`, `crit`, `recover` (default all three) |
| `mon.notify[NAME].secret` | `@secret:NAME`, HMAC key (a literal value is refused) |

Details and thresholds: [monitoring.md](monitoring.md).

## logs.*: log sources

| Path | Meaning |
|------|---------|
| `logs.source[NAME].path` | a file (rotations included) or glob pattern |
| `logs.source[NAME].journal` | a systemd unit instead of a path |
| `logs.source[NAME].format` | `iso`, `syslog`, `clf`, `dmy`, `epoch`, `regex:PATTERN`, or an alias (`nginx`, `apache`, `haproxy`, `mysql`, `opensearch`, `redis`, `nginx-error`) |
| `logs.source[NAME].tz` | zone for times written without one |
| `logs.source[NAME].service` | the service name shown in output |
| `logs.source[NAME].redact` | regex replaced on the node before sending (`card=[0-9]+`) |
| `logs.source[NAME].off` | `yes` turns off a source a layer brings |

Layers bring default sources: `nginx-access`, `nginx-error`, `haproxy`,
`mysql`, `redis`, `opensearch`, and journal sources for varnish, php-fpm,
sshd and docker. `cnc analyse sources` shows the result per node.

## analyse.*

| Path | Default | Meaning |
|------|---------|---------|
| `analyse.ports` | `7600-7699` | ports `cnc analyse` listens on for agents to send logs (`0` = any) |
| `analyse.max` | `2G` | size cap of one analysis session |

## Facts

Reported by the agent, read-only (they win over a setting with the same
path): `host`, `hw.cpus`, `hw.ram`, `hw.nic.<dev>.mac`, `os.id`,
`os.version`, `os.kernel`, `os.arch`, `agent.version`, `agent.backends`,
plus `path = value` lines in `/var/lib/cncd/facts`.

## Special values

| Value | Meaning |
|-------|---------|
| `@ADDR` | the whole value is another setting's value |
| `{{ @ADDR }}` | another setting's value inside text; several nodes join with `, ` |
| `{{ EXPR }}` | worked out per node at apply time, e.g. `{{ hw.ram / 4 }}` |
| `{{ rm }}` | block an inherited value at this level |
| `@secret:NAME` | a secret from `cnc secret set NAME` (notifiers) |
