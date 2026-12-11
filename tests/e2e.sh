#!/bin/sh
# e2e.sh - end-to-end tests of the cnc command line against a store in a temp dir
#
#   sh tests/e2e.sh ./bin/cnc ./bin/cncd

CNC=${1:-./bin/cnc}
CNCD=${2:-./bin/cncd}
case $CNC in /*) ;; *) CNC=$(pwd)/$CNC ;; esac
case $CNCD in /*) ;; *) CNCD=$(pwd)/$CNCD ;; esac
CNC_HOME=$(mktemp -d)
CNC_USER=tester
export CNC_HOME CNC_USER
unset CNC_CLUSTER
server=
agent=
hap=
web=
hook=
trap '[ -n "$hap" ] && kill $hap 2>/dev/null; [ -n "$web" ] && kill $web 2>/dev/null; [ -n "$hook" ] && kill $hook 2>/dev/null; [ -n "$agent" ] && kill $agent 2>/dev/null; [ -n "$server" ] && kill $server 2>/dev/null; rm -rf "$CNC_HOME"' EXIT

pass=0
fail=0

ok() { pass=$((pass + 1)); }
bad() { fail=$((fail + 1)); echo "FAIL: $*" >&2; }

# expect NAME WANT CMD...: stdout of CMD must equal WANT
expect() {
    name=$1 want=$2
    shift 2
    got=$("$@" 2>&1)
    if [ "$got" = "$want" ]; then ok; else bad "$name"; printf '  want: %s\n  got:  %s\n' "$want" "$got" >&2; fi
}

# contains NAME TEXT CMD...: output of CMD must contain TEXT
contains() {
    name=$1 text=$2
    shift 2
    got=$("$@" 2>&1)
    case $got in *"$text"*) ok ;; *) bad "$name"; printf '  want text: %s\n  got: %s\n' "$text" "$got" >&2 ;; esac
}

# fails NAME CMD...: CMD must exit non-zero
fails() {
    name=$1
    shift
    if "$@" >/dev/null 2>&1; then bad "$name (exited 0)"; else ok; fi
}

c() { "$CNC" "$@"; }

# jexpect NAME WANT EXPR CMD...: CMD prints JSON; the Python EXPR over it (as d) must print WANT
jexpect() {
    name=$1 want=$2 expr=$3
    shift 3
    got=$("$@" 2>/dev/null | python3 -c "import json, sys; d = json.load(sys.stdin); print($expr)" 2>&1)
    if [ "$got" = "$want" ]; then ok; else bad "$name"; printf '  want: %s\n  got:  %s\n' "$want" "$got" >&2; fi
}

# ---- building the example cluster ----

c init prod --domain cluster-domain.com >/dev/null || bad "init"
fails "init twice" c init prod
c group add lb --roles active,standby -i >/dev/null || bad "group lb"
c group add lb.web --roles active,standby -i >/dev/null || bad "group lb.web"
c group add lb.db -i >/dev/null || bad "group lb.db"
c group add cache -i >/dev/null || bad "group cache"
c group add app --roles master,slave -i >/dev/null || bad "group app"
c group add search --roles master,data -i >/dev/null || bad "group search"
fails "subgroup needs parent" c group add x.y -i
fails "group exists" c group add app -i

for n in "lb.web lb-1 active" "lb.web lb-2 standby" "lb.db lb-3" "cache cache-1" \
         "app app-1 master" "app app-2 slave" "app app-3 slave" \
         "search os-1 master" "search os-2 master" "search os-3 master" "search os-4 data" "search os-5 data"; do
    set -- $n
    if [ -n "$3" ]; then c node add "$1" "$2" --role "$3" -i >/dev/null || bad "node $2"
    else c node add "$1" "$2" -i >/dev/null || bad "node $2"; fi
done
fails "unknown role" c node add app app-9 --role boss -i
fails "host twice" c node add app app-1 -i

contains "list --paths" "prod.app              roles: master, slave          nodes: app-1 [0] master, app-2 [1] slave, app-3 [2] slave" \
    c list --paths

# ---- dry run is the default ----

contains "dry run" "dry run: add -i" c set app[master].net.vpc.ipv4 10.0.3.1/16
fails "dry run wrote nothing" c get app[master].net.vpc.ipv4
contains "typo in a group" "no group 'ap'" c set ap[0].x 1 -i

cat > "$CNC_HOME/setup.cnc" <<'EOF'
# the example cluster
set prod.vpc.cidr 10.0.0.0/16
set app[master].net.vpc.ipv4 10.0.3.1/16
set app[1].net.vpc.ipv4 10.0.3.2/16
set app[2].net.vpc.ipv4 10.0.3.3/16
set cache[0].net.vpc.ipv4 10.0.4.1/16
set app.nginx.worker_processes 4
set app[master].nginx.worker_processes 8
set lb.web.front[https].proto http
set lb.web.front[https].listen 443
set lb.web.front[https].back cache[*]
set lb.web.front[https].back_port 80
set lb.web.monitor.target {{ @cache[*].net.vpc.ipv4 }}
set cache.varnish.backend[app].host {{ @app[*].net.vpc.ipv4 }}
set search.opensearch.jvm.heap {{ hw.ram / 2 }}
EOF
contains "batch" "wrote #" c batch "$CNC_HOME/setup.cnc" -i -m "example cluster"

# ---- reading ----

expect "get role" "10.0.3.1/16" c get app[master].net.vpc.ipv4
expect "get by host" "10.0.3.2/16" c get app[app-2].net.vpc.ipv4
expect "get domain form" "10.0.3.3/16" c get cluster-domain.com:app[2].net.vpc.ipv4
expect "get bracket form" "10.0.3.3/16" c get '[cluster-domain.com].app[2].net.vpc.ipv4'
expect "inherit group" "4  # group app" c get app[1].nginx.worker_processes --origin
expect "role beats group" "8  # role app[master]" c get app[0].nginx.worker_processes --origin
expect "several nodes" "prod.app[0].net.vpc.ipv4 = 10.0.3.1/16
prod.app[1].net.vpc.ipv4 = 10.0.3.2/16
prod.app[2].net.vpc.ipv4 = 10.0.3.3/16" c get 'app[*].net.vpc.ipv4'
expect "reference list" "10.0.3.1/16, 10.0.3.2/16, 10.0.3.3/16" c get cache[0].varnish.backend[app].host
expect "nested reference" "10.0.4.1/16" c get lb.web[0].monitor.target
expect "front server line" "10.0.4.1:80 check" c get lb.web[0].front[https].server[cache-1]
expect "range" "prod.app[1].net.vpc.ipv4 = 10.0.3.2/16
prod.app[2].net.vpc.ipv4 = 10.0.3.3/16" c get 'app[1..2].net.vpc.ipv4'
expect "calc kept for the node" "{{ hw.ram / 2 }}" c get search[os-4].opensearch.jvm.heap
fails "not set" c get app[1].nope
expect "use other cluster name" "10.0.0.0/16" c get prod.vpc.cidr

contains "list stored" "prod.app[master].nginx.worker_processes = 8" c list app
contains "list node state" "prod.app[0].nginx.worker_processes = 8  # role app[master]" c list app[0] --origin

# ---- a change shows every node it touches, through references ----

out=$(c set app[master].net.vpc.ipv4 10.0.3.10/16 2>&1)
case $out in *"prod.cache[0] cache-1"*"varnish.backend[app].host: 10.0.3.1/16, 10.0.3.2/16, 10.0.3.3/16 -> 10.0.3.10/16, 10.0.3.2/16, 10.0.3.3/16"*) ok ;;
    *) bad "plan follows references"; echo "$out" >&2 ;; esac
case $out in *"lb.web"*) bad "plan shows lb.web, which does not use app"; echo "$out" >&2 ;; *) ok ;; esac
c set app[master].net.vpc.ipv4 10.0.3.10/16 -i -m "new master address" >/dev/null || bad "set -i"
expect "after set" "10.0.3.10/16, 10.0.3.2/16, 10.0.3.3/16" c get cache[0].varnish.backend[app].host

# ---- cycles are refused ----

fails "reference to a value that is not set" c set app[1].a '@app[2].b' -i
c set app[1].a 1 -i >/dev/null || bad "set a"
c set app[2].b '{{ @app[1].a }}' -i >/dev/null || bad "set b"
expect "reference" "1" c get app[2].b
contains "cycle refused" "reference cycle" c set app[1].a '@app[2].b' -i
expect "cycle not written" "1" c get app[1].a
contains "literal @word stays" "@fallback" c set app.nginx.error_page '@fallback'

# ---- rm, --all, {{ rm }} ----

c set 'app[*].sysctl.vm.swappiness' 10 --all -i >/dev/null || bad "set --all"
expect "set --all" "10" c get app[2].sysctl.vm.swappiness
fails "several nodes need --all" c set 'app[*].x' 1 -i
c rm app[master].nginx.worker_processes -i >/dev/null || bad "rm"
expect "rm falls back to group" "4" c get app[0].nginx.worker_processes
c set app[2].nginx.worker_processes '{{ rm }}' -i >/dev/null || bad "set {{ rm }}"
fails "{{ rm }} hides group value" c get app[2].nginx.worker_processes

# ---- log, show, undo ----

contains "log" "new master address" c log
contains "log filter" "set prod.app[master].net.vpc.ipv4: 10.0.3.1/16 -> 10.0.3.10/16" c log app[master].net
out=$(c log app[master].net | head -1)
case $out in "["[0-9][0-9][0-9][0-9]-*"] [tester] #"[0-9]*" changeset: set prod.app[master].net.vpc.ipv4: 10.0.3.1/16 -> 10.0.3.10/16  # new master address") ok ;;
    *) bad "log line format"; echo "$out" >&2 ;; esac
case $(c log app[master].net --color=always) in *"$(printf '\033[36m[tester]')"*) ok ;; *) bad "log in color" ;; esac
case $(c get app[1].net.vpc.ipv4 --origin --color) in *"$(printf '\033[2m# node app[1]')"*) ok ;; *) bad "get origin in color" ;; esac
case $(c log) in *"$(printf '\033')"*) bad "color when not a terminal" ;; *) ok ;; esac
fails "bad --color" c log --color=sometimes
id=$(c log app[master].net | head -1 | awk '{sub("#", "", $4); print $4}')
contains "show" "sha256=" c show "$id"
c undo "$id" -i >/dev/null || bad "undo"
expect "undo restores" "10.0.3.1/16" c get app[master].net.vpc.ipv4
c set app[master].net.vpc.ipv4 10.0.3.20/16 -i >/dev/null
fails "undo of a changed value" c undo "$id" -i
contains "undo message" "undo #$id" c log

# ---- the journal ----

contains "fsck" "hash chain intact" c fsck
cp "$CNC_HOME/prod/journal" "$CNC_HOME/journal.bak"
sed -i 's/10.0.3.2\/16/10.0.3.99\/16/' "$CNC_HOME/prod/journal"
contains "fsck finds an edit" "was changed after it was written" c fsck
fails "a damaged journal is refused" c get app[1].net.vpc.ipv4
cp "$CNC_HOME/journal.bak" "$CNC_HOME/prod/journal"
printf '#999 2026-01-01T00:00:00Z x changeset sha256=0 prev=0\nset\tx\n' >> "$CNC_HOME/prod/journal"
contains "torn record" "incomplete record" c fsck
contains "torn record is ignored" "10.0.3.2/16" c get app[1].net.vpc.ipv4
cp "$CNC_HOME/journal.bak" "$CNC_HOME/prod/journal"

# ---- snapshots, backup and restore ----

# a snapshot every 4 records here; loading replays only what came after the newest
c list > "$CNC_HOME/list.before"
for v in 1 2 3 4 5; do CNC_SNAPSHOT_EVERY=4 "$CNC" set app.snap.n $v -i >/dev/null; done
CNC_SNAPSHOT_EVERY=4 "$CNC" rm app.snap.n -i >/dev/null
[ -n "$(ls "$CNC_HOME/prod/snapshots" 2>/dev/null)" ] && ok || bad "no snapshot made"
expect "same state from a snapshot" "$(cat "$CNC_HOME/list.before")" c list
contains "fsck checks snapshots" "each the same as a replay to its record" c fsck
for i in 1 2 3 4 5 6 7 8 9; do CNC_SNAPSHOT_EVERY=1 "$CNC" set app.snap.n $i -i >/dev/null; done
expect "only the newest snapshots are kept" "3" sh -c "ls '$CNC_HOME/prod/snapshots' | wc -l | tr -d ' '"
c rm app.snap.n -i >/dev/null
snap=$CNC_HOME/prod/snapshots/$(ls "$CNC_HOME/prod/snapshots" | sort -n | tail -1)
cp "$snap" "$CNC_HOME/snap.bak"
sed -i 's/^node\tapp\t1\tapp-2/node\tapp\t1\tapp-X/' "$snap"
contains "damaged snapshot is skipped" "is not used: its checksum" c get app[app-2].net.vpc.ipv4
expect "damaged snapshot: state from the journal" "10.0.3.2/16" sh -c "\"$CNC\" get app[app-2].net.vpc.ipv4 2>/dev/null"
fails "fsck finds a damaged snapshot" c fsck
cp "$CNC_HOME/snap.bak" "$snap"
c fsck >/dev/null && ok || bad "fsck after the snapshot came back"

contains "backup" "records up to #" c backup "$CNC_HOME/prod.backup"
expect "backup is private" "600" stat -c %a "$CNC_HOME/prod.backup"
contains "restore dry run" "dry run" env CNC_HOME="$CNC_HOME/new" "$CNC" restore "$CNC_HOME/prod.backup"
[ -d "$CNC_HOME/new/prod" ] && bad "restore dry run made a store" || ok
contains "restore on a new machine" "restored prod" env CNC_HOME="$CNC_HOME/new" "$CNC" restore "$CNC_HOME/prod.backup" -i
expect "restored state" "$(c list)" env CNC_HOME="$CNC_HOME/new" "$CNC" list
expect "restored log" "$(c log)" env CNC_HOME="$CNC_HOME/new" "$CNC" log
contains "restored is the default" "hash chain intact" env CNC_HOME="$CNC_HOME/new" "$CNC" fsck
contains "restore over a store moves it aside" "it moved to" env CNC_HOME="$CNC_HOME/new" "$CNC" restore "$CNC_HOME/prod.backup" -i
[ -n "$(ls -d "$CNC_HOME"/new/prod.before-restore-* 2>/dev/null)" ] && ok || bad "old store not kept"
expect "backup through a pipe" "$(c list)" sh -c "\"$CNC\" backup - 2>/dev/null | CNC_HOME='$CNC_HOME/pipe' \"$CNC\" restore - -i >/dev/null && CNC_HOME='$CNC_HOME/pipe' \"$CNC\" list"
sed 's/10.0.3.2\/16/10.0.3.66\/16/' "$CNC_HOME/prod.backup" > "$CNC_HOME/bad.backup"
contains "a changed backup is refused" "checksum does not match" env CNC_HOME="$CNC_HOME/bad" "$CNC" restore "$CNC_HOME/bad.backup" -i
[ -d "$CNC_HOME/bad/prod" ] && bad "a changed backup was restored" || ok
if command -v python3 >/dev/null 2>&1; then
    # rewritten with fresh checksums: the hash chain, or the path, still gives it away
    cat > "$CNC_HOME/rebackup.py" <<'PYEOF'
import hashlib, sys
src, dst, old, new = sys.argv[1:5]
data = open(src, 'rb').read()
body = data[:data.rindex(b'end ')]
out, p = [], 0
lines = body.split(b'\n', 1)
out.append(lines[0] + b'\n')
rest = lines[1]
while rest:
    hdr, rest = rest.split(b'\n', 1)
    f = hdr.split(b'\t')
    size = int(f[3])
    content, rest = rest[:size], rest[size + 1:]
    if f[1] == b'journal':
        content = content.replace(old.encode(), new.encode())
    if new.startswith('path:'):
        f[1] = new[5:].encode() if f[1] == old.encode() else f[1]
    f[3] = str(len(content)).encode()
    f[4] = hashlib.sha256(content).hexdigest().encode()
    out.append(b'\t'.join(f) + b'\n' + content + b'\n')
body = b''.join(out)
open(dst, 'wb').write(body + b'end ' + hashlib.sha256(body).hexdigest().encode() + b'\n')
PYEOF
    python3 "$CNC_HOME/rebackup.py" "$CNC_HOME/prod.backup" "$CNC_HOME/bad2.backup" 10.0.3.2/16 10.0.3.66/16
    contains "an edited journal in a backup is refused" "was changed after it was written" env CNC_HOME="$CNC_HOME/bad" "$CNC" restore "$CNC_HOME/bad2.backup" -i
    python3 "$CNC_HOME/rebackup.py" "$CNC_HOME/prod.backup" "$CNC_HOME/bad3.backup" journal "path:../../evil"
    contains "a path outside the store is refused" "not a file cnc keeps" env CNC_HOME="$CNC_HOME/bad" "$CNC" restore "$CNC_HOME/bad3.backup" -i
    [ -e "$CNC_HOME/evil" ] && bad "restore wrote outside the store" || ok
    [ -d "$CNC_HOME/bad/prod" ] && bad "a bad backup was restored" || ok
fi

# ---- log sources: what cncd reads on a node ----

lg=$CNC_HOME/logs
mkdir -p "$lg/rot" "$lg/dated" "$lg/glob"
printf '10.0.4.1 - - [11/Dec/2026:02:00:01 +0100] "GET / HTTP/1.1" 200 612 "-" "curl"\n10.0.4.1 - - [11/Dec/2026:02:00:02 +0100] "GET /x HTTP/1.1" 404 0 "-" "curl"\n' | gzip > "$lg/rot/access.log.2.gz"
printf '10.0.4.1 - - [11/Dec/2026:03:00:01 +0100] "GET /cart HTTP/1.1" 502 0 "-" "curl"\n' > "$lg/rot/access.log.1"
printf '10.0.4.1 - - [11/Dec/2026:04:00:01 +0100] "GET / HTTP/1.1" 200 612 "-" "curl"\n10.0.4.1 - - [11/Dec/2026:04:00:01 +0100] "POST /api HTTP/1.1" 201 12 "-" "curl"\n' > "$lg/rot/access.log"
printf 'not a log\n' > "$lg/rot/access.log.bak"
expect "rotation order" "$lg/rot/access.log.2.gz gzip
$lg/rot/access.log.1 plain
$lg/rot/access.log plain" sh -c "\"$CNCD\" logs files '$lg/rot/access.log' | awk 'NR > 1 {print \$1, \$2}'"
contains "format found" "format clf" "$CNCD" logs files "$lg/rot/access.log"
expect "records across rotated and gzip files, in order" "02:00:01 02:00:02 03:00:01 04:00:01 04:00:01" sh -c "TZ=Europe/Berlin \"$CNCD\" logs parse '$lg/rot/access.log' | cut -c13-20 | tr '\n' ' ' | sed 's/ \$//'"
expect "access log levels from the status" "- warn error - -" sh -c "\"$CNCD\" logs parse '$lg/rot/access.log' | awk '{print \$3}' | tr -d '[]' | sed 's/^info\$/-/' | tr '\n' ' ' | sed 's/ \$//'"
expect "level filter" "1" sh -c "\"$CNCD\" logs parse '$lg/rot/access.log' --level error | wc -l | tr -d ' '"
expect "since skips older files" "2" sh -c "\"$CNCD\" logs parse '$lg/rot/access.log' --since 1796958000 | wc -l | tr -d ' '"
expect "until" "3" sh -c "\"$CNCD\" logs parse '$lg/rot/access.log' --until 1796954401 | wc -l | tr -d ' '"
expect "grep" "1" sh -c "\"$CNCD\" logs parse '$lg/rot/access.log' --grep 'POST /api' | wc -l | tr -d ' '"
fails "bad level" "$CNCD" logs parse "$lg/rot/access.log" --level loud
fails "bad time" "$CNCD" logs parse "$lg/rot/access.log" --since soon
if command -v python3 >/dev/null 2>&1; then
    jexpect "json records: epoch ms, file, offset, seq" "1796950801000 access.log.2.gz 0 0 1796950802000 78 1" "d[0]['ms'], d[0]['file'].split('/')[-1], d[0]['offset'], d[0]['seq'], d[1]['ms'], d[1]['offset'], d[1]['seq']" "$CNCD" logs parse "$lg/rot/access.log" -o json
fi
printf '2026-12-11 04:20:27,123 ERROR [main] Something failed\njava.lang.IllegalStateException: boom\n\tat com.shop.Cart.add(Cart.java:42)\n2026-12-11 04:20:28,001 INFO  [main] recovered\n' > "$lg/app.log"
expect "multi-line record" "2" sh -c "\"$CNCD\" logs parse '$lg/app.log' | grep -c '^\['"
contains "stack trace kept with its record" "boom" sh -c "\"$CNCD\" logs parse '$lg/app.log' --level error"
expect "zone for times without one" "[2026-12-11 03:20:27.123]" sh -c "TZ=UTC \"$CNCD\" logs parse '$lg/app.log' --tz Europe/Berlin | head -1 | cut -c1-25"
for d in 20261209 20261210; do printf '2026-12-%s 10:00:00 day %s\n' "${d#202612}" "$d" | gzip > "$lg/dated/app.log-$d.gz"; done
printf '2026-12-11 10:00:00 today\n' > "$lg/dated/app.log"
expect "dateext order" "day 20261209|day 20261210|today" sh -c "\"$CNCD\" logs parse '$lg/dated/app.log' | sed 's/.* 10:00:00 //' | paste -sd'|'"
printf '2026-12-11 01:00:00 b\n' > "$lg/glob/app-b.log"; touch -d '2026-12-11 01:00' "$lg/glob/app-b.log"
printf '2026-12-11 02:00:00 a\n' > "$lg/glob/app-a.log"; touch -d '2026-12-11 02:00' "$lg/glob/app-a.log"
expect "a pattern is ordered by age" "b|a" sh -c "\"$CNCD\" logs parse '$lg/glob/app-*.log' | sed 's/.* //' | paste -sd'|'"
seq 1 300000 | sed 's/^/2026-12-11 04:20:27 line /' > "$lg/big.log"
gzip -c "$lg/big.log" > "$lg/big.log.gz"
"$CNCD" __gunzip "$lg/big.log.gz" | cmp -s - "$lg/big.log" && ok || bad "gzip: same as the original"
cat "$lg/big.log.gz" "$lg/rot/access.log.2.gz" > "$lg/two.gz"
expect "gzip with two members" "300002" sh -c "\"$CNCD\" __gunzip '$lg/two.gz' | wc -l | tr -d ' '"
head -c 2000 "$lg/big.log.gz" > "$lg/cut.gz"
contains "a gzip file cut short" "cut short" "$CNCD" __gunzip "$lg/cut.gz"
expect "records from a big gzip file" "300000" sh -c "\"$CNCD\" logs parse '$lg/big.log.gz' | wc -l | tr -d ' '"
contains "journal without libsystemd" "need libsystemd.so.0" env CNCD_LIBSYSTEMD=/nonexistent "$CNCD" logs parse journal:ssh.service
contains "no files" "no files" "$CNCD" logs files "$lg/none.log"

# each node's sources, on the controller: its settings, and what its layers bring
contains "sources from a layer" "nginx-access     /var/log/nginx/access.log" c analyse sources app[1]
c set 'app.logs.source[shop].path' '/srv/shop/log/app-*.log' -i >/dev/null
c set 'app.logs.source[nginx-access].off' yes -i >/dev/null
out=$(c analyse sources app[1])
case $out in *"shop             /srv/shop/log/app-*.log"*) ok ;; *) bad "a set source"; echo "$out" >&2 ;; esac
case $out in *nginx-access*) bad "a source turned off" ;; *) ok ;; esac
c set 'db.logs.source[mysql].journal' mysql -i >/dev/null 2>&1 || c set 'cache.logs.source[varnishlog].journal' varnishncsa -i >/dev/null
contains "journal source" "journal:" c analyse sources
c rm 'app.logs.source[shop].path' -i >/dev/null
c rm 'app.logs.source[nginx-access].off' -i >/dev/null

# ---- completion ----

expect "complete selector" "cache[0]
cache[cache-1]" c complete 'cache['
expect "complete path" "app[0].net.backend
app[0].net.vpc." c complete 'app[0].net.'
contains "complete pkg unset" "app[0].pkg[" c complete 'app[0].p'
contains "complete net unset" "app[master].net." c complete 'app[master].n'
expect "complete pkg field" "app[0].pkg[redis].version" c complete 'app[0].pkg[redis].'
contains "complete net field" "app[0].net.lan.ipv4" c complete 'app[0].net.lan.'
contains "complete mon field" "prod.mon.check[root].disk" c complete 'prod.mon.check[root].d'
contains "complete with cluster" "prod.search[master]" c complete prod.sea
contains "bash script" "complete -F _cnc cnc" c --bash-completion

# the bash script itself: bc WORD... runs _cnc as bash would with the cursor on the
# last word; timeout is a no-op here so a slow sanitizer build still answers
cnc_dir=$(cd "$(dirname "$CNC")" && pwd)
bc() {
    PATH=$cnc_dir:$PATH bash -c 'source <(cnc --bash-completion)
        timeout() { shift; "$@"; }; compopt() { :; }
        COMP_WORDS=(cnc "$@"); COMP_CWORD=$#; _cnc; printf "%s\n" "${COMPREPLY[@]}"' cnc "$@"
}
# every command in cnc --help, by its whole name and by its first two letters
for w in $(c --help | sed -n 's/^  \([a-z][a-z]*\) .*/\1/p' | sort -u); do
    contains "bash: command $w" "$w" bc ""
    contains "bash: command $w from ${w%"${w#??}"}" "$w" bc "${w%"${w#??}"}"
done
expect "bash: gr" "group" bc gr
for sw in "group add" "node add" "drift adopt" "drift revert" "mon test" "secret set" "secret list" "secret rm" \
    "analyse sources" "analyse fetch" "analyse pull" "analyse follow" "analyse show" "analyse export" \
    "analyse grep" "analyse around" "analyse count" "analyse list" "analyse use" "analyse drop" "analyze pull"; do
    cmd=${sw% *} w=${sw#* }
    contains "bash: $sw" "$w" bc "$cmd" "${w%"${w#?}"}"
done
expect "bash: group a" "add" bc group a
contains "bash: node add GROUP" "cache[0]" bc node add cach
contains "bash: address" "app[0].net." bc get 'app[0].n'
contains "bash: address after -o json" "app[0].net." bc -o json get 'app[0].n'
contains "bash: address after -c" "cache[0]" bc -c prod get 'cache['
contains "bash: drift adopt NODE" "cache[0]" bc drift adopt 'cache['
contains "bash: mon test NOTIFY NODES" "cache[0]" bc mon test ops 'cache['
contains "bash: analyse fetch NODES" "cache[0]" bc analyse fetch 'cache['
expect "bash: no address for a value" "" bc set 'app.x' ''
expect "bash: no address for mon test NOTIFY" "" bc mon test ''
contains "bash: cluster for use" "prod" bc use pr
contains "bash: cluster for -c" "prod" bc -c pr
expect "bash: -o values" "json
text" bc get -o ''
contains "bash: option" "--origin" bc get --or
expect "bash: --color=" "always
never
auto" bc get --color = ''
expect "bash: --color=a" "always
auto" bc get --color = a

# ---- cnc use ----

c init test >/dev/null
fails "new default has no groups" c get app[0].x
c use prod
expect "use" "10.0.3.2/16" c get app[1].net.vpc.ipv4
expect "-c" "10.0.3.2/16" c -c prod get app[1].net.vpc.ipv4

# ---- apply to simulated nodes (needs python3 for confctl) ----

if command -v python3 >/dev/null 2>&1; then
    l() { "$CNC" -c lab "$@"; }
    sim=$CNC_HOME/lab/sim
    l init lab >/dev/null
    l group add app --roles master,slave -i >/dev/null
    l group add cache -i >/dev/null
    l node add app app-1 --role master -i >/dev/null
    l node add app app-2 --role slave -i >/dev/null
    l node add cache cache-1 -i >/dev/null
    cat > "$CNC_HOME/lab.cnc" <<'EOF'
set app[0].hostname app-1
set app[0].net.vpc.mac 52:54:00:12:34:56
set app[0].net.vpc.ipv4 10.0.3.1/16
set app[1].net.vpc.dev ens19
set app[1].net.vpc.ipv4 10.0.3.2/16
set app.nginx.http.server[example.com].listen 80
set app.nginx.worker_processes 4
set app.sysctl.vm.swappiness 10
set cache.varnish.backend[app].host {{ @app[master].net.vpc.addr }}
set cache[0].hw.ram 16G
set cache.redis.maxmemory {{ hw.ram / 4 }}
set app.pkg[nginx].version 1.26
set app.users[deploy].uid 1001
EOF
    l batch "$CNC_HOME/lab.cnc" -i >/dev/null || bad "lab batch"
    contains "status before" "never      8 settings" l status app[0]
    contains "plan shows confctl lines" "set 'http.server[example.com].listen' '80'" l plan
    [ -d "$sim" ] && bad "plan wrote files"
    out=$(l apply -i 2>&1)
    case $out in *"wrote #"*"3 nodes changed, 0 failed"*) ok ;; *) bad "apply"; echo "$out" >&2 ;; esac
    case $out in *"users has no module yet; not applied"*) ok ;; *) bad "unknown layer reported"; echo "$out" >&2 ;; esac
    contains "pkg on a simulated node" "pkg install nginx 1.26" cat "$sim/app.0/.cnc-actions"
    expect "hostname file" "app-1" cat "$sim/app.0/etc/hostname"
    expect "nginx via confctl" "worker_processes 4;
