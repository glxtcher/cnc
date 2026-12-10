TITLE = "sshd: the OpenSSH server"

INTRO = """
`confctl --sshd` reads `/etc/ssh/sshd_config` with the files its `Include`
lines pull in, as sshd does. For sshd **the first value counts**, so a
drop-in included at the top overrides what comes later in the main file.
This is a classic trap on cloud images, and confctl knows about it. Settings
are top-level names (`PermitRootLogin`). `Match` blocks are picked by their
criteria: `Match[User deploy]`.
"""

DEFAULTS = {"sshd": "/etc/ssh/sshd_config"}

FILES = {
    "/etc/ssh/sshd_config": """\
# See sshd_config(5)
Include /etc/ssh/sshd_config.d/*.conf

Port 22
Protocol 2
PermitRootLogin yes
PasswordAuthentication yes
KbdInteractiveAuthentication no
X11Forwarding yes
Ciphers chacha20-poly1305@openssh.com,aes256-gcm@openssh.com,aes128-cbc
AllowUsers alice bob deploy
Subsystem sftp /usr/lib/openssh/sftp-server

Match User deploy
    ForceCommand /usr/local/bin/deploy-shell
    AllowTcpForwarding no

Match Address 10.0.0.0/8
    PasswordAuthentication yes
""",
    "/etc/ssh/sshd_config.d/50-cloud-init.conf": """\
PasswordAuthentication yes
PermitRootLogin prohibit-password
""",
}

