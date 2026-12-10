"""--npm: the npm rc file (may hold registry tokens)."""
from confctl.api import App


RULES = (
    ("insecure", "strict-ssl", r"^\s*false\s*$",
     "registry certificates are not checked: packages can be swapped on the way"),
    ("insecure", "registry", r"^\s*http://", "packages are fetched without TLS"),
    ("insecure", "*:_authtoken", r"^\s*(?!\$\{)\S",
     "a token in clear text: use ${NPM_TOKEN} and set it in the environment"),
    ("insecure", "*:_password", r"^\s*(?!\$\{)\S", "a password in clear text"),
    ("deprecated", "always-auth", None, "ignored since npm 7"),
)


def register(confctl):
    confctl.add_app(App(name="npm", description="npm rc file", format="ini",
                        files=["~/.npmrc"], private=True, lint_rules=RULES))