http {
    server {
        server_name example.com;
        listen 80;
    }
}" cat "$sim/app.0/etc/nginx/nginx.conf"
    contains "networkd by mac" "MACAddress=52:54:00:12:34:56" cat "$sim/app.0/etc/systemd/network/10-cnc-vpc.network"
    contains "networkd by name" "Name=ens19" cat "$sim/app.1/etc/systemd/network/10-cnc-vpc.network"
    contains "networkd address" "Address=10.0.3.2/16" cat "$sim/app.1/etc/systemd/network/10-cnc-vpc.network"
    expect "sysctl" "# written by cnc; change it with cnc
vm.swappiness = 10" cat "$sim/app.1/etc/sysctl.d/90-cnc.conf"
    expect "calc from facts" "maxmemory 4G" cat "$sim/cache.0/etc/redis/redis.conf"
    contains "reference without prefix" '.host = "10.0.3.1";' cat "$sim/cache.0/etc/varnish/default.vcl"
    contains "skipped layer stays pending" "1 setting" l status app[0]
    contains "other node up to date" "up to date" l status cache

    # hand edits on the node survive: confctl changes only what cnc sets
    printf '# local tuning\nevents {\n    worker_connections 512;\n}\n' >> "$sim/app.1/etc/nginx/nginx.conf"
    l set app[0].net.vpc.ipv4 10.0.3.10/16 -i >/dev/null
    l rm app.nginx.worker_processes -i >/dev/null
    out=$(l plan 2>&1)
    case $out in *"varnish.backend[app].host: 10.0.3.1 -> 10.0.3.10"*) ok ;; *) bad "plan follows reference"; echo "$out" >&2 ;; esac
    l apply -i >/dev/null || bad "second apply"
    contains "reference applied" '.host = "10.0.3.10";' cat "$sim/cache.0/etc/varnish/default.vcl"
    out=$(cat "$sim/app.1/etc/nginx/nginx.conf")
    case $out in *worker_processes\ 4*) bad "rm not applied"; echo "$out" >&2 ;; *) ok ;; esac
    case $out in *"worker_connections 512"*) ok ;; *) bad "hand edit lost"; echo "$out" >&2 ;; esac
    contains "apply in log" "cache[0] ok: layers: redis,varnish" l log cache
    # each file cnc wrote has a version: a setting removed is MAJOR
    contains "versions" "/etc/nginx/nginx.conf                    2.0.0" l versions app[1]
    contains "versions -v" "/etc/nginx/nginx.conf                    1.0.0" l versions app[1] -v
    contains "first version of a host file" "/etc/sysctl.d/90-cnc.conf                1.0.0" l versions app[1]
    expect "no drift" "no drift: every file cnc wrote is as it wrote it" l drift app[1]
    echo '# by hand' >> "$sim/app.1/etc/sysctl.d/90-cnc.conf"
    contains "drift" "/etc/sysctl.d/90-cnc.conf                1.0.0  changed on the node" l drift app[1]
    fails "drift exits non-zero" l drift app[1]
    contains "drift -v" "+# by hand" l drift app[1] -v
    contains "revert dry run" "dry run" l drift revert app[1] /etc/sysctl.d/90-cnc.conf
    contains "revert dry run keeps the file" "# by hand" cat "$sim/app.1/etc/sysctl.d/90-cnc.conf"
    contains "revert" "reverted /etc/sysctl.d/90-cnc.conf to 1.0.0" l drift revert app[1] /etc/sysctl.d/90-cnc.conf -i
    expect "reverted file" "# written by cnc; change it with cnc
