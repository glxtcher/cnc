#!/bin/sh
# e2e.sh - end-to-end tests of the cnc command line against a store in a temp dir
#
#   sh tests/e2e.sh ./bin/cnc

CNC=${1:-./bin/cnc}
case $CNC in /*) ;; *) CNC=$(pwd)/$CNC ;; esac
CNC_HOME=$(mktemp -d)
CNC_USER=tester
export CNC_HOME CNC_USER
unset CNC_CLUSTER
trap 'rm -rf "$CNC_HOME"' EXIT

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
set lb.web.front[https].back {{ @cache[*].net.vpc.ipv4 }}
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
expect "nested reference" "10.0.4.1/16" c get lb.web[0].front[https].back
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
id=$(c log app[master].net | head -1 | sed 's/^#\([0-9]*\).*/\1/')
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

# ---- completion ----

expect "complete selector" "cache[0]
cache[cache-1]" c complete 'cache['
expect "complete path" "app[0].net.vpc." c complete 'app[0].net.'
contains "complete with cluster" "prod.search[master]" c complete prod.sea
contains "bash script" "complete -F _cnc cnc" c --bash-completion

# ---- cnc use ----

c init test >/dev/null
fails "new default has no groups" c get app[0].x
c use prod
expect "use" "10.0.3.2/16" c get app[1].net.vpc.ipv4
expect "-c" "10.0.3.2/16" c -c prod get app[1].net.vpc.ipv4

echo "e2e: $((pass + fail)) checks, $fail failed"
[ "$fail" -eq 0 ]
