# pip: pip.conf

`confctl --pip` works on `~/.config/pip/pip.conf` (or `~/.pip/pip.conf`). It
is an INI file: `[global]`, `[install]`, `[freeze]`, and the paths are
`global.index-url`, `install.trusted-host`. A value that lists several items
(`extra-index-url`, `trusted-host`) may go on over several indented lines;
each item is a part: `[0]`, `[1]`, and an edit keeps one item per line.

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Checking and fixing](#level-2-checking-and-fixing)
3. [A project file and a check for CI](#level-3-a-project-file-and-a-check-for-ci)

## The config these examples start from

The files are in [configs/pip/](configs/pip/); here they are where the application keeps them.

<details><summary><code>~/.config/pip/pip.conf</code></summary>

```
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
```

</details>

## Level 1: Reading

Values over several lines, and their items.

### 1.1 Everything

```console
$ confctl --pip list
global.index-url = http://pypi.internal.example.com/simple
global.extra-index-url = https://pypi.org/simple https://download.example.org/whl
global.timeout = 30
install.trusted-host = pypi.internal.example.com download.example.org
```

- A value over several lines is listed on one line, its items separated by a blank.

### 1.2 The whole value, as pip reads it

```console
$ confctl --pip get -q global.extra-index-url
https://pypi.org/simple
https://download.example.org/whl
```

- `get` prints one item per line, so the output can go into a loop.

### 1.3 One item

```console
$ confctl --pip get -q 'global.extra-index-url[1]'
https://download.example.org/whl
```

- `[1]` is the second item; `[-1]` would be the last.

### 1.4 A section with its comments

```console
$ confctl --pip show install
# File: .config/pip/pip.conf
#

[install]
# hosts whose certificate pip does not check
trusted-host =
    pypi.internal.example.com
    download.example.org
```

- `show` prints the lines as they are in the file.

## Level 2: Checking and fixing

`lint` finds the risks; each fix is one command.

### 2.1 Findings

```console
$ confctl --pip lint
.config/pip/pip.conf:2: insecure: global.index-url = http://pypi.internal.example.com/simple: packages are fetched without TLS
.config/pip/pip.conf:10: insecure: install.trusted-host = pypi.internal.example.com download.example.org: TLS is not checked for these hosts: packages can be swapped on the way
.config/pip/pip.conf:3: advice: global.extra-index-url = https://pypi.org/simple https://download.example.org/whl: pip takes the highest version from any index: a public package with your private package's name wins (dependency confusion)
(exit 1)
```

- `insecure`: the index is fetched over `http://`, and `trusted-host` turns the certificate check off for two hosts.
- `advice`: with `extra-index-url` pip takes the highest version from any index, so a public package with the name of a private one can win.

### 2.2 HTTPS for the internal index, only while it is plain HTTP

```console
$ confctl --pip set global.index-url https://pypi.internal.example.com/simple --if 'global.index-url =~ ^http://' -i
.config/pip/pip.conf: updated
```

- `--if` makes the command safe to run again: on the second run the condition is false and nothing is written (exit 0).

### 2.3 Remove one trusted host

```console
$ confctl --pip rm 'install.trusted-host[0]' -i && confctl --pip show install
.config/pip/pip.conf: updated
# File: .config/pip/pip.conf
#

[install]
# hosts whose certificate pip does not check
trusted-host =
    download.example.org
```

- With a certificate the internal host no longer needs `trusted-host`.
- `[0]` is the first item: its line goes, the other item stays on its own indented line.

### 2.4 Append an index

```console
$ confctl --pip set 'global.extra-index-url[2]' https://mirror.example.com/simple && echo "exit $?"
--- a/.config/pip/pip.conf
+++ b/.config/pip/pip.conf
@@ -3,6 +3,7 @@
 extra-index-url =
     https://pypi.org/simple
     https://download.example.org/whl
+    https://mirror.example.com/simple
 timeout = 30
 
 [install]
confctl: dry run, nothing written (add -i to write)
exit 0
```

- `[N]` with N = the number of items appends one, on a new line like the others.
- Without `-i` this is a dry run: the diff is shown, the file stays.

### 2.5 Remove the whole setting

```console
$ confctl --pip rm install.trusted-host -i && confctl --pip show install
.config/pip/pip.conf: updated
# File: .config/pip/pip.conf
#

[install]
# hosts whose certificate pip does not check
```

- `rm` of the setting takes all its lines. The section stays with its comment, so a later `set install.trusted-host` goes back in place.

### 2.6 A longer timeout, calculated

```console
$ confctl --pip set 'global.timeout *= 2' -i && confctl --pip get -q global.timeout
global.timeout = 60
.config/pip/pip.conf: updated
60
```

- `*=` changes the value in place: `30` becomes `60`.

## Level 3: A project file and a check for CI

A project can carry its own pip.conf (`PIP_CONFIG_FILE=./pip.conf`). The
same commands work on it with `--pip FILE`.

### 3.1 Create the project file in one batch

```console
$ mkdir -p ~/app && confctl --pip ~/app/pip.conf batch -i <<'EOF'
  set global.index-url https://pypi.internal.example.com/simple
  set global.timeout 15
  set install.require-hashes true
  EOF
app/pip.conf: updated
```

- The file and its sections are created as needed; the batch is one write.

### 3.2 How does it differ from mine?

```console
$ confctl --pip diff ~/app/pip.conf
--- .config/pip/pip.conf
+++ ~/app/pip.conf
- global.extra-index-url = https://pypi.org/simple https://download.example.org/whl
~ global.timeout = 60 -> 15
+ install.require-hashes = true
(exit 1)
```

- `diff` compares settings, not lines: a value only on one side, or different on both. Exit 1 when they differ, like `diff(1)`.

### 3.3 No plain HTTP anywhere

```console
$ confctl --pip test 'global.index-url =~ ^https:// && global.extra-index-url !~ http://' && echo ok
true
ok
```

- `test` exits 0 or 1, ready for a CI step.
- `!~` on a value over several lines holds when no item matches.

### 3.4 What changed, and taking one change back

```console
$ confctl --pip history && confctl --pip undo global.timeout -i && confctl --pip get -q global.timeout
#1    2026-12-09 10:03:07  root  confctl --pip set global.index-url https://pypi.internal.example.com/simple --if 'global.index-url =~ ^http://' -i
      .config/pip/pip.conf
#2    2026-12-09 10:06:14  root  confctl --pip rm 'install.trusted-host[0]' -i
      .config/pip/pip.conf
#3    2026-12-09 10:09:21  root  confctl --pip rm install.trusted-host -i
      .config/pip/pip.conf
#4    2026-12-09 10:12:28  root  confctl --pip set 'global.timeout *= 2' -i
      .config/pip/pip.conf
#5    2026-12-09 10:15:35  root  confctl --pip ~/app/pip.conf batch -i
      | set global.index-url https://pypi.internal.example.com/simple
      | set global.timeout 15
      | set install.require-hashes true
      app/pip.conf  (new)
confctl: undo #4 for global.timeout: 60 -> 30  (confctl --pip set 'global.timeout *= 2' -i, 2026-12-09 10:12:28)
.config/pip/pip.conf: updated
30
```

- Each write is in the history. `undo PATH` takes back the last change of that setting only: the timeout is 30 again, the HTTPS index stays.

### 3.5 Lint again

```console
$ confctl --pip lint; echo "exit $?"
.config/pip/pip.conf:3: advice: global.extra-index-url = https://pypi.org/simple https://download.example.org/whl: pip takes the highest version from any index: a public package with your private package's name wins (dependency confusion)
exit 1
```

- The `http://` index and `trusted-host` are gone. The advice about `extra-index-url` stays: whether a second index is worth the risk is the owner's choice. Any finding, advice too, makes the exit code 1.
