"""--haproxy: haproxy.cfg.  Sections start with a keyword (global, defaults,
frontend NAME, backend NAME, listen NAME, ...) and run until the next one;
inside, the first word of a line is its name:

    backend[web].server[web1][1]      the address of server web1
    defaults.timeout[connect][1]      the connect timeout
"""
import os

from confctl.api import App, Directives

SECTIONS = ("global", "defaults", "frontend", "backend", "listen", "resolvers", "peers",
            "userlist", "mailers", "program", "http-errors", "ring", "cache", "fcgi-app",
            "crt-store", "log-forward", "traces", "acme")


class Haproxy(Directives):
    def dropins(self, path):
        """conf.d/*.cfg next to haproxy.cfg (Red Hat's unit passes it with -f)."""
        return [(os.path.join(os.path.dirname(path), "conf.d"), (".cfg",))]


def register(confctl):
    confctl.add_format("haproxy", Haproxy(sections=SECTIONS, ci=False))
    confctl.add_app(App(name="haproxy", description="HAProxy config", format="haproxy",
                        units=("haproxy",), restart=(),     # a reload binds new ports too
                        files=["/etc/haproxy/haproxy.cfg"],
                        validate=["haproxy", "-c", "-q", "-f", "{file}"]))