vm.swappiness = 10" cat "$sim/app.1/etc/sysctl.d/90-cnc.conf"
    contains "revert reloads" "restart systemd-sysctl" cat "$sim/app.1/.cnc-actions"
    echo '# by hand' >> "$sim/app.1/etc/sysctl.d/90-cnc.conf"
    contains "adopt" "adopted /etc/sysctl.d/90-cnc.conf as 1.0.1" l drift adopt app[1] /etc/sysctl.d/90-cnc.conf -i
    expect "no drift after adopt" "no drift: every file cnc wrote is as it wrote it" l drift app[1]
    contains "drift in the log" "app[1] adopted: /etc/sysctl.d/90-cnc.conf as 1.0.1" l log app[1]
    contains "nothing to revert" "nothing to revert" l drift revert app[1] /etc/sysctl.d/90-cnc.conf -i
    contains "versions in the log" "versions: /etc/nginx/nginx.conf 2.0.0" l log app[1]
    contains "diff between versions" "-worker_processes 4;" l diff app[1] /etc/nginx/nginx.conf 1.0.0
    contains "diff labels" "+++ /etc/nginx/nginx.conf 2.0.0" l diff app[1] /etc/nginx/nginx.conf 1.0.0 2.0.0
    fails "diff of an unknown version" l diff app[1] /etc/nginx/nginx.conf 9.9.9
    l set app.nginx.http.server[example.com].listen 81 -i >/dev/null
    contains "a changed value is PATCH" "/etc/nginx/nginx.conf 2.0.0 -> 2.0.1" l apply app[1] -i

    # -o json on the read commands
    jexpect "json get" "10.0.3.2/16 app-2 lab.app[1]" "d[0]['value'], d[0]['host'], d[0]['node']" l get app[1].net.vpc.ipv4 -o json
    jexpect "json get several" "2" "len(d)" l get 'app[*].net.vpc.ipv4' --output=json
    jexpect "json list" "True" "any(x['address'] == 'lab.app[1].net.vpc.ipv4' for x in d)" l list app[1] -o json
    jexpect "json log" "apply True" "d[0]['kind'], all(isinstance(x['id'], int) for x in d)" l log -o json
    jexpect "json log has no color" "False" "any('\\x1b' in c for x in d for c in x['changes'])" l --color=always log -o json
    jexpect "json status" "lab.app[0] False" "d[0]['node'], d[0]['maintenance']" l status -o json
    jexpect "json versions" "2.0.1" "[x['version'] for x in d if x['node'] == 'lab.app[1]' and x['path'] == '/etc/nginx/nginx.conf'][0]" l versions app[1] -o json
    jexpect "json versions -v" "1.0.0 2.0.0 2.0.1" "' '.join(sorted(x['version'] for x in d if x['path'] == '/etc/nginx/nginx.conf'))" l versions app[1] -v -o json
    jexpect "json drift" "ok" "set(x['state'] for x in d).pop()" l drift app[1] -o json
    echo '# by hand' >> "$sim/app.1/etc/sysctl.d/90-cnc.conf"
    jexpect "json drift changed" "/etc/sysctl.d/90-cnc.conf" "[x['path'] for x in d if x['state'] != 'ok'][0]" l drift app[1] -o json
    fails "json drift exits non-zero" l drift app[1] -o json
    l drift revert app[1] /etc/sysctl.d/90-cnc.conf -i >/dev/null
    fails "bad output format" l get app[1].net.vpc.ipv4 -o yaml
    l set app.nginx.http.server[example.com].root /srv -i >/dev/null
    contains "an added setting is MINOR" "/etc/nginx/nginx.conf 2.0.1 -> 2.1.0" l apply app[1] -i
    l rm app[0].net.vpc.mac -i >/dev/null
    contains "net without binding fails" "neither .mac nor .dev" l apply app[0] -i
    contains "failed layer stays pending" "settings" l status app[0]
    l set cache[0].hw.ram '{{ rm }}' -i >/dev/null
    contains "plan names the missing fact" "hw.ram is not known on this node (the agent reports it)" l plan cache

    # services and the firewall
    l set app.svc[nginx].state running -i >/dev/null
    l set app.svc[nginx].enabled yes -i >/dev/null
    l set app.fw.policy drop -i >/dev/null
    l set app.fw.allow[http] 80/tcp -i >/dev/null
    l set app[1].fw.allow[ssh] '22/tcp from 10.0.0.0/16,fd00::/8' -i >/dev/null
    l set app[1].fw.deny[smtp] 25/tcp -i >/dev/null
    out=$(l plan app[1] 2>&1)
    case $out in *"svc enable nginx"*"svc start nginx"*) ok ;; *) bad "svc plan"; echo "$out" >&2 ;; esac
    l apply app[1] -i >/dev/null 2>&1
    expect "nft file" "# written by cnc; change it with cnc
