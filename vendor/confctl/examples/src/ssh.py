TITLE = "ssh: the OpenSSH client"

INTRO = """
`confctl --ssh` works on `~/.ssh/config` and the files its `Include` lines
pull in. `Host` blocks are picked by a pattern: `Host[github.com]`. For a
block with several patterns, any one of them works: `Host[gh]` finds
`Host github.com gh`. As in sshd, the first value ssh reads counts.
"""

DEFAULTS = {}

FILES = {
    "~/.ssh/config": """\
Include ~/.ssh/config.d/*

Host github.com gh
    HostName github.com
    User git
    IdentityFile ~/.ssh/id_ed25519

Host bastion
    HostName bastion.example.com
    User ada
    Port 2222
    ForwardAgent yes

Host db-* web-*
    User deploy
    ProxyJump bastion
    StrictHostKeyChecking no

Host legacy-router
    HostName 192.0.2.1
    User root
    KexAlgorithms +diffie-hellman-group14-sha1
    Ciphers +aes128-cbc

Host *
    ServerAliveInterval 30
    AddKeysToAgent yes
""",
    "~/.ssh/config.d/work": """\
Host build
    HostName build.internal.example.com
    User ci
    IdentityFile ~/.ssh/id_work
""",
}

LEVELS = [
    ("Reading", "", [
        {"title": "The hosts, as paths",
         "cmd": "confctl --ssh list --paths",
         "why": ["`--ssh` without a FILE reads `~/.ssh/config` and every file its "
                 "`Include` names.",
                 "A block with several patterns is named by its first one (`Host[github.com]`)."]},
        {"title": "One value of one host",
         "cmd": "confctl --ssh get -q 'Host[gh].User'",
         "why": ["`Host[gh]` finds the block by any of its patterns."]},
        {"title": "Everything about one host, with its file",
         "cmd": "confctl --ssh list 'Host[build]' --files",
         "why": ["`Host build` comes from `config.d/work`, through the `Include`."]},
    ]),
    ("Changing", "", [
        {"title": "A second key for GitHub",
         "cmd": "confctl --ssh set 'Host[github.com].IdentityFile' '~/.ssh/id_ed25519_sk' --add -i",
         "why": ["`--add` keeps the first `IdentityFile` and adds another one: ssh tries "
                 "both, in that order."]},
        {"title": "A new host, created with its block",
         "cmd": "confctl --ssh set 'Host[backup].HostName' backup.example.com -i",
         "why": ["A missing `Host backup` block is created before `Host *`, so the "
                 "catch-all stays last, as ssh needs it."]},
        {"title": "Settings for every host of a kind",
         "cmd": "confctl --ssh set 'Host[?User == deploy].IdentityFile' '~/.ssh/id_deploy' --all -i",
         "why": ["`[?User == deploy]` picks the blocks by a setting inside them.",
                 "`--all` because more than one block could match."]},
        {"title": "Remove a host",
         "cmd": "confctl --ssh rm 'Host[legacy-router]'",
         "why": ["A dry run: the diff shows what would go. Without `-i` nothing is "
                 "written.",
                 "The whole block goes; comment lines directly above it would go too."]},
    ]),
    ("Analysing", "", [
        {"title": "Settings that weaken security",
         "cmd": "confctl --ssh lint",
         "rc": 1,
         "why": ["The weak key exchange and cipher of the old router are `insecure`, even "
                 "when added with `+`.",
                 "`StrictHostKeyChecking no` lets a man in the middle go unnoticed. "
                 "`accept-new` is the safe middle way."]},
        {"title": "Fix that for every host at once",
         "cmd": "confctl --ssh set 'Host[?StrictHostKeyChecking == no].StrictHostKeyChecking' accept-new --all -i",
         "why": ["The condition finds the blocks with the bad value, and `--all` changes "
                 "it in each."]},
        {"title": "Is the agent forwarded anywhere?",
         "cmd": "confctl --ssh test 'Host.ForwardAgent is true'",
         "why": ["`Host.ForwardAgent` looks into every Host block; the test holds when any "
                 "of them forwards the agent (`any` is the default; `all` is possible)."]},
    ]),
    ("Formatting and scripting", "", [
        {"title": "Two-space indentation, without aligned values",
         "cmd": "confctl --ssh fmt --indent 2 --no-align",
         "why": ["`fmt` rewrites every file of the config in one style; here a dry run.",
                 "`--indent 2`: two spaces per level; `--no-align`: one space between "
                 "name and value."]},
        {"title": "Hosts and users for a script",
         "cmd": "confctl --ssh list 'Host.User' -o json | jq -r '.[] | .path + \" -> \" + .value'",
         "why": ["`-o json` gives each match with path, value, file and line."]},
    ]),
]
