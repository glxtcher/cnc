"""--elasticsearch: elasticsearch.yml (the generic yaml format)."""
from confctl.api import App


OFF = r"^\s*(false|no|off)\s*$"
RULES = (
    ("insecure", "xpack.security.enabled", OFF,
     "no authentication and no TLS: anyone who reaches the port reads and deletes data"),
    ("advice", "network.host", r"^\s*(0\.0\.0\.0|::|_global_)\s*$",
     "listens on every address: is the port firewalled?"),
    ("deprecated", "node.master", None, "removed in 8.0: node.roles: [master, ...]"),
    ("deprecated", "node.data", None, "removed in 8.0: node.roles: [data, ...]"),
    ("deprecated", "node.ingest", None, "removed in 8.0: node.roles: [ingest, ...]"),
    ("deprecated", "discovery.zen.minimum_master_nodes", None,
     "ignored since 7.0: cluster.initial_master_nodes"),
    ("deprecated", "discovery.zen.ping.unicast.hosts", None, "7.0: discovery.seed_hosts"),
)


def register(confctl):
    confctl.add_app(App(name="elasticsearch", description="Elasticsearch config",
                        format="yaml", files=["/etc/elasticsearch/elasticsearch.yml"],
                        lint_rules=RULES))
