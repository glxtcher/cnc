"""--docker: the Docker daemon config."""
from confctl.api import App


def register(confctl):
    confctl.add_app(App(name="docker", description="Docker daemon.json", format="json",
                        units=("docker",), restart=("*",),
                        # what dockerd takes on a reload (SIGHUP); the rest needs a restart
                        reloadable=("debug", "labels", "live-restore", "max-concurrent-downloads",
                                    "max-concurrent-uploads", "max-download-attempts",
                                    "default-runtime", "runtimes", "authorization-plugins",
                                    "insecure-registries", "registry-mirrors",
                                    "shutdown-timeout", "features", "builder", "builder.*"),
                        files=["/etc/docker/daemon.json"],
                        validate=["dockerd", "--validate", "--config-file", "{file}"],
                        lint_rules=(("insecure", "hosts", r"tcp://[^\"\s]*:2375\b",
                                     "the Docker API without TLS: root on this host for anyone "
                                     "who reaches the port"),)))
