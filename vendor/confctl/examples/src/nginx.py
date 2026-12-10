TITLE = "nginx"

INTRO = """
`confctl --nginx` reads `/etc/nginx/nginx.conf` with every file it
includes, as one config. A path walks the blocks: `http.server.location`.
A `[...]` after a block picks one: by its argument (`location[/api]`), by its
`server_name` (`server[shop.example.com]`), by number (`server[0]`), or by a
condition (`server[?listen =~ 443]`).
"""

DEFAULTS = {"nginx": "/etc/nginx/nginx.conf"}

FILES = {
    "/etc/nginx/nginx.conf": """\
user www-data;
worker_processes auto;
pid /run/nginx.pid;

events {
    worker_connections 768;
}

http {
    sendfile on;
    tcp_nopush on;
    keepalive_timeout 65 20;
    client_max_body_size 8m;
    server_tokens on;

    ssl_protocols TLSv1 TLSv1.2 TLSv1.3;
    ssl_prefer_server_ciphers on;

    gzip on;
    gzip_types text/plain text/css application/json;

    access_log /var/log/nginx/access.log;
    error_log /var/log/nginx/error.log;

    upstream shop_backend {
        server 10.0.0.11:8080;
        server 10.0.0.12:8080;
    }

    include /etc/nginx/conf.d/*.conf;
}
""",
    "/etc/nginx/conf.d/shop.example.com.conf": """\
# The shop: TLS, an API behind the upstream, static assets
server {
    listen 443 ssl http2;
    server_name shop.example.com www.shop.example.com;
    ssl_certificate /etc/ssl/shop.pem;
    ssl_certificate_key /etc/ssl/shop.key;

    location / {
        root /srv/shop/public;
        try_files $uri $uri/ /index.html;
    }

    location /api {
        proxy_pass http://shop_backend;
        proxy_read_timeout 30s;
    }

    location ~* \\.(css|js|png|jpg)$ {
        root /srv/shop/public;
        expires 7d;
    }
}

server {
    listen 80;
    server_name shop.example.com www.shop.example.com;
    return 301 https://$host$request_uri;
}
""",
    "/etc/nginx/conf.d/blog.example.org.conf": """\
server {
    listen 80;
    server_name blog.example.org;
    root /srv/blog;
    autoindex on;

    location /wp-admin {
        allow 10.0.0.0/8;
        deny all;
    }
}
""",
    "/etc/nginx/nginx.conf.rpmnew": """\
user nginx;
worker_processes auto;
pid /run/nginx.pid;

events {
    worker_connections 1024;
}

http {
    sendfile on;
    tcp_nopush on;
    keepalive_timeout 65;
    types_hash_max_size 4096;

    access_log /var/log/nginx/access.log;
    error_log /var/log/nginx/error.log;

    include /etc/nginx/conf.d/*.conf;
}
""",
}

