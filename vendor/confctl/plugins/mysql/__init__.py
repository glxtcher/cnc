"""--mysql: MySQL / MariaDB option files with !include and !includedir."""
import os
import re

from confctl.api import App, Ini


class MySQL(Ini):
    """my.cnf: plain INI plus !include FILE and !includedir DIR (*.cnf).
    Without any of them, the *.cnf files below the my.cnf directory load."""
    scan_exts = (".cnf",)

    def include_targets(self, parent, node):
        if node.kind != "entry":
            return None
        m = re.fullmatch(r"!include(dir)?\s+(.+?)\s*", node.name)
        return [(m.group(2), (".cnf",) if m.group(1) else None)] if m else None


ON = r"^\s*(on|1|true|yes)?\s*$"           # a bare name is on as well
RULES = (
    ("insecure", "skip_grant_tables", None, "anyone may log in with every privilege"),
    ("insecure", "local_infile", ON, "clients may make the server read its own files"),
    ("advice", "bind_address", r"^\s*(0\.0\.0\.0|\*|::)\s*$",
     "listens on every address: is the port firewalled?"),
    ("deprecated", "query_cache_size", None, "the query cache was removed in MySQL 8.0"),
    ("deprecated", "query_cache_type", None, "the query cache was removed in MySQL 8.0"),
    ("deprecated", "query_cache_limit", None, "the query cache was removed in MySQL 8.0"),
    ("deprecated", "innodb_file_format", None, "removed in MySQL 8.0 and MariaDB 10.3"),
    ("deprecated", "innodb_large_prefix", None, "removed in MySQL 8.0 and MariaDB 10.3"),
    ("deprecated", "expire_logs_days", None, "MySQL 8.0: binlog_expire_logs_seconds"),
    ("deprecated", "log_warnings", None, "MySQL 5.7: log_error_verbosity"),
    ("deprecated", "tx_isolation", None, "MySQL 8.0: transaction_isolation"),
)
REPEATABLE = ("plugin_load_add", "replicate_do_db", "replicate_ignore_db", "replicate_do_table",
              "replicate_ignore_table", "replicate_wild_do_table",
              "replicate_wild_ignore_table", "binlog_do_db", "binlog_ignore_db")


class MySQLApp(App):
    def effective_text(self, output):
        """mysqld --verbose --help: the table after 'Variables
        (--variable-name=value)' -> one [mysqld] section, names with _."""
        lines, table = ["[mysqld]"], False
        for line in output.splitlines():
            if not table:
                table = line.startswith("-" * 10) and " " in line.strip()
                continue
            if not line.strip():
                break
            name, _, value = line.partition(" ")
            value = value.strip()
            lines.append(f"{name.replace('-', '_')} = "
                         + ("" if value == "(No default value)" else value))
        return "\n".join(lines) + "\n"

    def is_private(self, path):
        """~/.my.cnf may hold a password; /etc/mysql/my.cnf is world-readable."""
        home = os.path.realpath(os.path.expanduser("~"))
        return os.path.realpath(path).startswith(home + os.sep)


def register(confctl):
    confctl.add_format("mysql", MySQL(indent_cont=True))
    confctl.add_app(MySQLApp(name="mysql", description="MySQL/MariaDB config", format="mysql",
                             files=["/etc/mysql/my.cnf", "/etc/my.cnf", "~/.my.cnf"],
                             effective=["mysqld", "--defaults-file={file}", "--verbose",
                                        "--help"],
                             repeatable=REPEATABLE, lint_rules=RULES))
