"""--nginx: nginx.conf with its include files."""
from confctl.api import App

from .format import Nginx


RULES = (
    ("insecure", "ssl_protocols", r"(?<![\w.])(SSLv2|SSLv3|TLSv1|TLSv1\.1)(?![\w.])",
     "protocols older than TLSv1.2: TLSv1.2 TLSv1.3"),
    ("insecure", "ssl_ciphers", r"(?<![!\-+\w])(RC4|3DES|DES-CBC3-SHA|MD5|EXPORT|aNULL|eNULL)\b",
     "weak ciphers: exclude them (!RC4) or use the defaults"),
    ("advice", "autoindex", r"^\s*on\s*$", "anyone may list the directory"),
    ("advice", "server_tokens", r"^\s*on\s*$", "the nginx version is in every response: off"),
    ("deprecated", "ssl", r"^\s*on\s*$", "use 'listen ... ssl' (nginx 1.15)"),
    ("deprecated", "listen", r"\bhttp2\b", "use 'http2 on;' (nginx 1.25.1)"),
    ("deprecated", "listen", r"\bspdy\b", "SPDY was removed in nginx 1.9.5: http2"),
)


def register(confctl):
    confctl.add_format("nginx", Nginx())
    confctl.add_app(App(name="nginx", description="nginx", format="nginx",
                        units=("nginx",), restart=(),       # a reload binds new ports too
                        files=["/etc/nginx/nginx.conf"],
                        validate=["nginx", "-t", "-q", "-c", "{file}"], lint_rules=RULES))
