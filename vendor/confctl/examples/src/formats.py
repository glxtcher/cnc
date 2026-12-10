TITLE = "Any file: --yaml, --json, --toml, --ini, --directives"

INTRO = """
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
"""

DEFAULTS = {}

FILES = {
    "~/shop/compose.yaml": """\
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
""",
    "~/shop/pyproject.toml": """\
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
""",
    "~/shop/config.json": """\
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
""",
    "/etc/supervisor/supervisord.conf": """\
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
""",
    "/etc/chrony/chrony.conf": """\
# NTP servers
server 0.pool.example.org iburst
server 1.pool.example.org iburst
server ntp.example.com iburst prefer

driftfile /var/lib/chrony/drift
makestep 1.0 3
allow 192.0.2.0/24
""",
}

LEVELS = [
    ("YAML: a compose file", """
Keys nest with dots; a list is one setting and its items are parts. New
keys are written the way the file writes its keys: nested here.
""", [
        {"title": "Everything",
         "cmd": "confctl --yaml ~/shop/compose.yaml list",
         "why": ["A list reads as its items joined by `, `; the item `[1]` is the second.",
                 "`volumes.dbdata = {}` is an empty block."]},
        {"title": "One item of a list",
         "cmd": "confctl --yaml ~/shop/compose.yaml get -q 'services.web.ports[1]'",
         "why": ["`get -q` prints the bare value, ready for a script."]},
        {"title": "Append a port, quoted like the others",
         "cmd": "confctl --yaml ~/shop/compose.yaml set 'services.web.ports[2]' 8443:8443",
         "why": ["`[N]` with N = the number of items appends one.",
                 "The new item is quoted because its neighbours are, and because YAML 1.1 "
                 "reads an unquoted `22:22` as a number (base 60).",
                 "No `-i`: a dry run that shows the diff."]},
        {"title": "Append to a one-line list",
         "cmd": "confctl --yaml ~/shop/compose.yaml set services.web.depends_on db --add -i "
                "&& confctl --yaml ~/shop/compose.yaml show services.web",
         "why": ["`--add` appends to a list; a list written `[a]` stays on one line.",
                 "`show` prints the block as it is in the file."]},
        {"title": "A new service in one batch",
         "cmd": """confctl --yaml ~/shop/compose.yaml batch -i <<'EOF'
set services.cache.image redis:7
set services.cache.restart unless-stopped
set services.app.depends_on '[db, cache]'
EOF
confctl --yaml ~/shop/compose.yaml show services.cache""",
         "why": ["The service is created as nested blocks, after the last one there.",
                 "A value written as `[..]` is stored as a flow list.",
                 "A batch is one write: all of it or nothing."]},
        {"title": "More memory, calculated",
         "cmd": "confctl --yaml ~/shop/compose.yaml set "
                "'services.app.deploy.resources.limits.memory *= 2' -i",
         "why": ["Sizes calculate with their unit: `512M * 2` is `1G`."]},
        {"title": "A check for CI",
         "cmd": "confctl --yaml ~/shop/compose.yaml test "
                "'services.app.environment.LOG_LEVEL != debug'",
         "rc": 1,
         "why": ["`test` prints `true`/`false` and exits 0/1: a CI step fails on `false`."]},
        {"title": "The fix, only while it is needed",
         "cmd": "confctl --yaml ~/shop/compose.yaml set services.app.environment.LOG_LEVEL info "
                "--if 'services.app.environment.LOG_LEVEL == debug' -i",
         "why": ["`--if`: only while it is `debug`; a second run changes nothing and exits 0."]},
    ]),
    ("JSON: the app's settings", """
An object is a block, an array a setting that repeats: `hosts[0]`,
`hosts[1]`. Values are typed: `8443` is a number, `true` a boolean,
anything else a string. Each object and array keeps its layout, one line or
several.
""", [
        {"title": "Everything",
         "cmd": "confctl --json ~/shop/config.json list",
         "why": ["The items of an array are listed one per line, with their index."]},
        {"title": "Several changes, looked at first",
         "cmd": """confctl --json ~/shop/config.json batch <<'EOF'
set server.hosts app3.example.com --add
set server.tls.enabled true
set server.tls.min_version TLSv1.2
set cache.ttl += 300
EOF""",
         "why": ["`batch` without `-i` shows the diff of all lines together and writes "
                 "nothing.",
                 "The one-line array and object stay on one line, with their blanks.",
                 "`true` is written as a boolean, `TLSv1.2` as a string."]},
        {"title": "Now written",
         "cmd": """confctl --json ~/shop/config.json batch -i <<'EOF'
set server.hosts app3.example.com --add
set server.tls.enabled true
set server.tls.min_version TLSv1.2
set cache.ttl += 300
EOF""",
         "why": ["The same script with `-i`."]},
        {"title": "A number as a string, and a new object",
         "cmd": "confctl --json ~/shop/config.json set logging.level warn -i && "
                "confctl --json ~/shop/config.json set logging.max_files '\"10\"' -i && "
                "confctl --json ~/shop/config.json show logging",
         "why": ["`logging` does not exist: it is created, opened up over several lines.",
                 "`'\"10\"'` keeps the quotes: the string `\"10\"`, not the number."]},
        {"title": "Drop a block",
         "cmd": "confctl --json ~/shop/config.json rm features -i",
         "why": ["`rm` of an object removes it with everything in it; the comma before it "
                 "goes too."]},
        {"title": "Compare with what the deploy tool expects",
         "cmd": """confctl --json ~/shop/config.json diff - <<'EOF'
{"server": {"port": 8080, "hosts": ["app1.example.com", "app2.example.com"],
            "tls": {"enabled": true, "min_version": "TLSv1.2"}},
 "cache": {"ttl": 900, "size": "256M"},
 "logging": {"level": "warn"},
 "metrics": {"port": 9100}}
EOF""",
         "rc": 1,
         "why": ["`diff -` reads the other config from stdin. Settings are compared, not "
                 "lines: the layout does not count.",
                 "`-` only in mine, `+` only in the other, `~` different."]},
    ]),
    ("INI: supervisord", """
`[program:web]` is a section named `program:web`; its settings are
`program:web.command`. A value of several words is indexed by word, a
comma list by item.
""", [
        {"title": "One word of a command line",
         "cmd": "confctl --ini /etc/supervisor/supervisord.conf get -q 'program:web.command[3]'",
         "why": ["The words of the value: `[0]` the program, `[2]` `--workers`, `[3]` its "
                 "number."]},
        {"title": "As many workers as CPUs, on big machines only",
         "cmd": "confctl --ini /etc/supervisor/supervisord.conf set 'program:web.command[3]' "
                "sys:nproc --if 'sys:nproc >= 8' -i",
         "why": ["`sys:nproc` is a fact of this machine (8 CPUs here); `--if` compares facts "
                 "too.",
                 "Only the word `4` changes; the rest of the line stays as it is."]},
        {"title": "Add an environment variable",
         "cmd": "confctl --ini /etc/supervisor/supervisord.conf set "
                "'program:web.environment[2]' 'SENTRY_ENV=\"prod\"' -i && "
                "confctl --ini /etc/supervisor/supervisord.conf get -q program:web.environment",
         "why": ["`environment` is a comma list, so its items are the parts and the new one "
                 "is joined with a comma."]},
        {"title": "A new program",
         "cmd": "confctl --ini /etc/supervisor/supervisord.conf set program:beat.command "
                "'/srv/shop/bin/celery -A shop beat' -i && "
                "confctl --ini /etc/supervisor/supervisord.conf set program:beat.autorestart "
                "true -i && confctl --ini /etc/supervisor/supervisord.conf show program:beat",
         "why": ["The section is created at the end, with a blank line before it.",
                 "Quote a value of several words: the shell would split it."]},
        {"title": "Every program that restarts always",
         "cmd": "confctl --ini /etc/supervisor/supervisord.conf list | grep 'autorestart = true'",
         "why": ["`list` lines are `path = value`, made for grep."]},
    ]),
    ("Directives: chrony.conf", """
`keyword arguments` lines: the first word names the setting. A keyword
that repeats is picked by index or by any word of its value:
`server[ntp.example.com]`.
""", [
        {"title": "Everything",
         "cmd": "confctl --directives /etc/chrony/chrony.conf list"},
        {"title": "A server by its name, and one word of its line",
         "cmd": "confctl --directives /etc/chrony/chrony.conf get -q 'server[ntp.example.com][1]'",
         "why": ["`server[ntp.example.com]` picks the line that has that word; `[1]` is "
                 "the word after the name."]},
        {"title": "Our own servers instead of the pool",
         "cmd": "confctl --directives /etc/chrony/chrony.conf rm 'server[?@ =~ pool]' --all -i "
                "&& confctl --directives /etc/chrony/chrony.conf set 'server[ntp2.example.com]' "
                "iburst -i && confctl --directives /etc/chrony/chrony.conf show server",
         "why": ["`[?@ =~ pool]` picks by a regex on the value; `--all` is needed when it "
                 "picks more than one.",
                 "A new server by name: the name goes in front of the value, so the line "
                 "is `server ntp2.example.com iburst`."]},
        {"title": "Step the clock sooner, allow a second network",
         "cmd": "confctl --directives /etc/chrony/chrony.conf set 'makestep[0]' 0.5 -i && "
                "confctl --directives /etc/chrony/chrony.conf set allow 198.51.100.0/24 --add -i",
         "why": ["`makestep[0]` is the first word of `makestep 1.0 3`.",
                 "`--add` writes another `allow` line after the last one."]},
        {"title": "What changed in this file",
         "cmd": "confctl --directives /etc/chrony/chrony.conf history",
         "why": ["Only the changes of this file, each with the command as it was typed.",
                 "The numbers count across all files: #1 to #12 changed the other three."]},
        {"title": "Take one change back",
         "cmd": "confctl --directives /etc/chrony/chrony.conf undo 'makestep[0]' -i",
         "why": ["`undo PATH` takes back the last change of that setting only; the servers "
                 "stay as they are now."]},
    ]),
    ("TOML: pyproject.toml", """
A table is a block: `[project.scripts]` is `project.scripts`, and a key in
it `project.scripts.shop`. A PATH finds the longest table it starts with.
Arrays read like lists, `[[name]]` tables are `name[0]`, `name[1]`.
""", [
        {"title": "Everything",
         "cmd": "confctl --toml ~/shop/pyproject.toml list"},
        {"title": "A new release: the version stays a string",
         "cmd": "confctl --toml ~/shop/pyproject.toml set project.version 2.4 -i",
         "why": ["`2.4` alone would be a number in TOML, but a value that replaces a "
                 "string is written as a string: `version = \"2.4\"`. A string where "
                 "there was a number is quoted anyway; to turn a string into a number, "
                 "`rm` the key and `set` it again."]},
        {"title": "One more dependency",
         "cmd": "confctl --toml ~/shop/pyproject.toml set --add project.dependencies 'gunicorn>=22' -n",
         "why": ["The array keeps one item per line and its trailing comma."]},
        {"title": "A table that is not there yet",
         "cmd": "confctl --toml ~/shop/pyproject.toml set tool.ruff.line-length 100 -n",
         "why": ["No table `tool` or `tool.ruff` exists, so `[tool.ruff]` is added at "
                 "the end of the file; `100` is a number."]},
    ]),
]
