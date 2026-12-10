# ssh: the OpenSSH client

`confctl --ssh` works on `~/.ssh/config` and the files its `Include` lines
pull in. `Host` blocks are picked by a pattern: `Host[github.com]`. For a
block with several patterns, any one of them works: `Host[gh]` finds
`Host github.com gh`. As in sshd, the first value ssh reads counts.

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Changing](#level-2-changing)
3. [Analysing](#level-3-analysing)
4. [Formatting and scripting](#level-4-formatting-and-scripting)

## The config these examples start from

The files are in [configs/ssh/](configs/ssh/); here they are where the application keeps them.

<details><summary><code>~/.ssh/config</code></summary>

```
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
```

</details>

<details><summary><code>~/.ssh/config.d/work</code></summary>

```
Host build
    HostName build.internal.example.com
    User ci
    IdentityFile ~/.ssh/id_work
```

</details>

## Level 1: Reading

### 1.1 The hosts, as paths

```console
$ confctl --ssh list --paths
Host[build]
Host[github.com]
Host[bastion]
Host[db-*]
Host[legacy-router]
Host[*]
```

- `--ssh` without a FILE reads `~/.ssh/config` and every file its `Include` names.
- A block with several patterns is named by its first one (`Host[github.com]`).

### 1.2 One value of one host

```console
$ confctl --ssh get -q 'Host[gh].User'
git
```

- `Host[gh]` finds the block by any of its patterns.

### 1.3 Everything about one host, with its file

```console
$ confctl --ssh list 'Host[build]' --files
.ssh/config.d/work: Host[build].HostName = build.internal.example.com
.ssh/config.d/work: Host[build].User = ci
.ssh/config.d/work: Host[build].IdentityFile = ~/.ssh/id_work
```

- `Host build` comes from `config.d/work`, through the `Include`.

## Level 2: Changing

### 2.1 A second key for GitHub

```console
$ confctl --ssh set 'Host[github.com].IdentityFile' '~/.ssh/id_ed25519_sk' --add -i
.ssh/config: updated
```

- `--add` keeps the first `IdentityFile` and adds another one: ssh tries both, in that order.

### 2.2 A new host, created with its block

```console
$ confctl --ssh set 'Host[backup].HostName' backup.example.com -i
.ssh/config: updated
```

- A missing `Host backup` block is created before `Host *`, so the catch-all stays last, as ssh needs it.

### 2.3 Settings for every host of a kind

```console
$ confctl --ssh set 'Host[?User == deploy].IdentityFile' '~/.ssh/id_deploy' --all -i
.ssh/config: updated
```

- `[?User == deploy]` picks the blocks by a setting inside them.
- `--all` because more than one block could match.

### 2.4 Remove a host

```console
$ confctl --ssh rm 'Host[legacy-router]'
--- a/.ssh/config
+++ b/.ssh/config
@@ -18,12 +18,6 @@
     StrictHostKeyChecking no
     IdentityFile ~/.ssh/id_deploy
 
-Host legacy-router
-    HostName 192.0.2.1
-    User root
-    KexAlgorithms +diffie-hellman-group14-sha1
-    Ciphers +aes128-cbc
-
 Host backup
     HostName backup.example.com
 
confctl: dry run, nothing written (add -i to write)
```

- A dry run: the diff shows what would go. Without `-i` nothing is written.
- The whole block goes; comment lines directly above it would go too.

## Level 3: Analysing

### 3.1 Settings that weaken security

```console
$ confctl --ssh lint
.ssh/config:18: insecure: Host[db-*].StrictHostKeyChecking = no: host keys are not checked: a man in the middle goes unnoticed (accept-new is safer)
.ssh/config:24: insecure: Host[legacy-router].KexAlgorithms = +diffie-hellman-group14-sha1: weak key exchange (SHA-1): use the defaults
.ssh/config:25: insecure: Host[legacy-router].Ciphers = +aes128-cbc: weak ciphers (RC4, CBC modes): use the defaults or chacha20-poly1305 / aes-gcm / aes-ctr
.ssh/config:13: advice: Host[bastion].ForwardAgent = yes: the remote host can use your keys while you are logged in (ProxyJump is safer)
(exit 1)
```

- The weak key exchange and cipher of the old router are `insecure`, even when added with `+`.
- `StrictHostKeyChecking no` lets a man in the middle go unnoticed. `accept-new` is the safe middle way.

### 3.2 Fix that for every host at once

```console
$ confctl --ssh set 'Host[?StrictHostKeyChecking == no].StrictHostKeyChecking' accept-new --all -i
.ssh/config: updated
```

- The condition finds the blocks with the bad value, and `--all` changes it in each.

### 3.3 Is the agent forwarded anywhere?

```console
$ confctl --ssh test 'Host.ForwardAgent is true'
true
```

- `Host.ForwardAgent` looks into every Host block; the test holds when any of them forwards the agent (`any` is the default; `all` is possible).

## Level 4: Formatting and scripting

### 4.1 Two-space indentation, without aligned values

```console
$ confctl --ssh fmt --indent 2 --no-align
--- a/.ssh/config
+++ b/.ssh/config
@@ -1,32 +1,32 @@
 Include ~/.ssh/config.d/*
 
 Host github.com gh
-    HostName github.com
-    User git
-    IdentityFile ~/.ssh/id_ed25519
-    IdentityFile ~/.ssh/id_ed25519_sk
+  HostName github.com
+  User git
+  IdentityFile ~/.ssh/id_ed25519
+  IdentityFile ~/.ssh/id_ed25519_sk
 
 Host bastion
-    HostName bastion.example.com
-    User ada
-    Port 2222
-    ForwardAgent yes
+  HostName bastion.example.com
+  User ada
+  Port 2222
+  ForwardAgent yes
 
 Host db-* web-*
-    User deploy
-    ProxyJump bastion
-    StrictHostKeyChecking accept-new
-    IdentityFile ~/.ssh/id_deploy
+  User deploy
+  ProxyJump bastion
+  StrictHostKeyChecking accept-new
+  IdentityFile ~/.ssh/id_deploy
 
 Host legacy-router
-    HostName 192.0.2.1
-    User root
-    KexAlgorithms +diffie-hellman-group14-sha1
-    Ciphers +aes128-cbc
+  HostName 192.0.2.1
+  User root
+  KexAlgorithms +diffie-hellman-group14-sha1
+  Ciphers +aes128-cbc
 
 Host backup
-    HostName backup.example.com
+  HostName backup.example.com
 
 Host *
-    ServerAliveInterval 30
-    AddKeysToAgent yes
+  ServerAliveInterval 30
+  AddKeysToAgent yes
--- a/.ssh/config.d/work
+++ b/.ssh/config.d/work
@@ -1,4 +1,4 @@
 Host build
-    HostName build.internal.example.com
-    User ci
-    IdentityFile ~/.ssh/id_work
+  HostName build.internal.example.com
+  User ci
+  IdentityFile ~/.ssh/id_work
confctl: dry run, nothing written (add -i to write)
```

- `fmt` rewrites every file of the config in one style; here a dry run.
- `--indent 2`: two spaces per level; `--no-align`: one space between name and value.

### 4.2 Hosts and users for a script

```console
$ confctl --ssh list 'Host.User' -o json | jq -r '.[] | .path + " -> " + .value'
Host[build].User -> ci
Host[github.com].User -> git
Host[bastion].User -> ada
Host[db-*].User -> deploy
Host[legacy-router].User -> root
```

- `-o json` gives each match with path, value, file and line.
