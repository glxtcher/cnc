TITLE = "pip: pip.conf"

INTRO = """
`confctl --pip` works on `~/.config/pip/pip.conf` (or `~/.pip/pip.conf`). It
is an INI file: `[global]`, `[install]`, `[freeze]`, and the paths are
`global.index-url`, `install.trusted-host`. A value that lists several items
(`extra-index-url`, `trusted-host`) may go on over several indented lines;
each item is a part: `[0]`, `[1]`, and an edit keeps one item per line.
"""

DEFAULTS = {}

FILES = {
    "~/.config/pip/pip.conf": """\
[global]
index-url = http://pypi.internal.example.com/simple
extra-index-url =
    https://pypi.org/simple
    https://download.example.org/whl
timeout = 30

[install]
# hosts whose certificate pip does not check
trusted-host =
    pypi.internal.example.com
    download.example.org
""",
}

LEVELS = [
    ("Reading", """
Values over several lines, and their items.
""", [
        {"title": "Everything",
         "cmd": "confctl --pip list",
         "why": ["A value over several lines is listed on one line, its items separated "
                 "by a blank."]},
        {"title": "The whole value, as pip reads it",
         "cmd": "confctl --pip get -q global.extra-index-url",
         "why": ["`get` prints one item per line, so the output can go into a loop."]},
        {"title": "One item",
         "cmd": "confctl --pip get -q 'global.extra-index-url[1]'",
         "why": ["`[1]` is the second item; `[-1]` would be the last."]},
        {"title": "A section with its comments",
         "cmd": "confctl --pip show install",
         "why": ["`show` prints the lines as they are in the file."]},
    ]),
    ("Checking and fixing", """
`lint` finds the risks; each fix is one command.
""", [
        {"title": "Findings",
         "cmd": "confctl --pip lint",
         "rc": 1,
         "why": ["`insecure`: the index is fetched over `http://`, and `trusted-host` turns "
                 "the certificate check off for two hosts.",
                 "`advice`: with `extra-index-url` pip takes the highest version from any "
                 "index, so a public package with the name of a private one can win."]},
        {"title": "HTTPS for the internal index, only while it is plain HTTP",
         "cmd": "confctl --pip set global.index-url https://pypi.internal.example.com/simple "
                "--if 'global.index-url =~ ^http://' -i",
         "why": ["`--if` makes the command safe to run again: on the second run the "
                 "condition is false and nothing is written (exit 0)."]},
        {"title": "Remove one trusted host",
         "cmd": "confctl --pip rm 'install.trusted-host[0]' -i && confctl --pip show install",
         "why": ["With a certificate the internal host no longer needs `trusted-host`.",
                 "`[0]` is the first item: its line goes, the other item stays on its own "
                 "indented line."]},
        {"title": "Append an index",
         "cmd": "confctl --pip set 'global.extra-index-url[2]' https://mirror.example.com/simple "
                "&& echo \"exit $?\"",
         "why": ["`[N]` with N = the number of items appends one, on a new line like the "
                 "others.",
                 "Without `-i` this is a dry run: the diff is shown, the file stays."]},
        {"title": "Remove the whole setting",
         "cmd": "confctl --pip rm install.trusted-host -i && confctl --pip show install",
         "why": ["`rm` of the setting takes all its lines. The section stays with its "
                 "comment, so a later `set install.trusted-host` goes back in place."]},
        {"title": "A longer timeout, calculated",
         "cmd": "confctl --pip set 'global.timeout *= 2' -i && confctl --pip get -q global.timeout",
         "why": ["`*=` changes the value in place: `30` becomes `60`."]},
    ]),
    ("A project file and a check for CI", """
A project can carry its own pip.conf (`PIP_CONFIG_FILE=./pip.conf`). The
same commands work on it with `--pip FILE`.
""", [
        {"title": "Create the project file in one batch",
         "cmd": """mkdir -p ~/app && confctl --pip ~/app/pip.conf batch -i <<'EOF'
set global.index-url https://pypi.internal.example.com/simple
set global.timeout 15
set install.require-hashes true
EOF""",
         "why": ["The file and its sections are created as needed; the batch is one write."]},
        {"title": "How does it differ from mine?",
         "cmd": "confctl --pip diff ~/app/pip.conf",
         "rc": 1,
         "why": ["`diff` compares settings, not lines: a value only on one side, or "
                 "different on both. Exit 1 when they differ, like `diff(1)`."]},
        {"title": "No plain HTTP anywhere",
         "cmd": "confctl --pip test 'global.index-url =~ ^https:// && global.extra-index-url !~ http://' "
                "&& echo ok",
         "why": ["`test` exits 0 or 1, ready for a CI step.",
                 "`!~` on a value over several lines holds when no item matches."]},
        {"title": "What changed, and taking one change back",
         "cmd": "confctl --pip history && confctl --pip undo global.timeout -i && "
                "confctl --pip get -q global.timeout",
         "why": ["Each write is in the history. `undo PATH` takes back the last change of "
                 "that setting only: the timeout is 30 again, the HTTPS index stays."]},
        {"title": "Lint again",
         "cmd": "confctl --pip lint; echo \"exit $?\"",
         "rc": 0,
         "why": ["The `http://` index and `trusted-host` are gone. The advice about "
                 "`extra-index-url` stays: whether a second index is worth the risk is the "
                 "owner's choice. Any finding, advice too, makes the exit code 1."]},
    ]),
]
