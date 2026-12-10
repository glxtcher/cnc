# shadow: /.etc over /etc

`/etc/nginx/nginx.conf` belongs to the package and to whoever edited it last.
`/.etc/nginx/nginx.conf`, its shadow, holds only what must be true of it, in
nginx's own format. confctl applies the shadow setting by setting: the real
file keeps its comments, its other settings and its layout. `{{ }}` in a
shadow file is a command for the setting it stands in (`{{ rm }}`,
`{{ set [1] 30 }}`) or a value worked out on each apply
(`{{ sys:nproc }}`). With a shadow tree, `get`, `set` and `rm` treat both
trees as one config, and `edit` opens the shadow.

This machine has 8 CPUs.

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Applying the shadow](#level-1-applying-the-shadow)
2. [One config](#level-2-one-config)
3. [The real file alone, and drift](#level-3-the-real-file-alone-and-drift)
4. [Editing and automation](#level-4-editing-and-automation)

## The config these examples start from

The files are in [configs/shadow/](configs/shadow/); here they are where the application keeps them.

<details><summary><code>/etc/nginx/nginx.conf</code></summary>

```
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
```

</details>

<details><summary><code>/.etc/nginx/nginx.conf</code></summary>

```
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
```

</details>

## Level 1: Applying the shadow

`shadow` needs no `--APP`: it covers every shadow file. `--nginx shadow ...`
covers nginx's only.

### 1.1 Which shadow files there are

```console
$ confctl shadow list
/.etc/nginx/nginx.conf -> /etc/nginx/nginx.conf  (--nginx)
```

- Each shadow file, the real file it decides and the application that reads it: nginx's default file is `/etc/nginx/nginx.conf`.

### 1.2 Is /etc as the shadow says?

```console
$ confctl shadow status
drift: /etc/nginx/nginx.conf  (shadow: /.etc/nginx/nginx.conf)
(exit 1)
```

- Exit 1: a real file has drifted. `-o json` gives the list.

### 1.3 What applying it would change

```console
$ confctl shadow apply
--- a/etc/nginx/nginx.conf
+++ b/etc/nginx/nginx.conf
@@ -1,5 +1,5 @@
 user www-data;
-worker_processes auto;
+worker_processes 8;
 
 events {
     worker_connections 768;
@@ -7,15 +7,15 @@
 
 http {
     sendfile on;
-    keepalive_timeout 65 20;
-    ssl_protocols TLSv1 TLSv1.2 TLSv1.3;
+    keepalive_timeout 65 30;
+    ssl_protocols TLSv1.2 TLSv1.3;
+    server_tokens off;
 
     # the main site
     server {
-        listen 80;
-        server_name example.com www.example.com;
+        listen 8080;
+        server_name example.com;
         root /var/www/html;
-        autoindex on;
 
         location /old {
             return 301 /;
confctl: dry run, nothing written (add -i to write)
```

- `server_name example.com` names the block, as `server[example.com]` does in a path; its `server_name` line becomes what the shadow says.
- `{{ set [1] 30 }}` changed one word, `{{ rm [0] }}` removed one, `{{ rm }}` the setting; `{{ sys:nproc }}` is 8 here.
- Comments and the settings the shadow does not name stay.

### 1.4 Apply it

```console
$ confctl shadow apply -i
/etc/nginx/nginx.conf: updated
confctl: reloaded nginx
```

- One check by nginx, one history entry, then `systemctl reload nginx` when nginx runs (`--no-reload` skips it).

### 1.5 Again: nothing to do

```console
$ confctl shadow apply -i
shadow: no change
```

## Level 2: One config

With a shadow tree, the commands read `/etc` with the shadow applied, and
write their changes into the shadow, then apply it.

### 2.1 A value as the shadow makes it

```console
$ confctl --nginx get -q worker_processes
8
```

### 2.2 A change goes into both files

```console
$ confctl --nginx set http.gzip on -i
/etc/nginx/nginx.conf: updated
/.etc/nginx/nginx.conf: updated
confctl: reloaded nginx
```

- `gzip` is new in `/.etc/nginx/nginx.conf` and in the real file: one change, one history entry, and `undo` takes back both.

### 2.3 A removed block

```console
$ confctl --nginx rm 'http.server[example.com].location[/old]' -i
/etc/nginx/nginx.conf: updated
/.etc/nginx/nginx.conf: updated
confctl: reloaded nginx
```

### 2.4 The shadow file now

```console
$ cat /.etc/nginx/nginx.conf
# what must be true of nginx.conf
worker_processes {{ sys:nproc }};
http {
    server_tokens off;
    keepalive_timeout {{ set [1] 30 }};
    ssl_protocols {{ rm [0] }};
    gzip on;
    server {
        server_name example.com;
        listen 8080;
        autoindex {{ rm }};

        location /old {
            {{ rm }}
        }
    }
}
```

- The removed block is `{{ rm }}` on a line of its own in it, so a package update that brings it back loses it again on the next apply.

### 2.5 A value worked out on each apply

```console
$ confctl --nginx set events.worker_connections 'sys:nproc * 128' --template -i
/.etc/nginx/nginx.conf: updated
/etc/nginx/nginx.conf: updated
confctl: reloaded nginx
```

- Without `--template` the shadow would store `1024`; with it, `{{ sys:nproc * 128 }}`.

### 2.6 Both files in the history

```console
$ confctl --nginx history
#1    2026-12-09 10:03:07  root  confctl shadow apply -i
      | set worker_processes 8 --raw
      | set http.server_tokens off --raw
      | set 'http.server[example.com].server_name' example.com --raw
      | set 'http.server[example.com].listen' 8080 --raw
      | set 'http.keepalive_timeout[1]' 30
      | rm 'http.ssl_protocols[0]' --all
      | rm 'http.server[example.com].autoindex' --all
      /etc/nginx/nginx.conf
#2    2026-12-09 10:06:14  root  confctl --nginx set http.gzip on -i
      /etc/nginx/nginx.conf
      /.etc/nginx/nginx.conf
#3    2026-12-09 10:09:21  root  confctl --nginx rm 'http.server[example.com].location[/old]' -i
      /etc/nginx/nginx.conf
      /.etc/nginx/nginx.conf
#4    2026-12-09 10:12:28  root  confctl --nginx set events.worker_connections 'sys:nproc * 128' --template -i
      /.etc/nginx/nginx.conf
      /etc/nginx/nginx.conf
```

## Level 3: The real file alone, and drift

A FILE starting with `/etc/` is the real file alone, `/.etc/` the shadow
file alone.

### 3.1 A setting the shadow decides

```console
$ confctl --nginx /etc/nginx/nginx.conf set worker_processes 2 -i
confctl: warning: 'worker_processes' is set by the shadow file /.etc/nginx/nginx.conf: the next 'confctl shadow apply' sets it back
/etc/nginx/nginx.conf: updated
confctl: reloaded nginx
```

- The real file changes, with a warning; `--strict` would refuse.

### 3.2 lint reports the drift

```console
$ confctl --nginx lint
/etc/nginx/nginx.conf: drift: not as /.etc/nginx/nginx.conf says: confctl shadow apply -i
(exit 1)
```

### 3.3 Apply sets it back

```console
$ confctl shadow apply -i --no-reload
/etc/nginx/nginx.conf: updated
```

### 3.4 No longer pinned

```console
$ confctl --nginx /.etc/nginx/nginx.conf rm worker_processes -i
/.etc/nginx/nginx.conf: updated
```

- `rm` on the shadow file alone: from now on the real file decides `worker_processes`.

## Level 4: Editing and automation

### 4.1 edit opens the shadow

```console
$ CONFCTL_EDITOR='sed -i s/8080/8081/' confctl --nginx edit
--- a/.etc/nginx/nginx.conf
+++ b/.etc/nginx/nginx.conf
@@ -6,7 +6,7 @@
     gzip on;
     server {
         server_name example.com;
-        listen 8080;
+        listen 8081;
         autoindex {{ rm }};
 
         location /old {
--- a/etc/nginx/nginx.conf
+++ b/etc/nginx/nginx.conf
@@ -14,7 +14,7 @@
 
     # the main site
     server {
-        listen 8080;
+        listen 8081;
         server_name example.com;
         root /var/www/html;
     }
/.etc/nginx/nginx.conf: updated
/etc/nginx/nginx.conf: updated
confctl: reloaded nginx
```

- `confctl --nginx edit` opens `/.etc/nginx/nginx.conf` in `$VISUAL` / `$EDITOR`, as a copy. Here `sed` is the editor.
- When the editor quits, confctl reads the copy, shows both diffs and asks `save? [y]es [e]dit again [n]o`; with no terminal, as here, it saves.

### 4.2 Applied by itself

```console
$ confctl shadow enable
confctl: /.etc is applied when it changes and at boot (confctl-shadow.path, confctl-shadow.service)
```

- `confctl-shadow.path` watches the directories of `/.etc`; `confctl-shadow.service` runs `confctl shadow apply -i` when they change and at boot. `shadow disable` removes both.

### 4.3 The path unit

```console
$ cat /etc/systemd/system/confctl-shadow.path
# made by confctl shadow enable: it follows the directories of the shadow tree
[Unit]
Description=Apply the confctl shadow tree when it changes

[Path]
PathChanged=/.etc
PathChanged=/.etc/nginx
Unit=confctl-shadow.service

[Install]
WantedBy=multi-user.target
```
