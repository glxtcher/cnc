"""examples/README.md: the pages, and where each option is shown.
build.py turns "page N.M" into a link to that step and fails when the step
is gone, so the index cannot point at nothing."""

INTRO = """
# confctl by example

One page per application. Each page starts from a realistic config (shown at
the top, and in [configs/](configs/)), then goes in levels from reading to
changing, checking and automating. Each command really ran: the output under
it is what confctl printed, and every command sees what the ones before it
changed.

The pages are built by `python3 examples/build.py`, and the tests run
`python3 examples/build.py --check`, so a page cannot drift from what
confctl does. The configs use example names and addresses only
(`example.com`, `192.0.2.0/24`).
"""

PAGES = [
    ("nginx", "every option once: paths, parts, conditions, calculations, `lint`, `diff`, "
              "`batch`, JSON, history and undo. Start here."),
    ("sshd", "`Match` blocks, the value that counts, `--effective`, hardening in one batch"),
    ("ssh", "`Host` blocks, keys per host, settings for every host of a kind, layout"),
    ("mysql", "option groups across files, sizes from the machine, `explain`, "
              "`--changed-exit`"),
    ("php", "php.ini with its conf.d, commented defaults, `--effective`, CLI against FPM"),
    ("systemd", "units and drop-ins, `ExecStart` argument by argument, resets"),
    ("git", "subsections (`remote[origin]`), quoting in aliases, `--unless`"),
    ("redis", "repeated keywords (`save`), renamed commands, undo order"),
    ("haproxy", "sections with names, `server` lines, conditions on words"),
    ("varnish", "VCL backends, probes and ACLs"),
    ("docker", "daemon.json: types, arrays of objects, one-line layout"),
    ("elasticsearch", "flat and nested YAML keys, lists, OpenSearch"),
    ("gitlab", "gitlab.rb: Ruby settings, arrays, heredocs kept, `ruby -c`, lint"),
    ("npm", "keys with `@` `:` `/`, tokens masked in `lint`, file modes"),
    ("pip", "values over several lines, items by index, a project file"),
    ("shadow", "`/.etc` over `/etc`: `{{ }}` commands, `shadow apply`, one config, "
               "`edit` with a stop before saving, `shadow enable`"),
    ("formats", "any file: `--yaml` (compose), `--json`, `--ini` (supervisord), "
                "`--directives` (chrony)"),
]

