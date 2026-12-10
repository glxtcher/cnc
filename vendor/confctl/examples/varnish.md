# varnish: VCL

`confctl --varnish` reads `/etc/varnish/default.vcl`. Its settings are the
attributes of `backend` and `probe` blocks (`.host = "..."`) and the entries
of `acl` blocks. `sub` blocks are code: they can be shown, tested for and
removed as a whole, and are never reformatted. Strings get their quotes
from confctl: `set backend[app1].host 10.0.3.9` writes `.host = "10.0.3.9";`.

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Changing](#level-2-changing)
3. [Checking and taking back](#level-3-checking-and-taking-back)

## The config these examples start from

The files are in [configs/varnish/](configs/varnish/); here they are where the application keeps them.

<details><summary><code>/etc/varnish/default.vcl</code></summary>

```
vcl 4.1;

import std;

probe health {
    .url = "/health";
    .interval = 5s;
    .timeout = 1s;
    .window = 5;
    .threshold = 3;
}

// the application servers
backend app1 {
    .host = "10.0.3.1";
    .port = "8080";
    .connect_timeout = 2s;
    .first_byte_timeout = 60s;
    .probe = health;
}

backend app2 {
    .host = "10.0.3.2";
    .port = "8080";
    .probe = {
        .url = "/";
        .interval = 10s;
    }
}

acl purge {
    "localhost";
    "10.0.3.0"/24;
}

sub vcl_recv {
    if (req.method == "PURGE") {
        if (!client.ip ~ purge) {
            return (synth(405, "Not allowed."));
        }
        return (purge);
    }
}
```

</details>

## Level 1: Reading

Backends, probes and ACLs as paths.

### 1.1 Everything that has a value

```console
$ confctl --varnish list
vcl = 4.1
import = std
probe[health].url = /health
probe[health].interval = 5s
probe[health].timeout = 1s
probe[health].window = 5
probe[health].threshold = 3
backend[app1].host = 10.0.3.1
backend[app1].port = 8080
backend[app1].connect_timeout = 2s
backend[app1].first_byte_timeout = 60s
backend[app1].probe = health
backend[app2].host = 10.0.3.2
backend[app2].port = 8080
backend[app2].probe.url = /
backend[app2].probe.interval = 10s
acl[purge].ip[0] = localhost
acl[purge].ip[1] = 10.0.3.0/24
sub[vcl_recv] {}
```

- The quotes and `;` of VCL are not part of a value.
- A `sub` is listed as a block (`{}`): its code is no setting.

### 1.2 The probe a backend uses, inline or named

```console
$ confctl --varnish get -q backend[app2].probe.interval && confctl --varnish get -q probe[health].interval
10s
5s
```

- `backend[app2].probe` is the block inside the backend, `probe[health]` a named probe on its own.

### 1.3 Which backends have a probe?

```console
$ confctl --varnish list --paths 'backend[?exists probe]'
backend[app1]
backend[app2]
```

- `[?exists probe]` keeps the blocks that have one, inline or by name.

### 1.4 A subroutine, as written

```console
$ confctl --varnish get 'sub[vcl_recv]'
# File: /etc/varnish/default.vcl
#

sub vcl_recv {
    if (req.method == "PURGE") {
        if (!client.ip ~ purge) {
            return (synth(405, "Not allowed."));
        }
        return (purge);
    }
}
```

- `get` of a `sub` prints its code unchanged.

## Level 2: Changing

Backends with quotes added, calculated timeouts, conditions per block, ACL entries.

### 2.1 A new backend, with its quotes

```console
$ confctl --varnish set backend[app3].host 10.0.3.3 -i && confctl --varnish set backend[app3].port 8080 -i && confctl --varnish set backend[app3].probe health -i
/etc/varnish/default.vcl: updated
/etc/varnish/default.vcl: updated
/etc/varnish/default.vcl: updated
```

- `.host` and `.port` are strings in VCL; confctl quotes them. `.probe = health` names the probe, so it stays bare.
- The new backend goes after the other backends and the ACL, before the `sub` code.

### 2.2 A timeout calculated from another backend's

```console
$ confctl --varnish set backend[app2].first_byte_timeout 'backend[app1].first_byte_timeout / 2' -i
/etc/varnish/default.vcl: updated
```

- `60s / 2` = `30s`; the attribute is added to `app2`.

### 2.3 Probe faster, but only where it is slow

```console
$ confctl --varnish set 'backend.probe.interval' 5s --if 'backend.probe.interval > 5s' --all -i
/etc/varnish/default.vcl: updated
```

- `backend.probe` looks at the inline probes of every backend; `--if` keeps those with an interval above 5s: only `app2`.

### 2.4 One more address that may purge

```console
$ confctl --varnish set acl[purge].ip '"192.0.2.10"' --add -i
/etc/varnish/default.vcl: updated
```

- An ACL entry is written as given, so a single address needs its quotes. `"10.0.3.0"/24` shows why: the mask is outside them.

### 2.5 Move a backend to another host, if it is still the old one

```console
$ confctl --varnish mod backend[app1].host 10.0.3.9 --if 'backend[app1].host[?@ =~ ^10\.0\.3\.]'
--- a/etc/varnish/default.vcl
+++ b/etc/varnish/default.vcl
@@ -12,7 +12,7 @@
 
 // the application servers
 backend app1 {
-    .host = "10.0.3.1";
+    .host = "10.0.3.9";
     .port = "8080";
     .connect_timeout = 2s;
     .first_byte_timeout = 60s;
confctl: dry run, nothing written (add -i to write)
```

- `mod` with a VALUE sets, and `--if` makes it safe to run twice.
- A dry run: the diff shows `.host = "10.0.3.9";`.

## Level 3: Checking and taking back

Checks, JSON for scripts, history, and removing a block.

### 3.1 Does the config still purge?

```console
$ confctl --varnish test 'exists sub[vcl_recv] and count acl[purge].ip >= 2'
true
```

- `exists` works for code blocks too.

### 3.2 The backends, as JSON

```console
$ confctl --varnish list backend -o json | jq -r '.[] | select(.path | endswith(".host")) | .value'
10.0.3.1
10.0.3.2
10.0.3.3
```

- `-o json` gives each value with its file and line.

### 3.3 What changed in the timeouts

```console
$ confctl --varnish history 'backend[app2].probe.interval'
#5    2026-12-09 10:15:35  root  backend[app2].probe.interval: 10s -> 5s   (confctl --varnish set backend.probe.interval 5s --if 'backend.probe.interval > 5s' --all -i)
```

- The history of one attribute: `10s -> 5s`.

### 3.4 Remove the third backend completely

```console
$ confctl --varnish rm 'backend[app3]' -i
/etc/varnish/default.vcl: updated
```

- The whole block goes. An `undo -i` would bring it back.
