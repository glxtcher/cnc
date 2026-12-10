# redis: redis.conf

`confctl --redis` reads `/etc/redis/redis.conf` and the files its `include`
lines name. Each line is `keyword arguments`. A keyword that appears several
times, such as `save` or `rename-command`, is picked by an argument:
`rename-command[FLUSHALL]`, or by its position: `save[0]`. A number in
quotes is an argument, not a position: `save["900"]`. As in Redis, the last
value counts.
The file may hold passwords, so confctl writes it readable by its owner only.

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Changing](#level-2-changing)
3. [Analysing](#level-3-analysing)
4. [Automating](#level-4-automating)

## The config these examples start from

The files are in [configs/redis/](configs/redis/); here they are where the application keeps them.

<details><summary><code>/etc/redis/redis.conf</code></summary>

```
# Redis configuration file
bind 127.0.0.1 -::1
protected-mode yes
port 6379
tcp-keepalive 300

# snapshots: after N seconds if at least M keys changed
save 900 1
save 300 10
save 60 10000

maxmemory 2gb
maxmemory-policy noeviction
appendonly no

rename-command FLUSHALL ""
rename-command CONFIG ""

include /etc/redis/local.conf
```

</details>

<details><summary><code>/etc/redis/local.conf</code></summary>

```
# local overrides
bind 0.0.0.0
protected-mode no
maxmemory-policy allkeys-lru
```

</details>

## Level 1: Reading

The values that count, and the repeated keywords.

### 1.1 Where does Redis listen?

```console
$ confctl --redis get bind
# File: /etc/redis/local.conf
#

0.0.0.0
#
# overridden:
#   main:bind = 127.0.0.1 -::1
```

- `local.conf` is included at the end, so its `bind 0.0.0.0` counts.

### 1.2 All snapshot rules

```console
$ confctl --redis list save
save[0] = 900 1
save[1] = 300 10
save[2] = 60 10000
```

- `save` is repeated: each line is one rule, named by its first argument, the seconds.

### 1.3 One rule, by its first argument

```console
$ confctl --redis get -q 'save["300"][1]'
10
```

- `save["300"]` is the line `save 300 10`; `[1]` its second word.
- Without the quotes `save[300]` would mean the 301st `save` line.

### 1.4 The memory limit in megabytes

```console
$ confctl --redis get 'maxmemory + 0mb'
2048mb
```

- `gb`, `mb` and `kb` are sizes; `+ 0mb` writes the result in `mb`.

## Level 2: Changing

Sizes from the machine, single words of a line, and settings that belong together.

### 2.1 Memory from the machine

```console
$ confctl --redis set maxmemory 'sys:mem.installed / 2 + 0mb' --if 'sys:mem.installed > 8G' -i
/etc/redis/redis.conf: updated
```

- Half of the 16 GiB, as Redis writes it: `8192mb`.

### 2.2 A snapshot rule changed in place

```console
$ confctl --redis set 'save["60"][1]' 5000 -i
/etc/redis/redis.conf: updated
```

- Only the second word of `save 60 10000` changes.

### 2.3 One more rule

```console
$ confctl --redis set save '30 100000' --add -i
/etc/redis/redis.conf: updated
```

- `--add` adds a line after the other `save` lines.

### 2.4 Turn on the append-only file, with its settings

```console
$ confctl --redis batch -i <<'EOF'
  set appendonly yes
  set appendfsync everysec
  set auto-aof-rewrite-percentage 100
  EOF
/etc/redis/redis.conf: updated
```

- New keywords go after the last setting of the main file, before the `include`, so that the included file can still override them.

## Level 3: Analysing

Who can reach this Redis, and fixing it where the value counts.

### 3.1 Who can reach it?

```console
$ confctl --redis lint
/etc/redis/redis.conf:2: overridden: bind = 127.0.0.1 -::1: has no effect: bind = 0.0.0.0 at /etc/redis/local.conf:2 counts
/etc/redis/redis.conf:3: overridden: protected-mode = yes: has no effect: protected-mode = no at /etc/redis/local.conf:3 counts
/etc/redis/redis.conf:14: overridden: maxmemory-policy = noeviction: has no effect: maxmemory-policy = allkeys-lru at /etc/redis/local.conf:4 counts
/etc/redis/local.conf:3: advice: protected-mode = no: anyone who reaches the port has full access unless bind and requirepass limit it
(exit 1)
```

- `advice`: `protected-mode no` with `bind 0.0.0.0` and no password: anyone who reaches the port has every right.
- `overridden`: the `bind`, `protected-mode` and `maxmemory-policy` of redis.conf have no effect.

### 3.2 A policy as one test

```console
$ confctl --redis test 'protected-mode is true or exists requirepass'
false
(exit 1)
```

- Exit 1: neither holds. A monitoring check can run exactly this.

### 3.3 Lock it down where the override is

```console
$ confctl --redis set protected-mode yes -i && confctl --redis set bind '127.0.0.1 -::1' -i
/etc/redis/local.conf: updated
/etc/redis/local.conf: updated
```

- Both values count in `local.conf`, so they are changed there; redis.conf is not touched.

### 3.4 Disable one more command

```console
$ confctl --redis set 'rename-command[KEYS]' 'KEYS ""' -i
/etc/redis/redis.conf: updated
```

- `rename-command[KEYS]` does not exist yet: a new line is added next to the other `rename-command` lines.
- The VALUE is the whole argument list, here the command and an empty name.

## Level 4: Automating

The history of the changes, and taking them back in order.

### 4.1 The changes so far

```console
$ confctl --redis history
#1    2026-12-09 10:03:07  root  confctl --redis set maxmemory 'sys:mem.installed / 2 + 0mb' --if 'sys:mem.installed > 8G' -i
      /etc/redis/redis.conf
#2    2026-12-09 10:06:14  root  confctl --redis set 'save["60"][1]' 5000 -i
      /etc/redis/redis.conf
#3    2026-12-09 10:09:21  root  confctl --redis set save '30 100000' --add -i
      /etc/redis/redis.conf
#4    2026-12-09 10:12:28  root  confctl --redis batch -i
      | set appendonly yes
      | set appendfsync everysec
      | set auto-aof-rewrite-percentage 100
      /etc/redis/redis.conf
#5    2026-12-09 10:15:35  root  confctl --redis set protected-mode yes -i
      /etc/redis/local.conf
#6    2026-12-09 10:18:42  root  confctl --redis set bind '127.0.0.1 -::1' -i
      /etc/redis/local.conf
#7    2026-12-09 10:21:49  root  confctl --redis set 'rename-command[KEYS]' 'KEYS ""' -i
      /etc/redis/redis.conf
```

- `#N` is the ID for `undo` and `history ID`.

### 4.2 One change in detail

```console
$ confctl --redis history 5
#5    2026-12-09 10:15:35  root  confctl --redis set protected-mode yes -i
      /etc/redis/local.conf
--- a/etc/redis/local.conf
+++ b/etc/redis/local.conf
@@ -1,4 +1,4 @@
 # local overrides
 bind 0.0.0.0
-protected-mode no
+protected-mode yes
 maxmemory-policy allkeys-lru
```

- With an ID, `history` shows that change in full: the command, and the diff of each file it changed.

### 4.3 Take the batch back? Not yet

```console
$ confctl --redis undo 4 -i
confctl: #4 cannot be undone:
  /etc/redis/redis.conf was changed again by #7: undo that first
the files as they were before #4 are in /var/lib/confctl/history/4
(exit 2)
```

- `undo ID` puts the files back as they were before that change. A newer change of the same file would be lost, so undo refuses and names it.
- The files as they were are kept in the history directory.

### 4.4 The newest change first

```console
$ confctl --redis undo -i
undo #7: confctl --redis set 'rename-command[KEYS]' 'KEYS ""' -i  (2026-12-09 10:21:49)
/etc/redis/redis.conf: restored
```

- `undo` without ID takes back the newest change: #7, the `rename-command` line.

### 4.5 ...now the batch

```console
$ confctl --redis undo 4 -i
undo #4: confctl --redis batch -i  (2026-12-09 10:12:28)
/etc/redis/redis.conf: restored
```

- redis.conf is as #4 left it again, so its undo can go ahead. #5 and #6 changed only local.conf and stay.
