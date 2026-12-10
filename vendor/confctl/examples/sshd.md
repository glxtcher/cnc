# sshd: the OpenSSH server

`confctl --sshd` reads `/etc/ssh/sshd_config` with the files its `Include`
lines pull in, as sshd does. For sshd **the first value counts**, so a
drop-in included at the top overrides what comes later in the main file.
This is a classic trap on cloud images, and confctl knows about it. Settings
are top-level names (`PermitRootLogin`). `Match` blocks are picked by their
criteria: `Match[User deploy]`.

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Changing](#level-2-changing)
3. [Precise targets](#level-3-precise-targets)
4. [Analysing](#level-4-analysing)
5. [Automating](#level-5-automating)

## The config these examples start from

The files are in [configs/sshd/](configs/sshd/); here they are where the application keeps them.

<details><summary><code>/etc/ssh/sshd_config</code></summary>

```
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
```

</details>

<details><summary><code>/etc/ssh/sshd_config.d/50-cloud-init.conf</code></summary>

```
PasswordAuthentication yes
PermitRootLogin prohibit-password
```

</details>

## Level 1: Reading

Which value counts, and where does it come from?

### 1.1 The value that counts, and its file

```console
$ confctl --sshd get PermitRootLogin
# File: /etc/ssh/sshd_config.d/50-cloud-init.conf
#

prohibit-password
#
# overridden:
#   main:PermitRootLogin = yes
```

- sshd takes the first value it reads. The `Include` at the top reads `50-cloud-init.conf` first, so `prohibit-password` counts, not the `yes` further down in sshd_config.
- `# File:` says where the value that counts is.

### 1.2 Every setting, with its file

```console
$ confctl --sshd list --files
/etc/ssh/sshd_config: Include = /etc/ssh/sshd_config.d/*.conf
/etc/ssh/sshd_config.d/50-cloud-init.conf: PasswordAuthentication = yes
/etc/ssh/sshd_config.d/50-cloud-init.conf: PermitRootLogin = prohibit-password
/etc/ssh/sshd_config: Port = 22
/etc/ssh/sshd_config: Protocol = 2
/etc/ssh/sshd_config: KbdInteractiveAuthentication = no
/etc/ssh/sshd_config: X11Forwarding = yes
/etc/ssh/sshd_config: Ciphers = chacha20-poly1305@openssh.com,aes256-gcm@openssh.com,aes128-cbc
/etc/ssh/sshd_config: AllowUsers = alice bob deploy
/etc/ssh/sshd_config: Subsystem = sftp /usr/lib/openssh/sftp-server
/etc/ssh/sshd_config: Match[User deploy].ForceCommand = /usr/local/bin/deploy-shell
/etc/ssh/sshd_config: Match[User deploy].AllowTcpForwarding = no
/etc/ssh/sshd_config: Match[Address 10.0.0.0/8].PasswordAuthentication = yes
```

- `list` shows the value that counts for each name. The overridden `PermitRootLogin yes` is not listed (level 4 finds it).

### 1.3 A `Match` block, as sshd_config writes it

```console
$ confctl --sshd get -q 'Match[User deploy]'
Match User deploy
    ForceCommand /usr/local/bin/deploy-shell
    AllowTcpForwarding no
```

- `Match[User deploy]` picks the block by its criteria.

### 1.4 One cipher of the list

```console
$ confctl --sshd get -q 'Ciphers[2]'
aes128-cbc
```

- A comma-separated value splits into parts: `[2]` is the third cipher, `[-1]` the last.

## Level 2: Changing

Without `-i` every change only shows its diff.

### 2.1 Change a setting where it counts

```console
$ confctl --sshd set PasswordAuthentication no -i.orig
/etc/ssh/sshd_config.d/50-cloud-init.conf: updated
```

- The value that counts is in `50-cloud-init.conf`, so that file is changed. A change in sshd_config would have no effect.
- `-i.orig` keeps the old file as `50-cloud-init.conf.orig`.

### 2.2 Drop the weak cipher

```console
$ confctl --sshd rm 'Ciphers[-1]' -i
/etc/ssh/sshd_config: updated
```

- `rm` on a part removes one word of the list and keeps the rest.

### 2.3 Allow one more user

```console
$ confctl --sshd set 'AllowUsers[3]' carol -i
/etc/ssh/sshd_config: updated
```

- `AllowUsers` has three words, so `[3]` is one past the end: the word is appended.

### 2.4 A new `Match` block with its settings

```console
$ confctl --sshd set 'Match[Group sftp-only].ChrootDirectory' '%h' -i
/etc/ssh/sshd_config: updated
```

- The block `Match Group sftp-only` does not exist, so it is created, at the end of the file where sshd expects `Match` blocks.

### 2.5 ...and one more setting in it

```console
$ confctl --sshd set 'Match[Group sftp-only].ForceCommand' internal-sftp -i
/etc/ssh/sshd_config: updated
```

- The block exists now, so the setting goes into it.

### 2.6 A typo is caught

```console
$ confctl --sshd set PermitRootLgin no --strict
confctl: 'PermitRootLgin' is a new setting: the config has none of that name and it is no keyword the application knows; did you mean 'PermitRootLogin'? (--strict: nothing changed; --new adds it)
(exit 2)
```

- confctl knows the OpenSSH keywords. A new name that is no keyword gets a warning with the keyword it probably means.
- `--strict` makes that an error, for scripts. `--new` says the new name is meant.

## Level 3: Precise targets

`Match` blocks can be picked by what they contain, and one command can
change all of them.

### 3.1 Which `Match` blocks still allow passwords?

```console
$ confctl --sshd list --paths 'Match[?PasswordAuthentication is true]'
Match[Address 10.0.0.0/8]
```

- `is true` accepts `yes`, `on`, `true` and `1`.

### 3.2 Turn passwords off in every `Match` block that has them

```console
$ confctl --sshd set 'Match[?exists PasswordAuthentication].PasswordAuthentication' no --all -i
/etc/ssh/sshd_config: updated
```

- `[?exists PasswordAuthentication]` keeps the blocks that set it, so no new line is added anywhere else.
- `--all`: change every match.

### 3.3 Only when the config is as expected: `--if`

```console
$ confctl --sshd set X11Forwarding no --if 'X11Forwarding is true and not exists Match[User x11]' -i
/etc/ssh/sshd_config: updated
```

- `--if` runs the change only when the condition holds. Here it holds: X11 forwarding is on, and no `Match User x11` block needs it.

## Level 4: Analysing

`lint` finds the overridden `PermitRootLogin yes`, the outdated `Protocol`
line and more. `test` makes a policy check out of a condition.

### 4.1 What does not do what it seems to?

```console
$ confctl --sshd lint
/etc/ssh/sshd_config:5: deprecated: Protocol = 2: OpenSSH speaks protocol 2 only (since 7.4)
/etc/ssh/sshd_config:7: overridden: PasswordAuthentication = yes: has no effect: PasswordAuthentication = no at /etc/ssh/sshd_config.d/50-cloud-init.conf:1 counts
/etc/ssh/sshd_config:6: overridden: PermitRootLogin = yes: has no effect: PermitRootLogin = prohibit-password at /etc/ssh/sshd_config.d/50-cloud-init.conf:2 counts
(exit 1)
```

- `deprecated`: `Protocol` is gone since OpenSSH 7.4.
- `overridden`: `PermitRootLogin yes` and `PasswordAuthentication yes` in sshd_config have no effect, because the drop-in's values count. A change there would do nothing.
- An overridden value is not reported as `insecure` as well: it is not in effect.

### 4.2 A policy as one condition

```console
$ confctl --sshd test 'PermitRootLogin != yes and PasswordAuthentication is false and Ciphers !~ cbc'
true
```

- Exit 0 when the policy holds, 1 when not: for monitoring or a CI check.
- `!=` and `!~` mean that no value matches.

### 4.3 How is a path read? `explain`

```console
$ confctl --sshd explain 'Match[?ForceCommand =~ sftp].ChrootDirectory'
files read: /etc/ssh/sshd_config, /etc/ssh/sshd_config.d/50-cloud-init.conf
path: Match[?ForceCommand =~ sftp].ChrootDirectory
1. Match[?ForceCommand =~ sftp]
   the 'Match' blocks at the top: those for which 'ForceCommand =~ sftp' holds (in it a name is a setting inside the block, @ the block's argument or the setting's value)
     no  Match[User deploy]  (/etc/ssh/sshd_config:14)
           false  ForceCommand =~ sftp   [ForceCommand = '/usr/local/bin/deploy-shell']
     no  Match[Address 10.0.0.0/8]  (/etc/ssh/sshd_config:18)
           false  ForceCommand =~ sftp   [ForceCommand = (none)]
     yes Match[Group sftp-only]  (/etc/ssh/sshd_config:21)
           true   ForceCommand =~ sftp   [ForceCommand = 'internal-sftp']
   -> 1 match:
      Match[Group sftp-only]  (/etc/ssh/sshd_config:21)
2. ChrootDirectory
   the 'ChrootDirectory' settings or blocks in each of them: every one
   -> 1 match:
      Match[Group sftp-only].ChrootDirectory  (/etc/ssh/sshd_config:22)
```

- Each candidate block with the result of the condition and the values it saw.

### 4.4 What sshd itself makes of it: `--effective`

```console
$ confctl --sshd --effective get MaxAuthTries
# File: sshd -T -f /etc/ssh/sshd_config
#

6
```

- `--effective` asks `sshd -T` and reads its answer, defaults included. `MaxAuthTries` is set nowhere, and 6 is sshd's default.
- This output is from a server with OpenSSH; sshd is not installed where these pages are built.

## Level 5: Automating

A hardening run that writes either everything or nothing, and can be taken back.

### 5.1 Harden in one go: `batch` with a guard

```console
$ confctl --sshd batch -i --changed-exit 10 <<'EOF'
  test 'exists AllowUsers'            # never lock everyone out
  set PermitRootLogin no
  set MaxAuthTries 3
  set ClientAliveInterval 5m
  rm Protocol
  EOF
  echo "exit $?"
/etc/ssh/sshd_config.d/50-cloud-init.conf: updated
/etc/ssh/sshd_config: updated
exit 10
```

- The `test` line stops the batch when it is false, and then nothing is written.
- `--changed-exit 10`: exit 10 when files changed, so a playbook knows to reload sshd.
- With OpenSSH installed, `sshd -t` checks the result once, before the files are kept.

### 5.2 The findings as JSON

```console
$ confctl --sshd lint -o json | jq -r '.[] | "\(.kind)\t\(.path)"'
overridden	PasswordAuthentication
overridden	PermitRootLogin
```

- `-o json` gives kind, path, value, file, line and message for each finding.

### 5.3 The history of one setting

```console
$ confctl --sshd history PermitRootLogin
#8    2026-12-09 10:24:56  root  PermitRootLogin: prohibit-password -> no   (confctl --sshd batch -i --changed-exit 10: set PermitRootLogin no)
```

- `history PATH` lists every change of that setting by confctl: old -> new.

### 5.4 Root logins back as they were: `undo PATH`

```console
$ confctl --sshd undo PermitRootLogin
confctl: undo #8 for PermitRootLogin: no -> prohibit-password  (confctl --sshd batch -i --changed-exit 10, 2026-12-09 10:24:56)
--- a/etc/ssh/sshd_config.d/50-cloud-init.conf
+++ b/etc/ssh/sshd_config.d/50-cloud-init.conf
@@ -1,2 +1,2 @@
 PasswordAuthentication no
-PermitRootLogin no
+PermitRootLogin prohibit-password
confctl: dry run, nothing written (add -i to write)
```

- Without `-i` undo shows the diff: only `PermitRootLogin` goes back. The other changes of the batch stay.
