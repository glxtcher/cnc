TITLE = "haproxy: haproxy.cfg"

INTRO = """
`confctl --haproxy` reads `/etc/haproxy/haproxy.cfg` and `conf.d/*.cfg` next
to it. A section is its keyword and name: `global`, `defaults`,
`frontend[www]`, `backend[web]`. Inside, the first word of a line is its
name, so `server`, `bind` and `timeout` lines are picked by their next word:
`backend[web].server[web1]`, `defaults.timeout[client]`. `[1]`, `[2]`, ...
are the words after that.
"""

DEFAULTS = {"haproxy": "/etc/haproxy/haproxy.cfg"}

FILES = {
    "/etc/haproxy/haproxy.cfg": """\
global
    log /dev/log local0
    maxconn 4096
    user haproxy
    group haproxy

defaults
    mode http
    log global
    option httplog
    timeout connect 5s
    timeout client 30s
    timeout server 30s

frontend www
    bind :80
    bind :443 ssl crt /etc/haproxy/certs/
    http-request redirect scheme https unless { ssl_fc }
    acl is_api path_beg /api
    use_backend api if is_api
    default_backend web

backend web
    balance roundrobin
    option httpchk GET /health
    server web1 10.0.0.11:8080 check
    server web2 10.0.0.12:8080 check
    server web3 10.0.0.13:8080 check backup
""",
    "/etc/haproxy/conf.d/api.cfg": """\
backend api
    balance leastconn
    server api1 10.0.1.21:9000 check
""",
}

LEVELS = [
    ("Reading", """
Sections, lines named by their first word, and single words of a line.
""", [
        {"title": "Every section",
         "cmd": "confctl --haproxy list --paths",
         "why": ["`backend[api]` comes from `conf.d/api.cfg`, which is loaded with the "
                 "main file."]},
        {"title": "The servers of a backend",
         "cmd": "confctl --haproxy list 'backend[web].server'",
         "why": ["Each `server` line is one value; `[0]`, `[1]`, ... count them."]},
        {"title": "The address of one server",
         "cmd": "confctl --haproxy get -q 'backend[web].server[web1][1]'",
         "why": ["`server[web1]` is the line whose next word is `web1`; `[1]` is the "
                 "word after it."]},
        {"title": "Servers picked by a condition",
         "cmd": "confctl --haproxy list 'backend.server[?@ =~ \\bbackup\\b]' --files",
         "why": ["`backend.server` looks into every backend; `[?@ =~ ...]` keeps the lines "
                 "that hold the word `backup`."]},
    ]),
    ("Changing", """
Timeouts by calculation, servers added, drained and removed.
""", [
        {"title": "Double the server timeout",
         "cmd": "confctl --haproxy set 'defaults.timeout[server][1]' 'defaults.timeout[server][1] * 2' -i",
         "why": ["`30s * 2` is exact in minutes: `1m`."]},
        {"title": "Connections from the CPUs",
         "cmd": "confctl --haproxy set global.maxconn 'sys:nproc * 2000' -i",
         "why": ["8 CPUs: `16000`."]},
        {"title": "A new server",
         "cmd": "confctl --haproxy set 'backend[web].server[web4]' 'web4 10.0.0.14:8080 check' -i",
         "why": ["The VALUE is the whole line after `server`; it goes after the other "
                 "`server` lines."]},
        {"title": "Drain one server: one word more",
         "cmd": "confctl --haproxy set 'backend[web].server[web2][3]' disabled",
         "why": ["The line has three words after `server` (`[0]` to `[2]`), so `[3]` "
                 "appends one. A dry run: the diff shows the one changed line."]},
        {"title": "Remove the backup servers from every backend",
         "cmd": "confctl --haproxy rm 'backend.server[?@ =~ \\bbackup\\b]' --all -i",
         "why": ["`--all`: every line the condition picks, in whichever backend."]},
        {"title": "A new backend, and a frontend rule for it",
         "cmd": """confctl --haproxy batch -i <<'EOF'
set backend[static].balance roundrobin
set backend[static].server[cdn1] 'cdn1 10.0.2.31:80 check'
set frontend[www].acl[is_static] 'is_static path_beg /static'
set frontend[www].use_backend 'static if is_static' --add
EOF""",
         "why": ["The new section is created at the end of haproxy.cfg.",
                 "`--add` keeps the first `use_backend` line and adds a second right after "
                 "it."]},
    ]),
    ("Checking", """
A section as it is now, a pre-deploy check, and the style.
""", [
        {"title": "The frontend now",
         "cmd": "confctl --haproxy get 'frontend[www]'",
         "why": ["A whole section, as it is in the file."]},
        {"title": "Before a deploy",
         "cmd": "confctl --haproxy test 'count backend[web].server >= 2 and defaults.timeout[server][1] >= 1m and exists frontend[www].default_backend'",
         "why": ["`count` counts the lines; times compare by their length (`1m` is "
                 "60s)."]},
        {"title": "How is that path read?",
         "cmd": "confctl --haproxy explain 'backend.server[?@ =~ ^web][1]'",
         "why": ["Every candidate line, and whether the condition holds for it."]},
        {"title": "In a consistent style?",
         "cmd": "confctl --haproxy fmt --check; confctl --haproxy fmt --check --no-align && echo 'one space: formatted'",
         "why": ["`fmt --check` writes nothing and exits 1 when `fmt` would change a "
                 "file. `fmt` aligns the values of lines that stick together, and these "
                 "files use one space.",
                 "With `--no-align` (one space everywhere) both files pass: a CI check "
                 "for the style the team uses."]},
    ]),
    ("Taking back", """
One line, taken back alone.
""", [
        {"title": "The address of web4, as it changed",
         "cmd": "confctl --haproxy history 'backend[web].server[web4]'",
         "why": ["`history PATH` lists the changes of that one line."]},
        {"title": "Remove web4 again",
         "cmd": "confctl --haproxy undo 'backend[web].server[web4]' -i",
         "why": ["web4 did not exist before, so undo removes the line. The newer changes "
                 "stay."]},
    ]),
]
