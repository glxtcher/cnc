"""--php: php.ini and the *.ini files PHP scans after it."""
import os
import re

from confctl.api import IMPLICIT, App, Ini, Node


class PhpIni(Ini):
    """php.ini: '; comment', also after a value; keys contain dots
    (PHP.ldap.max_links).  The directory PHP scans for more .ini files is
    loaded after the file: conf.d/ next to it (Debian: /etc/php/8.3/fpm),
    or /etc/php.d for /etc/php.ini (Red Hat), and any *.ini file below the
    php.ini directory."""
    scan_exts = (".ini",)

    def parse(self, text):
        """Settings before the first [section] (all of a conf.d file, as a
        rule) count as [PHP]: PHP itself ignores the section names."""
        root = super().parse(text)
        ch = root.children
        first = next((i for i, c in enumerate(ch) if c.kind == "section"), len(ch))
        if any(c.kind == "entry" for c in ch[:first]):
            sec = Node("section", "PHP", meta=IMPLICIT)
            sec.children, root.children = ch[:first], [sec] + ch[first:]
        return root

    def dropins(self, path):
        d = os.path.dirname(os.path.abspath(path))
        return [("/etc/php.d" if d == "/etc" else os.path.join(d, "conf.d"), (".ini",))]


ON = r"^\s*\"?(on|1|true|yes|stdout|stderr)\"?\s*$"
RULES = (
    ("insecure", "allow_url_include", ON, "include() may load code from URLs"),
    ("advice", "display_errors", ON,
     "errors are shown to visitors: Off in production, with log_errors = On"),
    ("advice", "expose_php", ON, "the PHP version is in every response (X-Powered-By): Off"),
    ("deprecated", "track_errors", None, "removed in PHP 8.0: error_get_last()"),
    ("deprecated", "mbstring.func_overload", None, "removed in PHP 8.0"),
    ("deprecated", "safe_mode", None, "removed in PHP 5.4"),
    ("deprecated", "register_globals", None, "removed in PHP 5.4"),
    ("deprecated", "magic_quotes_gpc", None, "removed in PHP 5.4"),
    ("deprecated", "magic_quotes_runtime", None, "removed in PHP 5.4"),
    ("deprecated", "asp_tags", None, "removed in PHP 7.0"),
    ("deprecated", "always_populate_raw_post_data", None, "removed in PHP 7.0"),
)


class PhpApp(App):
    def effective_text(self, output):
        """php -i: 'directive => local value => master value' lines -> one
        [PHP] section with the local values ('no value': empty)."""
        lines = ["[PHP]"]
        for line in output.splitlines():
            parts = line.split(" => ")
            if len(parts) == 3 and re.fullmatch(r"[a-z_][\w.]*", parts[0]):
                value = "" if parts[1] == "no value" else parts[1]
                lines.append(f"{parts[0]} = {value}")
        return "\n".join(lines) + "\n"


def register(confctl):
    confctl.add_format("php", PhpIni(comments=";"))
    confctl.add_app(PhpApp(name="php", description="PHP php.ini", format="php",
                        files=["/etc/php.ini", "/etc/php/*/fpm/php.ini",
                               "/etc/php/*/cli/php.ini"],
                        validate=["php", "-c", "{file}", "-r", ""],
                        validate_error=r"syntax error",
                        effective=["php", "-c", "{file}", "-i"],
                        repeatable=("extension", "zend_extension"), lint_rules=RULES))