table inet cnc
delete table inet cnc
table inet cnc {
    chain input {
        type filter hook input priority 0; policy drop;
        ct state established,related accept
        iif lo accept
        tcp dport 25 drop comment \"smtp\"
        tcp dport 80 accept comment \"http\"
        ip saddr { 10.0.0.0/16 } tcp dport 22 accept comment \"ssh\"
        ip6 saddr { fd00::/8 } tcp dport 22 accept comment \"ssh\"
    }
}" cat "$sim/app.1/etc/nftables.d/cnc.nft"
    contains "svc and nft actions" "svc start nginx" cat "$sim/app.1/.cnc-actions"
    contains "nft action" "nft /etc/nftables.d/cnc.nft" cat "$sim/app.1/.cnc-actions"
    l set app.svc[nginx].state stopped -i >/dev/null
    contains "only what changed" "svc stop nginx" l plan app[1]
    case $(l plan app[1]) in *"svc enable"*) bad "unchanged svc planned again" ;; *) ok ;; esac
    l set app[1].fw.allow[bad] 'eighty/tcp' -i >/dev/null
    contains "bad fw rule" "PORT[-PORT]/tcp|udp" l plan app[1]
    l rm app[1].fw.allow[bad] -i >/dev/null
    l set app.svc[nginx].state sleeping -i >/dev/null
    contains "bad svc state" "running or stopped" l plan app[1]
    l set app.svc[nginx].state stopped -i >/dev/null

    # a load balancer front: one server line per node behind it, disabled in maintenance
    l group add lb -i >/dev/null
    l node add lb lb-1 -i >/dev/null
    l set app[1].net.vpc.ipv4 10.0.3.2/16 -i >/dev/null 2>&1
    l set lb.front[web].listen 80 -i >/dev/null
    l set lb.front[web].back 'app[*]' -i >/dev/null
    l set lb.front[web].balance roundrobin -i >/dev/null
    contains "derived server" "front[web].server[app-2] = 10.0.3.2:80 check  # derived from front[web].back" l list lb[0] --origin
    l apply lb -i >/dev/null || bad "apply lb"
    hcfg=$sim/lb.0/etc/haproxy/haproxy.cfg
    contains "haproxy frontend" "frontend web
    bind *:80
    mode http
    default_backend web" cat "$hcfg"
    contains "haproxy servers" "    server app-1 10.0.3.10:80 check
    server app-2 10.0.3.2:80 check" cat "$hcfg"
    l set lb.sysctl.vm.swappiness 5 -i >/dev/null
    out=$(l maint app[1] 2>&1)
    case $out in *"front[web].server[app-2]: 10.0.3.2:80 check -> 10.0.3.2:80 check disabled"*"(no agent: config only)"*) ok ;;
        *) bad "maint dry run"; echo "$out" >&2 ;; esac
    case $(cat "$hcfg") in *disabled*) bad "maint dry run wrote the config" ;; *) ok ;; esac
    contains "maint" "no agent, so no runtime drain of web/app-2" l maint app[1] -i
    contains "disabled in config" "server app-2 10.0.3.2:80 check disabled" cat "$hcfg"
    contains "status shows maintenance" "in maintenance" l status app[1]
    contains "maint applies only the front" "1 setting" l status lb
    contains "maint twice" "already in maintenance" l maint app[1] -i
    l ready app[1] -i >/dev/null || bad "ready"
    out=$(cat "$hcfg")
    case $out in *disabled*) bad "ready left the server disabled"; echo "$out" >&2 ;; *) ok ;; esac
    contains "ready in log" "ready app[1]" l log
    l set lb.front[dns].proto udp -i >/dev/null
    l set lb.front[dns].listen 53 -i >/dev/null
    l set lb.front[dns].back 'app[*]' -i >/dev/null
    contains "udp front" "udp needs another engine than HAProxy" l plan lb
    l rm lb.front[dns].proto -i >/dev/null
    l rm lb.front[dns].listen -i >/dev/null
    l rm lb.front[dns].back -i >/dev/null

    # new hardware: same index, roles and settings; the balancers follow; NICs bound again
    l set app[0].net.vpc.mac 52:54:00:12:34:56 -i >/dev/null
    l apply -i >/dev/null 2>&1
    out=$(l replace app[0] --with app-9 2>&1)
    case $out in *"host app[0]: app-1 -> app-9"*"hostname: app-1 -> app-9"*"front[web].server[app-9]: (none) -> 10.0.3.10:80 check disabled"*"with -i, also"*) ok ;;
        *) bad "replace dry run"; echo "$out" >&2 ;; esac
    fails "replace with a used host" l replace app[0] --with app-2
    fails "replace with a role name" l replace app[0] --with master
    out=$(l replace app[0] --with app-9 -i 2>&1)
    case $out in *"cncd enroll "*"cnc bind app[0].net.vpc"*"cnc apply app[0] -i"*"cnc ready app[0] -i"*) ok ;;
        *) bad "replace"; echo "$out" >&2 ;; esac
    expect "replaced host" "app-9" l get app[master].hostname
    expect "replaced keeps role and settings" "10.0.3.10/16" l get app[master].net.vpc.ipv4
    expect "new host addresses it" "app-9" l get app[app-9].hostname
    contains "new server line, disabled" "server app-9 10.0.3.10:80 check disabled" cat "$hcfg"
    case $(cat "$hcfg") in *"server app-1 "*) bad "old server line left" ;; *) ok ;; esac
    contains "replaced node starts over" "never" l status app[0]
    contains "replaced is in maintenance" "in maintenance" l status app[0]
    contains "replace in log" "host app[0]: app-1 -> app-9" l log app[0]
    fails "replace cannot be undone by undo" l undo "$(l log | awk '$5 == "replace:" {sub("#", "", $4); print $4; exit}')"
    l set app[0].hw.nic.eth0.mac 52:54:00:00:00:99 -i >/dev/null
    l set app[0].hw.nic.eth1.mac 52:54:00:00:00:98 -i >/dev/null
    expect "bind lists NICs" "lab.app[0] app-9, net.vpc:
  eth0         52:54:00:00:00:99  unbound
  eth1         52:54:00:00:00:98  unbound" l bind app[0].net.vpc
    contains "bind refuses an unknown NIC" "reported no NIC 52:54:00:00:00:77" l bind app[0].net.vpc 52:54:00:00:00:77 -i
    out=$(l bind app[0].net.vpc 52:54:00:00:00:98 -i 2>&1)
    case $out in *"net.vpc.mac: 52:54:00:12:34:56 -> 52:54:00:00:00:98"*"wrote #"*) ok ;; *) bad "bind by mac"; echo "$out" >&2 ;; esac
    contains "bound" "eth1         52:54:00:00:00:98  net.vpc" l bind app[0].net.vpc
    contains "one NIC, one purpose" "already bound to net.vpc" l bind app[0].net.wan eth1
    out=$(l bind app[0].net.vpc eth0 -i 2>&1)
    case $out in *"net.vpc.dev: (none) -> eth0"*"rm  lab.app[0].net.vpc.mac"*) ok ;; *) bad "bind by dev"; echo "$out" >&2 ;; esac
    l apply app[0] -i >/dev/null 2>&1
    contains "full config on the new host" "app-9" cat "$sim/app.0/etc/hostname"
    contains "bound network file" "Name=eth0" cat "$sim/app.0/etc/systemd/network/10-cnc-vpc.network"
    l ready app[0] -i >/dev/null || bad "ready after replace"
    contains "back in" "server app-9 10.0.3.10:80 check
" cat "$hcfg"
else
    echo "e2e: python3 not found; apply tests need it for confctl" >&2
    bad "python3 missing"
fi

# ---- agents: enrollment, facts, reads and completion over the protocol ----

f() { "$CNC" -c farm "$@"; }
d() { CNCD_HOME=$CNC_HOME/agent "$CNCD" "$@"; }
f init farm -i >/dev/null
f group add web -i >/dev/null
f group add db -i >/dev/null
f set web.app.port 8080 -i >/dev/null
f set web[0].hw.ram 8G -i >/dev/null 2>&1   # no node yet: fails, which is fine
contains "enroll dry run" "with -i, also a one-time enrollment token" f enroll web web-1
[ -d "$CNC_HOME/farm/keys" ] && bad "enroll dry run made keys"
out=$(f enroll web web-1 -i 2>&1)
case $out in *"add node web[0] web-1"*"cncd enroll "*) ok ;; *) bad "enroll"; echo "$out" >&2 ;; esac
token=$(printf '%s\n' "$out" | awk '$1 == "cncd" && $2 == "enroll" {print $4}')
f set web[0].hw.ram 8G -i >/dev/null

# started directly, not through f(): $! must be the server itself, or kill misses it
# checks every 300 ms, an agent silent after 2.5 s; alerts grouped within 1 s, tried again after 300 ms
CNC_MON_TICK_MS=300 CNC_MON_SILENT_MS=2500 CNC_MON_GROUP_MS=1000 CNC_MON_RETRY_MS=300 CNC_MON_QUEUE_MS=200 "$CNC" -c farm serve --listen 127.0.0.1:0 >"$CNC_HOME/serve.out" 2>"$CNC_HOME/serve.log" &
server=$!
port=
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
    port=$(sed -n 's/.* on 127\.0\.0\.1:\([0-9]*\),.*/\1/p' "$CNC_HOME/serve.out")
    [ -n "$port" ] && break
    sleep 0.2
done
[ -n "$port" ] || bad "serve did not start: $(cat "$CNC_HOME/serve.log")"
ctl=127.0.0.1:$port

# a token with the right id and a wrong secret, a used one, an expired one
wrong=$(printf '%s' "$token" | cut -c1-16)$(printf '%064d' 0)
contains "wrong token refused" "enrollment refused" d enroll "$ctl" "$wrong"
contains "enrolled" "enrolled as farm.web[0]" d enroll "$ctl" "$token"
contains "token works once" "enrollment refused" d enroll "$ctl" "$token"
fails "malformed token" d enroll "$ctl" abc
expired=$(CNC_TOKEN_TTL=1 f enroll db db-1 -i | awk '$1 == "cncd" && $2 == "enroll" {print $4}')
sleep 2
contains "expired token refused" "enrollment refused" env CNCD_HOME="$CNC_HOME/agent2" "$CNCD" enroll "$ctl" "$expired"

# facts: measured ones, and the ones written down in CNCD_HOME/facts, which win
printf 'hw.ram = 16G\nrack = r12\n' > "$CNC_HOME/agent/facts"
contains "facts listed locally" "rack = r12" d facts
contains "run once" "reported web[0] facts" d run --once
expect "fact beats a stored value" "16G" f get web[0].hw.ram
contains "fact origin" "fact web[0]" f get web[0].hw.ram --origin
contains "measured fact" "hw.cpus" f list web[0]
contains "first report logged" "web[0] facts: first report" f log
printf 'hw.ram = 32G\nrack = r12\n' > "$CNC_HOME/agent/facts"
d run --once >/dev/null
contains "fact change logged" "hw.ram: 16G -> 32G" f log
out=$(f plan web 2>&1)
case $out in *os.kernel*|*rack*) bad "facts planned as settings"; echo "$out" >&2 ;; *) ok ;; esac
contains "agents list" "web-1" f agents
contains "agents list key" "127.0.0.1" f agents web

# reads and completion through the controller
expect "agent reads a value" "8080" d get web[0].app.port
expect "agent reads a fact" "32G" d get web[web-1].hw.ram
contains "agent read of an unset value" "is not set" d get web[0].nope
fails "agent read fails" d get web[0].nope
contains "agent completion" "web[0]" d complete 'web['
contains "agent completion paths" "web[0].app." d complete 'web[0].a'
bash -n -c "$(d --bash-completion)" 2>/dev/null && ok || bad "cncd bash completion parses"

# cncd run -d: in the background, its lines to the journal or a file (no journal here)
out=$(CNC_JOURNAL_SOCKET= CNC_LOG_FILE="$CNC_HOME/cncd.log" d run -d 2>&1)
bgagent=$(printf '%s\n' "$out" | sed -n 's/^cncd: in the background, pid \([0-9]*\),.*/\1/p')
contains "cncd run -d output" "logging to $CNC_HOME/cncd.log" echo "$out"
if [ -n "$bgagent" ]; then
    for i in $(seq 1 50); do grep -q "connected to" "$CNC_HOME/cncd.log" 2>/dev/null && break; sleep 0.1; done
    contains "cncd run -d log" "cncd: started in the background" cat "$CNC_HOME/cncd.log"
    contains "cncd run -d connects" "cncd: connected to $ctl as web[0]" cat "$CNC_HOME/cncd.log"
    kill "$bgagent" 2>/dev/null
    for i in $(seq 1 50); do kill -0 "$bgagent" 2>/dev/null || break; sleep 0.1; done
else
    bad "cncd run -d printed no pid"
fi
fails "cncd run -d --once" d run -d --once

