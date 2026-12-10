"""--redis: redis.conf ('keyword arguments' lines, include FILE)."""
from confctl.api import App, Directives


def register(confctl):
    confctl.add_format("redis", Directives(include="include"))
    confctl.add_app(App(name="redis", description="Redis server config", format="redis",
                        files=["/etc/redis/redis.conf", "/etc/redis.conf"],
                        private=True,           # may hold requirepass / masterauth
                        lint_rules=(("advice", "protected-mode", r"^\s*no\s*$",
                                     "anyone who reaches the port has full access unless "
                                     "bind and requirepass limit it"),)))
