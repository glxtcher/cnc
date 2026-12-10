TITLE = "shadow: /.etc over /etc"

INTRO = """
`/etc/nginx/nginx.conf` belongs to the package and to whoever edited it last.
`/.etc/nginx/nginx.conf`, its shadow, holds only what must be true of it, in
nginx's own format. confctl applies the shadow setting by setting: the real
file keeps its comments, its other settings and its layout. `{{ }}` in a
shadow file is a command for the setting it stands in (`{{ rm }}`,
`{{ set [1] 30 }}`) or a value worked out on each apply
(`{{ sys:nproc }}`). With a shadow tree, `get`, `set` and `rm` treat both
trees as one config, and `edit` opens the shadow.

This machine has 8 CPUs.
"""

ENV = {"CONFCTL_ETC": "{root}/etc", "CONFCTL_SHADOW": "{root}/.etc"}

FILES = {
    "/etc/nginx/nginx.conf": """\
user www-data;
worker_processes auto;

events {
    worker_connections 768;
}

http {
    sendfile on;
    keepalive_timeout 65 20;
    ssl_protocols TLSv1 TLSv1.2 TLSv1.3;

    # the main site
    server {
        listen 80;
        server_name example.com www.example.com;
        root /var/www/html;
        autoindex on;

        location /old {
            return 301 /;
        }
    }
}
""",
    "/.etc/nginx/nginx.conf": """\
# what must be true of nginx.conf
worker_processes {{ sys:nproc }};
http {
    server_tokens off;
    keepalive_timeout {{ set [1] 30 }};
    ssl_protocols {{ rm [0] }};
    server {
        server_name example.com;
        listen 8080;
        autoindex {{ rm }};
    }
}
""",
}

LEVELS = [
    ("Applying the shadow", """
`shadow` needs no `--APP`: it covers every shadow file. `--nginx shadow ...`
covers nginx's only.
""", [
        {"title": "Which shadow files there are",
         "cmd": "confctl shadow list",
         "why": ["Each shadow file, the real file it decides and the application that "
                 "reads it: nginx's default file is `/etc/nginx/nginx.conf`."]},
        {"title": "Is /etc as the shadow says?",
         "cmd": "confctl shadow status",
         "rc": 1,
         "why": ["Exit 1: a real file has drifted. `-o json` gives the list."]},
        {"title": "What applying it would change",
         "cmd": "confctl shadow apply",
         "why": ["`server_name example.com` names the block, as `server[example.com]` "
                 "does in a path; its `server_name` line becomes what the shadow says.",
                 "`{{ set [1] 30 }}` changed one word, `{{ rm [0] }}` removed one, "
                 "`{{ rm }}` the setting; `{{ sys:nproc }}` is 8 here.",
                 "Comments and the settings the shadow does not name stay."]},
        {"title": "Apply it",
         "cmd": "confctl shadow apply -i",
         "why": ["One check by nginx, one history entry, then `systemctl reload nginx` "
                 "when nginx runs (`--no-reload` skips it)."]},
        {"title": "Again: nothing to do",
         "cmd": "confctl shadow apply -i"},
    ]),
    ("One config", """
With a shadow tree, the commands read `/etc` with the shadow applied, and
write their changes into the shadow, then apply it.
""", [
        {"title": "A value as the shadow makes it",
         "cmd": "confctl --nginx get -q worker_processes"},
        {"title": "A change goes into both files",
         "cmd": "confctl --nginx set http.gzip on -i",
         "why": ["`gzip` is new in `/.etc/nginx/nginx.conf` and in the real file: one "
                 "change, one history entry, and `undo` takes back both."]},
        {"title": "A removed block",
         "cmd": "confctl --nginx rm 'http.server[example.com].location[/old]' -i"},
        {"title": "The shadow file now",
         "cmd": "cat /.etc/nginx/nginx.conf",
         "why": ["The removed block is `{{ rm }}` on a line of its own in it, so a "
                 "package update that brings it back loses it again on the next apply."]},
        {"title": "A value worked out on each apply",
         "cmd": "confctl --nginx set events.worker_connections 'sys:nproc * 128' --template -i",
         "why": ["Without `--template` the shadow would store `1024`; with it, "
                 "`{{ sys:nproc * 128 }}`."]},
        {"title": "Both files in the history",
         "cmd": "confctl --nginx history"},
    ]),
    ("The real file alone, and drift", """
A FILE starting with `/etc/` is the real file alone, `/.etc/` the shadow
file alone.
""", [
        {"title": "A setting the shadow decides",
         "cmd": "confctl --nginx /etc/nginx/nginx.conf set worker_processes 2 -i",
         "why": ["The real file changes, with a warning; `--strict` would refuse."]},
        {"title": "lint reports the drift",
         "cmd": "confctl --nginx lint",
         "rc": 1},
        {"title": "Apply sets it back",
         "cmd": "confctl shadow apply -i --no-reload"},
        {"title": "No longer pinned",
         "cmd": "confctl --nginx /.etc/nginx/nginx.conf rm worker_processes -i",
         "why": ["`rm` on the shadow file alone: from now on the real file decides "
                 "`worker_processes`."]},
    ]),
    ("Editing and automation", "", [
        {"title": "edit opens the shadow",
         "cmd": "CONFCTL_EDITOR='sed -i s/8080/8081/' confctl --nginx edit",
         "why": ["`confctl --nginx edit` opens `/.etc/nginx/nginx.conf` in "
                 "`$VISUAL` / `$EDITOR`, as a copy. Here `sed` is the editor.",
                 "When the editor quits, confctl reads the copy, shows both diffs and asks "
                 "`save? [y]es [e]dit again [n]o`; with no terminal, as here, it saves."]},
        {"title": "Applied by itself",
         "cmd": "confctl shadow enable",
         "why": ["`confctl-shadow.path` watches the directories of `/.etc`; "
                 "`confctl-shadow.service` runs `confctl shadow apply -i` when they "
                 "change and at boot. `shadow disable` removes both."]},
        {"title": "The path unit",
         "cmd": "cat /etc/systemd/system/confctl-shadow.path"},
    ]),
]
