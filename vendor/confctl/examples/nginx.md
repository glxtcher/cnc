# nginx

`confctl --nginx` reads `/etc/nginx/nginx.conf` with every file it
includes, as one config. A path walks the blocks: `http.server.location`.
A `[...]` after a block picks one: by its argument (`location[/api]`), by its
`server_name` (`server[shop.example.com]`), by number (`server[0]`), or by a
condition (`server[?listen =~ 443]`).

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Changing](#level-2-changing)
3. [Precise targets: conditions, back-links, calculations](#level-3-precise-targets-conditions-back-links-calculations)
4. [Analysing](#level-4-analysing)
5. [Automating](#level-5-automating)

## The config these examples start from

The files are in [configs/nginx/](configs/nginx/); here they are where the application keeps them.

<details><summary><code>/etc/nginx/nginx.conf</code></summary>

```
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
```

</details>

<details><summary><code>/etc/nginx/conf.d/shop.example.com.conf</code></summary>

```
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

    location ~* \.(css|js|png|jpg)$ {
        root /srv/shop/public;
        expires 7d;
    }
}

server {
    listen 80;
    server_name shop.example.com www.shop.example.com;
    return 301 https://$host$request_uri;
}
```

</details>

<details><summary><code>/etc/nginx/conf.d/blog.example.org.conf</code></summary>

```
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
```

</details>

<details><summary><code>/etc/nginx/nginx.conf.rpmnew</code></summary>

```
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
```

</details>

## Level 1: Reading

Nothing on this level changes a file. `get` prints a value, or a block in
nginx's own syntax. `list` prints every setting as `path = value`, ready to
paste into `set`.

### 1.1 One value, from wherever it is defined

```console
$ confctl --nginx get http.client_max_body_size
# File: /etc/nginx/nginx.conf
#

8m
```

- `--nginx` without a FILE reads `/etc/nginx/nginx.conf` and every file it includes.
- `# File:` on stderr says which file the value came from, so `$(...)` captures only the value. Use `-q` to leave the header out.

### 1.2 An outline of the whole config: every block, with a path you can pass back

```console
$ confctl --nginx list --paths
events
http
http.upstream[shop_backend]
http.server[blog.example.org]
http.server[blog.example.org].location[/wp-admin]
http.server[shop.example.com][0]
http.server[shop.example.com][0].location[/]
http.server[shop.example.com][0].location[/api]
http.server[shop.example.com][0].location[~* \.(css|js|png|jpg)$]
http.server[shop.example.com][1]
```

- `--paths` prints only the full path of each block.
- A block is named by its argument when that is unique. The two `server` blocks of the shop share their `server_name`, so they get a number too (`[0]`, `[1]`).

### 1.3 Settings of one server, and the file each comes from

```console
$ confctl --nginx list 'http.server[blog.example.org]' --files
/etc/nginx/conf.d/blog.example.org.conf: http.server[blog.example.org].listen = 80
/etc/nginx/conf.d/blog.example.org.conf: http.server[blog.example.org].server_name = blog.example.org
/etc/nginx/conf.d/blog.example.org.conf: http.server[blog.example.org].root = /srv/blog
/etc/nginx/conf.d/blog.example.org.conf: http.server[blog.example.org].autoindex = on
/etc/nginx/conf.d/blog.example.org.conf: http.server[blog.example.org].location[/wp-admin].allow = 10.0.0.0/8
/etc/nginx/conf.d/blog.example.org.conf: http.server[blog.example.org].location[/wp-admin].deny = all
```

- `server[blog.example.org]` picks the server by its `server_name`.
- `--files` puts the file before every line. The server comes from `conf.d/`, through the `include` in nginx.conf.

### 1.4 A whole block, as nginx writes it

```console
$ confctl --nginx get -q 'http.server[shop.example.com][0].location[/api]'
location /api {
    proxy_pass http://shop_backend;
    proxy_read_timeout 30s;
}
```

- `server[shop.example.com][0]` is the first of the two servers with that name: the TLS one.
- `location[/api]` picks the location by its argument.
- `-q` drops the `# File:` header.

### 1.5 One word of a value

```console
$ confctl --nginx get -q 'http.keepalive_timeout[1]'
20
```

- A value splits into parts at blanks. `[1]` is the second word: the `Keep-Alive` header timeout.

### 1.6 Search names and values in every file: `grep`

```console
$ confctl --nginx grep 10.0.0
/etc/nginx/nginx.conf:26: http.upstream[shop_backend].server[0]: server 10.0.0.11:8080;
/etc/nginx/nginx.conf:27: http.upstream[shop_backend].server[1]: server 10.0.0.12:8080;
/etc/nginx/conf.d/blog.example.org.conf:8: http.server[blog.example.org].location[/wp-admin].allow: allow 10.0.0.0/8;
```

- `grep` looks for the text in the name and value of every setting, and in the name and argument of every block, in nginx.conf and every file it includes.
- Each match shows its file and line, its path, and the line as written.

### 1.7 A regular expression, the matches ready to paste into `set`

```console
$ confctl --nginx grep -E '^/srv' -l
http.server[blog.example.org].root = /srv/blog
http.server[shop.example.com][0].location[/].root = /srv/shop/public
http.server[shop.example.com][0].location[~* \.(css|js|png|jpg)$].root = /srv/shop/public
```

- `-E` makes the pattern a regular expression; `^` anchors at the start of the value, not of the line.
- `-l` prints the matches as `list` does: `path = value`.

## Level 2: Changing

`set`, `rm` and `mod` show a unified diff and write nothing. `-i` writes,
as `sed -i` does, and `-i.bak` keeps a backup. Each write goes to a new file
that is renamed over the old one, and keeps its owner, mode and SELinux
label. When `nginx` is installed, `nginx -t` checks the change (see level 4).

### 2.1 Look first: the diff of a change

```console
$ confctl --nginx set http.client_max_body_size 64m
--- a/etc/nginx/nginx.conf
+++ b/etc/nginx/nginx.conf
@@ -10,7 +10,7 @@
     sendfile on;
     tcp_nopush on;
     keepalive_timeout 65 20;
-    client_max_body_size 8m;
+    client_max_body_size 64m;
     server_tokens on;
 
     ssl_protocols TLSv1 TLSv1.2 TLSv1.3;
confctl: dry run, nothing written (add -i to write)
```

- Without `-i` nothing is written: the diff shows what would change, in which file.

### 2.2 Write it, with a backup

```console
$ confctl --nginx set http.client_max_body_size 64m -i.bak
/etc/nginx/nginx.conf: updated
```

- `-i.bak` writes the file and keeps the old one as `nginx.conf.bak`.
- A `*` in the suffix stands for the file name: `-i'/root/backup/*.orig'`.

### 2.3 A second `listen` in one server only

```console
$ confctl --nginx set 'http.server[shop.example.com][0].listen' '[::]:443 ssl http2' --add -i
/etc/nginx/conf.d/shop.example.com.conf: updated
```

- `--add` appends another `listen` after the last one, instead of replacing it.
- The change goes into `conf.d/shop.example.com.conf`, the file the server is in.

### 2.4 A new server, with every block it needs

```console
$ confctl --nginx set 'http.server[status.example.net].location[/].return' '200 ok' -i
/etc/nginx/nginx.conf: updated
```

- Missing blocks are created on the way: `server` with `server_name status.example.net`, then `location /`.
- New blocks go into the main file, after the last block of their kind.

### 2.5 Change the same setting in every match: `--all`

```console
$ confctl --nginx set 'http.server[shop.example.com][0].location[?exists root].root' /srv/shop/current --all
--- a/etc/nginx/conf.d/shop.example.com.conf
+++ b/etc/nginx/conf.d/shop.example.com.conf
@@ -7,7 +7,7 @@
     ssl_certificate_key /etc/ssl/shop.key;
 
     location / {
-        root /srv/shop/public;
+        root /srv/shop/current;
         try_files $uri $uri/ /index.html;
     }
 
@@ -17,7 +17,7 @@
     }
 
     location ~* \.(css|js|png|jpg)$ {
-        root /srv/shop/public;
+        root /srv/shop/current;
         expires 7d;
     }
 }
confctl: dry run, nothing written (add -i to write)
```

- `location[?exists root]` keeps the locations that have a `root`; without it, `set` would add a `root` to `/api` as well.
- `set` refuses to change several matches unless `--all` says that is meant.
- No `-i`: this one only shows the diff.

### 2.6 Remove a whole block

```console
$ confctl --nginx rm 'http.server[blog.example.org].location[/wp-admin]' -i
/etc/nginx/conf.d/blog.example.org.conf: updated
```

- `rm` removes a setting or a block with everything inside it.
- Comment lines directly above a block go with it (`--keep-comments` keeps them).

### 2.7 `mod`: show what is there, or set it, with one command

```console
$ confctl --nginx mod http.gzip_types
# File: /etc/nginx/nginx.conf
#

text/plain text/css application/json
```

- `mod PATH` without a VALUE prints the setting, so you can look before changing it.

### 2.8 ...then add one part to a value

```console
$ confctl --nginx mod 'http.gzip_types[3]' application/javascript -i
/etc/nginx/nginx.conf: updated
```

- `[3]` is one past the last word, so the word is appended: `set` on `[count]` appends.

## Level 3: Precise targets: conditions, back-links, calculations

A selector can be a condition: `[?EXPR]`. In it a name is a setting inside
the candidate block, and `@` is the block's argument. A second `[?...]`
tests the block around the match: a back-link.

### 3.1 Which servers speak TLS?

```console
$ confctl --nginx list --paths 'http.server[?listen =~ ssl]'
http.server[shop.example.com][0]
```

- `[?listen =~ ssl]` keeps the servers that have a `listen` matching the regular expression `ssl`.

### 3.2 Locations by their argument, but only in the TLS servers

```console
$ confctl --nginx list --paths 'http.server.location[?@ =~ ^/][?listen =~ 443]'
http.server[shop.example.com][0].location[/]
http.server[shop.example.com][0].location[/api]
```

- `[?@ =~ ^/]`: `@` is the location's own argument; this keeps the prefix locations and leaves out the regex one (`~* ...`).
- The second `[?listen =~ 443]` is tested on the server each location is in: a back-link.

### 3.3 Change only the values below a limit

```console
$ confctl --nginx set 'http.server.location[?proxy_read_timeout < 1m].proxy_read_timeout' 120s --all -i
/etc/nginx/conf.d/shop.example.com.conf: updated
```

- `[?proxy_read_timeout < 1m]` keeps the locations whose timeout is below a minute: times compare by value, so `30s < 1m` holds.
- Locations without a `proxy_read_timeout` are left alone, because the condition is false there.

### 3.4 Change the file only when the config is in a known state: `--if` / `--unless`

```console
$ confctl --nginx set worker_processes sys:nproc --unless 'worker_processes == auto' -i
/etc/nginx/nginx.conf: condition not met, nothing changed
```

- `--unless EXPR` changes nothing when EXPR is true. Here it is true (`worker_processes auto`), so the file stays as it is.
- `--if EXPR` is the opposite. Conditions use full paths, from the top of the config.

### 3.5 Calculate a value from another one

```console
$ confctl --nginx set http.client_max_body_size 'http.client_max_body_size * 2' -i
/etc/nginx/nginx.conf: updated
```

- The VALUE is a calculation: sizes count in bytes and the result keeps the unit it was written in (`64m * 2` is `128m`).

### 3.6 ...or from the machine: `sys:` facts

```console
$ confctl --nginx set events.worker_connections 'sys:nproc * 1024' -i
/etc/nginx/nginx.conf: updated
```

- `sys:nproc` is the number of CPUs this machine has for nginx (8 here).
- Other facts: `sys:mem.total`, `sys:mem.available`, `sys:mem.limit` (the cgroup limit), `sys:swap.total`...

### 3.7 Arithmetic in place: `+=`

```console
$ confctl --nginx set 'http.keepalive_timeout[0] += 10' -i
http.keepalive_timeout[0] = 75
/etc/nginx/nginx.conf: updated
```

- `PATH += N` needs no VALUE: it changes the setting itself. Here the first word becomes 75 and the second stays 20.

### 3.8 A quick answer without changing anything

```console
$ confctl --nginx get 'http.client_max_body_size / 1fM'
128
```

- `get EXPR` calculates. `1fM`, an `f` between number and unit, asks for the result in M with decimals.

## Level 4: Analysing

`test` answers yes or no with its exit code. `explain` shows how confctl
reads a path step by step. `lint` finds what is outdated or insecure.
`diff` compares two configs setting by setting.

### 4.1 A yes/no question for scripts

```console
$ confctl --nginx test 'http.server_tokens is false and count http.server >= 3'
false
(exit 1)
```

- `is false` accepts `off`, `no`, `false`, `0`; `count` counts matches.
- False here: `server_tokens` is still `on` (the batch on level 5 turns it off).
- Exit 0 means true and 1 means false, so it works in `if confctl ...; then`.

### 4.2 Why does a path find nothing? `explain`

```console
$ confctl --nginx explain 'http.server[?listen == 443].location'
files read: /etc/nginx/nginx.conf, /etc/nginx/conf.d/blog.example.org.conf, /etc/nginx/conf.d/shop.example.com.conf
path: http.server[?listen == 443].location
1. http
   the 'http' blocks at the top: every one
   -> 1 match:
      http  (/etc/nginx/nginx.conf:9)
2. server[?listen == 443]
   the 'server' blocks in each of them: those for which 'listen == 443' holds (in it a name is a setting inside the block, @ the block's argument or the setting's value)
     no  http.server[blog.example.org]  (/etc/nginx/conf.d/blog.example.org.conf:1)
           false  listen == 443   [listen = '80']
     no  http.server[shop.example.com][0]  (/etc/nginx/conf.d/shop.example.com.conf:2)
           false  listen == 443   [listen = '443 ssl http2', '[::]:443 ssl http2']
                  == compares the whole value; to test its first word: listen =~ '^443\b'
     no  http.server[shop.example.com][1]  (/etc/nginx/conf.d/shop.example.com.conf:25)
           false  listen == 443   [listen = '80']
     no  http.server[status.example.net]  (/etc/nginx/nginx.conf:32)
           false  listen == 443   [listen = (none)]
   -> 0 matches
= not found
(exit 1)
```

- Each step shows which blocks a selector kept or left out, and the values its condition saw.
- Here `==` compares the whole value `443 ssl http2`. `explain` says so and shows the fix: `=~ '^443\b'`.

### 4.3 What is outdated or insecure? `lint`

```console
$ confctl --nginx lint
/etc/nginx/nginx.conf:16: insecure: http.ssl_protocols = TLSv1 TLSv1.2 TLSv1.3: protocols older than TLSv1.2: TLSv1.2 TLSv1.3
/etc/nginx/conf.d/shop.example.com.conf:3: deprecated: http.server[shop.example.com][0].listen[0] = 443 ssl http2: use 'http2 on;' (nginx 1.25.1)
/etc/nginx/conf.d/shop.example.com.conf:4: deprecated: http.server[shop.example.com][0].listen[1] = [::]:443 ssl http2: use 'http2 on;' (nginx 1.25.1)
/etc/nginx/nginx.conf:14: advice: http.server_tokens = on: the nginx version is in every response: off
/etc/nginx/conf.d/blog.example.org.conf:5: advice: http.server[blog.example.org].autoindex = on: anyone may list the directory
(exit 1)
```

- `FILE:LINE: KIND: PATH = VALUE: why`, one line per finding; exit 1 when there is any.
- Kinds: `insecure`, `deprecated`, `overridden`, `repeated`, `unknown`, `advice`.

### 4.4 The package's new default config against yours: `diff`

```console
$ confctl --nginx diff /etc/nginx/nginx.conf.rpmnew http
--- /etc/nginx/nginx.conf
+++ /etc/nginx/nginx.conf.rpmnew
~ http.keepalive_timeout = 75 20 -> 65
+ http.types_hash_max_size = 4096
- http.client_max_body_size = 128m
- http.server_tokens = on
- http.ssl_protocols = TLSv1 TLSv1.2 TLSv1.3
- http.ssl_prefer_server_ciphers = on
- http.gzip = on
- http.gzip_types = text/plain text/css application/json application/javascript
- http.upstream[shop_backend].server = 10.0.0.11:8080
- http.upstream[shop_backend].server = 10.0.0.12:8080
- http.server[status.example.net].server_name = status.example.net
- http.server[status.example.net].location[/].return = 200 ok
(exit 1)
```

- Compares settings, not lines: order, comments and spacing do not count.
- The trailing `http` compares only that block. Without it, the whole config is compared.
- `-` lines are only yours, `+` lines only the package's, and `~` lines are values that differ.

### 4.5 When nginx is installed: `nginx -t` guards every write

```console
$ confctl --nginx set http.gzipp on -i
confctl: warning: 'gzipp' is a new setting: the config has none of that name; did you mean 'gzip'?
confctl: nginx -t -q -c /etc/nginx/nginx.conf fails with this change, so nothing was changed (--no-validate writes it anyway):
nginx: [emerg] unknown directive "gzipp" in /etc/nginx/nginx.conf:20
(exit 2)
```

- `nginx -t` runs before and after the write. When it passed before and fails after, the file is put back.
- `--validate` requires the check; `--no-validate` skips it.
- This output is from a server with nginx installed; nginx is not installed where these pages are built.

## Level 5: Automating

For scripts and configuration management: several changes as one, exit
codes that say whether anything changed, JSON output, a history, and undo.

### 5.1 Several changes as one: `batch`

```console
$ confctl --nginx batch -i <<'EOF'
  # harden all servers
  set http.server_tokens off
  set http.ssl_protocols 'TLSv1.2 TLSv1.3'
  rm 'http.server[blog.example.org].autoindex'
  set 'http.server[shop.example.com][0].add_header' 'Strict-Transport-Security "max-age=63072000"'
  EOF
/etc/nginx/nginx.conf: updated
/etc/nginx/conf.d/blog.example.org.conf: updated
/etc/nginx/conf.d/shop.example.com.conf: updated
```

- Each line is a confctl command without `--nginx`. Every line sees the lines before it.
- Nothing is written until the last line has run. Then all files are written together, with one `nginx -t`.
- A failing line or a false `test` line stops the batch, and nothing is written.

### 5.2 Did anything change? `--changed-exit`

```console
$ confctl --nginx set http.server_tokens off -i --changed-exit 100; echo "exit $?"
/etc/nginx/nginx.conf: no change
exit 0
```

- The value is already `off`, so nothing changes and the exit code is 0. A change would exit 100.
- Configuration management can reload nginx only when the config changed.

### 5.3 JSON for scripts

```console
$ confctl --nginx get 'http.server.listen' -o json | jq -r '.[] | "\(.file):\(.line)  \(.value)"'
/etc/nginx/conf.d/blog.example.org.conf:2  80
/etc/nginx/conf.d/shop.example.com.conf:3  443 ssl http2
/etc/nginx/conf.d/shop.example.com.conf:4  [::]:443 ssl http2
/etc/nginx/conf.d/shop.example.com.conf:27  80
```

- `-o json` gives path, value, file and line for every match.

### 5.4 What did confctl change? `history`

```console
$ confctl --nginx history
#1    2026-12-09 10:03:07  root  confctl --nginx set http.client_max_body_size 64m -i.bak
      /etc/nginx/nginx.conf
#2    2026-12-09 10:06:14  root  confctl --nginx set 'http.server[shop.example.com][0].listen' '[::]:443 ssl http2' --add -i
      /etc/nginx/conf.d/shop.example.com.conf
#3    2026-12-09 10:09:21  root  confctl --nginx set 'http.server[status.example.net].location[/].return' '200 ok' -i
      /etc/nginx/nginx.conf
#4    2026-12-09 10:12:28  root  confctl --nginx rm 'http.server[blog.example.org].location[/wp-admin]' -i
      /etc/nginx/conf.d/blog.example.org.conf
#5    2026-12-09 10:15:35  root  confctl --nginx mod 'http.gzip_types[3]' application/javascript -i
      /etc/nginx/nginx.conf
#6    2026-12-09 10:18:42  root  confctl --nginx set 'http.server.location[?proxy_read_timeout < 1m].proxy_read_timeout' 120s --all -i
      /etc/nginx/conf.d/shop.example.com.conf
#7    2026-12-09 10:21:49  root  confctl --nginx set http.client_max_body_size 'http.client_max_body_size * 2' -i
      /etc/nginx/nginx.conf
#8    2026-12-09 10:24:56  root  confctl --nginx set events.worker_connections 'sys:nproc * 1024' -i
      /etc/nginx/nginx.conf
#9    2026-12-09 10:27:03  root  confctl --nginx set 'http.keepalive_timeout[0] += 10' -i
      /etc/nginx/nginx.conf
#10   2026-12-09 10:30:10  root  confctl --nginx batch -i
      | set http.server_tokens off
      | set http.ssl_protocols 'TLSv1.2 TLSv1.3'
      | rm 'http.server[blog.example.org].autoindex'
      | set 'http.server[shop.example.com][0].add_header' 'Strict-Transport-Security "max-age=63072000"'
      /etc/nginx/nginx.conf
      /etc/nginx/conf.d/blog.example.org.conf
      /etc/nginx/conf.d/shop.example.com.conf
```

- Every write is kept as a numbered change: when, by whom, the command, and the files.

### 5.5 The changes of one setting

```console
$ confctl --nginx history http.client_max_body_size
#1    2026-12-09 10:03:07  root  http.client_max_body_size: 8m -> 64m   (confctl --nginx set http.client_max_body_size 64m -i.bak)
#7    2026-12-09 10:21:49  root  http.client_max_body_size: 64m -> 128m   (confctl --nginx set http.client_max_body_size 'http.client_max_body_size * 2' -i)
```

- `history PATH` lists only the changes of that setting, old -> new.

### 5.6 Take back the newest change as a whole: `undo`

```console
$ confctl --nginx undo -i
undo #10: confctl --nginx batch -i  (2026-12-09 10:30:10)
/etc/nginx/nginx.conf: restored
/etc/nginx/conf.d/blog.example.org.conf: restored
/etc/nginx/conf.d/shop.example.com.conf: restored
```

- `undo` without a PATH restores every file of the newest change: here the batch, all three files of it. `undo 7` would take back change #7.
- A file that changed since then, by hand or by a later change, is not overwritten.

### 5.7 Take back one setting, keep the rest: `undo PATH`

```console
$ confctl --nginx undo http.client_max_body_size -i
confctl: undo #7 for http.client_max_body_size: 128m -> 64m  (confctl --nginx set http.client_max_body_size 'http.client_max_body_size * 2' -i, 2026-12-09 10:21:49)
/etc/nginx/nginx.conf: updated
```

- `undo PATH` sets only that setting back to its value before its newest change. Settings changed later stay as they are.
- Run it again to step back further: to 8m, the value before #1.

### 5.8 Consistent formatting, and a check for CI

```console
$ confctl --nginx /etc/nginx/conf.d/blog.example.org.conf fmt --check; echo "exit $?"
/etc/nginx/conf.d/blog.example.org.conf: not formatted (run: confctl fmt)
exit 1
```

- `fmt` rewrites a file in one consistent style. `--check` writes nothing and exits 1 when the file is not formatted.
- A FILE after `--nginx` works on that file and its includes.

### 5.9 ...and what `fmt` would change

```console
$ confctl --nginx /etc/nginx/conf.d/blog.example.org.conf fmt --indent 2
--- a/etc/nginx/conf.d/blog.example.org.conf
+++ b/etc/nginx/conf.d/blog.example.org.conf
@@ -1,6 +1,6 @@
 server {
-    listen 80;
-    server_name blog.example.org;
-    root /srv/blog;
-    autoindex on;
+  listen      80;
+  server_name blog.example.org;
+  root        /srv/blog;
+  autoindex   on;
 }
confctl: dry run, nothing written (add -i to write)
```

- Without `-i` `fmt` shows the diff. `--indent 2` indents by two spaces; `--no-align` would not align the values of settings that stick together.
- Before writing, `fmt` parses the result again: it must hold the same settings and comments, or nothing is written.
