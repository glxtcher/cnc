# Logs: sources, fetch, sessions, follow

cnc reads logs on the nodes through the agent, only from sources that
settings declare. You can print them once (`fetch`), keep them for an
incident (`pull` into a session), or watch them live (`follow`).

- [Log sources](#log-sources)
- [Checking a source on the node](#checking-a-source-on-the-node)
- [Fetch: print once](#fetch-print-once)
- [Sessions: pull, then look from every side](#sessions-pull-then-look-from-every-side)
- [Follow: live](#follow-live)
- [Times and filters](#times-and-filters)
- [Network and firewall](#network-and-firewall)
- [How records are read](#how-records-are-read)

## Log sources

Each layer a node has brings its usual sources (`nginx-access`,
`nginx-error`, `haproxy`, `mysql`, `redis`, `opensearch`; journal sources for
varnish, php-fpm, sshd, docker). Add or change sources with settings:

```sh
cnc set 'prod.app.logs.source[shop].path' '/srv/shop/log/app-*.log' -i
cnc set 'prod.app.logs.source[shop].format' iso -i
cnc set 'prod.app.logs.source[shop].tz' Europe/Berlin -i
cnc set 'prod.app.logs.source[shop].redact' 'card=[0-9]+' -i
cnc set 'prod.db.logs.source[mysql].journal' mysql -i
cnc set 'prod.app.logs.source[nginx-error].off' yes -i
```

See what each node ends up with:

```
$ cnc analyse sources app
prod.app[0] app-1
  nginx-access     /var/log/nginx/access.log                nginx      from its layer
  nginx-error      /var/log/nginx/error.log                 iso        from its layer
prod.app[1] app-2: no log sources
```

All fields are listed in [settings.md](settings.md#logs-log-sources).
`logs.*` settings take effect without `cnc apply`.

## Checking a source on the node

On the node itself, `cncd logs` shows exactly how a source is read:

```sh
cncd logs files /var/log/nginx/access.log          # rotated files, oldest first, format found
cncd logs parse /var/log/nginx/access.log --since 2h --level warn
cncd logs parse journal:mysql --grep deadlock -o json
```

## Fetch: print once

```sh
cnc analyse fetch app --since 2h --level warn
cnc analyse fetch app[1] --source nginx-access,php-fpm --since 2026-12-11T04:00 --until 30m
cnc analyse fetch --grep 'deadlock|timeout' -o json
cnc analyse fetch db -v               # also how many records each source gave
```

Output is merged by time, then host, then service:

```
[2026-12-11 04:14:07.250] [app-2] [nginx] "GET /cart" 502
```

A node that is offline, not enrolled or fails is named on stderr; the
others still print, and the exit status is 1. A source with no files says
`nginx-access: no files at /var/log/nginx/access.log`.

JSON keys: `ms`, `node`, `host`, `service`, `source`, `level`, `text`,
`file`, `offset`, `seq`.

## Sessions: pull, then look from every side

A session keeps pulled records on the controller, so you can query an
incident many ways without asking the nodes again.

```sh
cnc analyse pull app --since 2h                   # into the current session ("default")
cnc analyse show --since 03:10 --until 03:20      # a time of day is on the session's last day
cnc analyse show app[1] --source nginx-access --level warn
cnc analyse around 03:14:07.250 30s               # every host, 30 s either side
cnc analyse grep 'deadlock|timeout'
cnc analyse count by host,service per 1m
cnc analyse export --since 03:10 > incident.json
cnc analyse -s incident-42 pull db --since 1d     # a named session; becomes current
cnc analyse list                                  # sessions, sizes, time spans
cnc analyse use incident-42
cnc analyse drop incident-42
```

`cnc analyse` alone opens an interactive shell on the current session
(`-s NAME` for another). Type `help` for the commands, `exit` or `^D` to
leave. With libreadline installed, it completes commands, nodes and
sources.

```
$ cnc analyse -s incident-42
cnc analyse on prod, session incident-42: help lists the commands, exit or ^D leaves
analyse incident-42> pull app --since 1h
analyse incident-42> count by host per 5m
analyse incident-42> around 03:14:07 1m
```

Storage and limits:

- Sessions live in `$CNC_HOME/<cluster>/analyse/NAME/` (files mode 0600).
- A session is capped at `analyse.max` (default `2G`); the oldest blocks go first.
- Sessions unused for 7 days are removed.
- Pulling again replaces what the session holds for each node and source
  pulled; a source that fails keeps what it had.

## Follow: live

```sh
cnc analyse follow app                          # from now on, every source, merged
cnc analyse follow db --source mysql --level warn
cnc analyse follow lb --since 10m -o json       # what came before too; one JSON object per line
```

Records wait up to 2 s for slower nodes so lines land in order. A node
silent for 60 s is given up and named on stderr. `^C` stops. Follow survives
logrotate (rename and `copytruncate`).

## Times and filters

| Filter | Meaning |
|--------|---------|
| `--since T`, `--until T` | a time (`2026-12-11T04:00`, local unless it has a zone; epoch seconds or ms) or an age (`90s`, `15m`, `2h`, `3d`). In sessions also a time of day (`03:10`) |
| `--level L` | at least this level: `trace`, `debug`, `info`, `notice`, `warn`, `error`, `crit` |
| `--grep RE` | regular expression on the text |
| `--source NAME[,NAME]` | only these sources |
| `--ports RANGE` | override `analyse.ports` for this pull |

Filters run on the node, so only matching records travel.

## Network and firewall

`cnc analyse` (not `cnc serve`) opens a random free port from
`analyse.ports` (default `7600-7699`), and each agent connects **back** to
the controller host on it with its own Noise key and a one-time token.
**Nodes must reach the controller on that range.** Otherwise the agent says:

```
cannot connect to ctl:7642 (is the controller's analyse.ports range open to this node?)
```

## How records are read

- **Rotation**: the live file plus its siblings, oldest first
  (`access.log.3.gz`, `.2.gz`, `.1`, then `dateext` names by date). Patterns
  are ordered by mtime. Gzip is detected by content.
- **Timestamps** are detected from the first 200 lines, or set with
  `format`. Times without a zone use `tz` or the node's zone. Every record
  is stored as UTC milliseconds and shown in local time.
- **Multi-line**: a line without a timestamp (stack trace) belongs to the
  record before it, up to 64 KiB.
- **Level** from the text (`ERROR`, `[warn]`), the HTTP status of access
  logs, or the journal priority.
- **journald** sources need libsystemd on the node (loaded at run time).
- **Clock skew** over 1 s is reported after the records; times are left as
  the node wrote them.
