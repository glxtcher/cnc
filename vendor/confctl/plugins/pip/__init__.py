"""--pip: the pip config."""
from confctl.api import App


RULES = (
    ("insecure", "index-url", r"^\s*http://", "packages are fetched without TLS"),
    ("insecure", "extra-index-url", r"(^|\s)http://", "packages are fetched without TLS"),
    ("insecure", "trusted-host", None,
     "TLS is not checked for these hosts: packages can be swapped on the way"),
    ("advice", "extra-index-url", None,
     "pip takes the highest version from any index: a public package with your "
     "private package's name wins (dependency confusion)"),
)


def register(confctl):
    confctl.add_app(App(name="pip", description="pip config", format="ini",
                        files=["~/.config/pip/pip.conf", "~/.pip/pip.conf"],
                        lint_rules=RULES))
