TITLE = "redis: redis.conf"

INTRO = """
`confctl --redis` reads `/etc/redis/redis.conf` and the files its `include`
lines name. Each line is `keyword arguments`. A keyword that appears several
times, such as `save` or `rename-command`, is picked by an argument:
`rename-command[FLUSHALL]`, or by its position: `save[0]`. A number in
quotes is an argument, not a position: `save["900"]`. As in Redis, the last
value counts.
The file may hold passwords, so confctl writes it readable by its owner only.
"""

DEFAULTS = {"redis": "/etc/redis/redis.conf"}

FILES = {
    "/etc/redis/redis.conf": """\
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
""",
    "/etc/redis/local.conf": """\
# local overrides
bind 0.0.0.0
protected-mode no
maxmemory-policy allkeys-lru
""",
}

LEVELS = [
    ("Reading", """
The values that count, and the repeated keywords.
""", [
        {"title": "Where does Redis listen?",
         "cmd": "confctl --redis get bind",
         "why": ["`local.conf` is included at the end, so its `bind 0.0.0.0` counts."]},
        {"title": "All snapshot rules",
         "cmd": "confctl --redis list save",
         "why": ["`save` is repeated: each line is one rule, named by its first "
                 "argument, the seconds."]},
        {"title": "One rule, by its first argument",
         "cmd": "confctl --redis get -q 'save[\"300\"][1]'",
         "why": ["`save[\"300\"]` is the line `save 300 10`; `[1]` its second word.",
                 "Without the quotes `save[300]` would mean the 301st `save` line."]},
        {"title": "The memory limit in megabytes",
         "cmd": "confctl --redis get 'maxmemory + 0mb'",
         "why": ["`gb`, `mb` and `kb` are sizes; `+ 0mb` writes the result in `mb`."]},
    ]),
    ("Changing", """
Sizes from the machine, single words of a line, and settings that belong together.
""", [
        {"title": "Memory from the machine",
         "cmd": "confctl --redis set maxmemory 'sys:mem.installed / 2 + 0mb' --if 'sys:mem.installed > 8G' -i",
         "why": ["Half of the 16 GiB, as Redis writes it: `8192mb`."]},
        {"title": "A snapshot rule changed in place",
         "cmd": "confctl --redis set 'save[\"60\"][1]' 5000 -i",
         "why": ["Only the second word of `save 60 10000` changes."]},
        {"title": "One more rule",
         "cmd": "confctl --redis set save '30 100000' --add -i",
         "why": ["`--add` adds a line after the other `save` lines."]},
        {"title": "Turn on the append-only file, with its settings",
         "cmd": """confctl --redis batch -i <<'EOF'
set appendonly yes
set appendfsync everysec
set auto-aof-rewrite-percentage 100
EOF""",
         "why": ["New keywords go after the last setting of the main file, before the "
                 "`include`, so that the included file can still override them."]},
    ]),
    ("Analysing", """
Who can reach this Redis, and fixing it where the value counts.
""", [
        {"title": "Who can reach it?",
         "cmd": "confctl --redis lint",
         "rc": 1,
         "why": ["`advice`: `protected-mode no` with `bind 0.0.0.0` and no password: anyone "
                 "who reaches the port has every right.",
                 "`overridden`: the `bind`, `protected-mode` and `maxmemory-policy` of "
                 "redis.conf have no effect."]},
        {"title": "A policy as one test",
         "cmd": "confctl --redis test 'protected-mode is true or exists requirepass'",
         "rc": 1,
         "why": ["Exit 1: neither holds. A monitoring check can run exactly this."]},
        {"title": "Lock it down where the override is",
         "cmd": "confctl --redis set protected-mode yes -i && confctl --redis set bind '127.0.0.1 -::1' -i",
         "why": ["Both values count in `local.conf`, so they are changed there; "
                 "redis.conf is not touched."]},
        {"title": "Disable one more command",
         "cmd": "confctl --redis set 'rename-command[KEYS]' 'KEYS \"\"' -i",
         "why": ["`rename-command[KEYS]` does not exist yet: a new line is added next to "
                 "the other `rename-command` lines.",
                 "The VALUE is the whole argument list, here the command and an empty "
                 "name."]},
    ]),
    ("Automating", """
The history of the changes, and taking them back in order.
""", [
        {"title": "The changes so far",
         "cmd": "confctl --redis history",
         "why": ["`#N` is the ID for `undo` and `history ID`."]},
        {"title": "One change in detail",
         "cmd": "confctl --redis history 5",
         "why": ["With an ID, `history` shows that change in full: the command, and the "
                 "diff of each file it changed."]},
        {"title": "Take the batch back? Not yet",
         "cmd": "confctl --redis undo 4 -i",
         "rc": 2,
         "why": ["`undo ID` puts the files back as they were before that change. A newer "
                 "change of the same file would be lost, so undo refuses and names it.",
                 "The files as they were are kept in the history directory."]},
        {"title": "The newest change first",
         "cmd": "confctl --redis undo -i",
         "why": ["`undo` without ID takes back the newest change: #7, the `rename-command` "
                 "line."]},
        {"title": "...now the batch",
         "cmd": "confctl --redis undo 4 -i",
         "why": ["redis.conf is as #4 left it again, so its undo can go ahead. #5 and #6 "
                 "changed only local.conf and stay."]},
    ]),
]
