"""ssh_config / sshd_config: top-level options, then Host / Match blocks."""
import re

from confctl.api import ConfError, LineFormat, Node, split_comment, unquote


# --------------------------------------------------------------------- SSH
# ssh_config / sshd_config: top-level options, then Host / Match blocks

# lint: weak algorithms, for ssh and sshd alike ('-name' removes one)
WEAK_CRYPTO = (
    ("insecure", "Ciphers", r"(?<![-!^])\b(arcfour\w*|3des-cbc|blowfish-cbc|cast128-cbc|"
     r"aes\d+-cbc|rijndael-cbc@lysator\.liu\.se)",
     "weak ciphers (RC4, CBC modes): use the defaults or chacha20-poly1305 / aes-gcm / aes-ctr"),
    ("insecure", "MACs", r"(?<![-!^])\b(hmac-md5\S*|hmac-sha1(-96)?(?![-\w])|umac-64@\S+|"
     r"hmac-ripemd160\S*)",
     "weak MACs (MD5, SHA-1, 64-bit): use the defaults or hmac-sha2-*-etm"),
    ("insecure", "KexAlgorithms", r"(?<![-!^])\bdiffie-hellman-group(1-sha1|14-sha1|"
     r"-exchange-sha1)\b", "weak key exchange (SHA-1): use the defaults"),
)


class Ssh(LineFormat):
    BLOCKS = {"host": "Host", "match": "Match"}
    indent, sep, comments = "    ", " ", "#"
    merges = lift = first_wins = True
    inc_base = "main"                       # relative to ~/.ssh or /etc/ssh
    lint_rules = WEAK_CRYPTO

    @property
    def keywords(self):                     # typo warnings: the OpenSSH keywords
        return SSH_KEYWORDS
    fmt_indent = True                       # fmt: settings in Host blocks indented
    fmt_empty_sep = False                   # fmt: 'Key' alone, not 'Key '

    def fmt_header(self, node):
        return f"{node.name} {' '.join(node.args.split())}"

    def commented_setting(self, raw, known=()):
        """'# Port 22': only OpenSSH keywords or names used in the file (in
        `known`), so '# Use this host' stays prose."""
        m = re.match(r"\s*(#+)\s*([A-Za-z][A-Za-z0-9]*)(?:\s*=\s*|\s+)(\S.*?)\s*$", raw)
        if not m or (m.group(2).lower() not in SSH_KEYWORDS and m.group(2).lower() not in known):
            return None
        return m.groups() + ("",)

    def include_targets(self, parent, node):
        if node.kind == "entry" and node.name.lower() == "include" and node.value:
            return [(unquote(w), None) for w in node.value.split()]
        return None

    def parse(self, text):
        root = cur = Node("section")
        for line in text.splitlines():
            s = line.strip()
            if not s:
                cur.children.append(Node("blank", raw=line))
                continue
            if s.startswith("#"):
                cur.children.append(Node("comment", raw=line))
                continue
            n = self.entry_line(line, r"(\S+?)(\s*=\s*|\s+)")
            if n is None:
                n = Node("entry", split_comment(s, "#")[0].strip(), value="", raw=line)
            if n.name.lower() in self.BLOCKS:
                cur = Node("section", n.name, n.value, raw=line)
                cur.post = n.post                # keeps a comment on the header line
                root.children.append(cur)
            else:
                cur.children.append(n)
        return root

    def render(self, root):
        out = []
        for n in root.children:
            out.append(self._line(n, ""))
            if n.kind == "section":
                out.extend(self._line(c, self.indent) for c in n.children)
        return "\n".join(out) + "\n" if out else ""

    def _line(self, n, indent):
        if n.raw is not None:
            return n.raw
        if n.kind == "blank":
            return ""
        if n.kind == "section":
            return f"{n.name} {n.args}"
        return f"{indent}{n.name} {n.value}".rstrip()

    def matches(self, node, sel):
        sel = unquote(sel)
        if node.kind == "section":
            return node.args == sel or sel in node.args.split()
        return node.value == sel or sel in (node.value or "").split()

    def sel_keys(self, node):
        if node.name.lower() == "match":    # criteria and their values: Match[User deploy]
            return [node.args] if node.args else []
        pats = node.args.split()
        return pats + [node.args] if len(pats) > 1 else pats

    def catch_all(self, node):              # new blocks go in front of these
        args = node.args.split()
        return node.name.lower() == "host" and args == ["*"] or \
            node.name.lower() == "match" and [a.lower() for a in args] == ["all"]

    def new_section(self, name, sel, depth):
        if depth > 0 or name.lower() not in self.BLOCKS:
            raise ConfError("only top-level Host[...] or Match[...] blocks can be created")
        if not sel:
            raise ConfError(f"{name} needs a pattern, e.g. {name}[example.com]")
        return super().new_section(self.BLOCKS[name.lower()], sel, depth)



