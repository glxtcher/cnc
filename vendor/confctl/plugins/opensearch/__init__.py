"""--opensearch: opensearch.yml (the generic yaml format)."""
from confctl.api import App


RULES = (
    ("insecure", "plugins.security.disabled", r"^\s*(true|yes|on)\s*$",
     "no authentication and no TLS: anyone who reaches the port reads and deletes data"),
    ("advice", "network.host", r"^\s*(0\.0\.0\.0|::|_global_)\s*$",
     "listens on every address: is the port firewalled?"),
    ("deprecated", "node.master", None, "OpenSearch 2: node.roles: [cluster_manager, ...]"),
    ("deprecated", "cluster.initial_master_nodes", None,
     "OpenSearch 2: cluster.initial_cluster_manager_nodes"),
)


def register(confctl):
    confctl.add_app(App(name="opensearch", description="OpenSearch config",
                        format="yaml", files=["/etc/opensearch/opensearch.yml"],
                        lint_rules=RULES))
