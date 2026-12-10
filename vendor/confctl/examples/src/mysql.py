TITLE = "mysql: MySQL and MariaDB"

INTRO = """
`confctl --mysql` reads `/etc/mysql/my.cnf` and the files its `!includedir`
lines pull in, in the order the server reads them. For MySQL **the last
value counts**, so `conf.d/zz-tuning.cnf` wins over `my.cnf`. Paths are
`group.option`: `mysqld.max_connections`. This page is also the tour of
**calculations**: sizes with units, other settings and facts of the machine
(`sys:`) in one expression.

The machine of these examples has 8 CPUs and 16 GiB of memory (a fake
`CONFCTL_SYS` makes the output repeatable).
"""

DEFAULTS = {"mysql": "/etc/mysql/my.cnf"}

FILES = {
    "/etc/mysql/my.cnf": """\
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
""",
    "/etc/mysql/conf.d/zz-tuning.cnf": """\
# Local tuning: loaded last, so these values win.
[mysqld]
max_connections = 300
""",
    "/etc/mysql/conf.d/replication.cnf": """\
[mysqld]
server_id        = 1
log_bin          = mysql-bin
binlog_do_db     = shop
binlog_do_db     = blog
""",
}

LEVELS = [
    ("Reading", """
One value, all values, and where they come from.
""", [
        {"title": "The value that counts, and its file",
         "cmd": "confctl --mysql get mysqld.max_connections",
         "why": ["`my.cnf` says 151, but `conf.d/zz-tuning.cnf` is read later: 300 counts.",
                 "`# File:` names the file of the value that counts, and `overridden:` "
                 "the values it replaces."]},
        {"title": "A whole group, with the file of each setting",
         "cmd": "confctl --mysql list mysqld --files",
         "why": ["`list` gives `path = value` lines, ready to paste into `set`.",
                 "`--files` puts the file before each one: the group is spread over "
                 "three files."]},
        {"title": "An option without a value",
         "cmd": "confctl --mysql test 'exists mysqldump.quick'",
         "why": ["`quick` is a bare switch: `exists` checks that it is there.",
                 "`test` prints `true` or `false` and exits 0 or 1."]},
        {"title": "A repeated option: every value",
         "cmd": "confctl --mysql list mysqld.binlog_do_db",
         "why": ["`binlog_do_db` may appear several times, one database per line. "
                 "`get` prints every value, and `list` numbers them: `[1]` is the second."]},
    ]),
    ("Calculations", """
Sizes such as `1G` and `256M` can be calculated with. The result keeps a
unit MySQL understands.
""", [
        {"title": "A quarter of the buffer pool",
         "cmd": "confctl --mysql get 'mysqld.innodb_buffer_pool_size / 4'",
         "why": ["`1G / 4` is 0.25G. A size below 1 is written one unit lower: `256M`."]},
        {"title": "The buffer pool from the machine's memory",
         "cmd": "confctl --mysql set mysqld.innodb_buffer_pool_size 'sys:mem.installed * 0.6 + 0M' -i",
         "why": ["`sys:mem.installed` is the installed memory (16 GiB here).",
                 "`+ 0M` picks the unit of the result: `9830M`, not a cut-off `9G`."]},
        {"title": "Several settings in one expression: `*=`",
         "cmd": "confctl --mysql set mysqld.max_heap_table_size '(mysqld.tmp_table_size *= 4) + 0M' -i",
         "why": ["`*=` multiplies `tmp_table_size` in place, and its new value (128M) "
                 "is used from there on: `max_heap_table_size` gets the same size.",
                 "Each changed setting is reported."]},
        {"title": "Connections per CPU",
         "cmd": "confctl --mysql get 'mysqld.max_connections / sys:nproc'",
         "why": ["A setting and a fact in one expression: `300 / 8`.",
                 "Plain numbers are cut off to whole ones (`37`); only results below 1 "
                 "keep their decimals."]},
        {"title": "How was that calculated? `explain`",
         "cmd": "confctl --mysql explain 'mysqld.innodb_log_file_size * 2 + 0fG'",
         "why": ["`explain` shows each operand with its value and where it comes from, "
                 "then the result.",
                 "The `f` in `0fG` asks for decimals: `0.5G` instead of `512M`."]},
    ]),
    ("Conditions", """
Change only what needs it, on machines where it makes sense.
""", [
        {"title": "Only on big machines: `--if` with facts",
         "cmd": "confctl --mysql set mysqld.innodb_buffer_pool_instances sys:nproc --if 'sys:mem.installed >= 8G' -i",
         "why": ["`--if` runs the change when the condition holds; 16G ≥ 8G, so it does.",
                 "`innodb_buffer_pool_instances` was not set: it is added to `[mysqld]` "
                 "in the file where that group counts."]},
        {"title": "Raise it, but never lower it: `--unless`",
         "cmd": "confctl --mysql set mysqld.max_connections 200 --unless 'mysqld.max_connections >= 200'",
         "why": ["The value is already 300: the condition blocks the change and nothing "
                 "is written. This is no error (exit 0).",
                 "The same command in a playbook runs on every host without lowering a "
                 "bigger value."]},
        {"title": "A health check in one condition",
         "cmd": "confctl --mysql test 'mysqld.innodb_buffer_pool_size < sys:mem.installed and count mysqld.binlog_do_db >= 1 and missing mysqld.skip_grant_tables'",
         "why": ["In a condition a fact is a number, and sizes compare as bytes: "
                 "9830M < 16G.",
                 "`count` counts the values of a repeated option; `missing` is true "
                 "when an option is not set at all.",
                 "The right side is a value or a fact, not another setting. Two settings "
                 "are compared with a calculation: "
                 "`get 'mysqld.max_heap_table_size / mysqld.tmp_table_size'` gives `1`."]},
    ]),
    ("Analysing", """
Outdated and risky options, and how two servers differ.
""", [
        {"title": "What does not do what it seems to?",
         "cmd": "confctl --mysql lint",
         "rc": 1,
         "why": ["`insecure`: `local_infile = 1` lets clients make the server read its "
                 "files.",
                 "`deprecated`: the query cache and `expire_logs_days` are gone in "
                 "MySQL 8.0.",
                 "`overridden`: `max_connections = 151` in my.cnf has no effect.",
                 "`advice`: `bind_address = 0.0.0.0` listens on every address.",
                 "`binlog_do_db` twice is not reported: it is meant to be repeated."]},
        {"title": "Replace the outdated option with its successor",
         "cmd": """confctl --mysql batch -i <<'EOF'
set mysqld.binlog_expire_logs_seconds 'mysqld.expire_logs_days * 86400'
rm mysqld.expire_logs_days
rm mysqld.query_cache_size
set mysqld.local_infile 0
EOF""",
         "why": ["The new value is calculated from the old one before the old one goes: "
                 "10 days → `864000` seconds.",
                 "`batch` writes all four changes, or none when one fails."]},
        {"title": "How does this server differ from a replica?",
         "cmd": """cat > ~/replica.cnf <<'EOF'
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
confctl --mysql diff ~/replica.cnf mysqld""",
         "rc": 1,
         "why": ["`diff` compares settings, not lines: the replica has another order, "
                 "no spaces and one file instead of three, and only four real "
                 "differences show.",
                 "`mysqld` limits the comparison to that group. Exit 1: there are "
                 "differences."]},
    ]),
    ("Automating", """
For configuration management: report changes by exit code, read results as
JSON, and take a change back.
""", [
        {"title": "Changed anything? For Ansible and friends",
         "cmd": "confctl --mysql set mysqld.max_connections 300 -i --changed-exit 10; echo \"exit $?\"",
         "why": ["The value is already 300: nothing is written, and the exit code is 0, "
                 "not 10. A handler that restarts MySQL is not needed."]},
        {"title": "The whole group as JSON",
         "cmd": "confctl --mysql list mysqld -o json | jq -r '.[] | select(.path | test(\"size\")) | \"\\(.path)=\\(.value)\"'",
         "why": ["`-o json` gives path, value, file and line of each setting."]},
        {"title": "What confctl changed",
         "cmd": "confctl --mysql history",
         "why": ["Every write is recorded with time, user and command."]},
        {"title": "Back to the old buffer pool size",
         "cmd": "confctl --mysql undo mysqld.innodb_buffer_pool_size -i",
         "why": ["`undo PATH` takes back the newest change of that one setting. The other "
                 "changes stay.",
                 "With `-i` the undo is written, and recorded in the history as well."]},
    ]),
]
