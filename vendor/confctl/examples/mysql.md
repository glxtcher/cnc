# mysql: MySQL and MariaDB

`confctl --mysql` reads `/etc/mysql/my.cnf` and the files its `!includedir`
lines pull in, in the order the server reads them. For MySQL **the last
value counts**, so `conf.d/zz-tuning.cnf` wins over `my.cnf`. Paths are
`group.option`: `mysqld.max_connections`. This page is also the tour of
**calculations**: sizes with units, other settings and facts of the machine
(`sys:`) in one expression.

The machine of these examples has 8 CPUs and 16 GiB of memory (a fake
`CONFCTL_SYS` makes the output repeatable).

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Calculations](#level-2-calculations)
3. [Conditions](#level-3-conditions)
4. [Analysing](#level-4-analysing)
5. [Automating](#level-5-automating)

## The config these examples start from

The files are in [configs/mysql/](configs/mysql/); here they are where the application keeps them.

<details><summary><code>/etc/mysql/my.cnf</code></summary>

```
# The MySQL database server configuration file.
[client]
port   = 3306
socket = /run/mysqld/mysqld.sock

[mysqld]
user                    = mysql
datadir                 = /var/lib/mysql
bind_address            = 0.0.0.0
max_connections         = 151
innodb_buffer_pool_size = 1G
innodb_log_file_size    = 256M
tmp_table_size          = 32M
max_heap_table_size     = 32M
query_cache_size        = 64M
expire_logs_days        = 10
local_infile            = 1

[mysqldump]
quick
max_allowed_packet = 64M

!includedir /etc/mysql/conf.d/
```

</details>

<details><summary><code>/etc/mysql/conf.d/zz-tuning.cnf</code></summary>

```
# Local tuning: loaded last, so these values win.
[mysqld]
max_connections = 300
```

</details>

<details><summary><code>/etc/mysql/conf.d/replication.cnf</code></summary>

```
[mysqld]
server_id        = 1
log_bin          = mysql-bin
binlog_do_db     = shop
binlog_do_db     = blog
```

</details>

## Level 1: Reading

One value, all values, and where they come from.

### 1.1 The value that counts, and its file

```console
$ confctl --mysql get mysqld.max_connections
# File: /etc/mysql/conf.d/zz-tuning.cnf
#

300
#
# overridden:
#   main:mysqld.max_connections = 151
```

- `my.cnf` says 151, but `conf.d/zz-tuning.cnf` is read later: 300 counts.
- `# File:` names the file of the value that counts, and `overridden:` the values it replaces.

### 1.2 A whole group, with the file of each setting

```console
$ confctl --mysql list mysqld --files
/etc/mysql/my.cnf: mysqld.user = mysql
/etc/mysql/my.cnf: mysqld.datadir = /var/lib/mysql
/etc/mysql/my.cnf: mysqld.bind_address = 0.0.0.0
/etc/mysql/my.cnf: mysqld.innodb_buffer_pool_size = 1G
/etc/mysql/my.cnf: mysqld.innodb_log_file_size = 256M
/etc/mysql/my.cnf: mysqld.tmp_table_size = 32M
/etc/mysql/my.cnf: mysqld.max_heap_table_size = 32M
/etc/mysql/my.cnf: mysqld.query_cache_size = 64M
/etc/mysql/my.cnf: mysqld.expire_logs_days = 10
/etc/mysql/my.cnf: mysqld.local_infile = 1
/etc/mysql/conf.d/replication.cnf: mysqld.server_id = 1
/etc/mysql/conf.d/replication.cnf: mysqld.log_bin = mysql-bin
/etc/mysql/conf.d/replication.cnf: mysqld.binlog_do_db[0] = shop
/etc/mysql/conf.d/replication.cnf: mysqld.binlog_do_db[1] = blog
/etc/mysql/conf.d/zz-tuning.cnf: mysqld.max_connections = 300
```

- `list` gives `path = value` lines, ready to paste into `set`.
- `--files` puts the file before each one: the group is spread over three files.

### 1.3 An option without a value

```console
$ confctl --mysql test 'exists mysqldump.quick'
true
```

- `quick` is a bare switch: `exists` checks that it is there.
- `test` prints `true` or `false` and exits 0 or 1.

### 1.4 A repeated option: every value

```console
$ confctl --mysql list mysqld.binlog_do_db
mysqld.binlog_do_db[0] = shop
mysqld.binlog_do_db[1] = blog
```

- `binlog_do_db` may appear several times, one database per line. `get` prints every value, and `list` numbers them: `[1]` is the second.

## Level 2: Calculations

Sizes such as `1G` and `256M` can be calculated with. The result keeps a
unit MySQL understands.

### 2.1 A quarter of the buffer pool

```console
$ confctl --mysql get 'mysqld.innodb_buffer_pool_size / 4'
256M
```

- `1G / 4` is 0.25G. A size below 1 is written one unit lower: `256M`.

### 2.2 The buffer pool from the machine's memory

```console
$ confctl --mysql set mysqld.innodb_buffer_pool_size 'sys:mem.installed * 0.6 + 0M' -i
/etc/mysql/my.cnf: updated
```

- `sys:mem.installed` is the installed memory (16 GiB here).
- `+ 0M` picks the unit of the result: `9830M`, not a cut-off `9G`.

### 2.3 Several settings in one expression: `*=`

```console
$ confctl --mysql set mysqld.max_heap_table_size '(mysqld.tmp_table_size *= 4) + 0M' -i
mysqld.tmp_table_size = 128M
mysqld.max_heap_table_size = 128M
/etc/mysql/my.cnf: updated
```

- `*=` multiplies `tmp_table_size` in place, and its new value (128M) is used from there on: `max_heap_table_size` gets the same size.
- Each changed setting is reported.

### 2.4 Connections per CPU

```console
$ confctl --mysql get 'mysqld.max_connections / sys:nproc'
37
```

- A setting and a fact in one expression: `300 / 8`.
- Plain numbers are cut off to whole ones (`37`); only results below 1 keep their decimals.

### 2.5 How was that calculated? `explain`

```console
$ confctl --mysql explain 'mysqld.innodb_log_file_size * 2 + 0fG'
files read: /etc/mysql/my.cnf, /etc/mysql/conf.d/replication.cnf, /etc/mysql/conf.d/zz-tuning.cnf
calculation: mysqld.innodb_log_file_size * 2 + 0fG
  m / M mean mega (MiB) (from the other units, then the setting names)
  mysqld.innodb_log_file_size = 256M    (the setting, /etc/mysql/my.cnf:12)
  2 = 2    (a number)
  0fG = 0G    (a size (G))
  256M * 2 = 512M
  512M + 0G = 512M
  a 0 with a unit (0G): the result is written in G
  an f before a unit (1fG): the result keeps decimals (two, or up to the first that is not 0)
= 0.5G
```

- `explain` shows each operand with its value and where it comes from, then the result.
- The `f` in `0fG` asks for decimals: `0.5G` instead of `512M`.

## Level 3: Conditions

Change only what needs it, on machines where it makes sense.

### 3.1 Only on big machines: `--if` with facts

```console
$ confctl --mysql set mysqld.innodb_buffer_pool_instances sys:nproc --if 'sys:mem.installed >= 8G' -i
/etc/mysql/conf.d/zz-tuning.cnf: updated
```

- `--if` runs the change when the condition holds; 16G ≥ 8G, so it does.
- `innodb_buffer_pool_instances` was not set: it is added to `[mysqld]` in the file where that group counts.

### 3.2 Raise it, but never lower it: `--unless`

```console
$ confctl --mysql set mysqld.max_connections 200 --unless 'mysqld.max_connections >= 200'
/etc/mysql/my.cnf: condition not met, nothing changed
```

- The value is already 300: the condition blocks the change and nothing is written. This is no error (exit 0).
- The same command in a playbook runs on every host without lowering a bigger value.

### 3.3 A health check in one condition

```console
$ confctl --mysql test 'mysqld.innodb_buffer_pool_size < sys:mem.installed and count mysqld.binlog_do_db >= 1 and missing mysqld.skip_grant_tables'
true
```

- In a condition a fact is a number, and sizes compare as bytes: 9830M < 16G.
- `count` counts the values of a repeated option; `missing` is true when an option is not set at all.
- The right side is a value or a fact, not another setting. Two settings are compared with a calculation: `get 'mysqld.max_heap_table_size / mysqld.tmp_table_size'` gives `1`.

## Level 4: Analysing

Outdated and risky options, and how two servers differ.

### 4.1 What does not do what it seems to?

```console
$ confctl --mysql lint
/etc/mysql/my.cnf:17: insecure: mysqld.local_infile = 1: clients may make the server read its own files
/etc/mysql/my.cnf:15: deprecated: mysqld.query_cache_size = 64M: the query cache was removed in MySQL 8.0
/etc/mysql/my.cnf:16: deprecated: mysqld.expire_logs_days = 10: MySQL 8.0: binlog_expire_logs_seconds
/etc/mysql/my.cnf:10: overridden: mysqld.max_connections = 151: has no effect: mysqld.max_connections = 300 at /etc/mysql/conf.d/zz-tuning.cnf:3 counts
/etc/mysql/my.cnf:9: advice: mysqld.bind_address = 0.0.0.0: listens on every address: is the port firewalled?
(exit 1)
```

- `insecure`: `local_infile = 1` lets clients make the server read its files.
- `deprecated`: the query cache and `expire_logs_days` are gone in MySQL 8.0.
- `overridden`: `max_connections = 151` in my.cnf has no effect.
- `advice`: `bind_address = 0.0.0.0` listens on every address.
- `binlog_do_db` twice is not reported: it is meant to be repeated.

### 4.2 Replace the outdated option with its successor

```console
$ confctl --mysql batch -i <<'EOF'
  set mysqld.binlog_expire_logs_seconds 'mysqld.expire_logs_days * 86400'
  rm mysqld.expire_logs_days
  rm mysqld.query_cache_size
  set mysqld.local_infile 0
  EOF
/etc/mysql/conf.d/zz-tuning.cnf: updated
/etc/mysql/my.cnf: updated
```

- The new value is calculated from the old one before the old one goes: 10 days → `864000` seconds.
- `batch` writes all four changes, or none when one fails.

### 4.3 How does this server differ from a replica?

```console
$ cat > ~/replica.cnf <<'EOF'
  [mysqld]
  user=mysql
  datadir=/var/lib/mysql
  server_id=2
  read_only=ON
  log_bin=mysql-bin
  binlog_do_db=shop
  binlog_do_db=blog
  max_connections=300
  innodb_buffer_pool_size=8G
  innodb_buffer_pool_instances=8
  innodb_log_file_size=256M
  tmp_table_size=128M
  max_heap_table_size=128M
  local_infile=0
  binlog_expire_logs_seconds=864000
  bind_address=127.0.0.1
  EOF
  confctl --mysql diff ~/replica.cnf mysqld
--- /etc/mysql/my.cnf
+++ ~/replica.cnf
~ mysqld.datadir = /var/lib/mysql -> /var/lib/mysql
~ mysqld.bind_address = 0.0.0.0 -> 127.0.0.1
~ mysqld.innodb_buffer_pool_size = 9830M -> 8G
~ mysqld.server_id = 1 -> 2
+ mysqld.read_only = ON
(exit 1)
```

- `diff` compares settings, not lines: the replica has another order, no spaces and one file instead of three, and only four real differences show.
- `mysqld` limits the comparison to that group. Exit 1: there are differences.

## Level 5: Automating

For configuration management: report changes by exit code, read results as
JSON, and take a change back.

### 5.1 Changed anything? For Ansible and friends

```console
$ confctl --mysql set mysqld.max_connections 300 -i --changed-exit 10; echo "exit $?"
/etc/mysql/my.cnf: no change
exit 0
```

- The value is already 300: nothing is written, and the exit code is 0, not 10. A handler that restarts MySQL is not needed.

### 5.2 The whole group as JSON

```console
$ confctl --mysql list mysqld -o json | jq -r '.[] | select(.path | test("size")) | "\(.path)=\(.value)"'
mysqld.innodb_buffer_pool_size=9830M
mysqld.innodb_log_file_size=256M
mysqld.tmp_table_size=128M
mysqld.max_heap_table_size=128M
```

- `-o json` gives path, value, file and line of each setting.

### 5.3 What confctl changed

```console
$ confctl --mysql history
#1    2026-12-09 10:03:07  root  confctl --mysql set mysqld.innodb_buffer_pool_size 'sys:mem.installed * 0.6 + 0M' -i
      /etc/mysql/my.cnf
#2    2026-12-09 10:06:14  root  confctl --mysql set mysqld.max_heap_table_size '(mysqld.tmp_table_size *= 4) + 0M' -i
      /etc/mysql/my.cnf
#3    2026-12-09 10:09:21  root  confctl --mysql set mysqld.innodb_buffer_pool_instances sys:nproc --if 'sys:mem.installed >= 8G' -i
      /etc/mysql/conf.d/zz-tuning.cnf
#4    2026-12-09 10:12:28  root  confctl --mysql batch -i
      | set mysqld.binlog_expire_logs_seconds 'mysqld.expire_logs_days * 86400'
      | rm mysqld.expire_logs_days
      | rm mysqld.query_cache_size
      | set mysqld.local_infile 0
      /etc/mysql/conf.d/zz-tuning.cnf
      /etc/mysql/my.cnf
```

- Every write is recorded with time, user and command.

### 5.4 Back to the old buffer pool size

```console
$ confctl --mysql undo mysqld.innodb_buffer_pool_size -i
confctl: undo #1 for mysqld.innodb_buffer_pool_size: 9830M -> 1G  (confctl --mysql set mysqld.innodb_buffer_pool_size 'sys:mem.installed * 0.6 + 0M' -i, 2026-12-09 10:03:07)
/etc/mysql/my.cnf: updated
```

- `undo PATH` takes back the newest change of that one setting. The other changes stay.
- With `-i` the undo is written, and recorded in the history as well.
