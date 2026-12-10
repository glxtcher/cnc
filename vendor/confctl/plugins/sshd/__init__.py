"""--sshd: the OpenSSH server config (the "ssh" format of the ssh plugin)."""
from confctl.api import App

REPEATABLE = ("HostKey", "HostCertificate", "ListenAddress", "Port", "AcceptEnv", "SetEnv",
              "Subsystem", "Include", "Match", "AllowUsers", "DenyUsers", "AllowGroups",
              "DenyGroups", "PermitOpen", "PermitListen", "AuthorizedKeysFile", "ChannelTimeout")


RULES = (    # weak ciphers, MACs and key exchange: the ssh format's lint_rules
    ("insecure", "PermitRootLogin", r"^\s*yes\s*$",
     "root may log in with a password: prohibit-password or no"),
    ("insecure", "PermitEmptyPasswords", r"^\s*yes\s*$",
     "accounts without a password may log in"),
    ("advice", "PasswordAuthentication", r"^\s*yes\s*$",
     "passwords can be guessed; with keys for every account: no"),
    ("advice", "X11Forwarding", r"^\s*yes\s*$", "X11 forwarding: no when nobody needs it"),
    ("deprecated", "Protocol", None, "OpenSSH speaks protocol 2 only (since 7.4)"),
    ("deprecated", "UsePrivilegeSeparation", None, "always on since OpenSSH 7.5"),
    ("deprecated", "RSAAuthentication", None, "protocol 1 only; removed in OpenSSH 7.4"),
    ("deprecated", "RhostsRSAAuthentication", None,
     "protocol 1 only; removed in OpenSSH 7.4"),
    ("deprecated", "KeyRegenerationInterval", None, "protocol 1 only; removed"),
    ("deprecated", "ServerKeyBits", None, "protocol 1 only; removed"),
    ("deprecated", "UseLogin", None, "removed in OpenSSH 7.4"),
    ("deprecated", "ChallengeResponseAuthentication", None,
     "renamed KbdInteractiveAuthentication (OpenSSH 8.7)"),
    ("deprecated", "PubkeyAcceptedKeyTypes", None,
     "renamed PubkeyAcceptedAlgorithms (OpenSSH 8.5)"),
)


def register(confctl):
    confctl.add_app(App(name="sshd", description="OpenSSH server config", format="ssh",
                        units=("ssh", "sshd"), restart=(),  # SIGHUP re-executes sshd: new Port too
                        files=["/etc/ssh/sshd_config"], private=True,
                        validate=["sshd", "-t", "-f", "{file}"],
                        effective=["sshd", "-T", "-f", "{file}"],
                        repeatable=REPEATABLE, lint_rules=RULES))