# (what, [steps]): a step is "page N.M"
FEATURES = [
    ("Reading", [
        ("`get`: one value, the one that counts", ["nginx 1.1", "sshd 1.1", "mysql 1.1"]),
        ("`get -q`: the bare value for a script", ["pip 1.3", "formats 1.2"]),
        ("`list`: every setting as `path = value`", ["docker 1.1", "formats 2.1"]),
        ("`list --files`: with the file of each setting", ["nginx 1.3", "mysql 1.2"]),
        ("`list --paths`: an outline of the blocks", ["nginx 1.2", "ssh 1.1"]),
        ("`grep`: search names and values in every file", ["nginx 1.6", "nginx 1.7"]),
        ("a block as it is written: `get` of a block", ["nginx 1.4", "sshd 1.3",
                                                         "varnish 1.4"]),
        ("`show`: the lines of a block or setting", ["pip 1.4", "formats 1.4", "git 2.3"]),
        ("`--effective`: what the program itself reads", ["sshd 4.4", "php 3.5"]),
        ("`explain`: how a path or a calculation is read", ["nginx 4.2", "mysql 2.5",
                                                            "haproxy 3.3"]),
    ]),
    ("Paths", [
        ("`block[name]`: a block by its name", ["nginx 1.3", "git 1.2", "haproxy 1.2"]),
        ("`name[N]`: one word or item of a value", ["nginx 1.5", "sshd 1.4", "pip 1.3"]),
        ("`[?EXPR]`: blocks or values by a condition", ["nginx 3.1", "haproxy 1.4",
                                                        "sshd 3.1"]),
        ("`[sel][?EXPR]`: by the block around it", ["nginx 3.2"]),
        ("command lines: argument by argument", ["systemd 1.3", "systemd 1.4"]),
        ("keys with dots, `@`, `:` or blanks", ["php 1.3", "npm 1.2", "git 1.4"]),
    ]),
    ("Changing", [
        ("`set` without `-i`: the diff only", ["nginx 2.1", "pip 2.4"]),
        ("`-i` with a backup", ["nginx 2.2"]),
        ("a new block with every block it needs", ["nginx 2.4", "git 2.2", "formats 3.4"]),
        ("`--add`: one more line or list item", ["nginx 2.3", "elasticsearch 3.2",
                                                 "formats 4.4"]),
        ("`name[count]`: append a word or item", ["pip 2.4", "formats 1.3", "nginx 2.8"]),
        ("`--all`: every match at once", ["nginx 2.5", "sshd 3.2", "haproxy 2.5"]),
        ("`rm`: a value, a word, a block", ["nginx 2.6", "sshd 2.2", "pip 2.3"]),
        ("`mod`: show, or set when given a value", ["nginx 2.7"]),
        ("a commented-out default set in place", ["php 2.1"]),
        ("a drop-in of its own", ["systemd 2.5"]),
    ]),
    ("Values", [
        ("calculations: `*= 2`, `+ 0M`, units", ["nginx 3.7", "mysql 2.3", "formats 1.6"]),
        ("from another setting", ["nginx 3.5", "varnish 2.2"]),
        ("from the machine: `sys:mem`, `sys:nproc`", ["nginx 3.6", "mysql 2.2",
                                                      "formats 3.2"]),
        ("types in JSON: number, string, boolean", ["docker 2.2", "formats 2.4"]),
    ]),
    ("Conditions", [
        ("`--if` / `--unless`: only in a known state", ["nginx 3.4", "mysql 3.2",
                                                         "pip 2.2"]),
        ("`--if` with facts of the machine", ["mysql 3.1", "formats 3.2"]),
        ("`test`: a yes/no answer for CI", ["nginx 4.1", "sshd 4.2", "redis 3.2",
                                            "formats 1.7"]),
    ]),
    ("Checking", [
        ("`lint`: insecure, outdated, no effect", ["nginx 4.3", "sshd 4.1", "pip 2.1",
                                                   "npm 2.1"]),
        ("`diff OTHER`: two configs, setting by setting", ["nginx 4.4", "mysql 4.3",
                                                           "pip 3.2"]),
        ("`diff -`: against a config on stdin", ["docker 3.2", "formats 2.6"]),
        ("`fmt --check`: in a consistent style?", ["haproxy 3.4", "php 4.2"]),
        ("`nginx -t` and friends guard every write", ["nginx 4.5"]),
        ("`--strict`: a name the config does not know", ["sshd 2.6"]),
    ]),
    ("Automating", [
        ("`batch`: several changes, one write", ["nginx 5.1", "php 4.1", "formats 1.5"]),
        ("`batch` without `-i`: one diff for all", ["formats 2.2"]),
        ("`--changed-exit`: did anything change?", ["nginx 5.2", "mysql 5.1", "npm 2.4"]),
        ("`-o json`: output for scripts", ["nginx 5.3", "sshd 5.2", "varnish 3.2"]),
    ]),
    ("History", [
        ("`history`: what confctl changed", ["nginx 5.4", "docker 4.1", "formats 4.5"]),
        ("`history PATH`: one setting", ["nginx 5.5", "haproxy 4.1"]),
        ("`history ID`: one change with its diff", ["docker 4.2", "redis 4.2"]),
        ("`undo PATH`: one setting back", ["sshd 5.4", "mysql 5.4", "formats 4.6"]),
        ("`undo`: the newest change, a batch, in order", ["redis 4.4", "php 4.4"]),
    ]),
    ("The shadow tree `/.etc`", [
        ("`shadow list`, `shadow status`: the files and their drift", ["shadow 1.1",
                                                                      "shadow 1.2"]),
        ("`shadow apply`: `{{ rm }}`, `{{ set [1] 30 }}`, `{{ sys:nproc }}`",
         ["shadow 1.3", "shadow 1.4", "shadow 1.5"]),
        ("`get` and `set` on both trees as one config", ["shadow 2.1", "shadow 2.2"]),
        ("`rm` writes `{{ rm }}` into the shadow", ["shadow 2.3", "shadow 2.4"]),
        ("`set --template`: a value worked out on each apply", ["shadow 2.5"]),
        ("`/etc/...` alone: a warning, `lint` reports drift", ["shadow 3.1", "shadow 3.2"]),
        ("`/.etc/...` alone: a setting no longer pinned", ["shadow 3.4"]),
        ("`edit`: the shadow, as a copy, both diffs before saving", ["shadow 4.1"]),
        ("`shadow enable`: applied when it changes and at boot", ["shadow 4.2", "shadow 4.3"]),
    ]),
]
