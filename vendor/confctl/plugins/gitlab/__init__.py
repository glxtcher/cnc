"""--gitlab: /etc/gitlab/gitlab.rb, the Ruby file GitLab's Omnibus package
reads on `gitlab-ctl reconfigure` (the "ruby" format of format.py):

    external_url                       external_url 'https://gitlab.example.com'
    gitlab_rails.time_zone             gitlab_rails['time_zone'] = 'UTC'
    nginx.listen_addresses[1]          nginx['listen_addresses'] = ['*', '[::]']

A change takes effect with `gitlab-ctl reconfigure`, which `shadow apply -i`
runs (App.reload) when it changed the file.  The check before and after a
write is `ruby -c` (GitLab's embedded Ruby when it is there): a syntax
error is never written."""
import os

from confctl.api import App, Check

from .format import GitlabRb

TRUE, FALSE = r"^\s*true\s*$", r"^\s*false\s*$"
RULES = (
    ("insecure", "gitlab_rails.initial_root_password", None,
     "the root password stays readable here: remove it once GitLab is set up"),
    ("insecure", "external_url", r"^\s*http://",
     "GitLab without TLS: sign-ins and tokens cross the network in clear text "
     "(https:// gets a Let's Encrypt certificate)"),
    ("insecure", "nginx.ssl_protocols", r"\bTLSv1(\.1)?\b(?!\.[23])",
     "TLS 1.0 / 1.1 are broken: TLSv1.2 TLSv1.3"),
    ("insecure", "gitlab_rails.smtp_openssl_verify_mode", r"^\s*none\s*$",
     "the mail server's certificate is not checked: peer"),
    ("insecure", "letsencrypt.auto_renew", FALSE,
     "the certificate expires after 90 days and is not renewed"),
    ("advice", "postgresql.listen_address", r"^\s*(\*|0\.0\.0\.0|::)\s*$",
     "the database listens on every address: is md5_auth_cidr_addresses narrow?"),
    ("advice", "redis.bind", r"^\s*(\*|0\.0\.0\.0|::)\s*$",
     "Redis listens on every address: redis.password, and a firewall"),
    ("advice", "prometheus.listen_address", r"^\s*(0\.0\.0\.0|\[?::\]?)?:\d+\s*$",
     "Prometheus listens on every address and has no authentication"),
    ("deprecated", "git_data_dirs", None,
     "removed in GitLab 18.0: gitaly['configuration'] = { storage: [...] }"),
    ("deprecated", "unicorn.enable", None, "Unicorn was removed in GitLab 14.0: puma"),
    ("deprecated", "unicorn.worker_processes", None,
     "Unicorn was removed in GitLab 14.0: puma.worker_processes"),
    ("deprecated", "unicorn.worker_timeout", None,
     "Unicorn was removed in GitLab 14.0: puma.worker_timeout"),
    ("deprecated", "sidekiq_cluster.enable", None,
     "removed in GitLab 14.0: sidekiq runs as a cluster always"),
    ("deprecated", "grafana.enable", None, "the bundled Grafana was removed in GitLab 16.3"),
    ("deprecated", "gitaly.storage", None,
     "removed in GitLab 16.0: gitaly['configuration'] = { storage: [...] }"),
    ("deprecated", "gitaly.listen_addr", None,
     "removed in GitLab 16.0: gitaly['configuration'] = { listen_addr: ... }"),
    ("deprecated", "gitaly.auth_token", None,
     "removed in GitLab 16.0: gitaly['configuration'] = { auth: { token: ... } }"),
    ("deprecated", "gitaly.prometheus_listen_addr", None,
     "removed in GitLab 16.0: gitaly['configuration'] = { prometheus_listen_addr: ... }"),
)

EMBEDDED_RUBY = "/opt/gitlab/embedded/bin/ruby"


class Gitlab(App):
    def is_main(self, path):
        """Every file stands alone (gitlab.rb loads no directory), so
        `ruby -c` checks the file that is written, whatever its name."""
        return True

    def validator(self, main):
        """ruby -c: GitLab's own Ruby when it is there, else one on PATH."""
        check = super().validator(main)
        if check is not None and os.access(EMBEDDED_RUBY, os.X_OK):
            check = Check([EMBEDDED_RUBY] + check.argv[1:])
        return check


def register(confctl):
    confctl.add_format("ruby", GitlabRb())
    confctl.add_app(Gitlab(name="gitlab", description="GitLab Omnibus gitlab.rb",
                           format="ruby", files=["/etc/gitlab/gitlab.rb"],
                           private=True,        # passwords, tokens, LDAP bind secrets
                           validate=["ruby", "-c", "{file}"],
                           reload=["gitlab-ctl", "reconfigure"],
                           repeatable=(), lint_rules=RULES))
