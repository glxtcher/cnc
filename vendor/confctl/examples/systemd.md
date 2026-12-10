# systemd: units and drop-ins

`confctl --systemd UNIT` edits a unit the way systemd intends. It reads the
vendor unit with every drop-in that applies, as `systemctl cat` shows them.
Every change goes into a drop-in below `/etc/systemd/system`, never into the
vendor file, and `systemctl daemon-reload` runs after each write. Paths are
`Section.Key`: `Service.LimitNOFILE`. `Exec*` command lines can be changed
one argument at a time.

Here the unit directories are `/etc/systemd/system` and
`/usr/lib/systemd/system` (`SYSTEMD_UNIT_PATH`). `systemctl` is a no-op
(`CONFCTL_SYSTEMCTL=true`), so the daemon-reload does nothing.

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Changing](#level-2-changing)
3. [Analysing](#level-3-analysing)
4. [Taking it back](#level-4-taking-it-back)

## The config these examples start from

The files are in [configs/systemd/](configs/systemd/); here they are where the application keeps them.

<details><summary><code>/usr/lib/systemd/system/varnish.service</code></summary>

```
[Unit]
Description=Varnish Cache, a high-performance HTTP accelerator
After=network-online.target nss-lookup.target

[Service]
Type=forking
KillMode=mixed
LimitNOFILE=131072
LimitMEMLOCK=85983232
TimeoutStartSec=90
ExecStart=/usr/sbin/varnishd \
          -a :6081 \
          -a localhost:8443,PROXY \
          -p feature=+http2 \
          -f /etc/varnish/default.vcl \
          -s malloc,256m
ExecReload=/usr/sbin/varnishreload

[Install]
WantedBy=multi-user.target
```

</details>

<details><summary><code>/etc/systemd/system/varnish.service.d/10-limits.conf</code></summary>

```
[Service]
LimitNOFILE=65536
```

</details>

## Level 1: Reading

The unit as systemd uses it: vendor file plus drop-ins.

### 1.1 The whole unit, as `systemctl cat` shows it

```console
$ confctl --systemd varnish get
# File: /usr/lib/systemd/system/varnish.service
#

[Unit]
Description=Varnish Cache, a high-performance HTTP accelerator
After=network-online.target nss-lookup.target

[Service]
Type=forking
KillMode=mixed
LimitNOFILE=131072
LimitMEMLOCK=85983232
TimeoutStartSec=90
ExecStart=/usr/sbin/varnishd \
          -a :6081 \
          -a localhost:8443,PROXY \
          -p feature=+http2 \
          -f /etc/varnish/default.vcl \
          -s malloc,256m
ExecReload=/usr/sbin/varnishreload

[Install]
WantedBy=multi-user.target

# File: /etc/systemd/system/varnish.service.d/10-limits.conf
#

[Service]
LimitNOFILE=65536
```

- A unit name (`varnish` is `varnish.service`) reads the vendor unit and every drop-in, each with its `# File:` line.

### 1.2 The value that counts

```console
$ confctl --systemd varnish get Service.LimitNOFILE
# File: /etc/systemd/system/varnish.service.d/10-limits.conf
#

65536
#
# overridden:
#   main:Service.LimitNOFILE = 131072
```

- The drop-in `10-limits.conf` comes after the unit, so `65536` counts; `overridden:` shows the unit's own `131072`.

### 1.3 A command line, argument by argument

```console
$ confctl --systemd varnish list Service.ExecStart
Service.ExecStart[0][0] = /usr/sbin/varnishd
Service.ExecStart[0][1] = -a :6081
Service.ExecStart[0][2] = -a localhost:8443,PROXY
Service.ExecStart[0][3] = -p feature=+http2
Service.ExecStart[0][4] = -f /etc/varnish/default.vcl
Service.ExecStart[0][5] = -s malloc,256m
```

- `[0]` is the first `ExecStart` line, the second `[..]` its argument: `[0]` the command, then each option with its value.
- The `\` line breaks are kept when an argument changes.

### 1.4 One piece of one argument

```console
$ confctl --systemd varnish get -q 'Service.ExecStart[0][?@ =~ ^-s][1]'
256m
```

- `[?@ =~ ^-s]` picks the argument that starts with `-s`; `[1]` is the second comma-separated piece of its value: the cache size.

## Level 2: Changing

Each change lands in `/etc/systemd/system/varnish.service.d/override.conf`.

### 2.1 A limit, calculated from the one in effect

```console
$ confctl --systemd varnish set Service.LimitNOFILE 'Service.LimitNOFILE * 4'
--- a/etc/systemd/system/varnish.service.d/override.conf
+++ b/etc/systemd/system/varnish.service.d/override.conf
@@ -0,0 +1,2 @@
+[Service]
+LimitNOFILE=262144
confctl: dry run, nothing written (add -i to write)
```

- The calculation reads the value that counts (65536 from the drop-in, not the unit's 131072), so the result is `262144`.
- Without `-i` the diff shows the new `override.conf`: the vendor unit and `10-limits.conf` stay as they are.
- The new drop-in sorts after `10-limits.conf`, so its value counts.

### 2.2 A cache size from the machine's memory

```console
$ confctl --systemd varnish set 'Service.ExecStart[0][?@ =~ ^-s][1]' 'sys:mem.installed / 4 + 0m' -i && cat /etc/systemd/system/varnish.service.d/override.conf
/etc/systemd/system/varnish.service.d/override.conf: updated
confctl: restarted varnish: ExecStart changed; systemd applies a unit's settings when the service starts
[Service]
ExecStart=
ExecStart=/usr/sbin/varnishd \
          -a :6081 \
          -a localhost:8443,PROXY \
          -p feature=+http2 \
          -f /etc/varnish/default.vcl \
          -s malloc,4096m
```

- A quarter of the 16 GiB, in `m` as varnishd writes it: `4096m`.
- The first change of a command line copies it into the drop-in, after an empty `ExecStart=`. Without that reset systemd would run both lines.

### 2.3 One more argument

```console
$ confctl --systemd varnish set 'Service.ExecStart[0][6]' '-T localhost:6082' -i
/etc/systemd/system/varnish.service.d/override.conf: updated
confctl: restarted varnish: ExecStart changed; systemd applies a unit's settings when the service starts
```

- The line has 6 arguments (`[0]` to `[5]`), so `[6]` appends one, with the same `\` line break as the others.
- This time the line is already in the drop-in: it is changed there.

### 2.4 Remove an option

```console
$ confctl --systemd varnish rm 'Service.ExecStart[0][?@ =~ feature=]' -i
/etc/systemd/system/varnish.service.d/override.conf: updated
confctl: restarted varnish: ExecStart changed; systemd applies a unit's settings when the service starts
```

- The argument goes with its line break; the others stay.

### 2.5 A drop-in of its own: `UNIT/NAME`

```console
$ confctl --systemd varnish/zz-memory set Service.MemoryMax 'sys:mem.installed * 0.75 + 0M' --if 'sys:mem.installed > 8G' -i
/etc/systemd/system/varnish.service.d/zz-memory-override.conf: updated
confctl: restarted varnish: MemoryMax changed; systemd applies a unit's settings when the service starts
```

- `varnish/zz-memory` writes to `zz-memory-override.conf`, a file that one team or one playbook owns.
- `--if` with a fact: only on machines with more than 8 GiB.

## Level 3: Analysing

The unit after these changes, what no longer has an effect, and a check.

### 3.1 The unit now

```console
$ confctl --systemd varnish list Service
Service.Type = forking
Service.KillMode = mixed
Service.LimitMEMLOCK = 85983232
Service.TimeoutStartSec = 90
Service.ExecReload[0] = /usr/sbin/varnishreload
Service.LimitNOFILE = 65536
Service.ExecStart[0] = /usr/sbin/varnishd \
-a :6081 \
-a localhost:8443,PROXY \
-f /etc/varnish/default.vcl \
-s malloc,4096m \
-T localhost:6082
Service.MemoryMax = 12288M
```

- `list` shows the values that count, from whichever file they come.

### 3.2 What has no effect?

```console
$ confctl --systemd varnish lint
/usr/lib/systemd/system/varnish.service:8: overridden: Service.LimitNOFILE = 131072: has no effect: Service.LimitNOFILE = 65536 at /etc/systemd/system/varnish.service.d/10-limits.conf:2 counts
/usr/lib/systemd/system/varnish.service:11: overridden: Service.ExecStart = /usr/sbin/varnishd -a :6081 -a localhost:8443,PROXY -p feature=+http2 -f /etc/varnish/default.vcl -s malloc,256m: has no effect: Service.ExecStart = /usr/sbin/varnishd -a :6081 -a localhost:8443,PROXY -f /etc/varnish/default.vcl -s malloc,4096m -T localhost:6082 at /etc/systemd/system/varnish.service.d/override.conf:3 counts
(exit 1)
```

- Each `overridden` line names the value that replaces it.
- The vendor `ExecStart` is overridden too: the drop-in clears it with an empty `ExecStart=` and gives its own. That empty line is needed, so it is no finding.

### 3.3 How is the path read? `explain`

```console
$ confctl --systemd varnish explain 'Service.ExecStart[0][?@ =~ ^-a][-1]'
files read: /usr/lib/systemd/system/varnish.service, /etc/systemd/system/varnish.service.d/10-limits.conf, /etc/systemd/system/varnish.service.d/override.conf, /etc/systemd/system/varnish.service.d/zz-memory-override.conf
path: Service.ExecStart[0][?@ =~ ^-a][-1]
1. Service
   the 'Service' blocks at the top: every one
   -> 4 matches:
      Service  (/usr/lib/systemd/system/varnish.service:5)
      Service  (/etc/systemd/system/varnish.service.d/10-limits.conf:1)
      Service  (/etc/systemd/system/varnish.service.d/override.conf:1)
      Service  (/etc/systemd/system/varnish.service.d/zz-memory-override.conf:1)
2. ExecStart[0][?@ =~ ^-a][-1]
   'ExecStart' is a command line: ExecStart[LINE][ARG][VALUE] picks a line, an argument of it and a comma-separated value
   [0]: line number 0, counted from 0
   [?@ =~ ^-a]: the arguments for which '@ =~ ^-a' holds (in it @ is the argument)
   [-1]: the last value
   -> 2 matches:
      Service.ExecStart[0][1][0]  (/etc/systemd/system/varnish.service.d/override.conf:3)
      Service.ExecStart[0][2][1]  (/etc/systemd/system/varnish.service.d/override.conf:3)
```

- `[?@ =~ ^-a]` picks every `-a` argument, and `[-1]` the last piece of each: `PROXY` has one, `:6081` has only itself.

### 3.4 A check before a deploy

```console
$ confctl --systemd varnish test 'Service.LimitNOFILE >= 65536 and Service.ExecStart[0] =~ "-s malloc" and exists Service.MemoryMax'
true
```

- `Service.ExecStart[0]` is the whole command line, searched with a regular expression.

## Level 4: Taking it back

Every write is in the history, with the drop-ins it touched.

### 4.1 What changed

```console
$ confctl --systemd varnish history
#1    2026-12-09 10:03:07  root  confctl --systemd varnish set 'Service.ExecStart[0][?@ =~ ^-s][1]' 'sys:mem.installed / 4 + 0m' -i
      /etc/systemd/system/varnish.service.d/override.conf  (new)
#2    2026-12-09 10:06:14  root  confctl --systemd varnish set 'Service.ExecStart[0][6]' '-T localhost:6082' -i
      /etc/systemd/system/varnish.service.d/override.conf
#3    2026-12-09 10:09:21  root  confctl --systemd varnish rm 'Service.ExecStart[0][?@ =~ feature=]' -i
      /etc/systemd/system/varnish.service.d/override.conf
#4    2026-12-09 10:12:28  root  confctl --systemd varnish/zz-memory set Service.MemoryMax 'sys:mem.installed * 0.75 + 0M' --if 'sys:mem.installed > 8G' -i
      /etc/systemd/system/varnish.service.d/zz-memory-override.conf  (new)
```

- The newest change is last. `#N` is the ID for `undo`.

### 4.2 The cache size, back as it was

```console
$ confctl --systemd varnish undo 'Service.ExecStart[0][?@ =~ ^-s][1]' -i
confctl: undo #1 for Service.ExecStart[0][?@ =~ ^-s][1]: 4096m -> 256m  (confctl --systemd varnish set 'Service.ExecStart[0][?@ =~ ^-s][1]' 'sys:mem.installed / 4 + 0m' -i, 2026-12-09 10:03:07)
/etc/systemd/system/varnish.service.d/override.conf: updated
confctl: restarted varnish: ExecStart changed; systemd applies a unit's settings when the service starts
```

- `undo PATH` finds the newest change of that piece and sets the old value again: `256m`. The other arguments stay as they are now.

### 4.3 Remove the memory limit drop-in

```console
$ confctl --systemd varnish/zz-memory rm Service.MemoryMax -i
/etc/systemd/system/varnish.service.d/zz-memory-override.conf: removed
confctl: restarted varnish: MemoryMax changed; systemd applies a unit's settings when the service starts
```

- `rm` only removes from drop-ins. `zz-memory-override.conf` is left without settings, so it is deleted, and systemd reloads.
