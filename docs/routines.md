# Routines

Step-by-step recipes for the things you do with cnc week to week. Each
recipe is a sequence you can copy; the dry run in each step shows what will
happen before you add `-i`.

- [The daily loop: change, check, apply](#the-daily-loop-change-check-apply)
- [Set up a controller for production](#set-up-a-controller-for-production)
- [Run cnc serve and cncd as services](#run-cnc-serve-and-cncd-as-services)
- [Add a node](#add-a-node)
- [Several changes as one](#several-changes-as-one)
- [Roll out carefully: rolling apply](#roll-out-carefully-rolling-apply)
- [Take a node out of service and back](#take-a-node-out-of-service-and-back)
- [Replace hardware](#replace-hardware)
- [A NIC was swapped](#a-nic-was-swapped)
- [Reinstall a node / re-enroll](#reinstall-a-node--re-enroll)
- [Take back a change](#take-back-a-change)
- [Find and fix drift](#find-and-fix-drift)
- [What changed in a config file](#what-changed-in-a-config-file)
- [Set up monitoring and alerts](#set-up-monitoring-and-alerts)
- [Investigate an incident with logs](#investigate-an-incident-with-logs)
- [Watch logs live](#watch-logs-live)
- [Back up and restore the controller](#back-up-and-restore-the-controller)
- [Move the controller to a new machine](#move-the-controller-to-a-new-machine)
- [Check the store's integrity](#check-the-stores-integrity)
- [Start over (lab clusters)](#start-over-lab-clusters)
- [Scripting with JSON](#scripting-with-json)
- [Bash completion](#bash-completion)

## The daily loop: change, check, apply

```sh
cnc set app.nginx.worker_processes 8                 # 1. read the plan
cnc set app.nginx.worker_processes 8 -i -m "more workers"   # 2. write it
cnc plan app                                         # 3. what apply will do on the nodes
cnc apply app -i                                     # 4. do it
cnc status                                           # 5. anything still pending?
cnc log app | head                                   # 6. the history
```

Rules of thumb:

- Always read the dry run first. It lists **every** node that changes,
  including nodes that only reference the value you changed.
- Use `-m` for the why; it shows up in `cnc log` forever.
- `set` without `apply` changes nothing on servers. `status` tells you what
  is waiting.

## Set up a controller for production

```sh
sudo make install
cnc init prod --domain example.com
cnc set prod.cnc.controller 10.0.0.1:7531 -i    # the address agents will dial
cnc group add app --roles master,slave -i
...
```

Open TCP **7531** (agents to `cnc serve`) and **7600-7699** (agents to
`cnc analyse`, see `analyse.ports`) from the nodes to the controller.

Set `CNC_USER` if several people use the same Unix account, so the journal
names the right person:

```sh
export CNC_USER=alice
```

## Run cnc serve and cncd as services

`cnc serve -d` and `cncd run -d` daemonize by themselves. Under systemd,
run them in the foreground instead and let systemd supervise. These units
are examples, not shipped with cnc; adjust paths and the cluster name.

`/etc/systemd/system/cnc-serve.service` on the controller:

```ini
[Unit]
Description=cnc controller (serves agents)
After=network-online.target
Wants=network-online.target

[Service]
ExecStart=/usr/local/bin/cnc -c prod serve
Restart=always

[Install]
WantedBy=multi-user.target
```

`/etc/systemd/system/cncd.service` on each node:

```ini
[Unit]
Description=cnc agent
After=network-online.target
Wants=network-online.target

[Service]
ExecStart=/usr/local/bin/cncd run
Restart=always

[Install]
WantedBy=multi-user.target
```

```sh
systemctl daemon-reload && systemctl enable --now cnc-serve   # controller
systemctl daemon-reload && systemctl enable --now cncd        # node, after cncd enroll
journalctl -u cnc-serve -f
```

## Add a node

```sh
# controller
cnc enroll app app-4 --role slave              # the plan
cnc enroll app app-4 --role slave -i           # prints: cncd enroll 10.0.0.1:7531 <token>
cnc set app[app-4].net.vpc.ipv4 10.0.3.4/16 -i

# on app-4, as root, within 15 minutes
cncd enroll 10.0.0.1:7531 <token>
systemctl enable --now cncd                    # or: cncd run -d

# controller
cnc agents app                                 # app-4 is "up", with facts
cnc bind app[app-4].net.vpc                    # see its NICs
cnc bind app[app-4].net.vpc ens19 -i
cnc plan app[app-4]
cnc apply app[app-4] -i
```

If a load balancer front points at `app[*]`, the plan also shows the new
server line on the balancers; apply them too (`cnc apply lb -i`).

## Several changes as one

```sh
cat > tls.batch <<'EOF'
# enable TLS on the web front
set lb.web.front[https].listen 443
set lb.web.front[https].tls on
set lb.web.front[https].back cache[*]
set lb.web.front[https].back_port 80
EOF
cnc batch tls.batch                 # one plan for all
cnc batch tls.batch -i -m "https front"
```

One record means one `cnc undo` takes it all back.

## Roll out carefully: rolling apply

```sh
cnc apply app --rolling 2 --canary 1 --pause 10m        # see the batches
cnc apply app --rolling 2 --canary 1 --pause 10m -i
```

1. The first batch has `--canary` nodes; then `--rolling` at a time.
2. Before its batch, a node behind a load balancer is drained there.
3. After its batch, it is made ready again, which waits for HAProxy's health
   check: that is the gate.
4. Any failure stops the rollout. The rest stay pending in `cnc status`;
   fix the cause and run the same command again.

`--no-drain` skips the balancers; `--timeout` changes the 120 s drain/health
wait.

## Take a node out of service and back

```sh
cnc maint cache[0]           # which balancers, which server lines
cnc maint cache[0] -i        # drain, then out of service
cnc status                   # "..., in maintenance"
# ... do your work on the machine ...
cnc ready cache[0] -i        # back in, waits for the health check
```

While in maintenance the node sends no alerts. The runtime drain needs an
agent on the balancer and HAProxy's admin socket at
`/run/haproxy/admin.sock` (`stats socket ... level admin`), or set
`CNCD_HAPROXY_SOCK` for `cncd`.

## Replace hardware

The old server `app-2` (app[1]) dies; the new one is called `app-9`:

```sh
cnc replace app[1] --with app-9          # the plan
cnc replace app[1] --with app-9 -i       # prints the cncd enroll line and next steps
# on app-9: cncd enroll ...; start cncd
cnc bind app[1].net.vpc                  # if purposes were bound by MAC
cnc bind app[1].net.vpc 52:54:00:12:34:57 -i
cnc apply app[1] -i                      # writes the full config
cnc ready app[1] -i                      # back into its balancers
```

The node keeps index, roles and settings. It goes into maintenance first,
so it is not in a balancer until you say `ready`. New RAM or disks need no
command: they arrive as fact changes.

## A NIC was swapped

```sh
cnc bind app[2].net.vpc                  # the NICs the agent reports now
cnc bind app[2].net.vpc 52:54:00:aa:bb:cc -i
cnc apply app[2] -i
```

`--force` binds a NIC the agent has not reported.

## Reinstall a node / re-enroll

A reinstalled OS has a new agent key. Make a new token for the same node:

```sh
cnc enroll app app-3 -i     # existing node: just a new token
# on app-3: cncd enroll ...; start cncd
cnc apply app[2] -i
```

To lock out a node's agent (stolen disk, decommissioned):

```sh
cnc revoke app[2] -i
```

## Take back a change

```sh
cnc log app.nginx                         # find the record
cnc undo 15                               # plan
cnc undo 15 -i                            # a new record that reverts #15
cnc undo 15 app.nginx -i                  # only the part of #15 under app.nginx
cnc apply app -i
```

If a value changed again after #15, undo refuses that value and tells you
(`... changed after #15 (now ...)`); `--force` reverts anyway.

## Find and fix drift

Someone edited a file by hand on a node:

```
$ cnc drift
prod.app[0] app-1
  /etc/nginx/nginx.conf                    1.0.1  changed on the node

cnc drift adopt NODE FILE -i keeps the node's file; cnc drift revert NODE FILE -i puts cnc's back
$ echo $?
1
$ cnc drift app[0] -v                     # see the diff
```

Then either:

```sh
cnc drift revert app[0] /etc/nginx/nginx.conf -i   # cnc's version back, then reload
cnc drift adopt  app[0] /etc/nginx/nginx.conf -i   # keep the hand edit as the next version
```

`adopt` keeps lines cnc does not manage. A value cnc also sets is still
cnc's; change that one with `cnc set`. Run `cnc drift` from cron to catch
drift early; it exits 1 when something drifted.

## What changed in a config file

```sh
cnc versions app                                   # current versions
cnc versions app[0] -v                             # every version, record and time
cnc diff app[0] /etc/nginx/nginx.conf 1.0.0        # 1.0.0 vs current
cnc diff app[0] /etc/nginx/nginx.conf 1.0.0 1.0.1
```

## Set up monitoring and alerts

```sh
cnc set 'prod.mon.check[root].disk' / -i
cnc set 'prod.mon.check[mem].mem' yes -i
cnc set 'prod.app.mon.check[health].http' http://127.0.0.1/health -i
echo "$HOOK_SECRET" | cnc secret set ops-hook
cnc set 'prod.mon.notify[ops].webhook' https://hooks.example.com/cnc -i
cnc set 'prod.mon.notify[ops].secret' @secret:ops-hook -i
cnc mon test ops                  # does the hook receive it?
cnc mon --failed                  # daily look
cnc alerts                        # anything stuck?
```

More in [monitoring.md](monitoring.md).

## Investigate an incident with logs

```sh
cnc analyse -s incident-42 pull app --since 3h     # one session for the incident
cnc analyse pull db --since 3h                     # adds db to the same session
cnc analyse count by host,service per 1m           # where and when did it spike?
cnc analyse around 03:14:07 30s                    # everything around the moment
cnc analyse grep 'deadlock|timeout'
cnc analyse show app[1] --level warn --since 03:10 --until 03:20
cnc analyse export --since 03:10 > incident-42.json
cnc analyse drop incident-42                       # when done
```

Or open the shell and do the same interactively: `cnc analyse -s incident-42`.

## Watch logs live

```sh
cnc analyse follow app --level warn
cnc analyse follow db --source mysql
```

## Back up and restore the controller

```sh
cnc backup /safe/prod-$(date +%F).cnc-backup
cnc backup - | gpg -e -r ops@example.com > prod.cnc-backup.gpg      # stream it
```

The file holds the controller's private key (mode 600). Keep it safe.

Restore:

```sh
systemctl stop cnc-serve                 # restore refuses while cnc serve runs
cnc restore /safe/prod.cnc-backup        # what it holds and what it would do
cnc restore /safe/prod.cnc-backup -i     # old store moves to prod.before-restore-<time>
systemctl start cnc-serve
cnc fsck
```

## Move the controller to a new machine

1. Old machine: `cnc backup prod.cnc-backup`, copy it over securely.
2. New machine: `make install`, then `cnc restore prod.cnc-backup -i`.
3. Make the address the agents enrolled with (`cnc.controller`) point to
   the new machine (move the IP or DNS name).
4. Start `cnc serve`. Agents reconnect by themselves: the controller key
   came back with the backup. Check with `cnc agents`.

## Check the store's integrity

```sh
cnc fsck            # hash chain and snapshots; exits 1 on damage
```

If cnc warns `journal ... ends in an incomplete record; it is ignored`, a
write was cut off (power loss). The incomplete record is ignored; `cnc fsck`
reports it.

## Start over (lab clusters)

There is no `reset` command and no command that removes groups or nodes:
the journal is append-only by design. For a lab or a mistake right after
`init`, remove the cluster's store and init again (this deletes its
history, keys and enrolled agents):

```sh
cnc backup /tmp/lab-before-reset.cnc-backup      # just in case
rm -rf "${CNC_HOME:-/var/lib/cnc}/lab"
cnc init lab
```

To try things without touching a real store at all, point `CNC_HOME`
somewhere else: `export CNC_HOME=/tmp/cnc-lab`.

## Scripting with JSON

`-o json` gives a JSON array (one object per line for `logs -f` and
`analyse follow`). Examples with `jq`:

```sh
cnc status -o json | jq -r '.[] | select(.pending > 0) | .node'      # nodes with pending changes
cnc agents -o json | jq -r '.[] | select(.status == "down") | .host'  # agents that are down
cnc mon -o json | jq -r '.[] | select(.state == "crit") | "\(.host) \(.check)"'
cnc drift -o json | jq -r '.[] | select(.state != "ok") | "\(.host) \(.path)"'
cnc log -o json | jq '.[0]'                                           # newest record
```

## Bash completion

```sh
echo 'source <(cnc --bash-completion)' >> ~/.bashrc        # controller
echo 'source <(cncd --bash-completion)' >> ~/.bashrc       # nodes
```
