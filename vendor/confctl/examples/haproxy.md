# haproxy: haproxy.cfg

`confctl --haproxy` reads `/etc/haproxy/haproxy.cfg` and `conf.d/*.cfg` next
to it. A section is its keyword and name: `global`, `defaults`,
`frontend[www]`, `backend[web]`. Inside, the first word of a line is its
name, so `server`, `bind` and `timeout` lines are picked by their next word:
`backend[web].server[web1]`, `defaults.timeout[client]`. `[1]`, `[2]`, ...
are the words after that.

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Changing](#level-2-changing)
3. [Checking](#level-3-checking)
4. [Taking back](#level-4-taking-back)

## The config these examples start from

The files are in [configs/haproxy/](configs/haproxy/); here they are where the application keeps them.

<details><summary><code>/etc/haproxy/haproxy.cfg</code></summary>

```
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
```

</details>

<details><summary><code>/etc/haproxy/conf.d/api.cfg</code></summary>

```
backend api
    balance leastconn
    server api1 10.0.1.21:9000 check
```

</details>

## Level 1: Reading

Sections, lines named by their first word, and single words of a line.

### 1.1 Every section

```console
$ confctl --haproxy list --paths
global
defaults
frontend[www]
backend[web]
backend[api]
```

- `backend[api]` comes from `conf.d/api.cfg`, which is loaded with the main file.

### 1.2 The servers of a backend

```console
$ confctl --haproxy list 'backend[web].server'
backend[web].server[0] = web1 10.0.0.11:8080 check
backend[web].server[1] = web2 10.0.0.12:8080 check
backend[web].server[2] = web3 10.0.0.13:8080 check backup
```

- Each `server` line is one value; `[0]`, `[1]`, ... count them.

### 1.3 The address of one server

```console
$ confctl --haproxy get -q 'backend[web].server[web1][1]'
10.0.0.11:8080
```

- `server[web1]` is the line whose next word is `web1`; `[1]` is the word after it.

### 1.4 Servers picked by a condition

```console
$ confctl --haproxy list 'backend.server[?@ =~ \bbackup\b]' --files
/etc/haproxy/haproxy.cfg: backend[web].server[2] = web3 10.0.0.13:8080 check backup
```

- `backend.server` looks into every backend; `[?@ =~ ...]` keeps the lines that hold the word `backup`.

## Level 2: Changing

Timeouts by calculation, servers added, drained and removed.

### 2.1 Double the server timeout

```console
$ confctl --haproxy set 'defaults.timeout[server][1]' 'defaults.timeout[server][1] * 2' -i
/etc/haproxy/haproxy.cfg: updated
```

- `30s * 2` is exact in minutes: `1m`.

### 2.2 Connections from the CPUs

```console
$ confctl --haproxy set global.maxconn 'sys:nproc * 2000' -i
/etc/haproxy/haproxy.cfg: updated
```

- 8 CPUs: `16000`.

### 2.3 A new server

```console
$ confctl --haproxy set 'backend[web].server[web4]' 'web4 10.0.0.14:8080 check' -i
/etc/haproxy/haproxy.cfg: updated
```

- The VALUE is the whole line after `server`; it goes after the other `server` lines.

### 2.4 Drain one server: one word more

```console
$ confctl --haproxy set 'backend[web].server[web2][3]' disabled
--- a/etc/haproxy/haproxy.cfg
+++ b/etc/haproxy/haproxy.cfg
@@ -24,6 +24,6 @@
     balance roundrobin
     option httpchk GET /health
     server web1 10.0.0.11:8080 check
-    server web2 10.0.0.12:8080 check
+    server web2 10.0.0.12:8080 check disabled
     server web3 10.0.0.13:8080 check backup
     server web4 10.0.0.14:8080 check
confctl: dry run, nothing written (add -i to write)
```

- The line has three words after `server` (`[0]` to `[2]`), so `[3]` appends one. A dry run: the diff shows the one changed line.

### 2.5 Remove the backup servers from every backend

```console
$ confctl --haproxy rm 'backend.server[?@ =~ \bbackup\b]' --all -i
/etc/haproxy/haproxy.cfg: updated
```

- `--all`: every line the condition picks, in whichever backend.

### 2.6 A new backend, and a frontend rule for it

```console
$ confctl --haproxy batch -i <<'EOF'
  set backend[static].balance roundrobin
  set backend[static].server[cdn1] 'cdn1 10.0.2.31:80 check'
  set frontend[www].acl[is_static] 'is_static path_beg /static'
  set frontend[www].use_backend 'static if is_static' --add
  EOF
/etc/haproxy/haproxy.cfg: updated
```

- The new section is created at the end of haproxy.cfg.
- `--add` keeps the first `use_backend` line and adds a second right after it.

## Level 3: Checking

A section as it is now, a pre-deploy check, and the style.

### 3.1 The frontend now

```console
$ confctl --haproxy get 'frontend[www]'
# File: /etc/haproxy/haproxy.cfg
#

frontend www
    bind :80
    bind :443 ssl crt /etc/haproxy/certs/
    http-request redirect scheme https unless { ssl_fc }
    acl is_api path_beg /api
    acl is_static path_beg /static
    use_backend api if is_api
    use_backend static if is_static
    default_backend web
```

- A whole section, as it is in the file.

### 3.2 Before a deploy

```console
$ confctl --haproxy test 'count backend[web].server >= 2 and defaults.timeout[server][1] >= 1m and exists frontend[www].default_backend'
true
```

- `count` counts the lines; times compare by their length (`1m` is 60s).

### 3.3 How is that path read?

```console
$ confctl --haproxy explain 'backend.server[?@ =~ ^web][1]'
files read: /etc/haproxy/haproxy.cfg, /etc/haproxy/conf.d/api.cfg
path: backend.server[?@ =~ ^web][1]
1. backend
   the 'backend' blocks at the top: every one
   -> 3 matches:
      backend[web]  (/etc/haproxy/haproxy.cfg:25)
      backend[static]  (/etc/haproxy/haproxy.cfg:32)
      backend[api]  (/etc/haproxy/conf.d/api.cfg:1)
2. server[?@ =~ ^web][1]
   the 'server' settings or blocks in each of them: those for which '@ =~ ^web' holds (in it a name is a setting inside the block, @ the block's argument or the setting's value)
   then [1]: on a setting, word 1 of its value (counted from 0); on blocks, the 1-th of those found
     yes backend[web].server[0]  (/etc/haproxy/haproxy.cfg:28)
           true   @ =~ ^web   [@ = 'web1 10.0.0.11:8080 check']
     yes backend[web].server[1]  (/etc/haproxy/haproxy.cfg:29)
           true   @ =~ ^web   [@ = 'web2 10.0.0.12:8080 check']
     yes backend[web].server[2]  (/etc/haproxy/haproxy.cfg:30)
           true   @ =~ ^web   [@ = 'web4 10.0.0.14:8080 check']
     no  backend[static].server  (/etc/haproxy/haproxy.cfg:34)
           false  @ =~ ^web   [@ = 'cdn1 10.0.2.31:80 check']
     no  backend[api].server  (/etc/haproxy/conf.d/api.cfg:3)
           false  @ =~ ^web   [@ = 'api1 10.0.1.21:9000 check']
   -> 3 matches:
      backend[web].server[0][1]  (/etc/haproxy/haproxy.cfg:28)
      backend[web].server[1][1]  (/etc/haproxy/haproxy.cfg:29)
      backend[web].server[2][1]  (/etc/haproxy/haproxy.cfg:30)
```

- Every candidate line, and whether the condition holds for it.

### 3.4 In a consistent style?

```console
$ confctl --haproxy fmt --check; confctl --haproxy fmt --check --no-align && echo 'one space: formatted'
/etc/haproxy/haproxy.cfg: not formatted (run: confctl fmt)
/etc/haproxy/conf.d/api.cfg: not formatted (run: confctl fmt)
one space: formatted
```

- `fmt --check` writes nothing and exits 1 when `fmt` would change a file. `fmt` aligns the values of lines that stick together, and these files use one space.
- With `--no-align` (one space everywhere) both files pass: a CI check for the style the team uses.

## Level 4: Taking back

One line, taken back alone.

### 4.1 The address of web4, as it changed

```console
$ confctl --haproxy history 'backend[web].server[web4]'
#3    2026-12-09 10:09:21  root  backend[web].server[web4]: (not set) -> web4 10.0.0.14:8080 check   (confctl --haproxy set 'backend[web].server[web4]' 'web4 10.0.0.14:8080 check' -i)
```

- `history PATH` lists the changes of that one line.

### 4.2 Remove web4 again

```console
$ confctl --haproxy undo 'backend[web].server[web4]' -i
confctl: undo #3 for backend[web].server[web4]: web4 10.0.0.14:8080 check -> (not set)  (confctl --haproxy set 'backend[web].server[web4]' 'web4 10.0.0.14:8080 check' -i, 2026-12-09 10:09:21)
/etc/haproxy/haproxy.cfg: updated
```

- web4 did not exist before, so undo removes the line. The newer changes stay.