SSH_KEYWORDS = {k.lower() for k in """
    AcceptEnv AddKeysToAgent AddressFamily AllowAgentForwarding AllowGroups
    AllowStreamLocalForwarding AllowTcpForwarding AllowUsers AuthenticationMethods
    AuthorizedKeysCommand AuthorizedKeysCommandUser AuthorizedKeysFile
    AuthorizedPrincipalsCommand AuthorizedPrincipalsCommandUser AuthorizedPrincipalsFile
    Banner BatchMode BindAddress BindInterface CanonicalDomains CanonicalizeFallbackLocal
    CanonicalizeHostname CanonicalizeMaxDots CanonicalizePermittedCNAMEs
    CASignatureAlgorithms CertificateFile ChallengeResponseAuthentication CheckHostIP
    ChrootDirectory Ciphers ClearAllForwardings ClientAliveCountMax ClientAliveInterval
    Compression ConnectionAttempts ConnectTimeout ControlMaster ControlPath ControlPersist
    DenyGroups DenyUsers DisableForwarding DynamicForward EnableSSHKeysign EscapeChar
    ExitOnForwardFailure ExposeAuthInfo FingerprintHash ForceCommand
    ForkAfterAuthentication ForwardAgent ForwardX11 ForwardX11Timeout ForwardX11Trusted
    GatewayPorts GlobalKnownHostsFile GSSAPIAuthentication GSSAPICleanupCredentials
    GSSAPIDelegateCredentials GSSAPIStrictAcceptorCheck HashKnownHosts
    HostbasedAcceptedAlgorithms HostbasedAuthentication HostbasedUsesNameFromPacketOnly
    HostCertificate HostKey HostKeyAgent HostKeyAlgorithms HostKeyAlias HostName
    IdentitiesOnly IdentityAgent IdentityFile IgnoreRhosts IgnoreUnknown
    IgnoreUserKnownHosts Include IPQoS KbdInteractiveAuthentication KbdInteractiveDevices
    KerberosAuthentication KerberosGetAFSToken KerberosOrLocalPasswd KerberosTicketCleanup
    KexAlgorithms KeyRegenerationInterval KnownHostsCommand ListenAddress LocalCommand
    LocalForward LoginGraceTime LogLevel LogVerbose MACs MaxAuthTries MaxSessions
    MaxStartups ModuliFile NoHostAuthenticationForLocalhost NumberOfPasswordPrompts
    PasswordAuthentication PermitEmptyPasswords PermitListen PermitLocalCommand PermitOpen
    PermitRemoteOpen PermitRootLogin PermitTTY PermitTunnel PermitUserEnvironment
    PermitUserRC PerSourceMaxStartups PerSourceNetBlockSize PidFile PKCS11Provider Port
    PreferredAuthentications PrintLastLog PrintMotd Protocol ProxyCommand ProxyJump
    ProxyUseFdpass PubkeyAcceptedAlgorithms PubkeyAcceptedKeyTypes PubkeyAuthentication
    RekeyLimit RemoteCommand RemoteForward RequestTTY RequiredRSASize RevokedHostKeys
    RevokedKeys RhostsRSAAuthentication RSAAuthentication SecurityKeyProvider SendEnv
    ServerAliveCountMax ServerAliveInterval ServerKeyBits SessionType SetEnv StdinNull
    StreamLocalBindMask StreamLocalBindUnlink StrictHostKeyChecking StrictModes Subsystem
    SyslogFacility TCPKeepAlive TrustedUserCAKeys Tunnel TunnelDevice UpdateHostKeys
    UseDNS UsePAM UsePrivilegeSeparation User UserKnownHostsFile VerifyHostKeyDNS
    VersionAddendum VisualHostKey X11DisplayOffset X11Forwarding X11UseLocalhost
    XAuthLocation""".split()}
