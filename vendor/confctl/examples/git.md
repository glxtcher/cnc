# git: ~/.gitconfig

`confctl --git` reads `~/.gitconfig` and the files its `[include] path`
lines pull in. Subsections work both ways: `remote[origin].url` and git's
own `remote.origin.url` are the same path. Values that git allows several
times (`fetch`, `pushurl`, `url.*.insteadOf`) are kept as a list.

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Changing](#level-2-changing)
3. [Analysing](#level-3-analysing)
4. [Formatting and automating](#level-4-formatting-and-automating)

## The config these examples start from

The files are in [configs/git/](configs/git/); here they are where the application keeps them.

<details><summary><code>~/.gitconfig</code></summary>

```
[user]
	name = Ada Example
	email = ada@example.com
[core]
	editor = vim
	autocrlf = input
[init]
	defaultBranch = main
[alias]
	st = status -sb
	lg = log --oneline --graph --decorate
[remote "origin"]
	url = git@git.example.com:ada/notes.git
	fetch = +refs/heads/*:refs/remotes/origin/*
[http "https://legacy.example.org/"]
	sslVerify = false
[include]
	path = ~/.config/git/work.inc
```

</details>

<details><summary><code>~/.config/git/work.inc</code></summary>

```
# work settings, included at the end: they win
[user]
	email = ada@work.example.com
[url "git@git.example.com:"]
	insteadOf = https://git.example.com/
```

</details>

## Level 1: Reading

Which value git uses, and two ways to name a subsection.

### 1.1 Which e-mail address do commits get?

```console
$ confctl --git get user.email
# File: .config/git/work.inc
#

ada@work.example.com
#
# overridden:
#   main:user.email = ada@example.com
```

- The `[include]` comes last, so the work address counts, as with `git config user.email`.

### 1.2 A subsection, two ways

```console
$ confctl --git get -q 'remote[origin].url' && confctl --git get -q remote.origin.url
git@git.example.com:ada/notes.git
git@git.example.com:ada/notes.git
```

- `remote[origin]` is confctl's selector syntax, `remote.origin` git's own; both find `[remote "origin"]`.

### 1.3 Every alias

```console
$ confctl --git list alias
alias.st = status -sb
alias.lg = log --oneline --graph --decorate
```

- `list` prints `path = value`; the lines can be pasted into `set`.

### 1.4 A subsection with dots and slashes

```console
$ confctl --git list --paths 'http'
http[https://legacy.example.org/]
```

- `--paths` lists the blocks; a subsection name in `[..]` may hold any character but `]`.

## Level 2: Changing

Lists of values, new subsections, quoting, and changes only where needed.

### 2.1 A second fetch refspec

```console
$ confctl --git set remote.origin.fetch '+refs/pull/*/head:refs/remotes/origin/pr/*' --add -i
.gitconfig: updated
```

- `--add` keeps the first `fetch` line and adds one, as `git config --add` does.

### 2.2 A new remote, created with its subsection

```console
$ confctl --git set 'remote[backup].url' /srv/backup/notes.git -i
.gitconfig: updated
```

- The `[remote "backup"]` section is created at the end of the file.

### 2.3 An alias that holds quotes and a `;`

```console
$ confctl --git set alias.last "log -1 HEAD --format='%h %s'; echo" -i && confctl --git show alias.last
.gitconfig: updated
# File: .gitconfig
#

last = "log -1 HEAD --format='%h %s'; echo"
```

- git needs the value in double quotes, because of the `;`. confctl adds them, and `get` gives the value back as git reads it.
- `show` prints the line as it is in the file.

### 2.4 Only where the setting is missing: `--unless`

```console
$ confctl --git set pull.rebase true --unless 'exists pull.rebase' -i
.gitconfig: updated
```

- A setting that a person may have chosen on purpose is only added, never replaced.

## Level 3: Analysing

Risky settings, and how two configs differ.

### 3.1 TLS checks turned off?

```console
$ confctl --git lint
.gitconfig:18: insecure: http[https://legacy.example.org/].sslVerify = false: TLS certificates are not checked
.gitconfig:3: overridden: user.email = ada@example.com: has no effect: user.email = ada@work.example.com at .config/git/work.inc:3 counts
(exit 1)
```

- `insecure`: with `sslVerify = false` git does not check the server's certificate.
- `overridden`: the private `user.email` has no effect: the included work address counts.

### 3.2 Turn the check on where it is off

```console
$ confctl --git rm 'http[?sslVerify is false]' -i
.gitconfig: updated
```

- `[?sslVerify is false]` picks the subsection by its content; `rm` removes the whole block.

### 3.3 Compare with a colleague's config

```console
$ cat > ~/colleague.gitconfig <<'EOF'
  [user]
  	name = Bob Example
  	email = bob@work.example.com
  [core]
  	editor = nano
  	autocrlf = input
  [pull]
  	rebase = true
  EOF
  confctl --git diff ~/colleague.gitconfig core
--- .gitconfig
+++ ~/colleague.gitconfig
~ core.editor = vim -> nano
(exit 1)
```

- `diff` compares settings, here only those of `[core]`.

## Level 4: Formatting and automating

Style, JSON for scripts, and a change taken back.

### 4.1 In git's own style

```console
$ confctl --git fmt --no-include
--- a/.gitconfig
+++ b/.gitconfig
@@ -1,19 +1,24 @@
 [user]
-	name = Ada Example
+	name  = Ada Example
 	email = ada@example.com
+
 [core]
-	editor = vim
+	editor   = vim
 	autocrlf = input
+
 [init]
 	defaultBranch = main
+
 [alias]
-	st = status -sb
-	lg = log --oneline --graph --decorate
+	st   = status -sb
+	lg   = log --oneline --graph --decorate
 	last = "log -1 HEAD --format='%h %s'; echo"
+
 [remote "origin"]
-	url = git@git.example.com:ada/notes.git
+	url   = git@git.example.com:ada/notes.git
 	fetch = +refs/heads/*:refs/remotes/origin/*
 	fetch = +refs/pull/*/head:refs/remotes/origin/pr/*
+
 [include]
 	path = ~/.config/git/work.inc
 
confctl: dry run, nothing written (add -i to write)
```

- `fmt` keeps git's tab, aligns the values of each section and puts a blank line between sections.
- `--no-include` leaves the included file alone.

### 4.2 Settings for a script

```console
$ confctl --git list -o json | jq -r '.[] | select(.file | endswith("work.inc")) | .path'
user.email
url[git@git.example.com:].insteadOf
```

- Each setting with its file: here the ones the work file sets.

### 4.3 Take back the new remote

```console
$ confctl --git undo 'remote[backup].url' -i
confctl: undo #2 for remote[backup].url: /srv/backup/notes.git -> (not set)  (confctl --git set 'remote[backup].url' /srv/backup/notes.git -i, 2026-12-09 10:06:14)
.gitconfig: updated
```

- The newest change of that one setting is undone; the other changes stay.
- The block it was in stays, now empty. `rm 'remote[backup]'` removes it, or `undo` without PATH takes back a whole command.