# keys: one the controller never saw, a controller that is not ours, a revoked one
mkdir -p "$CNC_HOME/stranger"
cp "$CNC_HOME/agent/controller" "$CNC_HOME/stranger/controller"
od -An -tx1 -N32 /dev/urandom | tr -d ' \n' > "$CNC_HOME/stranger/agent.key"
contains "unknown key rejected" "unknown agent key" env CNCD_HOME="$CNC_HOME/stranger" "$CNCD" run --once
sed "s/^key .*/key $(od -An -tx1 -N32 /dev/urandom | tr -d ' \n')/" "$CNC_HOME/agent/controller" > "$CNC_HOME/stranger/controller"
od -An -tx1 -N32 /dev/urandom | tr -d ' \n' > "$CNC_HOME/stranger/agent.key"
contains "wrong controller key" "handshake with" env CNCD_HOME="$CNC_HOME/stranger" "$CNCD" run --once
contains "revoke dry run" "web[0] revoked" f revoke web[0]
d run --once >/dev/null || bad "dry run revoked nothing"
f revoke web[0] -i >/dev/null
contains "revoked key rejected" "unknown agent key" d run --once
contains "revoke logged" "revoked: key" f log
contains "backup with keys" "the controller's private key" f backup "$CNC_HOME/farm.backup"
contains "restore refused while serving" "cnc serve is running for farm" f restore "$CNC_HOME/farm.backup" -i
contains "farm backup has the keys" "1 snapshot, the controller's keys" env CNC_HOME="$CNC_HOME/farm2" "$CNC" restore "$CNC_HOME/farm.backup"

# the event log: apart from the change log
contains "logs" "enrolled as farm.web[0]" f logs
contains "logs format" "] [127.0.0.1:" f logs
out=$(f logs --failed)
case $out in *"handshake failed"*"unknown agent key"*"failed, by peer:"*"127.0.0.1 "*) ok ;; *) bad "logs --failed"; echo "$out" >&2 ;; esac
case $out in *"enrolled as"*) bad "logs --failed shows the rest" ;; *) ok ;; esac
contains "logs by node" "web[0] connected" f logs web[0]
case $(f logs web[0]) in *"db[0]"*) bad "logs by node shows others" ;; *) ok ;; esac
contains "logs by host" "web[0] connected" f logs web-1
case $(f log) in *"handshake failed"*) bad "events in the change log" ;; *) ok ;; esac
printf '2026-01-01T00:00:00Z\t10.9.9.9:1\tfail\thandshake failed (old)\n' > "$CNC_HOME/farm/events.1"
expect "logs reads the moved file first" "handshake failed (old)" sh -c "\"$CNC\" -c farm logs 10.9.9.9 | sed 's/.*\] //'"
expect "logs since" "" f logs 10.9.9.9 --since 1h
timeout 3 "$CNC" -c farm logs -f > "$CNC_HOME/follow.out" 2>&1 &
sleep 0.5
d run --once >/dev/null 2>&1
sleep 1
contains "logs -f" "unknown agent key" cat "$CNC_HOME/follow.out"
if command -v python3 >/dev/null 2>&1; then
    jexpect "json logs" "True" "any(x['status'] == 'failed' and 'unknown agent key' in x['event'] for x in d)" f logs -o json
    jexpect "json logs --failed" "failed" "set(x['status'] for x in d).pop()" f logs --failed -o json
    jexpect "json agents: revoked has no key" "web-1 None none" "d[0]['host'], d[0]['key'], d[0]['status']" f agents web -o json
    expect "empty json" "[]" f logs 10.9.9.8 -o json
    timeout 3 "$CNC" -c farm logs -f -o json > "$CNC_HOME/follow.json" 2>&1 &
    sleep 0.5
    d run --once >/dev/null 2>&1
    sleep 1
    expect "json logs -f: an object per line" "ok" python3 -c "
import json, sys
lines = open(sys.argv[1]).read().splitlines()
assert lines and all(json.loads(l)['time'] for l in lines)
print('ok')" "$CNC_HOME/follow.json"
fi
contains "server log" "enrolled as farm.web[0]" cat "$CNC_HOME/serve.log"
contains "server log format" "] [127.0.0.1:" cat "$CNC_HOME/serve.log"
contains "handshake failure logged" "handshake failed" cat "$CNC_HOME/serve.log"

# ---- apply through the agent: confctl on the controller, files and reloads on the node ----

if command -v python3 >/dev/null 2>&1; then
    node=$CNC_HOME/node1
    mkdir -p "$node/etc/nginx"
    printf 'worker_processes 2;\n# tuned by hand\nevents {\n    worker_connections 512;\n}\n' > "$node/etc/nginx/nginx.conf"
    cat > "$CNC_HOME/systemctl" <<EOF
#!/bin/sh
echo "\$*" >> "$CNC_HOME/systemctl.log"
[ "\$1" = is-active ] && exit 0
[ -f "$CNC_HOME/reload-fails" ] && { echo "Job for \$2 failed"; exit 1; }
exit 0
EOF
    chmod +x "$CNC_HOME/systemctl"
    out=$(f enroll db db-1 -i)
    tok=$(printf '%s\n' "$out" | awk '$1 == "cncd" && $2 == "enroll" {print $4}')
    a() { CNCD_HOME=$CNC_HOME/agent1 CNCD_ROOT=$node CNCD_SYSTEMCTL=$CNC_HOME/systemctl "$CNCD" "$@"; }
    a enroll "$ctl" "$tok" >/dev/null || bad "enroll db[0]"
    cat > "$CNC_HOME/pkg" <<EOF
#!/bin/sh
echo "\$*" >> "$CNC_HOME/pkg.log"
[ -f "$CNC_HOME/pkg-fails" ] && { echo "E: Unable to locate package \$2"; exit 100; }
exit 0
EOF
    cat > "$CNC_HOME/nft" <<EOF
#!/bin/sh
echo "\$*" >> "$CNC_HOME/nft.log"
exit 0
EOF
    chmod +x "$CNC_HOME/pkg" "$CNC_HOME/nft"
    CNCD_HOME=$CNC_HOME/agent1 CNCD_ROOT=$node CNCD_SYSTEMCTL=$CNC_HOME/systemctl CNCD_MON_SUMMARY_MS=500 \
        CNCD_HAPROXY_SOCK=$CNC_HOME/haproxy.sock CNCD_PKG=$CNC_HOME/pkg CNCD_NFT=$CNC_HOME/nft \
        "$CNCD" run 2>"$CNC_HOME/agent1.log" &
    agent=$!
    for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
        f agents db | grep -q ' up ' && break
        sleep 0.2
    done
    contains "agent up" " up " f agents db
    contains "agent up, json" '"status": "up"' f agents db -o json
    f set db.nginx.worker_processes 4 -i >/dev/null
    f set db.nginx.http.server[example.com].listen 80 -i >/dev/null
    f set db[0].sysctl.vm.swappiness 10 -i >/dev/null
    contains "plan through the agent" "farm.db[0] db-1 (agent)" f plan db
    out=$(f apply db -i 2>&1)
    case $out in *"node: wrote /etc/nginx/nginx.conf"*"node: reloaded nginx"*"1 node changed, 0 failed"*) ok ;;
        *) bad "apply through the agent"; echo "$out" >&2 ;; esac
    contains "file on the node" "listen 80;" cat "$node/etc/nginx/nginx.conf"
    contains "hand edit kept" "# tuned by hand" cat "$node/etc/nginx/nginx.conf"
    contains "host module on the node" "vm.swappiness = 10" cat "$node/etc/sysctl.d/90-cnc.conf"
    contains "reload asked by confctl" "reload nginx" cat "$CNC_HOME/systemctl.log"
    contains "sysctl applied" "restart systemd-sysctl" cat "$CNC_HOME/systemctl.log"
    contains "up to date" "up to date" f status db
    contains "agent keeps the record" "record " cat "$CNC_HOME/agent1/applied"
    [ -d "$CNC_HOME/farm/stage/db.0" ] && bad "staging root left behind"

    # a reload that fails puts the old files back, and the change stays pending
    touch "$CNC_HOME/reload-fails"
    f set db.nginx.worker_processes 8 -i >/dev/null
    contains "failed reload" "the files were put back" f apply db -i
    contains "old file back" "worker_processes 4;" cat "$node/etc/nginx/nginx.conf"
    contains "still pending" "1 setting" f status db
    rm -f "$CNC_HOME/reload-fails"

    # a file changed on the node after cnc read it: nothing is written
    cat > "$CNC_HOME/confctl-then-drift" <<EOF
#!/bin/sh
echo '# changed meanwhile' >> "$node/etc/nginx/nginx.conf"
exec "$(cd "$(dirname "$CNC")/.." && pwd)/vendor/confctl/bin/confctl" "\$@"
EOF
    chmod +x "$CNC_HOME/confctl-then-drift"
    contains "drift refused" "changed on the node since cnc read it" env CNC_CONFCTL="$CNC_HOME/confctl-then-drift" "$CNC" -c farm apply db -i
    contains "drift: old value kept" "worker_processes 4;" cat "$node/etc/nginx/nginx.conf"
    out=$(f apply db -i 2>&1)
    case $out in *"0 failed"*) ok ;; *) bad "apply after drift"; echo "$out" >&2 ;; esac
    contains "applied after drift" "worker_processes 8;" cat "$node/etc/nginx/nginx.conf"
    expect "versions through the agent" "farm.db[0] db-1
  /etc/nginx/nginx.conf                    1.0.1
  /etc/sysctl.d/90-cnc.conf                1.0.0" sh -c "\"$CNC\" -c farm versions db | cut -c1-49 | sed 's/ *$//'"
    echo '# tuned on the node' >> "$node/etc/nginx/nginx.conf"
    contains "drift through the agent" "/etc/nginx/nginx.conf                    1.0.1  changed on the node" f drift db
    : > "$CNC_HOME/systemctl.log"
    contains "revert through the agent" "reverted /etc/nginx/nginx.conf to 1.0.1" f drift revert db[0] /etc/nginx/nginx.conf -i
    case $(cat "$node/etc/nginx/nginx.conf") in *"tuned on the node"*) bad "revert through the agent left the edit" ;; *) ok ;; esac
    contains "revert reloads on the node" "reload nginx" cat "$CNC_HOME/systemctl.log"
    echo '# tuned on the node' >> "$node/etc/nginx/nginx.conf"
    contains "adopt through the agent" "as 1.0.2" f drift adopt db[0] /etc/nginx/nginx.conf -i
    expect "no drift through the agent" "no drift: every file cnc wrote is as it wrote it" f drift db
    contains "drift kept" "# changed meanwhile" cat "$node/etc/nginx/nginx.conf"

    # packages, services and the firewall through the agent
    f set db.pkg[haproxy].version 2.8 -i >/dev/null
    f set db.svc[haproxy].enabled yes -i >/dev/null
    f set db.fw.allow[web] 80/tcp -i >/dev/null
    out=$(f apply db -i 2>&1)
    case $out in *"node: wrote /etc/nftables.d/cnc.nft"*"node: pkg install haproxy 2.8"*"node: nft /etc/nftables.d/cnc.nft"*"node: svc enable haproxy"*"0 failed"*) ok ;;
        *) bad "pkg, svc and fw through the agent"; echo "$out" >&2 ;; esac
    expect "pkg command" "install haproxy 2.8" cat "$CNC_HOME/pkg.log"
    expect "nft loaded" "-f $node/etc/nftables.d/cnc.nft" cat "$CNC_HOME/nft.log"
    contains "svc via systemctl" "enable haproxy" cat "$CNC_HOME/systemctl.log"
    touch "$CNC_HOME/pkg-fails"
    f set db.pkg[haproxy].version 2.9 -i >/dev/null
    f set db.fw.allow[web] 8080/tcp -i >/dev/null
    contains "failed install" "pkg install haproxy 2.9 failed: E: Unable to locate package haproxy" f apply db -i
    contains "failed install puts files back" "tcp dport 80 accept" cat "$node/etc/nftables.d/cnc.nft"
    rm -f "$CNC_HOME/pkg-fails"
    f set db.pkg[haproxy].version 2.8 -i >/dev/null
    f set db.fw.allow[web] 80/tcp -i >/dev/null

    # maintenance through the agent: drained at runtime, then disabled in the config
    f node add web web-2 -i >/dev/null
    f set web[0].net.vpc.ipv4 10.0.5.1/16 -i >/dev/null
    f set web[1].net.vpc.ipv4 10.0.5.2/16 -i >/dev/null
    f set db.front[web].listen 80 -i >/dev/null
    f set db.front[web].back_port 8080 -i >/dev/null
    f set db.front[web].back 'web[*]' -i >/dev/null
    out=$(f apply db -i 2>&1)
    case $out in *"node: wrote /etc/haproxy/haproxy.cfg"*"reloaded haproxy"*"0 failed"*) ok ;;
        *) bad "front through the agent"; echo "$out" >&2 ;; esac
    contains "haproxy.cfg on the node" "server web-1 10.0.5.1:8080 check" cat "$node/etc/haproxy/haproxy.cfg"
    python3 "$(dirname "$0")/fake_haproxy.py" "$CNC_HOME/haproxy.sock" "$CNC_HOME/haproxy.log" \
        web/web-1=3 'web/web-2=2!' 2>"$CNC_HOME/haproxy.err" &
    hap=$!
    for i in 1 2 3 4 5 6 7 8 9 10; do [ -S "$CNC_HOME/haproxy.sock" ] && break; sleep 0.2; done
    out=$(f maint web[0] -i 2>&1)
    case $out in *"drain web/web-1"*"drained, in maintenance"*"reloaded haproxy"*"0 steps failed"*) ok ;;
        *) bad "maint through the agent"; echo "$out" >&2 ;; esac
    expect "runtime commands" "set server web/web-1 state drain