LEVELS = [
    ("Reading", """
Which value counts, and where does it come from?
""", [
        {"title": "The value that counts, and its file",
         "cmd": "confctl --sshd get PermitRootLogin",
         "why": ["sshd takes the first value it reads. The `Include` at the top reads "
                 "`50-cloud-init.conf` first, so `prohibit-password` counts, not the `yes` "
                 "further down in sshd_config.",
                 "`# File:` says where the value that counts is."]},
        {"title": "Every setting, with its file",
         "cmd": "confctl --sshd list --files",
         "why": ["`list` shows the value that counts for each name. The overridden "
                 "`PermitRootLogin yes` is not listed (level 4 finds it)."]},
        {"title": "A `Match` block, as sshd_config writes it",
         "cmd": "confctl --sshd get -q 'Match[User deploy]'",
         "why": ["`Match[User deploy]` picks the block by its criteria."]},
        {"title": "One cipher of the list",
         "cmd": "confctl --sshd get -q 'Ciphers[2]'",
         "why": ["A comma-separated value splits into parts: `[2]` is the third cipher, "
                 "`[-1]` the last."]},
    ]),
    ("Changing", """
Without `-i` every change only shows its diff.
""", [
        {"title": "Change a setting where it counts",
         "cmd": "confctl --sshd set PasswordAuthentication no -i.orig",
         "why": ["The value that counts is in `50-cloud-init.conf`, so that file is "
                 "changed. A change in sshd_config would have no effect.",
                 "`-i.orig` keeps the old file as `50-cloud-init.conf.orig`."]},
        {"title": "Drop the weak cipher",
         "cmd": "confctl --sshd rm 'Ciphers[-1]' -i",
         "why": ["`rm` on a part removes one word of the list and keeps the rest."]},
        {"title": "Allow one more user",
         "cmd": "confctl --sshd set 'AllowUsers[3]' carol -i",
         "why": ["`AllowUsers` has three words, so `[3]` is one past the end: the word is "
                 "appended."]},
        {"title": "A new `Match` block with its settings",
         "cmd": "confctl --sshd set 'Match[Group sftp-only].ChrootDirectory' '%h' -i",
         "why": ["The block `Match Group sftp-only` does not exist, so it is created, at the "
                 "end of the file where sshd expects `Match` blocks."]},
        {"title": "...and one more setting in it",
         "cmd": "confctl --sshd set 'Match[Group sftp-only].ForceCommand' internal-sftp -i",
         "why": ["The block exists now, so the setting goes into it."]},
        {"title": "A typo is caught",
         "cmd": "confctl --sshd set PermitRootLgin no --strict",
         "rc": 2,
         "why": ["confctl knows the OpenSSH keywords. A new name that is no keyword gets "
                 "a warning with the keyword it probably means.",
                 "`--strict` makes that an error, for scripts. `--new` says the new name "
                 "is meant."]},
    ]),
    ("Precise targets", """
`Match` blocks can be picked by what they contain, and one command can
change all of them.
""", [
        {"title": "Which `Match` blocks still allow passwords?",
         "cmd": "confctl --sshd list --paths 'Match[?PasswordAuthentication is true]'",
         "why": ["`is true` accepts `yes`, `on`, `true` and `1`."]},
        {"title": "Turn passwords off in every `Match` block that has them",
         "cmd": "confctl --sshd set 'Match[?exists PasswordAuthentication].PasswordAuthentication' no --all -i",
         "why": ["`[?exists PasswordAuthentication]` keeps the blocks that set it, so no "
                 "new line is added anywhere else.",
                 "`--all`: change every match."]},
        {"title": "Only when the config is as expected: `--if`",
         "cmd": "confctl --sshd set X11Forwarding no --if 'X11Forwarding is true and not exists Match[User x11]' -i",
         "why": ["`--if` runs the change only when the condition holds. Here it holds: X11 "
                 "forwarding is on, and no `Match User x11` block needs it."]},
    ]),
    ("Analysing", """
`lint` finds the overridden `PermitRootLogin yes`, the outdated `Protocol`
line and more. `test` makes a policy check out of a condition.
""", [
        {"title": "What does not do what it seems to?",
         "cmd": "confctl --sshd lint",
         "rc": 1,
         "why": ["`deprecated`: `Protocol` is gone since OpenSSH 7.4.",
                 "`overridden`: `PermitRootLogin yes` and `PasswordAuthentication yes` in "
                 "sshd_config have no effect, because the drop-in's values count. A change "
                 "there would do nothing.",
                 "An overridden value is not reported as `insecure` as well: it is not in "
                 "effect."]},
        {"title": "A policy as one condition",
         "cmd": "confctl --sshd test 'PermitRootLogin != yes and PasswordAuthentication is false and Ciphers !~ cbc'",
         "why": ["Exit 0 when the policy holds, 1 when not: for monitoring or a CI check.",
                 "`!=` and `!~` mean that no value matches."]},
        {"title": "How is a path read? `explain`",
         "cmd": "confctl --sshd explain 'Match[?ForceCommand =~ sftp].ChrootDirectory'",
         "why": ["Each candidate block with the result of the condition and the values "
                 "it saw."]},
        {"title": "What sshd itself makes of it: `--effective`",
         "cmd": "confctl --sshd --effective get MaxAuthTries",
         "out": "# File: sshd -T -f /etc/ssh/sshd_config\n#\n\n6",
         "why": ["`--effective` asks `sshd -T` and reads its answer, defaults included. "
                 "`MaxAuthTries` is set nowhere, and 6 is sshd's default.",
                 "This output is from a server with OpenSSH; sshd is not installed where "
                 "these pages are built."]},
    ]),
    ("Automating", """
A hardening run that writes either everything or nothing, and can be taken back.
""", [
        {"title": "Harden in one go: `batch` with a guard",
         "cmd": """confctl --sshd batch -i --changed-exit 10 <<'EOF'
test 'exists AllowUsers'            # never lock everyone out
set PermitRootLogin no
set MaxAuthTries 3
set ClientAliveInterval 5m
rm Protocol
EOF
echo "exit $?"
""",
         "why": ["The `test` line stops the batch when it is false, and then nothing is "
                 "written.",
                 "`--changed-exit 10`: exit 10 when files changed, so a playbook knows to "
                 "reload sshd.",
                 "With OpenSSH installed, `sshd -t` checks the result once, before the "
                 "files are kept."]},
        {"title": "The findings as JSON",
         "cmd": "confctl --sshd lint -o json | jq -r '.[] | \"\\(.kind)\\t\\(.path)\"'",
         "why": ["`-o json` gives kind, path, value, file, line and message for each "
                 "finding."]},
        {"title": "The history of one setting",
         "cmd": "confctl --sshd history PermitRootLogin",
         "why": ["`history PATH` lists every change of that setting by confctl: "
                 "old -> new."]},
        {"title": "Root logins back as they were: `undo PATH`",
         "cmd": "confctl --sshd undo PermitRootLogin",
         "why": ["Without `-i` undo shows the diff: only `PermitRootLogin` goes back. "
                 "The other changes of the batch stay."]},
    ]),
]
