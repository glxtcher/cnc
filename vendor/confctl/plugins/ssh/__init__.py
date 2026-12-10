"""--ssh: the OpenSSH client config.  Also provides the "ssh" format, which
--sshd uses."""
from confctl.api import App

from .format import Ssh

CLIENT_RULES = (    # weak crypto: the ssh format's lint_rules
    ("insecure", "StrictHostKeyChecking", r"^\s*(no|off)\s*$",
     "host keys are not checked: a man in the middle goes unnoticed (accept-new is safer)"),
    ("advice", "ForwardAgent", r"^\s*yes\s*$",
     "the remote host can use your keys while you are logged in (ProxyJump is safer)"),
    ("deprecated", "Protocol", None, "OpenSSH speaks protocol 2 only (since 7.4)"),
    ("deprecated", "PubkeyAcceptedKeyTypes", None,
     "renamed PubkeyAcceptedAlgorithms (OpenSSH 8.5)"),
    ("deprecated", "ChallengeResponseAuthentication", None,
     "renamed KbdInteractiveAuthentication (OpenSSH 8.7)"),
)


def register(confctl):
    confctl.add_format("ssh", Ssh())
    confctl.add_app(App(name="ssh", description="OpenSSH client config", format="ssh",
                        files=["~/.ssh/config"], private=True,
                        validate=["ssh", "-G", "-F", "{file}", "confctl.invalid"],
                        lint_rules=CLIENT_RULES))