show stat
show stat
show stat
set server web/web-1 state maint" cat "$CNC_HOME/haproxy.log"
    contains "disabled on the node" "server web-1 10.0.5.1:8080 check disabled" cat "$node/etc/haproxy/haproxy.cfg"
    contains "drain in log" "db[0] ok: drain web/web-1: drained, in maintenance" f log
    contains "drain timeout" "2 sessions still open after 1s" f maint web[1] --timeout 1 -i
    : > "$CNC_HOME/haproxy.log"
    out=$(f ready web[0] -i 2>&1)
    case $out in *"reloaded haproxy"*"ready web/web-1"*"ready, UP"*"0 steps failed"*) ok ;;
        *) bad "ready through the agent"; echo "$out" >&2 ;; esac
    contains "ready at runtime" "set server web/web-1 state ready" cat "$CNC_HOME/haproxy.log"
    contains "enabled on the node" "server web-1 10.0.5.1:8080 check
    server web-2" cat "$node/etc/haproxy/haproxy.cfg"

    # rolling apply: drained before its batch, ready after; a node in maintenance stays out
    f set web.net.vpc.dev ens19 -i >/dev/null
    f set web.sysctl.vm.swappiness 3 -i >/dev/null
    out=$(f apply web --rolling 1 --canary 1 2>&1)
    case $out in *"batch 1/2 (canary): web-1"*"drain web-1 on farm.db[0] db-1 front[web], ready after"*"batch 2/2: web-2"*"dry run"*) ok ;;
        *) bad "rolling dry run"; echo "$out" >&2 ;; esac
    case $out in *"drain web-2"*) bad "rolling drains a node in maintenance"; echo "$out" >&2 ;; *) ok ;; esac
    : > "$CNC_HOME/haproxy.log"
    out=$(f apply web --rolling 1 --pause 1 -i 2>&1)
    case $out in *"batch 1/2: web-1"*"drain web/web-1"*"ready web/web-1"*"ready, UP"*"pausing 1 before batch 2/2"*"batch 2/2: web-2"*"rolled out to 2 nodes"*) ok ;;
        *) bad "rolling apply"; echo "$out" >&2 ;; esac
    expect "rolling runtime commands" "set server web/web-1 state drain
show stat
set server web/web-1 state maint
set server web/web-1 state ready
show stat" cat "$CNC_HOME/haproxy.log"
    contains "rolling batches in log" "rolling apply #" f log
    contains "rolled out" "vm.swappiness = 3" cat "$CNC_HOME/farm/sim/web.1/etc/sysctl.d/90-cnc.conf"
    f rm web.net.vpc.dev -i >/dev/null
    f set web.sysctl.vm.swappiness 4 -i >/dev/null
    out=$(f apply web --rolling 1 -i 2>&1)
    case $out in *"stopped after batch 1/2; not started: web-2"*) ok ;; *) bad "rolling stops"; echo "$out" >&2 ;; esac
    contains "not started stays pending" "vm.swappiness = 3" cat "$CNC_HOME/farm/sim/web.1/etc/sysctl.d/90-cnc.conf"
    fails "rolling failure exits non-zero" f apply web --rolling 1 -i
    fails "pause without rolling" f apply web --pause 1m

    kill $hap 2>/dev/null
    wait $hap 2>/dev/null
    hap=
    contains "haproxy not running" "failed: HAProxy's runtime socket" f ready web[1] -i
    fails "failed step exits non-zero" f maint web[1] --timeout 1 -i
    fails "bad timeout" f maint web[1] --timeout soon

    # logs pulled from the agent: a port of its own, records merged by time, host, service
    mkdir -p "$node/var/log/app"
    printf '2026-12-11T04:00:00.100Z INFO one, rotated\n2026-12-11T04:00:02.000Z WARN login password=hunter2 ok\n' |
        gzip >"$node/var/log/app/app.log.1.gz"
    printf '2026-12-11T04:00:03.000Z ERROR three\n  at line 7\n2026-12-11T04:00:05.000Z INFO five\n' >"$node/var/log/app/app.log"
    printf '2026-12-11T04:00:01.000Z INFO worker one\n2026-12-11T04:00:03.000Z DEBUG worker three\n' >"$node/var/log/app/worker.log"
    f set db.logs.source[app].path /var/log/app/app.log -i >/dev/null
    f set db.logs.source[app].redact 'password=[^ ]*' -i >/dev/null
    f set db.logs.source[worker].path /var/log/app/worker.log -i >/dev/null
    f set db.logs.source[worker].service app -i >/dev/null
    f set db.logs.source[gone].path /var/log/app/none.log -i >/dev/null
    contains "fetch needs a port" "port $port:" f analyse fetch db --ports "$port"
    f set farm.analyse.ports 0 -i >/dev/null
    out=$(f analyse fetch db 2>&1)
    case $out in
    *"04:00:00.100] [db-1] [app] "*"one, rotated"*"04:00:01.000] [db-1] [app] "*"worker one"*"WARN login *** ok"*"ERROR three
  at line 7"*"worker three"*"five"*) ok ;;
    *) bad "fetch merges sources in time order"; echo "$out" >&2 ;;
    esac
    case $out in *hunter2*) bad "redact before the record leaves the node" ;; *) ok ;; esac
    contains "fetch notes a source without files" "gone: no files at /var/log/app/none.log" f analyse fetch db
    contains "fetch summary" "app: 4 records (iso), 2 files" f analyse fetch db -v
    contains "fetch total" "6 records from 1 of 1 nodes" f analyse fetch db -v
    out=$(f analyse fetch db --source app --level warn 2>/dev/null)
    case $out in *"WARN login"*"ERROR three"*) case $out in *"INFO"*) bad "fetch level filter" ;; *) ok ;; esac ;; *) bad "fetch level"; echo "$out" >&2 ;; esac
    out=$(f analyse fetch db --since 2026-12-11T04:00:01Z --until 2026-12-11T04:00:03Z --source app,worker 2>/dev/null)
    case $out in *"rotated"*|*"five"*) bad "fetch since/until"; echo "$out" >&2 ;; *"worker one"*"three"*) ok ;; *) bad "fetch since/until"; echo "$out" >&2 ;; esac
    contains "fetch grep" "worker three" f analyse fetch db --grep 'w.rker t'
    jexpect "fetch json" "6 db-1 app worker /var/log/app/app.log.1.gz 1796961600100" \
        "len(d), d[0]['host'], d[0]['service'], d[1]['source'], d[0]['file'], d[0]['ms']" f analyse fetch db -o json
    jexpect "fetch json order" "True" "[r['ms'] for r in d] == sorted(r['ms'] for r in d)" f analyse fetch db -o json
    contains "fetch unknown source" "no node of these has a log source named nope" f analyse fetch db --source nope
    contains "fetch bad level" "--level loud" f analyse fetch db --level loud
    contains "fetch bad since" "--since someday" f analyse fetch db --since someday

    # analysis sessions: pulled once, kept compressed, read back merged
    contains "show before any pull" "no analysis session default" f analyse show
    contains "list before any pull" "no analysis sessions" f analyse list
    contains "pull into a session" "session default: pulled 6 records from 1 of 1 nodes" f analyse pull db
    contains "list sessions" "* default" f analyse list
    out=$(f analyse show 2>&1)
    case $out in
    *"04:00:00.100] [db-1] [app] "*"one, rotated"*"worker one"*"WARN login *** ok"*"ERROR three
  at line 7"*"worker three"*"five"*) ok ;;
    *) bad "show merges the session"; echo "$out" >&2 ;;
    esac
    out=$(f analyse show --level warn)
    case $out in *"WARN login"*"ERROR three"*) case $out in *INFO*|*DEBUG*) bad "show level" ;; *) ok ;; esac ;; *) bad "show level"; echo "$out" >&2 ;; esac
    out=$(f analyse show --source worker)
    case $out in *"worker one"*"worker three"*) case $out in *rotated*) bad "show source" ;; *) ok ;; esac ;; *) bad "show source"; echo "$out" >&2 ;; esac
    contains "show by node" "worker three" f analyse show 'db[0]'
    [ -z "$(f analyse show 'web[0]')" ] && ok || bad "show for a node the session does not have"
    contains "grep a session" "  at line 7" f analyse grep 'line 7'
    out=$(f analyse around 04:00:02 1s)
    case $out in *"worker one"*"WARN login"*"ERROR three"*) case $out in *rotated*|*five*) bad "around span" ;; *) ok ;; esac ;; *) bad "around"; echo "$out" >&2 ;; esac
    out=$(f analyse show --since 04:00:04)
    case $out in *five*) case $out in *three*) bad "show since a time of day" ;; *) ok ;; esac ;; *) bad "show since a time of day"; echo "$out" >&2 ;; esac
    out=$(f analyse count by source)
    case $out in *"app"*" 4"*"worker"*" 2"*"6 records"*) ok ;; *) bad "count by source"; echo "$out" >&2 ;; esac
    jexpect "count per span" "3 [2, 3, 1]" "len(d), [x['count'] for x in d]" f analyse count per 2s -o json
    jexpect "export" "6 db-1 app" "len(d), d[0]['host'], d[0]['service']" f analyse export
    fails "count by something unknown" f analyse count by colour
    fails "around without a time" f analyse around
    contains "around a bad time" "someday:" f analyse around someday
    f analyse pull db --source app >/dev/null 2>&1
    jexpect "a pull replaces that source's records" "6" "len(d)" f analyse export
    out=$(printf 'show --source worker\nbogus\ncount by service\n' | f analyse 2>&1)
    case $out in *"worker one"*"unknown analyse command 'bogus'"*"app"*"6"*) ok ;; *) bad "shell reads commands"; echo "$out" >&2 ;; esac
    contains "pull into a named session" "session other: pulled 2 records" f analyse -s other pull db --source worker
    out=$(f analyse list)
    case $out in *"  default"*"* other"*) ok ;; *) bad "list marks the current session"; echo "$out" >&2 ;; esac
    jexpect "list json" "2 other 2" "len(d), [x['session'] for x in d if x['current']][0], d[1]['records']" f analyse list -o json
    contains "drop a session" "dropped session other" f analyse drop other
    contains "after dropping the current one, default" "* default" f analyse list
    fails "drop twice" f analyse drop other
    fails "bad session name" f analyse -s ../x list
    case $(stat -c %a "$CNC_HOME/farm/analyse/default/farm.db[0]@app.seg" 2>&1) in 600) ok ;; *) bad "segments only for the controller's user" ;; esac
    f analyse drop default >/dev/null
    f set web.logs.source[app].path /var/log/app/app.log -i >/dev/null
    out=$(f analyse fetch 2>&1)
    case $out in *"farm.web[0] web-1: no agent is enrolled for it"*) ok ;; *) bad "fetch with a node not enrolled"; echo "$out" >&2 ;; esac
    case $out in *"worker three"*) ok ;; *) bad "fetch goes on past a node without an agent"; echo "$out" >&2 ;; esac
    fails "fetch with a node failing exits non-zero" f analyse fetch
    f rm 'web.logs.source[app].path' -i >/dev/null
    # following: what is written from now on, through rotation and copytruncate, merged by time
    # times set apart by a fixed step from one start, not read from the clock at each write:
    # on a busy machine a slow date would put them out of the order they were written in
    at() { python3 -c "import datetime as d; print(d.datetime.fromtimestamp($base + $1 / 1000, d.timezone.utc).strftime('%Y-%m-%dT%H:%M:%S.%f')[:-3] + 'Z')"; }
    wait_for() { # FILE TEXT: up to 10 s
        for i in $(seq 1 50); do grep -q "$2" "$1" 2>/dev/null && return 0; sleep 0.2; done
        return 1
    }
    "$CNC" -c farm analyse follow db >"$CNC_HOME/follow.out" 2>"$CNC_HOME/follow.err" &
    fp=$!
    sleep 1.5
    base=$(python3 -c 'import time; print(time.time())')
    echo "$(at 0) INFO live one" >>"$node/var/log/app/app.log"
    echo "$(at 100) INFO worker live" >>"$node/var/log/app/worker.log"
    printf '%s ERROR live two\n  at frame 1\n' "$(at 200)" >>"$node/var/log/app/app.log"
    sleep 0.8
    mv "$node/var/log/app/app.log" "$node/var/log/app/app.log-20261211"
    echo "$(at 1000) INFO after the rename" >"$node/var/log/app/app.log"
    sleep 0.8
    : >"$node/var/log/app/worker.log"
    echo "$(at 1800) WARN worker after copytruncate" >>"$node/var/log/app/worker.log"
    sleep 0.8
    printf '%s INFO half' "$(at 2600)" >>"$node/var/log/app/app.log"
    sleep 0.6
    printf ' a line\n' >>"$node/var/log/app/app.log"
    if wait_for "$CNC_HOME/follow.out" "half a line"; then ok; else bad "follow shows a line written in two parts"; cat "$CNC_HOME/follow.err" >&2; fi
    kill $fp 2>/dev/null
    wait $fp 2>/dev/null
    out=$(cat "$CNC_HOME/follow.out")
    case $out in
    *"[db-1] [app] "*"INFO live one"*"worker live"*"ERROR live two
  at frame 1"*"after the rename"*"worker after copytruncate"*"INFO half a line"*) ok ;;
    *) bad "follow, in order, through rotation and copytruncate"; echo "$out" >&2 ;;
    esac
    case $out in *rotated*|*five*) bad "follow starts from now" ;; *) ok ;; esac
    "$CNC" -c farm analyse follow db --source app --since 2026-12-11T04:00:04Z -o json >"$CNC_HOME/follow.json" 2>&1 &
    fp=$!
    wait_for "$CNC_HOME/follow.json" "half a line" && ok || bad "follow --since reads what came before"
    kill $fp 2>/dev/null
    wait $fp 2>/dev/null
    got=$(python3 -c "import json; rs = [json.loads(l) for l in open('$CNC_HOME/follow.json')]; print(rs[0]['text'].split()[-1], rs[-1]['text'].split()[-1], len(rs))" 2>&1)
    [ "$got" = "five line 5" ] && ok || { bad "follow -o json: a JSON object a line"; echo "$got" >&2; cat "$CNC_HOME/follow.json" >&2; }
    contains "follow has no until" "--until does not go with follow" f analyse follow db --until 1h
    for k in farm.analyse.ports 'db.logs.source[app].path' 'db.logs.source[app].redact' 'db.logs.source[worker].path' \
        'db.logs.source[worker].service' 'db.logs.source[gone].path'; do
        f rm "$k" -i >/dev/null
    done

    # ---- checks: settings on a group, run by the agent, kept by cnc serve ----
    python3 "$(dirname "$0")/fake_haproxy.py" "$CNC_HOME/haproxy.sock" "$CNC_HOME/haproxy.log" app/a=0 app/b=0 other/c=0 &
    hap=$!
    python3 -c "
