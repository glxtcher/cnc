# elasticsearch: elasticsearch.yml (and opensearch.yml)

`confctl --elasticsearch` works on `/etc/elasticsearch/elasticsearch.yml`;
`--opensearch` does the same for `/etc/opensearch/opensearch.yml`. YAML
writes a setting as one dotted key (`cluster.name: logs`) or as nested
blocks (`path:` / `  data: ...`). The path is `cluster.name` and `path.data`
either way. A list is one value with parts (`node.roles[1]`), whether it is
written `[a, b]` or as `- a` lines. Comments and the file's layout stay.

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Analysing](#level-2-analysing)
3. [Changing](#level-3-changing)
4. [Checking](#level-4-checking)

## The config these examples start from

The files are in [configs/elasticsearch/](configs/elasticsearch/); here they are where the application keeps them.

<details><summary><code>/etc/elasticsearch/elasticsearch.yml</code></summary>

```yaml
# ---------------------------------- Cluster -----------------------------------
cluster.name: logs-prod
node.name: es-01
node.roles: [ master, data ]

# ----------------------------------- Paths ------------------------------------
path:
  data: /var/lib/elasticsearch
  logs: /var/log/elasticsearch

# ---------------------------------- Network -----------------------------------
network.host: 0.0.0.0
http.port: 9200

# --------------------------------- Discovery ----------------------------------
discovery.seed_hosts:
  - es-01.example.com
  - es-02.example.com
cluster.initial_master_nodes: ["es-01", "es-02"]

# ---------------------------------- Security ----------------------------------
xpack.security.enabled: false
node.master: true
```

</details>

<details><summary><code>/etc/opensearch/opensearch.yml</code></summary>

```yaml
cluster.name: search
node.name: os-01
network.host: 127.0.0.1
plugins.security.disabled: true
cluster.initial_master_nodes: ["os-01"]
```

</details>

## Level 1: Reading

Dotted keys and nested blocks, lists in both styles.

### 1.1 Every setting as a path

```console
$ confctl --elasticsearch list
cluster.name = logs-prod
node.name = es-01
node.roles = master, data
path.data = /var/lib/elasticsearch
path.logs = /var/log/elasticsearch
network.host = 0.0.0.0
http.port = 9200
discovery.seed_hosts = es-01.example.com, es-02.example.com
cluster.initial_master_nodes = es-01, es-02
xpack.security.enabled = false
node.master = true
```

- `path.data` is nested in the file, `cluster.name` a dotted key: both are plain paths.
- A list is one value; its elements are its parts.

### 1.2 One element of a list

```console
$ confctl --elasticsearch get -q 'discovery.seed_hosts[1]'
es-02.example.com
```

- `[1]` is the second element, written as a `- ...` line.

### 1.3 How many seed hosts?

```console
$ confctl --elasticsearch test 'count discovery.seed_hosts >= 3'
false
(exit 1)
```

- `count` counts the elements: two. Exit 1.

## Level 2: Analysing

What Elasticsearch 8 refuses or would rather not see.

### 2.1 Findings

```console
$ confctl --elasticsearch lint
/etc/elasticsearch/elasticsearch.yml:22: insecure: xpack.security.enabled = false: no authentication and no TLS: anyone who reaches the port reads and deletes data
/etc/elasticsearch/elasticsearch.yml:23: deprecated: node.master = true: removed in 8.0: node.roles: [master, ...]
/etc/elasticsearch/elasticsearch.yml:12: advice: network.host = 0.0.0.0: listens on every address: is the port firewalled?
(exit 1)
```

- `insecure`: without security, anyone who reaches port 9200 reads and deletes data.
- `deprecated`: `node.master` is gone in 8.0; `node.roles` replaces it.
- `advice`: `0.0.0.0` listens on every address.

### 2.2 The same for OpenSearch

```console
$ confctl --opensearch lint
/etc/opensearch/opensearch.yml:4: insecure: plugins.security.disabled = true: no authentication and no TLS: anyone who reaches the port reads and deletes data
/etc/opensearch/opensearch.yml:5: deprecated: cluster.initial_master_nodes = os-01: OpenSearch 2: cluster.initial_cluster_manager_nodes
(exit 1)
```

- OpenSearch has its own rules: `plugins.security.disabled`, and the `master` names renamed to `cluster_manager`.

## Level 3: Changing

Fix the findings, then grow the cluster.

### 3.1 Security on, the old role setting gone

```console
$ confctl --elasticsearch batch -i <<'EOF'
  set xpack.security.enabled true
  rm node.master
  set network.host _site_ --unless 'network.host == 127.0.0.1'
  EOF
/etc/elasticsearch/elasticsearch.yml: updated
```

- `_site_` is Elasticsearch's name for the site-local addresses. `--unless` keeps a node that already listens on localhost only.

### 3.2 One more role, in the list's own style

```console
$ confctl --elasticsearch set node.roles ingest --add -i && confctl --elasticsearch show node.roles
/etc/elasticsearch/elasticsearch.yml: updated
# File: /etc/elasticsearch/elasticsearch.yml
#

node.roles: [master, data, ingest]
```

- `[ master, data ]` gets one element more and stays a `[...]` list.

### 3.3 A third seed host, as a `- ...` line

```console
$ confctl --elasticsearch set discovery.seed_hosts es-03.example.com --add -i
/etc/elasticsearch/elasticsearch.yml: updated
```

- The `- ...` list gets one line more, at the same indentation.

### 3.4 A new key inside the nested block

```console
$ confctl --elasticsearch set path.repo /mnt/backups -i
/etc/elasticsearch/elasticsearch.yml: updated
```

- `path:` is a block in this file, so `repo:` goes into it, next to `data` and `logs`.

### 3.5 A memory setting from the machine

```console
$ confctl --elasticsearch set indices.fielddata.cache.size 'sys:mem.installed / 10 + 0fgb' -i
/etc/elasticsearch/elasticsearch.yml: updated
```

- 16 GiB / 10 with the `f`: `1.6gb`. Elasticsearch reads decimals in sizes.

## Level 4: Checking

The result: no findings, the layout kept, and a comparison.

### 4.1 Lint again

```console
$ confctl --elasticsearch lint; echo "exit $?"
exit 0
```

- Nothing left: exit 0.

### 4.2 The Network and Security part of the file

```console
$ sed -n '/Network/,$p' /etc/elasticsearch/elasticsearch.yml
# ---------------------------------- Network -----------------------------------
network.host: _site_
http.port: 9200

# --------------------------------- Discovery ----------------------------------
discovery.seed_hosts:
  - es-01.example.com
  - es-02.example.com
  - es-03.example.com
cluster.initial_master_nodes: ["es-01", "es-02"]

# ---------------------------------- Security ----------------------------------
xpack.security.enabled: true
```

- Comments, blank lines and both list styles are as they were.

### 4.3 Two clusters compared

```console
$ confctl --elasticsearch diff /etc/opensearch/opensearch.yml
--- /etc/elasticsearch/elasticsearch.yml
+++ /etc/opensearch/opensearch.yml
~ cluster.name = logs-prod -> search
~ node.name = es-01 -> os-01
- node.roles = master, data, ingest
- indices.fielddata.cache.size = 1.6gb
- path.data = /var/lib/elasticsearch
- path.logs = /var/log/elasticsearch
- path.repo = /mnt/backups
~ network.host = _site_ -> 127.0.0.1
+ plugins.security.disabled = true
- http.port = 9200
- discovery.seed_hosts = es-01.example.com, es-02.example.com, es-03.example.com
~ cluster.initial_master_nodes = es-01, es-02 -> os-01
- xpack.security.enabled = true
(exit 1)
```

- `diff` reads the other file with the same format; any two YAML configs can be compared.
