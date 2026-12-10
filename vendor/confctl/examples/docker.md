# docker: daemon.json

`confctl --docker` works on `/etc/docker/daemon.json`. An object is a block
(`log-opts.max-size`), an array is a list of values (`dns`, `dns[1]`), and an
array of objects is a list of blocks (`default-address-pools[0].size`).
A VALUE is read as JSON: `true`, `5` and `["a", "b"]` are a boolean, a number
and an array; anything that is no JSON is a string. Key order and the file's
layout stay as they are.

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Changing](#level-2-changing)
3. [Analysing](#level-3-analysing)
4. [Taking back](#level-4-taking-back)

## The config these examples start from

The files are in [configs/docker/](configs/docker/); here they are where the application keeps them.

<details><summary><code>/etc/docker/daemon.json</code></summary>

```json
{
  "log-driver": "json-file",
  "log-opts": {
    "max-size": "10m",
    "max-file": "3"
  },
  "dns": ["192.0.2.53"],
  "insecure-registries": ["registry.example.com:5000"],
  "hosts": ["unix:///var/run/docker.sock", "tcp://0.0.0.0:2375"],
  "default-address-pools": [
    {"base": "172.30.0.0/16", "size": 24}
  ],
  "features": {"buildkit": true}
}
```

</details>

## Level 1: Reading

Objects, arrays and arrays of objects as paths.

### 1.1 Every value as a path

```console
$ confctl --docker list
log-driver = json-file
log-opts.max-size = 10m
log-opts.max-file = 3
dns = 192.0.2.53
insecure-registries = registry.example.com:5000
hosts[0] = unix:///var/run/docker.sock
hosts[1] = tcp://0.0.0.0:2375
default-address-pools.base = 172.30.0.0/16
default-address-pools.size = 24
features.buildkit = true
```

- An array with one element is listed without `[0]`; `hosts` has two.

### 1.2 One value inside an array of objects

```console
$ confctl --docker get -q 'default-address-pools[0].base'
172.30.0.0/16
```

- `[0]` is the first object of the array, `.base` its key.

### 1.3 A check on counts and values

```console
$ confctl --docker test 'count dns >= 2 or features.buildkit is true'
true
```

- One DNS server only, but BuildKit is on: true.

## Level 2: Changing

Values as JSON, arrays extended, one element removed.

### 2.1 A second DNS server

```console
$ confctl --docker set dns 198.51.100.53 --add
--- a/etc/docker/daemon.json
+++ b/etc/docker/daemon.json
@@ -4,7 +4,7 @@
     "max-size": "10m",
     "max-file": "3"
   },
-  "dns": ["192.0.2.53"],
+  "dns": ["192.0.2.53", "198.51.100.53"],
   "insecure-registries": ["registry.example.com:5000"],
   "hosts": ["unix:///var/run/docker.sock", "tcp://0.0.0.0:2375"],
   "default-address-pools": [
confctl: dry run, nothing written (add -i to write)
```

- `--add` appends to the array. It stays on one line, as it was written.

### 2.2 Numbers or strings?

```console
$ confctl --docker set log-opts.max-file '"5"' -i && confctl --docker set log-opts.max-size 50m -i && confctl --docker show log-opts
/etc/docker/daemon.json: updated
/etc/docker/daemon.json: updated
# File: /etc/docker/daemon.json
#

{
  "log-opts": {
    "max-size": "50m",
    "max-file": "5"
  }
}
```

- Docker wants `max-file` as a string. `5` alone would be the JSON number 5, so the quotes are part of the VALUE.
- `50m` is no JSON, so it is a string anyway.

### 2.3 A boolean and a whole array

```console
$ confctl --docker set live-restore true -i && confctl --docker set registry-mirrors '["https://mirror.example.com"]' -i
/etc/docker/daemon.json: updated
/etc/docker/daemon.json: updated
```

- `true` is a JSON boolean, `[...]` a JSON array: both are written as such.

### 2.4 Close the Docker API without TLS

```console
$ confctl --docker rm 'hosts[?@ =~ :2375]' -i
/etc/docker/daemon.json: updated
```

- `[?@ =~ :2375]` picks the element by its value; the other element and the array's layout stay.

### 2.5 Bigger subnets for the address pool

```console
$ confctl --docker set 'default-address-pools[0].size' 'default-address-pools[0].size - 4' -i
/etc/docker/daemon.json: updated
```

- A calculation with a number from the file: `/24` becomes `/20`.

## Level 3: Analysing

Findings, and the difference to a template.

### 3.1 Anything risky left?

```console
$ confctl --docker lint; echo "exit $?"
exit 0
```

- The API on port 2375 is gone, so there is no finding: exit 0.

### 3.2 Compare with what a template says

```console
$ confctl --docker diff - <<'EOF'
  {
    "log-driver": "local",
    "live-restore": true,
    "log-opts": {"max-size": "50m", "max-file": "5"},
    "dns": ["192.0.2.53", "198.51.100.53"],
    "hosts": ["unix:///var/run/docker.sock"],
    "features": {"buildkit": true}
  }
  EOF
--- /etc/docker/daemon.json
+++ (stdin)
~ log-driver = json-file -> local
- registry-mirrors = https://mirror.example.com
+ dns = 198.51.100.53
- insecure-registries = registry.example.com:5000
- default-address-pools.base = 172.30.0.0/16
- default-address-pools.size = 20
(exit 1)
```

- `diff -` reads the other config from stdin, here a template from a configuration tool.
- Key order and layout do not count, only the values: `~` differs, `-` only this host has it, `+` only the template.

### 3.3 The file as it is now

```console
$ cat /etc/docker/daemon.json
{
  "log-driver": "json-file",
  "live-restore": true,
  "registry-mirrors": ["https://mirror.example.com"],
  "log-opts": {
    "max-size": "50m",
    "max-file": "5"
  },
  "dns": ["192.0.2.53"],
  "insecure-registries": ["registry.example.com:5000"],
  "hosts": ["unix:///var/run/docker.sock"],
  "default-address-pools": [
    {"base": "172.30.0.0/16", "size": 20}
  ],
  "features": {"buildkit": true}
}
```

- Every one-line array and object is still on one line.

## Level 4: Taking back

What changed, and one value taken back.

### 4.1 The changes

```console
$ confctl --docker history
#1    2026-12-09 10:03:07  root  confctl --docker set log-opts.max-file '"5"' -i
      /etc/docker/daemon.json
#2    2026-12-09 10:06:14  root  confctl --docker set log-opts.max-size 50m -i
      /etc/docker/daemon.json
#3    2026-12-09 10:09:21  root  confctl --docker set live-restore true -i
      /etc/docker/daemon.json
#4    2026-12-09 10:12:28  root  confctl --docker set registry-mirrors '["https://mirror.example.com"]' -i
      /etc/docker/daemon.json
#5    2026-12-09 10:15:35  root  confctl --docker rm 'hosts[?@ =~ :2375]' -i
      /etc/docker/daemon.json
#6    2026-12-09 10:18:42  root  confctl --docker set 'default-address-pools[0].size' 'default-address-pools[0].size - 4' -i
      /etc/docker/daemon.json
```

- `#N` is the ID for `history N` and `undo N`.

### 4.2 One change, with its diff

```console
$ confctl --docker history 2
#2    2026-12-09 10:06:14  root  confctl --docker set log-opts.max-size 50m -i
      /etc/docker/daemon.json
--- a/etc/docker/daemon.json
+++ b/etc/docker/daemon.json
@@ -1,7 +1,7 @@
 {
   "log-driver": "json-file",
   "log-opts": {
-    "max-size": "10m",
+    "max-size": "50m",
     "max-file": "5"
   },
   "dns": ["192.0.2.53"],
```

- The command, and what it did to the file.

### 4.3 Undo the registry mirror

```console
$ confctl --docker undo registry-mirrors -i
confctl: undo #4 for registry-mirrors: https://mirror.example.com -> (not set)  (confctl --docker set registry-mirrors '["https://mirror.example.com"]' -i, 2026-12-09 10:12:28)
/etc/docker/daemon.json: updated
```

- The mirror did not exist before, so it is removed; nothing else changes.