import http.server
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(503 if self.path == '/down' else 200)
        self.send_header('Content-Length', '2')
        self.end_headers()
        self.wfile.write(b'ok')
    def log_message(self, *a):
        pass
s = http.server.HTTPServer(('127.0.0.1', 0), H)
print(s.server_address[1], flush=True)
s.serve_forever()" >"$CNC_HOME/web.port" &
web=$!
    wait_for "$CNC_HOME/web.port" "[0-9]" || bad "test web server did not start"
    wport=$(cat "$CNC_HOME/web.port")
    echo "RAID ok" >"$CNC_HOME/raid"
    echo 0 >"$CNC_HOME/raid.rc"
    mon_keys="db.mon.check[root].disk db.mon.check[root].warn db.mon.check[mem].mem db.mon.check[mem].warn
        db.mon.check[mem].crit db.mon.check[nginx].svc db.mon.check[health].http db.mon.check[health].expect
        db.mon.check[down].http db.mon.check[port].tcp db.mon.check[raid].cmd db.mon.check[raid].every
        db.mon.check[backends].haproxy db.mon.check[backends].every db.mon.check[bad].tcp"
    # alerts: a webhook, signed with a secret that is not in the journal
    python3 "$(dirname "$0")/fake_hook.py" "$CNC_HOME/hook.log" >"$CNC_HOME/hook.port" &
    hook=$!
    wait_for "$CNC_HOME/hook.port" "[0-9]" || bad "test hook did not start"
    hport=$(cat "$CNC_HOME/hook.port")
    contains "secret set" "use it as @secret:ops" sh -c "echo s3cret | \"$CNC\" -c farm secret set ops"
    expect "secret list" "ops" f secret list
    expect "secret mode" "600" stat -c %a "$CNC_HOME/farm/secrets/ops"
    contains "secret in backups" "secrets/ops	600" f backup -
    case $(cat "$CNC_HOME/farm/journal") in *s3cret*) bad "the secret is in the journal" ;; *) ok ;; esac
    f set 'farm.mon.notify[ops].webhook' "http://127.0.0.1:$hport/hook/T0K3N" -i >/dev/null
    f set 'farm.mon.notify[ops].secret' @secret:ops -i >/dev/null
    f set 'farm.mon.notify[ops].on' crit,recover -i >/dev/null
    f set 'db.mon.for' 0s -i >/dev/null
    f set 'farm.mon.notify[leak].webhook' "http://127.0.0.1:$hport/leak" -i >/dev/null
    f set 'farm.mon.notify[leak].secret' hunter2 -i >/dev/null
    f set 'db.mon.check[root].disk' / -i >/dev/null
    f set 'db.mon.check[root].warn' 0% -i >/dev/null
    f set 'db.mon.check[mem].mem' yes -i >/dev/null
    f set 'db.mon.check[mem].warn' 100% -i >/dev/null
    f set 'db.mon.check[mem].crit' 100% -i >/dev/null
    f set 'db.mon.check[nginx].svc' nginx -i >/dev/null
    f set 'db.mon.check[health].http' "http://127.0.0.1:$wport/health" -i >/dev/null
    f set 'db.mon.check[health].expect' 200 -i >/dev/null
    f set 'db.mon.check[down].http' "http://127.0.0.1:$wport/down" -i >/dev/null
    f set 'db.mon.check[port].tcp' "127.0.0.1:$wport" -i >/dev/null
    f set 'db.mon.check[raid].cmd' "cat $CNC_HOME/raid; exit \$(cat $CNC_HOME/raid.rc)" -i >/dev/null
    f set 'db.mon.check[raid].every' 1s -i >/dev/null
    f set 'db.mon.check[backends].haproxy' 'app down > 0' -i >/dev/null
    f set 'db.mon.check[backends].every' 1s -i >/dev/null
    f set 'db.mon.check[bad].tcp' nohost -i >/dev/null
    for i in $(seq 1 50); do f mon db 2>/dev/null | grep -q backends && f mon db | grep -q 'bad setting' && break; sleep 0.2; done
    out=$(f mon db 2>&1)
    case $out in
    "NODE "*"farm.db[0]"*"db-1"*"down"*"crit"*"HTTP 503 in "*"expected below 400"*) ok ;;
    *) bad "mon: the bad ones first"; echo "$out" >&2 ;;
    esac
    contains "mon: disk" "warn  " sh -c "\"$CNC\" -c farm mon db | grep ' root '"
    contains "mon: disk value" "% of inodes" f mon db
    contains "mon: svc" "active" sh -c "\"$CNC\" -c farm mon db | grep ' nginx ' | grep ' ok '"
    contains "mon: http" "HTTP 200 in " sh -c "\"$CNC\" -c farm mon db | grep ' health ' | grep ' ok '"
    contains "mon: tcp" "connected in " f mon db
    contains "mon: cmd value" "RAID ok" f mon db
    contains "mon: haproxy" "none down" f mon db
    contains "mon: mem" "% used of " f mon db
    contains "mon: a bad setting" "bad setting: tcp takes HOST:PORT" f mon db
    contains "mon: node-silent" "connected" sh -c "\"$CNC\" -c farm mon db | grep node-silent"
    contains "mon: skew" "within 1 s of the controller" f mon db
    out=$(f mon db --failed)
    case $out in *nginx*|*" mem "*) bad "mon --failed shows ok ones"; echo "$out" >&2 ;; *down*root*) ok ;; *) bad "mon --failed"; echo "$out" >&2 ;; esac
    jexpect "json mon" "crit warn ok ok" "' '.join(next(x['state'] for x in d if x['check'] == c) for c in ('down', 'root', 'raid', 'skew'))" f mon db -o json
    jexpect "json mon: times in ms" "True" "all(x['since'] > 1700000000000 and x['checked'] >= x['since'] for x in d)" f mon db -o json
    mkdir -p "$CNC_HOME/empty"
    CNC_HOME=$CNC_HOME/empty "$CNC" init empty >/dev/null
    contains "mon: none yet" "no check states yet" env CNC_HOME="$CNC_HOME/empty" "$CNC" -c empty mon
    # a change of state: in cnc mon and the event log at once
    echo "RAID degraded" >"$CNC_HOME/raid"
    echo 2 >"$CNC_HOME/raid.rc"
    for i in $(seq 1 50); do f mon db --failed | grep -q raid && break; sleep 0.2; done
    contains "mon: a check went crit" "RAID degraded" sh -c "\"$CNC\" -c farm mon db --failed | grep ' raid ' | grep crit"
    contains "mon: change logged" "check raid: ok -> crit (RAID degraded)" f logs db[0] --failed
    # the alert: posted, grouped, signed; the URL's path kept out of the logs
    for i in $(seq 1 50); do grep -q 'raid ok -> crit' "$CNC_HOME/hook.log" 2>/dev/null && break; sleep 0.2; done
    contains "alert posted" "raid ok -> crit (RAID degraded)" cat "$CNC_HOME/hook.log"
    expect "alert signed, fresh, JSON" "ok" python3 -c "
import hashlib, hmac, json, sys, time
for l in open(sys.argv[1]):
    r = json.loads(l)
    if 'raid ok -> crit' not in r['body']:
        continue
    want = 'sha256=' + hmac.new(b's3cret', (r['ts'] + '.' + r['body']).encode(), hashlib.sha256).hexdigest()
    b = json.loads(r['body'])
    a = [x for x in b['alerts'] if x['check'] == 'raid'][0]
    assert r['sig'] == want, 'signature'
    assert r['ctype'] == 'application/json' and r['path'] == '/hook/T0K3N'
    assert abs(int(r['ts']) - time.time() * 1000) < 60000
    assert b['cluster'] == 'farm' and a['node'] == 'farm.db[0]' and a['host'] == 'db-1' and a['to'] == 'crit'
    print('ok')
    break" "$CNC_HOME/hook.log"
    case $(cat "$CNC_HOME/hook.log") in *'"check": "root"'*) bad "a warn went to a crit,recover hook" ;; *) ok ;; esac
    contains "alert in the event log" "alert: check raid ok -> crit, to ops" f logs db[0]
    contains "posted in the event log" "posted " f logs ops
    case $(f logs; f alerts) in *T0K3N*) bad "the hook's path is in the logs" ;; *) ok ;; esac
    contains "a secret in a setting is refused" "notifier leak: secret takes @secret:NAME" f logs --failed
    contains "alerts: lately" "posted" f alerts
    jexpect "json alerts" "posted" "d[-1]['status']" f alerts -o json
    echo "RAID ok" >"$CNC_HOME/raid"
    echo 1 >"$CNC_HOME/raid.rc"
    for i in $(seq 1 50); do f mon db --failed | grep ' raid ' | grep -q warn && break; sleep 0.2; done
    contains "mon: exit 1 is warn" "warn" sh -c "\"$CNC\" -c farm mon db | grep ' raid '"
    python3 -c "
