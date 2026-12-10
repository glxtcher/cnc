# Any file: --yaml, --json, --toml, --ini, --directives

A config file of an application confctl has no plugin for is read with the
generic format it is written in. `--yaml FILE`, `--json FILE`, `--toml FILE`,
`--ini FILE` and `--directives FILE` (`keyword arguments` lines) always take
the FILE;
`--vcl FILE` works like [varnish](varnish.md). Everything else is the same as
for the applications: paths, parts, calculations, conditions, `batch`,
`diff`, `history` and `undo`. Only `lint` needs an application's rules, and
no program checks the file before it is written.

The examples work on a small shop: a compose file, the app's JSON settings,
supervisord for its processes, chrony for its clock and the app's
pyproject.toml.

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [YAML: a compose file](#level-1-yaml-a-compose-file)
2. [JSON: the app's settings](#level-2-json-the-apps-settings)
3. [INI: supervisord](#level-3-ini-supervisord)
4. [Directives: chrony.conf](#level-4-directives-chronyconf)
5. [TOML: pyproject.toml](#level-5-toml-pyprojecttoml)

## The config these examples start from

The files are in [configs/formats/](configs/formats/); here they are where the application keeps them.

<details><summary><code>~/shop/compose.yaml</code></summary>

```yaml
# the stack of the shop
services:
  web:
    image: nginx:1.25
    ports:
      - "80:80"
      - "443:443"
    depends_on: [app]
  app:
    image: registry.example.com/shop/app:2.3.1
    environment:
      DATABASE_URL: postgres://shop@db/shop
      LOG_LEVEL: debug
    deploy:
      resources:
        limits:
          memory: 512M
  db:
    image: postgres:16
    volumes:
      - dbdata:/var/lib/postgresql/data

volumes:
  dbdata: {}
```

</details>

<details><summary><code>~/shop/pyproject.toml</code></summary>

```
[project]
name = "shop"
version = "2.3"
requires-python = ">=3.10"
dependencies = [
    "flask>=3",
    "psycopg[binary]",
]

[project.scripts]
shop = "shop.cli:main"

[tool.pytest.ini_options]
addopts = "-q"
```

</details>

<details><summary><code>~/shop/config.json</code></summary>

```json
{
  "server": {
    "port": 8080,
    "hosts": ["app1.example.com", "app2.example.com"],
    "tls": { "enabled": false }
  },
  "cache": {
    "ttl": 300,
    "size": "256M"
  },
  "features": {
    "beta": true
  }
}
```

</details>

<details><summary><code>/etc/supervisor/supervisord.conf</code></summary>

```
[supervisord]
logfile = /var/log/supervisor/supervisord.log
nodaemon = false

[program:web]
command = /srv/shop/bin/gunicorn shop.wsgi --workers 4 --bind 127.0.0.1:8000
autostart = true
autorestart = true
environment = LOG_LEVEL="info",TZ="UTC"

[program:worker]
command = /srv/shop/bin/celery -A shop worker --concurrency 2
numprocs = 2
autorestart = unexpected
```

</details>

<details><summary><code>/etc/chrony/chrony.conf</code></summary>

```
# NTP servers
server 0.pool.example.org iburst
server 1.pool.example.org iburst
server ntp.example.com iburst prefer

driftfile /var/lib/chrony/drift
makestep 1.0 3
allow 192.0.2.0/24
```

</details>

## Level 1: YAML: a compose file

Keys nest with dots; a list is one setting and its items are parts. New
keys are written the way the file writes its keys: nested here.

### 1.1 Everything

```console
$ confctl --yaml ~/shop/compose.yaml list
services.web.image = nginx:1.25
services.web.ports = 80:80, 443:443
services.web.depends_on = app
services.app.image = registry.example.com/shop/app:2.3.1
services.app.environment.DATABASE_URL = postgres://shop@db/shop
services.app.environment.LOG_LEVEL = debug
services.app.deploy.resources.limits.memory = 512M
services.db.image = postgres:16
services.db.volumes = dbdata:/var/lib/postgresql/data
volumes.dbdata = {}
```

- A list reads as its items joined by `, `; the item `[1]` is the second.
- `volumes.dbdata = {}` is an empty block.

### 1.2 One item of a list

```console
$ confctl --yaml ~/shop/compose.yaml get -q 'services.web.ports[1]'
443:443
```

- `get -q` prints the bare value, ready for a script.

### 1.3 Append a port, quoted like the others

```console
$ confctl --yaml ~/shop/compose.yaml set 'services.web.ports[2]' 8443:8443
--- a/shop/compose.yaml
+++ b/shop/compose.yaml
@@ -5,6 +5,7 @@
     ports:
       - "80:80"
       - "443:443"
+      - "8443:8443"
     depends_on: [app]
   app:
     image: registry.example.com/shop/app:2.3.1
confctl: dry run, nothing written (add -i to write)
```

- `[N]` with N = the number of items appends one.
- The new item is quoted because its neighbours are, and because YAML 1.1 reads an unquoted `22:22` as a number (base 60).
- No `-i`: a dry run that shows the diff.

### 1.4 Append to a one-line list

```console
$ confctl --yaml ~/shop/compose.yaml set services.web.depends_on db --add -i && confctl --yaml ~/shop/compose.yaml show services.web
shop/compose.yaml: updated
# File: shop/compose.yaml
#

web:
  image: nginx:1.25
  ports:
    - "80:80"
    - "443:443"
  depends_on: [app, db]
```

- `--add` appends to a list; a list written `[a]` stays on one line.
- `show` prints the block as it is in the file.

### 1.5 A new service in one batch

```console
$ confctl --yaml ~/shop/compose.yaml batch -i <<'EOF'
  set services.cache.image redis:7
  set services.cache.restart unless-stopped
  set services.app.depends_on '[db, cache]'
  EOF
  confctl --yaml ~/shop/compose.yaml show services.cache
shop/compose.yaml: updated
# File: shop/compose.yaml
#

cache:
  image: redis:7
  restart: unless-stopped
```

- The service is created as nested blocks, after the last one there.
- A value written as `[..]` is stored as a flow list.
- A batch is one write: all of it or nothing.

### 1.6 More memory, calculated

```console
$ confctl --yaml ~/shop/compose.yaml set 'services.app.deploy.resources.limits.memory *= 2' -i
services.app.deploy.resources.limits.memory = 1G
shop/compose.yaml: updated
```

- Sizes calculate with their unit: `512M * 2` is `1G`.

### 1.7 A check for CI

```console
$ confctl --yaml ~/shop/compose.yaml test 'services.app.environment.LOG_LEVEL != debug'
false
(exit 1)
```

- `test` prints `true`/`false` and exits 0/1: a CI step fails on `false`.

### 1.8 The fix, only while it is needed

```console
$ confctl --yaml ~/shop/compose.yaml set services.app.environment.LOG_LEVEL info --if 'services.app.environment.LOG_LEVEL == debug' -i
shop/compose.yaml: updated
```

- `--if`: only while it is `debug`; a second run changes nothing and exits 0.

## Level 2: JSON: the app's settings

An object is a block, an array a setting that repeats: `hosts[0]`,
`hosts[1]`. Values are typed: `8443` is a number, `true` a boolean,
anything else a string. Each object and array keeps its layout, one line or
several.

### 2.1 Everything

```console
$ confctl --json ~/shop/config.json list
server.port = 8080
server.hosts[0] = app1.example.com
server.hosts[1] = app2.example.com
server.tls.enabled = false
cache.ttl = 300
cache.size = 256M
features.beta = true
```

- The items of an array are listed one per line, with their index.

### 2.2 Several changes, looked at first

```console
$ confctl --json ~/shop/config.json batch <<'EOF'
  set server.hosts app3.example.com --add
  set server.tls.enabled true
  set server.tls.min_version TLSv1.2
  set cache.ttl += 300
  EOF
--- a/shop/config.json
+++ b/shop/config.json
@@ -1,11 +1,11 @@
 {
   "server": {
     "port": 8080,
-    "hosts": ["app1.example.com", "app2.example.com"],
-    "tls": { "enabled": false }
+    "hosts": ["app1.example.com", "app2.example.com", "app3.example.com"],
+    "tls": { "enabled": true, "min_version": "TLSv1.2" }
   },
   "cache": {
-    "ttl": 300,
+    "ttl": 600,
     "size": "256M"
   },
   "features": {
confctl: dry run, nothing written (add -i to write)
```

- `batch` without `-i` shows the diff of all lines together and writes nothing.
- The one-line array and object stay on one line, with their blanks.
- `true` is written as a boolean, `TLSv1.2` as a string.

### 2.3 Now written

```console
$ confctl --json ~/shop/config.json batch -i <<'EOF'
  set server.hosts app3.example.com --add
  set server.tls.enabled true
  set server.tls.min_version TLSv1.2
  set cache.ttl += 300
  EOF
shop/config.json: updated
```

- The same script with `-i`.

### 2.4 A number as a string, and a new object

```console
$ confctl --json ~/shop/config.json set logging.level warn -i && confctl --json ~/shop/config.json set logging.max_files '"10"' -i && confctl --json ~/shop/config.json show logging
shop/config.json: updated
shop/config.json: updated
# File: shop/config.json
#

{
  "logging": {
    "level": "warn",
    "max_files": "10"
  }
}
```

- `logging` does not exist: it is created, opened up over several lines.
- `'"10"'` keeps the quotes: the string `"10"`, not the number.

### 2.5 Drop a block

```console
$ confctl --json ~/shop/config.json rm features -i
shop/config.json: updated
```

- `rm` of an object removes it with everything in it; the comma before it goes too.

### 2.6 Compare with what the deploy tool expects

```console
$ confctl --json ~/shop/config.json diff - <<'EOF'
  {"server": {"port": 8080, "hosts": ["app1.example.com", "app2.example.com"],
              "tls": {"enabled": true, "min_version": "TLSv1.2"}},
   "cache": {"ttl": 900, "size": "256M"},
   "logging": {"level": "warn"},
   "metrics": {"port": 9100}}
  EOF
--- shop/config.json
+++ (stdin)
- server.hosts = app3.example.com
~ cache.ttl = 600 -> 900
+ metrics.port = 9100
- logging.max_files = 10
(exit 1)
```

- `diff -` reads the other config from stdin. Settings are compared, not lines: the layout does not count.
- `-` only in mine, `+` only in the other, `~` different.

## Level 3: INI: supervisord

`[program:web]` is a section named `program:web`; its settings are
`program:web.command`. A value of several words is indexed by word, a
comma list by item.

### 3.1 One word of a command line

```console
$ confctl --ini /etc/supervisor/supervisord.conf get -q 'program:web.command[3]'
4
```

- The words of the value: `[0]` the program, `[2]` `--workers`, `[3]` its number.

### 3.2 As many workers as CPUs, on big machines only

```console
$ confctl --ini /etc/supervisor/supervisord.conf set 'program:web.command[3]' sys:nproc --if 'sys:nproc >= 8' -i
/etc/supervisor/supervisord.conf: updated
```

- `sys:nproc` is a fact of this machine (8 CPUs here); `--if` compares facts too.
- Only the word `4` changes; the rest of the line stays as it is.

### 3.3 Add an environment variable

```console
$ confctl --ini /etc/supervisor/supervisord.conf set 'program:web.environment[2]' 'SENTRY_ENV="prod"' -i && confctl --ini /etc/supervisor/supervisord.conf get -q program:web.environment
/etc/supervisor/supervisord.conf: updated
LOG_LEVEL="info",TZ="UTC",SENTRY_ENV="prod"
```

- `environment` is a comma list, so its items are the parts and the new one is joined with a comma.

### 3.4 A new program

```console
$ confctl --ini /etc/supervisor/supervisord.conf set program:beat.command '/srv/shop/bin/celery -A shop beat' -i && confctl --ini /etc/supervisor/supervisord.conf set program:beat.autorestart true -i && confctl --ini /etc/supervisor/supervisord.conf show program:beat
/etc/supervisor/supervisord.conf: updated
/etc/supervisor/supervisord.conf: updated
# File: /etc/supervisor/supervisord.conf
#

[program:beat]
command = /srv/shop/bin/celery -A shop beat
autorestart = true
```

- The section is created at the end, with a blank line before it.
- Quote a value of several words: the shell would split it.

### 3.5 Every program that restarts always

```console
$ confctl --ini /etc/supervisor/supervisord.conf list | grep 'autorestart = true'
program:web.autorestart = true
program:beat.autorestart = true
```

- `list` lines are `path = value`, made for grep.

## Level 4: Directives: chrony.conf

`keyword arguments` lines: the first word names the setting. A keyword
that repeats is picked by index or by any word of its value:
`server[ntp.example.com]`.

### 4.1 Everything

```console
$ confctl --directives /etc/chrony/chrony.conf list
server[0] = 0.pool.example.org iburst
server[1] = 1.pool.example.org iburst
server[2] = ntp.example.com iburst prefer
driftfile = /var/lib/chrony/drift
makestep = 1.0 3
allow = 192.0.2.0/24
```

### 4.2 A server by its name, and one word of its line

```console
$ confctl --directives /etc/chrony/chrony.conf get -q 'server[ntp.example.com][1]'
iburst
```

- `server[ntp.example.com]` picks the line that has that word; `[1]` is the word after the name.

### 4.3 Our own servers instead of the pool

```console
$ confctl --directives /etc/chrony/chrony.conf rm 'server[?@ =~ pool]' --all -i && confctl --directives /etc/chrony/chrony.conf set 'server[ntp2.example.com]' iburst -i && confctl --directives /etc/chrony/chrony.conf show server
/etc/chrony/chrony.conf: updated
/etc/chrony/chrony.conf: updated
# File: /etc/chrony/chrony.conf
#

# server[0]
server ntp.example.com iburst prefer
# server[1]
server ntp2.example.com iburst
```

- `[?@ =~ pool]` picks by a regex on the value; `--all` is needed when it picks more than one.
- A new server by name: the name goes in front of the value, so the line is `server ntp2.example.com iburst`.

### 4.4 Step the clock sooner, allow a second network

```console
$ confctl --directives /etc/chrony/chrony.conf set 'makestep[0]' 0.5 -i && confctl --directives /etc/chrony/chrony.conf set allow 198.51.100.0/24 --add -i
/etc/chrony/chrony.conf: updated
/etc/chrony/chrony.conf: updated
```

- `makestep[0]` is the first word of `makestep 1.0 3`.
- `--add` writes another `allow` line after the last one.

### 4.5 What changed in this file

```console
$ confctl --directives /etc/chrony/chrony.conf history
#13   2026-12-09 10:39:31  root  confctl --directives /etc/chrony/chrony.conf rm 'server[?@ =~ pool]' --all -i
      /etc/chrony/chrony.conf
#14   2026-12-09 10:42:38  root  confctl --directives /etc/chrony/chrony.conf set 'server[ntp2.example.com]' iburst -i
      /etc/chrony/chrony.conf
#15   2026-12-09 10:45:45  root  confctl --directives /etc/chrony/chrony.conf set 'makestep[0]' 0.5 -i
      /etc/chrony/chrony.conf
#16   2026-12-09 10:48:52  root  confctl --directives /etc/chrony/chrony.conf set allow 198.51.100.0/24 --add -i
      /etc/chrony/chrony.conf
```

- Only the changes of this file, each with the command as it was typed.
- The numbers count across all files: #1 to #12 changed the other three.

### 4.6 Take one change back

```console
$ confctl --directives /etc/chrony/chrony.conf undo 'makestep[0]' -i
confctl: undo #15 for makestep[0]: 0.5 -> 1.0  (confctl --directives /etc/chrony/chrony.conf set 'makestep[0]' 0.5 -i, 2026-12-09 10:45:45)
/etc/chrony/chrony.conf: updated
```

- `undo PATH` takes back the last change of that setting only; the servers stay as they are now.

## Level 5: TOML: pyproject.toml

A table is a block: `[project.scripts]` is `project.scripts`, and a key in
it `project.scripts.shop`. A PATH finds the longest table it starts with.
Arrays read like lists, `[[name]]` tables are `name[0]`, `name[1]`.

### 5.1 Everything

```console
$ confctl --toml ~/shop/pyproject.toml list
project.name = shop
project.version = 2.3
project.requires-python = >=3.10
project.dependencies = flask>=3, psycopg[binary]
project.scripts.shop = shop.cli:main
tool.pytest.ini_options.addopts = -q
```

### 5.2 A new release: the version stays a string

```console
$ confctl --toml ~/shop/pyproject.toml set project.version 2.4 -i
shop/pyproject.toml: updated
```

- `2.4` alone would be a number in TOML, but a value that replaces a string is written as a string: `version = "2.4"`. A string where there was a number is quoted anyway; to turn a string into a number, `rm` the key and `set` it again.

### 5.3 One more dependency

```console
$ confctl --toml ~/shop/pyproject.toml set --add project.dependencies 'gunicorn>=22' -n
--- a/shop/pyproject.toml
+++ b/shop/pyproject.toml
@@ -5,6 +5,7 @@
 dependencies = [
     "flask>=3",
     "psycopg[binary]",
+    "gunicorn>=22",
 ]
 
 [project.scripts]
```

- The array keeps one item per line and its trailing comma.

### 5.4 A table that is not there yet

```console
$ confctl --toml ~/shop/pyproject.toml set tool.ruff.line-length 100 -n
--- a/shop/pyproject.toml
+++ b/shop/pyproject.toml
@@ -12,3 +12,6 @@
 
 [tool.pytest.ini_options]
 addopts = "-q"
+
+[tool.ruff]
+line-length = 100
```

- No table `tool` or `tool.ruff` exists, so `[tool.ruff]` is added at the end of the file; `100` is a number.
