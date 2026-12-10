TITLE = "git: ~/.gitconfig"

INTRO = """
`confctl --git` reads `~/.gitconfig` and the files its `[include] path`
lines pull in. Subsections work both ways: `remote[origin].url` and git's
own `remote.origin.url` are the same path. Values that git allows several
times (`fetch`, `pushurl`, `url.*.insteadOf`) are kept as a list.
"""

DEFAULTS = {}

FILES = {
    "~/.gitconfig": """\
[user]
\tname = Ada Example
\temail = ada@example.com
[core]
\teditor = vim
\tautocrlf = input
[init]
\tdefaultBranch = main
[alias]
\tst = status -sb
\tlg = log --oneline --graph --decorate
[remote "origin"]
\turl = git@git.example.com:ada/notes.git
\tfetch = +refs/heads/*:refs/remotes/origin/*
[http "https://legacy.example.org/"]
\tsslVerify = false
[include]
\tpath = ~/.config/git/work.inc
""",
    "~/.config/git/work.inc": """\
# work settings, included at the end: they win
[user]
\temail = ada@work.example.com
[url "git@git.example.com:"]
\tinsteadOf = https://git.example.com/
""",
}

LEVELS = [
    ("Reading", """
Which value git uses, and two ways to name a subsection.
""", [
        {"title": "Which e-mail address do commits get?",
         "cmd": "confctl --git get user.email",
         "why": ["The `[include]` comes last, so the work address counts, as with "
                 "`git config user.email`."]},
        {"title": "A subsection, two ways",
         "cmd": "confctl --git get -q 'remote[origin].url' && confctl --git get -q remote.origin.url",
         "why": ["`remote[origin]` is confctl's selector syntax, `remote.origin` git's "
                 "own; both find `[remote \"origin\"]`."]},
        {"title": "Every alias",
         "cmd": "confctl --git list alias",
         "why": ["`list` prints `path = value`; the lines can be pasted into `set`."]},
        {"title": "A subsection with dots and slashes",
         "cmd": "confctl --git list --paths 'http'",
         "why": ["`--paths` lists the blocks; a subsection name in `[..]` may hold any "
                 "character but `]`."]},
    ]),
    ("Changing", """
Lists of values, new subsections, quoting, and changes only where needed.
""", [
        {"title": "A second fetch refspec",
         "cmd": "confctl --git set remote.origin.fetch '+refs/pull/*/head:refs/remotes/origin/pr/*' --add -i",
         "why": ["`--add` keeps the first `fetch` line and adds one, as "
                 "`git config --add` does."]},
        {"title": "A new remote, created with its subsection",
         "cmd": "confctl --git set 'remote[backup].url' /srv/backup/notes.git -i",
         "why": ["The `[remote \"backup\"]` section is created at the end of the file."]},
        {"title": "An alias that holds quotes and a `;`",
         "cmd": "confctl --git set alias.last \"log -1 HEAD --format='%h %s'; echo\" -i && confctl --git show alias.last",
         "why": ["git needs the value in double quotes, because of the `;`. confctl adds "
                 "them, and `get` gives the value back as git reads it.",
                 "`show` prints the line as it is in the file."]},
        {"title": "Only where the setting is missing: `--unless`",
         "cmd": "confctl --git set pull.rebase true --unless 'exists pull.rebase' -i",
         "why": ["A setting that a person may have chosen on purpose is only added, never "
                 "replaced."]},
    ]),
    ("Analysing", """
Risky settings, and how two configs differ.
""", [
        {"title": "TLS checks turned off?",
         "cmd": "confctl --git lint",
         "rc": 1,
         "why": ["`insecure`: with `sslVerify = false` git does not check the server's "
                 "certificate.",
                 "`overridden`: the private `user.email` has no effect: the included work "
                 "address counts."]},
        {"title": "Turn the check on where it is off",
         "cmd": "confctl --git rm 'http[?sslVerify is false]' -i",
         "why": ["`[?sslVerify is false]` picks the subsection by its content; `rm` "
                 "removes the whole block."]},
        {"title": "Compare with a colleague's config",
         "cmd": """cat > ~/colleague.gitconfig <<'EOF'
[user]
	name = Bob Example
	email = bob@work.example.com
[core]
	editor = nano
	autocrlf = input
[pull]
	rebase = true
EOF
confctl --git diff ~/colleague.gitconfig core""",
         "rc": 1,
         "why": ["`diff` compares settings, here only those of `[core]`."]},
    ]),
    ("Formatting and automating", """
Style, JSON for scripts, and a change taken back.
""", [
        {"title": "In git's own style",
         "cmd": "confctl --git fmt --no-include",
         "why": ["`fmt` keeps git's tab, aligns the values of each section and puts a "
                 "blank line between sections.",
                 "`--no-include` leaves the included file alone."]},
        {"title": "Settings for a script",
         "cmd": "confctl --git list -o json | jq -r '.[] | select(.file | endswith(\"work.inc\")) | .path'",
         "why": ["Each setting with its file: here the ones the work file sets."]},
        {"title": "Take back the new remote",
         "cmd": "confctl --git undo 'remote[backup].url' -i",
         "why": ["The newest change of that one setting is undone; the other changes "
                 "stay.",
                 "The block it was in stays, now empty. `rm 'remote[backup]'` removes it, "
                 "or `undo` without PATH takes back a whole command."]},
    ]),
]