import socket, sys
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.sendall(b'set server app/b health down\n'); s.recv(100)" "$CNC_HOME/haproxy.sock"
    for i in $(seq 1 50); do f mon db --failed | grep -q backends && break; sleep 0.2; done
    contains "mon: haproxy down" "1 down: app/b" sh -c "\"$CNC\" -c farm mon db --failed | grep ' backends ' | grep crit"
    # a check removed: gone from the table; the others keep their since
    since=$(f mon db -o json | python3 -c "import json, sys; print([x['since'] for x in json.load(sys.stdin) if x['check'] == 'root'][0])")
    f rm 'db.mon.check[down].http' -i >/dev/null
    for i in $(seq 1 50); do f mon db | grep -q ' down ' || break; sleep 0.2; done
    case $(f mon db) in *" down "*) bad "mon: a removed check stays" ;; *) ok ;; esac
    jexpect "mon: since kept" "$since" "[x['since'] for x in d if x['check'] == 'root'][0]" f mon db -o json
    # the agent gives no checks to apply: they are cnc's own settings
    case $(f plan db) in *mon.check*) bad "checks in the plan" ;; *) ok ;; esac
    [ -f "$CNC_HOME/farm/alerts/state" ] && ok || bad "no alerts/state"
    # a hook that fails: kept in the queue and tried again, then posted
    touch "$CNC_HOME/hook.log.fail"
    echo "RAID ok" >"$CNC_HOME/raid"
    echo 0 >"$CNC_HOME/raid.rc"
    for i in $(seq 1 50); do f alerts | grep -q 'raid warn -> ok' && f alerts | grep -q 'last: HTTP 500' && break; sleep 0.2; done
    contains "alerts: queued with the error" "[ops] to http://127.0.0.1:$hport, " f alerts
    contains "alerts: what is queued" "db[0] raid warn -> ok (RAID ok)" f alerts
    contains "alerts: the failure" "last: HTTP 500: nope" f alerts
    jexpect "json alerts: queued" "queued" "d[0]['status']" f alerts -o json
    contains "failure logged" "failed (try " f logs ops --failed
    rm -f "$CNC_HOME/hook.log.fail"
    for i in $(seq 1 50); do grep -q 'raid warn -> ok' "$CNC_HOME/hook.log" && break; sleep 0.2; done
    contains "posted after failing" "raid warn -> ok" cat "$CNC_HOME/hook.log"
    contains "queue empty" "queued: none" f alerts
    # silent while in maintenance or a rolling apply; once ready, what still holds is posted
    n0=$(wc -l <"$CNC_HOME/hook.log")
    mkdir -p "$CNC_HOME/farm/alerts/quiet"
    echo "$(($(date +%s) * 1000 + 600000)) rolling apply" >"$CNC_HOME/farm/alerts/quiet/db[0]"
    echo 2 >"$CNC_HOME/raid.rc"
    for i in $(seq 1 50); do f mon db --failed | grep -q ' raid ' && break; sleep 0.2; done
    sleep 1
    expect "quiet during a rolling apply" "$n0" sh -c "wc -l <\"$CNC_HOME/hook.log\""
    rm -f "$CNC_HOME/farm/alerts/quiet/db[0]"
    for i in $(seq 1 50); do [ "$(wc -l <"$CNC_HOME/hook.log")" -gt "$n0" ] && break; sleep 0.2; done
    contains "posted once the batch is done" "raid ok -> crit" sh -c "tail -1 \"$CNC_HOME/hook.log\""
    echo 0 >"$CNC_HOME/raid.rc"
    for i in $(seq 1 50); do grep -q 'raid crit -> ok' "$CNC_HOME/hook.log" && break; sleep 0.2; done
    f maint db[0] -i >/dev/null 2>&1
    n0=$(wc -l <"$CNC_HOME/hook.log")
    echo 2 >"$CNC_HOME/raid.rc"
    for i in $(seq 1 50); do f mon db --failed | grep -q ' raid ' && break; sleep 0.2; done
    sleep 1
    expect "quiet in maintenance" "$n0" sh -c "wc -l <\"$CNC_HOME/hook.log\""
    contains "agent in maintenance" " maint " f agents db
    f ready db[0] -i >/dev/null 2>&1
    for i in $(seq 1 50); do [ "$(wc -l <"$CNC_HOME/hook.log")" -gt "$n0" ] && break; sleep 0.2; done
    contains "posted once ready" "raid ok -> crit" sh -c "tail -1 \"$CNC_HOME/hook.log\""
    # a log check: matches counted on the node, the last lines (redacted) with the alert
    f set 'db.logs.source[checks].path' /var/log/app/checks.log -i >/dev/null
    f set 'db.logs.source[checks].redact' 'password=[^ ]*' -i >/dev/null
    f set 'db.mon.check[errors].log' 'error > 1 / 1m' -i >/dev/null
    f set 'db.mon.check[errors].every' 1s -i >/dev/null
    f set 'db.mon.check[errors].warn' 1 -i >/dev/null
    f set 'db.mon.check[nosrc].log' 'error > 1 / 1m' -i >/dev/null
    f set 'db.mon.check[nosrc].source' nope -i >/dev/null
    echo "$(date -u +%Y-%m-%dT%H:%M:%SZ) INFO started" >"$node/var/log/app/checks.log"
    for i in $(seq 1 50); do f mon db | grep ' errors ' | grep -q 'matching' && f mon db | grep -q 'no log source nope' && break; sleep 0.2; done
    contains "log check: none yet" "0 matching records in 1m" sh -c "\"$CNC\" -c farm mon db | grep ' errors ' | grep ' ok '"
    contains "log check: unknown source" "bad setting: this node has no log source nope" f mon db
    echo "$(date -u +%Y-%m-%dT%H:%M:%SZ) ERROR db gone password=hunter2" >>"$node/var/log/app/checks.log"
    echo "$(date -u +%Y-%m-%dT%H:%M:%SZ) INFO retrying" >>"$node/var/log/app/checks.log"
    for i in $(seq 1 50); do f mon db | grep ' errors ' | grep -q warn && break; sleep 0.2; done
    contains "log check: warn at one" "1 matching record in 1m" sh -c "\"$CNC\" -c farm mon db | grep ' errors ' | grep warn"
    echo "$(date -u +%Y-%m-%dT%H:%M:%SZ) ERROR db gone again password=hunter2" >>"$node/var/log/app/checks.log"
    echo "$(date -u +%Y-%m-%dT%H:%M:%SZ) INFO retrying" >>"$node/var/log/app/checks.log"
    for i in $(seq 1 50); do grep -q 'errors warn -> crit' "$CNC_HOME/hook.log" && break; sleep 0.2; done
    expect "log check: the alert has the lines, redacted" "ok" python3 -c "
import json, sys
for l in open(sys.argv[1]):
    for a in json.loads(json.loads(l)['body'])['alerts']:
        if a['check'] == 'errors' and a['to'] == 'crit':
            assert a['value'] == '2 matching records in 1m', a['value']
            assert len(a['lines']) == 2 and a['lines'][1].endswith('ERROR db gone again ***'), a['lines']
            assert 'hunter2' not in l
            print('ok')
            sys.exit(0)
print('no alert')" "$CNC_HOME/hook.log"
    for k in 'db.logs.source[checks].path' 'db.logs.source[checks].redact' 'db.mon.check[errors].log' \
        'db.mon.check[errors].every' 'db.mon.check[errors].warn' 'db.mon.check[nosrc].log' 'db.mon.check[nosrc].source'; do
        f rm "$k" -i >/dev/null
    done
    # a test alert, now, from the command line
    contains "mon test" "posted a test alert for farm.db[0] to http://127.0.0.1:$hport (HTTP 200), signed" f mon test ops db
    contains "mon test posted" "a test alert from cnc mon test" sh -c "tail -1 \"$CNC_HOME/hook.log\""
    contains "mon test: a bad notifier" "mon.notify[leak]: secret takes" f mon test leak
    contains "mon test: none" "no node has mon.notify[nope]" f mon test nope
    # https: the certificate is checked
    if command -v openssl >/dev/null 2>&1 && openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj /CN=localhost \
        -addext "subjectAltName=IP:127.0.0.1" -keyout "$CNC_HOME/key.pem" -out "$CNC_HOME/cert.pem" >/dev/null 2>&1; then
        python3 "$(dirname "$0")/fake_hook.py" "$CNC_HOME/tls.log" "$CNC_HOME/cert.pem" "$CNC_HOME/key.pem" >"$CNC_HOME/tls.port" &
        tlshook=$!
        wait_for "$CNC_HOME/tls.port" "[0-9]" || bad "tls hook did not start"
        f set 'farm.mon.notify[tls].webhook' "https://127.0.0.1:$(cat "$CNC_HOME/tls.port")/" -i >/dev/null
        contains "https: an unknown certificate is refused" "certificate verify failed" f mon test tls db
        contains "https: a known one works" "(HTTP 200)" env CNC_CA_FILE="$CNC_HOME/cert.pem" "$CNC" -c farm mon test tls db
        contains "https posted" "a test alert from cnc mon test" cat "$CNC_HOME/tls.log"
        f rm 'farm.mon.notify[tls].webhook' -i >/dev/null
        kill $tlshook 2>/dev/null
        wait $tlshook 2>/dev/null
    else
        echo "e2e: no openssl, https not tested" >&2
    fi
    for k in 'farm.mon.notify[ops].webhook' 'farm.mon.notify[ops].secret' 'farm.mon.notify[ops].on' db.mon.for \
        'farm.mon.notify[leak].webhook' 'farm.mon.notify[leak].secret'; do
        f rm "$k" -i >/dev/null
    done
    kill $hook 2>/dev/null
    wait $hook 2>/dev/null
    hook=
    for k in $mon_keys; do
        [ "$k" = 'db.mon.check[down].http' ] || f rm "$k" -i >/dev/null
    done
    kill $hap $web 2>/dev/null
    wait $hap $web 2>/dev/null
    hap= web=

    # the agent gone, then the server gone: nothing changes, it stays pending
    kill $agent 2>/dev/null
    wait $agent 2>/dev/null
    agent=
    f set db.nginx.worker_processes 6 -i >/dev/null
    contains "agent offline" "is not connected" f apply db -i
    for i in $(seq 1 50); do f mon db | grep node-silent | grep -q crit && break; sleep 0.2; done
    contains "mon: an agent gone" "no contact for more than 2500ms" sh -c "\"$CNC\" -c farm mon db | grep node-silent | grep crit"
    contains "mon: silence logged" "check node-silent: ok -> crit" f logs db[0]
    contains "offline stays pending" "1 setting" f status db
    contains "fetch from an offline agent" "the agent of db[0] is not connected" f analyse fetch db
    kill $server 2>/dev/null
    wait $server 2>/dev/null
    server=
    contains "server down" "cnc serve is not running" f plan db
    contains "mon with the server down" "cnc serve is not running: these are the states it saw last" f mon db
    contains "drift with the server down" "cannot check: cnc serve is not running" f drift db
    contains "status unknown" "(status is unknown" f agents
    contains "status unknown, json" '"status": "unknown"' f agents db -o json
    [ -f "$CNC_HOME/farm/agents/db.0.pub" ] || bad "db[0] has a key before replace"
    contains "replace an enrolled node" "cncd enroll " env CNC_TOKEN_TTL=60 "$CNC" -c farm replace db[0] --with db-9 -i
    [ -f "$CNC_HOME/farm/agents/db.0.pub" ] && bad "replace left the old agent key"
    [ -f "$CNC_HOME/farm/nodes/db.0.applied" ] && bad "replace left the applied state"
    contains "replaced node has no agent" "db-9" f status db
else
    bad "python3 missing"
fi
kill $server 2>/dev/null
server=

# ---- serve -d: in the background, the log to the journal or a file ----

# no journal: appended to the file, the command returns once the port is open
out=$(CNC_JOURNAL_SOCKET= CNC_LOG_FILE="$CNC_HOME/bg.log" "$CNC" -c farm serve -d --listen 127.0.0.1:0 2>&1)
server=$(printf '%s\n' "$out" | sed -n 's/.*background, pid \([0-9]*\),.*/\1/p')
case $out in *"cnc serve: cluster farm on 127.0.0.1:"*"logging to $CNC_HOME/bg.log"*) ok ;; *) bad "serve -d output"; echo "$out" >&2 ;; esac
if [ -n "$server" ]; then
    kill -0 "$server" 2>/dev/null && ok || bad "serve -d not running"
    for i in $(seq 1 50); do grep -q "started in the background" "$CNC_HOME/bg.log" 2>/dev/null && break; sleep 0.1; done
    contains "serve -d log format" "] [serve] started in the background, cluster farm" cat "$CNC_HOME/bg.log"
    case $(cat "$CNC_HOME/bg.log") in *"$(printf '\033')"*|"<6>"*) bad "serve -d log has colors or a level prefix" ;; *) ok ;; esac
    contains "serve -d is the running server" "cnc serve is running for farm" f restore "$CNC_HOME/farm.backup" -i
    kill "$server" 2>/dev/null
    for i in $(seq 1 50); do kill -0 "$server" 2>/dev/null || break; sleep 0.1; done
    server=
else
    bad "serve -d printed no pid"
fi
fails "serve -d with a log it cannot write" env CNC_JOURNAL_SOCKET= CNC_LOG_FILE="$CNC_HOME/no/such/dir/cnc.log" "$CNC" -c farm serve -d --listen 127.0.0.1:0

# a journal: what sd_journal_stream_fd() sends, then the lines with their priority
if command -v python3 >/dev/null 2>&1; then
    js="$CNC_HOME/journal.sock"
    python3 -c '
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.bind(sys.argv[1]); s.listen(1)
c, _ = s.accept()
with open(sys.argv[2], "wb", buffering=0) as f:
    while True:
        b = c.recv(4096)
        if not b:
            break
        f.write(b)
' "$js" "$CNC_HOME/journal.out" &
    jpid=$!
    for i in $(seq 1 50); do [ -S "$js" ] && break; sleep 0.1; done
    out=$(CNC_JOURNAL_SOCKET="$js" "$CNC" -c farm serve -d --listen 127.0.0.1:0 2>&1)
    server=$(printf '%s\n' "$out" | sed -n 's/.*background, pid \([0-9]*\),.*/\1/p')
    contains "serve -d to the journal" "logging to the systemd journal" echo "$out"
    for i in $(seq 1 50); do grep -q "started in the background" "$CNC_HOME/journal.out" 2>/dev/null && break; sleep 0.1; done
    contains "journal stream header" "$(printf 'cnc\n\n6\n1\n0\n0\n0\n<6>[')" cat "$CNC_HOME/journal.out"
    contains "journal line" "] [serve] started in the background" cat "$CNC_HOME/journal.out"
    [ -n "$server" ] && kill "$server" 2>/dev/null
    wait $jpid 2>/dev/null
    server=
fi

echo "e2e: $((pass + fail)) checks, $fail failed"
[ "$fail" -eq 0 ]