LEVELS = [
    ("Reading", """
Nothing on this level changes a file. `get` prints a value, or a block in
nginx's own syntax. `list` prints every setting as `path = value`, ready to
paste into `set`.
""", [
        {"title": "One value, from wherever it is defined",
         "cmd": "confctl --nginx get http.client_max_body_size",
         "why": ["`--nginx` without a FILE reads `/etc/nginx/nginx.conf` and every file it "
                 "includes.",
                 "`# File:` on stderr says which file the value came from, so `$(...)` "
                 "captures only the value. Use `-q` to leave the header out."]},
        {"title": "An outline of the whole config: every block, with a path you can pass back",
         "cmd": "confctl --nginx list --paths",
         "why": ["`--paths` prints only the full path of each block.",
                 "A block is named by its argument when that is unique. The two `server` "
                 "blocks of the shop share their `server_name`, so they get a number too "
                 "(`[0]`, `[1]`)."]},
        {"title": "Settings of one server, and the file each comes from",
         "cmd": "confctl --nginx list 'http.server[blog.example.org]' --files",
         "why": ["`server[blog.example.org]` picks the server by its `server_name`.",
                 "`--files` puts the file before every line. The server comes from "
                 "`conf.d/`, through the `include` in nginx.conf."]},
        {"title": "A whole block, as nginx writes it",
         "cmd": "confctl --nginx get -q 'http.server[shop.example.com][0].location[/api]'",
         "why": ["`server[shop.example.com][0]` is the first of the two servers with that "
                 "name: the TLS one.",
                 "`location[/api]` picks the location by its argument.",
                 "`-q` drops the `# File:` header."]},
        {"title": "One word of a value",
         "cmd": "confctl --nginx get -q 'http.keepalive_timeout[1]'",
         "why": ["A value splits into parts at blanks. `[1]` is the second word: the "
                 "`Keep-Alive` header timeout."]},
        {"title": "Search names and values in every file: `grep`",
         "cmd": "confctl --nginx grep 10.0.0",
         "why": ["`grep` looks for the text in the name and value of every setting, and in "
                 "the name and argument of every block, in nginx.conf and every file it "
                 "includes.",
                 "Each match shows its file and line, its path, and the line as written."]},
        {"title": "A regular expression, the matches ready to paste into `set`",
         "cmd": "confctl --nginx grep -E '^/srv' -l",
         "why": ["`-E` makes the pattern a regular expression; `^` anchors at the start of "
                 "the value, not of the line.",
                 "`-l` prints the matches as `list` does: `path = value`."]},
    ]),
    ("Changing", """
`set`, `rm` and `mod` show a unified diff and write nothing. `-i` writes,
as `sed -i` does, and `-i.bak` keeps a backup. Each write goes to a new file
that is renamed over the old one, and keeps its owner, mode and SELinux
label. When `nginx` is installed, `nginx -t` checks the change (see level 4).
""", [
        {"title": "Look first: the diff of a change",
         "cmd": "confctl --nginx set http.client_max_body_size 64m",
         "why": ["Without `-i` nothing is written: the diff shows what would change, in "
                 "which file."]},
        {"title": "Write it, with a backup",
         "cmd": "confctl --nginx set http.client_max_body_size 64m -i.bak",
         "why": ["`-i.bak` writes the file and keeps the old one as `nginx.conf.bak`.",
                 "A `*` in the suffix stands for the file name: `-i'/root/backup/*.orig'`."]},
        {"title": "A second `listen` in one server only",
         "cmd": "confctl --nginx set 'http.server[shop.example.com][0].listen' '[::]:443 ssl http2' --add -i",
         "why": ["`--add` appends another `listen` after the last one, instead of replacing it.",
                 "The change goes into `conf.d/shop.example.com.conf`, the file the server "
                 "is in."]},
        {"title": "A new server, with every block it needs",
         "cmd": "confctl --nginx set 'http.server[status.example.net].location[/].return' '200 ok' -i",
         "why": ["Missing blocks are created on the way: `server` with "
                 "`server_name status.example.net`, then `location /`.",
                 "New blocks go into the main file, after the last block of their kind."]},
        {"title": "Change the same setting in every match: `--all`",
         "cmd": "confctl --nginx set 'http.server[shop.example.com][0].location[?exists root].root' /srv/shop/current --all",
         "why": ["`location[?exists root]` keeps the locations that have a `root`; without "
                 "it, `set` would add a `root` to `/api` as well.",
                 "`set` refuses to change several matches unless `--all` says that is meant.",
                 "No `-i`: this one only shows the diff."]},
        {"title": "Remove a whole block",
         "cmd": "confctl --nginx rm 'http.server[blog.example.org].location[/wp-admin]' -i",
         "why": ["`rm` removes a setting or a block with everything inside it.",
                 "Comment lines directly above a block go with it (`--keep-comments` keeps "
                 "them)."]},
        {"title": "`mod`: show what is there, or set it, with one command",
         "cmd": "confctl --nginx mod http.gzip_types",
         "why": ["`mod PATH` without a VALUE prints the setting, so you can look before "
                 "changing it."]},
        {"title": "...then add one part to a value",
         "cmd": "confctl --nginx mod 'http.gzip_types[3]' application/javascript -i",
         "why": ["`[3]` is one past the last word, so the word is appended: `set` on "
                 "`[count]` appends."]},
    ]),
    ("Precise targets: conditions, back-links, calculations", """
A selector can be a condition: `[?EXPR]`. In it a name is a setting inside
the candidate block, and `@` is the block's argument. A second `[?...]`
tests the block around the match: a back-link.
""", [
        {"title": "Which servers speak TLS?",
         "cmd": "confctl --nginx list --paths 'http.server[?listen =~ ssl]'",
         "why": ["`[?listen =~ ssl]` keeps the servers that have a `listen` matching the "
                 "regular expression `ssl`."]},
        {"title": "Locations by their argument, but only in the TLS servers",
         "cmd": "confctl --nginx list --paths 'http.server.location[?@ =~ ^/][?listen =~ 443]'",
         "why": ["`[?@ =~ ^/]`: `@` is the location's own argument; this keeps the prefix "
                 "locations and leaves out the regex one (`~* ...`).",
                 "The second `[?listen =~ 443]` is tested on the server each location is "
                 "in: a back-link."]},
        {"title": "Change only the values below a limit",
         "cmd": "confctl --nginx set 'http.server.location[?proxy_read_timeout < 1m].proxy_read_timeout' 120s --all -i",
         "why": ["`[?proxy_read_timeout < 1m]` keeps the locations whose timeout is below a "
                 "minute: times compare by value, so `30s < 1m` holds.",
                 "Locations without a `proxy_read_timeout` are left alone, because the "
                 "condition is false there."]},
        {"title": "Change the file only when the config is in a known state: `--if` / `--unless`",
         "cmd": "confctl --nginx set worker_processes sys:nproc --unless 'worker_processes == auto' -i",
         "why": ["`--unless EXPR` changes nothing when EXPR is true. Here it is true "
                 "(`worker_processes auto`), so the file stays as it is.",
                 "`--if EXPR` is the opposite. Conditions use full paths, from the top of the "
                 "config."]},
        {"title": "Calculate a value from another one",
         "cmd": "confctl --nginx set http.client_max_body_size 'http.client_max_body_size * 2' -i",
         "why": ["The VALUE is a calculation: sizes count in bytes and the result keeps the "
                 "unit it was written in (`64m * 2` is `128m`)."]},
        {"title": "...or from the machine: `sys:` facts",
         "cmd": "confctl --nginx set events.worker_connections 'sys:nproc * 1024' -i",
         "why": ["`sys:nproc` is the number of CPUs this machine has for nginx (8 here).",
                 "Other facts: `sys:mem.total`, `sys:mem.available`, `sys:mem.limit` (the "
                 "cgroup limit), `sys:swap.total`..."]},
        {"title": "Arithmetic in place: `+=`",
         "cmd": "confctl --nginx set 'http.keepalive_timeout[0] += 10' -i",
         "why": ["`PATH += N` needs no VALUE: it changes the setting itself. Here the first "
                 "word becomes 75 and the second stays 20."]},
        {"title": "A quick answer without changing anything",
         "cmd": "confctl --nginx get 'http.client_max_body_size / 1fM'",
         "why": ["`get EXPR` calculates. `1fM`, an `f` between number and unit, asks for "
                 "the result in M with decimals."]},
    ]),
    ("Analysing", """
`test` answers yes or no with its exit code. `explain` shows how confctl
reads a path step by step. `lint` finds what is outdated or insecure.
`diff` compares two configs setting by setting.
""", [
        {"title": "A yes/no question for scripts",
         "cmd": "confctl --nginx test 'http.server_tokens is false and count http.server >= 3'",
         "rc": 1,
         "why": ["`is false` accepts `off`, `no`, `false`, `0`; `count` counts matches.",
                 "False here: `server_tokens` is still `on` (the batch on level 5 turns it "
                 "off).",
                 "Exit 0 means true and 1 means false, so it works in `if confctl ...; then`."]},
        {"title": "Why does a path find nothing? `explain`",
         "cmd": "confctl --nginx explain 'http.server[?listen == 443].location'",
         "rc": 1,
         "why": ["Each step shows which blocks a selector kept or left out, and the "
                 "values its condition saw.",
                 "Here `==` compares the whole value `443 ssl http2`. `explain` says "
                 "so and shows the fix: `=~ '^443\\b'`."]},
        {"title": "What is outdated or insecure? `lint`",
         "cmd": "confctl --nginx lint",
         "rc": 1,
         "why": ["`FILE:LINE: KIND: PATH = VALUE: why`, one line per finding; exit 1 "
                 "when there is any.",
                 "Kinds: `insecure`, `deprecated`, `overridden`, `repeated`, `unknown`, "
                 "`advice`."]},
        {"title": "The package's new default config against yours: `diff`",
         "cmd": "confctl --nginx diff /etc/nginx/nginx.conf.rpmnew http",
         "rc": 1,
         "why": ["Compares settings, not lines: order, comments and spacing do not count.",
                 "The trailing `http` compares only that block. Without it, the whole "
                 "config is compared.",
                 "`-` lines are only yours, `+` lines only the package's, and `~` lines "
                 "are values that differ."]},
        {"title": "When nginx is installed: `nginx -t` guards every write",
         "cmd": "confctl --nginx set http.gzipp on -i",
         "out": "confctl: warning: 'gzipp' is a new setting: the config has none of that "
                "name; did you mean 'gzip'?\n"
                "confctl: nginx -t -q -c /etc/nginx/nginx.conf fails with this change, so "
                "nothing was changed (--no-validate writes it anyway):\n"
                "nginx: [emerg] unknown directive \"gzipp\" in /etc/nginx/nginx.conf:20",
         "rc": 2,
         "why": ["`nginx -t` runs before and after the write. When it passed before and "
                 "fails after, the file is put back.",
                 "`--validate` requires the check; `--no-validate` skips it.",
                 "This output is from a server with nginx installed; nginx is not "
                 "installed where these pages are built."]},
    ]),
    ("Automating", """
For scripts and configuration management: several changes as one, exit
codes that say whether anything changed, JSON output, a history, and undo.
""", [
        {"title": "Several changes as one: `batch`",
         "cmd": """confctl --nginx batch -i <<'EOF'
# harden all servers
set http.server_tokens off
set http.ssl_protocols 'TLSv1.2 TLSv1.3'
rm 'http.server[blog.example.org].autoindex'
set 'http.server[shop.example.com][0].add_header' 'Strict-Transport-Security "max-age=63072000"'
EOF""",
         "why": ["Each line is a confctl command without `--nginx`. Every line sees the "
                 "lines before it.",
                 "Nothing is written until the last line has run. Then all files are "
                 "written together, with one `nginx -t`.",
                 "A failing line or a false `test` line stops the batch, and nothing is "
                 "written."]},
        {"title": "Did anything change? `--changed-exit`",
         "cmd": "confctl --nginx set http.server_tokens off -i --changed-exit 100; echo \"exit $?\"",
         "why": ["The value is already `off`, so nothing changes and the exit code is 0. "
                 "A change would exit 100.",
                 "Configuration management can reload nginx only when the config "
                 "changed."]},
        {"title": "JSON for scripts",
         "cmd": "confctl --nginx get 'http.server.listen' -o json | jq -r '.[] | \"\\(.file):\\(.line)  \\(.value)\"'",
         "why": ["`-o json` gives path, value, file and line for every match."]},
        {"title": "What did confctl change? `history`",
         "cmd": "confctl --nginx history",
         "why": ["Every write is kept as a numbered change: when, by whom, the command, "
                 "and the files."]},
        {"title": "The changes of one setting",
         "cmd": "confctl --nginx history http.client_max_body_size",
         "why": ["`history PATH` lists only the changes of that setting, old -> new."]},
        {"title": "Take back the newest change as a whole: `undo`",
         "cmd": "confctl --nginx undo -i",
         "why": ["`undo` without a PATH restores every file of the newest change: here the "
                 "batch, all three files of it. `undo 7` would take back change #7.",
                 "A file that changed since then, by hand or by a later change, is not "
                 "overwritten."]},
        {"title": "Take back one setting, keep the rest: `undo PATH`",
         "cmd": "confctl --nginx undo http.client_max_body_size -i",
         "why": ["`undo PATH` sets only that setting back to its value before its newest "
                 "change. Settings changed later stay as they are.",
                 "Run it again to step back further: to 8m, the value before #1."]},
        {"title": "Consistent formatting, and a check for CI",
         "cmd": "confctl --nginx /etc/nginx/conf.d/blog.example.org.conf fmt --check; echo \"exit $?\"",
         "why": ["`fmt` rewrites a file in one consistent style. `--check` writes nothing "
                 "and exits 1 when the file is not formatted.",
                 "A FILE after `--nginx` works on that file and its includes."]},
        {"title": "...and what `fmt` would change",
         "cmd": "confctl --nginx /etc/nginx/conf.d/blog.example.org.conf fmt --indent 2",
         "why": ["Without `-i` `fmt` shows the diff. `--indent 2` indents by two spaces; "
                 "`--no-align` would not align the values of settings that stick together.",
                 "Before writing, `fmt` parses the result again: it must hold the same "
                 "settings and comments, or nothing is written."]},
    ]),
]
