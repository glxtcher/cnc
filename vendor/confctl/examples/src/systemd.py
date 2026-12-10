TITLE = "systemd: units and drop-ins"

INTRO = """
`confctl --systemd UNIT` edits a unit the way systemd intends. It reads the
vendor unit with every drop-in that applies, as `systemctl cat` shows them.
Every change goes into a drop-in below `/etc/systemd/system`, never into the
vendor file, and `systemctl daemon-reload` runs after each write. Paths are
`Section.Key`: `Service.LimitNOFILE`. `Exec*` command lines can be changed
one argument at a time.

Here the unit directories are `/etc/systemd/system` and
`/usr/lib/systemd/system` (`SYSTEMD_UNIT_PATH`). `systemctl` is a no-op
(`CONFCTL_SYSTEMCTL=true`), so the daemon-reload does nothing.
"""

DEFAULTS = {}

FILES = {
    "/usr/lib/systemd/system/varnish.service": """\
[Unit]
Description=Varnish Cache, a high-performance HTTP accelerator
After=network-online.target nss-lookup.target

[Service]
Type=forking
KillMode=mixed
LimitNOFILE=131072
LimitMEMLOCK=85983232
TimeoutStartSec=90
ExecStart=/usr/sbin/varnishd \\
          -a :6081 \\
          -a localhost:8443,PROXY \\
          -p feature=+http2 \\
          -f /etc/varnish/default.vcl \\
          -s malloc,256m
ExecReload=/usr/sbin/varnishreload

[Install]
WantedBy=multi-user.target
""",
    "/etc/systemd/system/varnish.service.d/10-limits.conf": """\
[Service]
LimitNOFILE=65536
""",
}

LEVELS = [
    ("Reading", """
The unit as systemd uses it: vendor file plus drop-ins.
""", [
        {"title": "The whole unit, as `systemctl cat` shows it",
         "cmd": "confctl --systemd varnish get",
         "why": ["A unit name (`varnish` is `varnish.service`) reads the vendor unit and "
                 "every drop-in, each with its `# File:` line."]},
        {"title": "The value that counts",
         "cmd": "confctl --systemd varnish get Service.LimitNOFILE",
         "why": ["The drop-in `10-limits.conf` comes after the unit, so `65536` counts; "
                 "`overridden:` shows the unit's own `131072`."]},
        {"title": "A command line, argument by argument",
         "cmd": "confctl --systemd varnish list Service.ExecStart",
         "why": ["`[0]` is the first `ExecStart` line, the second `[..]` its argument: "
                 "`[0]` the command, then each option with its value.",
                 "The `\\` line breaks are kept when an argument changes."]},
        {"title": "One piece of one argument",
         "cmd": "confctl --systemd varnish get -q 'Service.ExecStart[0][?@ =~ ^-s][1]'",
         "why": ["`[?@ =~ ^-s]` picks the argument that starts with `-s`; `[1]` is the "
                 "second comma-separated piece of its value: the cache size."]},
    ]),
    ("Changing", """
Each change lands in `/etc/systemd/system/varnish.service.d/override.conf`.
""", [
        {"title": "A limit, calculated from the one in effect",
         "cmd": "confctl --systemd varnish set Service.LimitNOFILE 'Service.LimitNOFILE * 4'",
         "why": ["The calculation reads the value that counts (65536 from the drop-in, not "
                 "the unit's 131072), so the result is `262144`.",
                 "Without `-i` the diff shows the new `override.conf`: the vendor unit and "
                 "`10-limits.conf` stay as they are.",
                 "The new drop-in sorts after `10-limits.conf`, so its value counts."]},
        {"title": "A cache size from the machine's memory",
         "cmd": "confctl --systemd varnish set 'Service.ExecStart[0][?@ =~ ^-s][1]' 'sys:mem.installed / 4 + 0m' -i && cat /etc/systemd/system/varnish.service.d/override.conf",
         "why": ["A quarter of the 16 GiB, in `m` as varnishd writes it: `4096m`.",
                 "The first change of a command line copies it into the drop-in, after an "
                 "empty `ExecStart=`. Without that reset systemd would run both lines."]},
        {"title": "One more argument",
         "cmd": "confctl --systemd varnish set 'Service.ExecStart[0][6]' '-T localhost:6082' -i",
         "why": ["The line has 6 arguments (`[0]` to `[5]`), so `[6]` appends one, with "
                 "the same `\\` line break as the others.",
                 "This time the line is already in the drop-in: it is changed there."]},
        {"title": "Remove an option",
         "cmd": "confctl --systemd varnish rm 'Service.ExecStart[0][?@ =~ feature=]' -i",
         "why": ["The argument goes with its line break; the others stay."]},
        {"title": "A drop-in of its own: `UNIT/NAME`",
         "cmd": "confctl --systemd varnish/zz-memory set Service.MemoryMax 'sys:mem.installed * 0.75 + 0M' --if 'sys:mem.installed > 8G' -i",
         "why": ["`varnish/zz-memory` writes to `zz-memory-override.conf`, a file that one "
                 "team or one playbook owns.",
                 "`--if` with a fact: only on machines with more than 8 GiB."]},
    ]),
    ("Analysing", """
The unit after these changes, what no longer has an effect, and a check.
""", [
        {"title": "The unit now",
         "cmd": "confctl --systemd varnish list Service",
         "why": ["`list` shows the values that count, from whichever file they come."]},
        {"title": "What has no effect?",
         "cmd": "confctl --systemd varnish lint",
         "rc": 1,
         "why": ["Each `overridden` line names the value that replaces it.",
                 "The vendor `ExecStart` is overridden too: the drop-in clears it with an "
                 "empty `ExecStart=` and gives its own. That empty line is needed, so it "
                 "is no finding."]},
        {"title": "How is the path read? `explain`",
         "cmd": "confctl --systemd varnish explain 'Service.ExecStart[0][?@ =~ ^-a][-1]'",
         "why": ["`[?@ =~ ^-a]` picks every `-a` argument, and `[-1]` the last piece of each: "
                 "`PROXY` has one, `:6081` has only itself."]},
        {"title": "A check before a deploy",
         "cmd": "confctl --systemd varnish test 'Service.LimitNOFILE >= 65536 and Service.ExecStart[0] =~ \"-s malloc\" and exists Service.MemoryMax'",
         "why": ["`Service.ExecStart[0]` is the whole command line, searched with a "
                 "regular expression."]},
    ]),
    ("Taking it back", """
Every write is in the history, with the drop-ins it touched.
""", [
        {"title": "What changed",
         "cmd": "confctl --systemd varnish history",
         "why": ["The newest change is last. `#N` is the ID for `undo`."]},
        {"title": "The cache size, back as it was",
         "cmd": "confctl --systemd varnish undo 'Service.ExecStart[0][?@ =~ ^-s][1]' -i",
         "why": ["`undo PATH` finds the newest change of that piece and sets the old value "
                 "again: `256m`. The other arguments stay as they are now."]},
        {"title": "Remove the memory limit drop-in",
         "cmd": "confctl --systemd varnish/zz-memory rm Service.MemoryMax -i",
         "why": ["`rm` only removes from drop-ins. `zz-memory-override.conf` is left "
                 "without settings, so it is deleted, and systemd reloads."]},
    ]),
]
