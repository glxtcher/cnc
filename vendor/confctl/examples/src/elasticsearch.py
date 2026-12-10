TITLE = "elasticsearch: elasticsearch.yml (and opensearch.yml)"

INTRO = """
`confctl --elasticsearch` works on `/etc/elasticsearch/elasticsearch.yml`;
`--opensearch` does the same for `/etc/opensearch/opensearch.yml`. YAML
writes a setting as one dotted key (`cluster.name: logs`) or as nested
blocks (`path:` / `  data: ...`). The path is `cluster.name` and `path.data`
either way. A list is one value with parts (`node.roles[1]`), whether it is
written `[a, b]` or as `- a` lines. Comments and the file's layout stay.
"""

DEFAULTS = {"elasticsearch": "/etc/elasticsearch/elasticsearch.yml",
            "opensearch": "/etc/opensearch/opensearch.yml"}

FILES = {
    "/etc/elasticsearch/elasticsearch.yml": """\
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
""",
    "/etc/opensearch/opensearch.yml": """\
cluster.name: search
node.name: os-01
network.host: 127.0.0.1
plugins.security.disabled: true
cluster.initial_master_nodes: ["os-01"]
""",
}

LEVELS = [
    ("Reading", """
Dotted keys and nested blocks, lists in both styles.
""", [
        {"title": "Every setting as a path",
         "cmd": "confctl --elasticsearch list",
         "why": ["`path.data` is nested in the file, `cluster.name` a dotted key: both are "
                 "plain paths.",
                 "A list is one value; its elements are its parts."]},
        {"title": "One element of a list",
         "cmd": "confctl --elasticsearch get -q 'discovery.seed_hosts[1]'",
         "why": ["`[1]` is the second element, written as a `- ...` line."]},
        {"title": "How many seed hosts?",
         "cmd": "confctl --elasticsearch test 'count discovery.seed_hosts >= 3'",
         "rc": 1,
         "why": ["`count` counts the elements: two. Exit 1."]},
    ]),
    ("Analysing", """
What Elasticsearch 8 refuses or would rather not see.
""", [
        {"title": "Findings",
         "cmd": "confctl --elasticsearch lint",
         "rc": 1,
         "why": ["`insecure`: without security, anyone who reaches port 9200 reads and "
                 "deletes data.",
                 "`deprecated`: `node.master` is gone in 8.0; `node.roles` replaces it.",
                 "`advice`: `0.0.0.0` listens on every address."]},
        {"title": "The same for OpenSearch",
         "cmd": "confctl --opensearch lint",
         "rc": 1,
         "why": ["OpenSearch has its own rules: `plugins.security.disabled`, and the "
                 "`master` names renamed to `cluster_manager`."]},
    ]),
    ("Changing", """
Fix the findings, then grow the cluster.
""", [
        {"title": "Security on, the old role setting gone",
         "cmd": """confctl --elasticsearch batch -i <<'EOF'
set xpack.security.enabled true
rm node.master
set network.host _site_ --unless 'network.host == 127.0.0.1'
EOF""",
         "why": ["`_site_` is Elasticsearch's name for the site-local addresses. "
                 "`--unless` keeps a node that already listens on localhost only."]},
        {"title": "One more role, in the list's own style",
         "cmd": "confctl --elasticsearch set node.roles ingest --add -i && confctl --elasticsearch show node.roles",
         "why": ["`[ master, data ]` gets one element more and stays a `[...]` list."]},
        {"title": "A third seed host, as a `- ...` line",
         "cmd": "confctl --elasticsearch set discovery.seed_hosts es-03.example.com --add -i",
         "why": ["The `- ...` list gets one line more, at the same indentation."]},
        {"title": "A new key inside the nested block",
         "cmd": "confctl --elasticsearch set path.repo /mnt/backups -i",
         "why": ["`path:` is a block in this file, so `repo:` goes into it, next to `data` "
                 "and `logs`."]},
        {"title": "A memory setting from the machine",
         "cmd": "confctl --elasticsearch set indices.fielddata.cache.size 'sys:mem.installed / 10 + 0fgb' -i",
         "why": ["16 GiB / 10 with the `f`: `1.6gb`. Elasticsearch reads decimals in "
                 "sizes."]},
    ]),
    ("Checking", """
The result: no findings, the layout kept, and a comparison.
""", [
        {"title": "Lint again",
         "cmd": "confctl --elasticsearch lint; echo \"exit $?\"",
         "why": ["Nothing left: exit 0."]},
        {"title": "The Network and Security part of the file",
         "cmd": "sed -n '/Network/,$p' /etc/elasticsearch/elasticsearch.yml",
         "why": ["Comments, blank lines and both list styles are as they were."]},
        {"title": "Two clusters compared",
         "cmd": "confctl --elasticsearch diff /etc/opensearch/opensearch.yml",
         "rc": 1,
         "why": ["`diff` reads the other file with the same format; any two YAML configs "
                 "can be compared."]},
    ]),
]
