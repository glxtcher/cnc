"""INI files: git config, systemd units, my.cnf, php.ini, pip.conf, npmrc
and plain .ini all build on this class."""
import re

from ..core import LineFormat, resolve
from ..tree import IMPLICIT, ConfError, Node, Part, split_comment, unquote


# --------------------------------------------------------------------- INI
# git config, systemd units, npmrc, pip.conf, my.cnf, generic .ini

class Ini(LineFormat):
    HEADER = re.compile(r'\[\s*([^\]\s"]+)(?:\s+"((?:[^"\\]|\\.)*)")?\s*\]')
    PLAIN_HEADER = re.compile(r'\[\s*([^\]]*?)\s*\]')  # [mail function]

    def __init__(self, indent="", sep=" = ", subsections=False, root_entries=True,
                 comments="", quotes=False, indent_cont=False, fmt_indent=False):
        self.indent, self.sep = indent, sep
        self.subsections, self.root_entries = subsections, root_entries
        self.comments, self.quotes = comments, quotes
        self.indent_cont = indent_cont    # deeper-indented line continues a value
        self.fmt_indent = fmt_indent      # fmt indents keys inside sections

    @staticmethod
    def _lead(line):
        return len(line) - len(line.lstrip())

    def _continues(self, prev, line):
        """Is `line` a continuation of entry `prev`?  A trailing backslash
        always continues; plain INI (configparser) also continues a value on
        lines indented deeper than the key."""
        if prev.raw.rsplit("\n", 1)[-1].rstrip().endswith("\\"):
            return True
        s = line.strip()
        return (self.indent_cont and s[:1] not in ("#", ";")
                and self._lead(line) > self._lead(prev.raw.split("\n", 1)[0]))

    def parse(self, text):
        root = cur = Node("section")
        for line in text.splitlines():
            s = line.strip()
            prev = cur.children[-1] if cur.children and cur.children[-1].kind == "entry" else None
            if s and prev is not None and prev.raw is not None and self._continues(prev, line):
                prev.raw += "\n" + line
                prev.value = (prev.value or "") + "\n" + s
                prev.meta = (prev.meta or []) + [line]
                continue
            if not s:
                cur.children.append(Node("blank", raw=line))
            elif s[0] in "#;":
                cur.children.append(Node("comment", raw=line))
            elif (m := (self.HEADER if self.subsections else self.PLAIN_HEADER).match(s)):
                args = ((m.group(2) or "").replace('\\"', '"').replace("\\\\", "\\")
                        if self.subsections else "")
                cur = Node("section", m.group(1), args, raw=line)
                rest = s[m.end():].strip()
                cur.post = rest if rest[:1] in ("#", ";") else None   # header comment
                root.children.append(cur)
            else:
                n = self.entry_line(line, r"([^=]*?)(\s*=\s*)")
                if n is None:                  # bare key (git: boolean true)
                    body, comment = split_comment(line, self.comments)
                    key = body.strip()
                    n = Node("entry", key, raw=line)
                    n.pre = body[:len(body) - len(body.lstrip())] + key + self.sep
                    n.post = comment
                cur.children.append(n)
        return root

    def render(self, root):
        out = []

        def emit(n, indent):
            if n.raw is not None:
                out.append(n.raw)
            elif n.kind == "blank":
                out.append("")
            elif n.kind == "section" and n.meta == IMPLICIT:
                pass                            # no header line: php.ini conf.d files
            elif n.kind == "section":
                if n.args:
                    a = n.args.replace("\\", "\\\\").replace('"', '\\"')
                    out.append(f'[{n.name} "{a}"]')
                else:
                    out.append(f"[{n.name}]")
            elif n.kind == "entry":
                out.append(indent + (n.name if n.value is None else f"{n.name}{self.sep}{n.value}"))
            if n.kind == "section":
                for c in n.children:
                    emit(c, self.indent)

        for c in root.children:
            emit(c, "")
        return "\n".join(out) + "\n" if out else ""

    merges = lift = True

    def commented_setting(self, raw, known=()):
        """'# key = value', ';key=value', '# skip-name-resolve' (a bare name
        needs '-' or '_', so '# Logging' stays prose)."""
        m = re.match(r"\s*([#;]+)\s*([A-Za-z0-9_][\w.\-]*)\s*=\s*(.*?)\s*$", raw) \
            or re.match(r"\s*([#;]+)\s*([A-Za-z_][\w.]*[-_][\w.\-]*)()\s*$", raw)
        if m and m.group(3) == "" and "=" not in raw:   # '# skip-name-resolve'
            return m.group(1), m.group(2), None, ""
        return m.groups() + ("",) if m else None

    def display(self, node):
        v = super().display(node)
        if isinstance(node, Part):
            return v
        if v and v.startswith("\n"):         # 'key =' with the items on the next lines
            v = v.lstrip("\n")
        if self.quotes and len(v) >= 2 and v[0] == v[-1] == '"':
            v = re.sub(r'\\(.)', r'\1', v[1:-1])
        return v

    def encode(self, value):
        if self.quotes and (value != value.strip() or value.startswith('"')
                            or any(c in value for c in self.comments)):
            return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'
        return value

    def normalize(self, segs, base=None):
        if self.subsections:
            # git style: remote.origin.url  ->  remote[origin].url
            if len(segs) >= 3 and segs[0][1] is None and segs[1][1] is None:
                return [(segs[0][0], ".".join(s[0] for s in segs[1:-1]))] + [segs[-1]]
            return segs
        # Plain INI sections do not nest, so further dots belong to a name:
        # PHP.ldap.max_links is the key 'ldap.max_links' in [PHP].  The file
        # decides where the section name ends ([server.1], npmrc keys).
        if len(segs) < 2:
            return segs

        def join(group):
            if any(len(g) != 2 or g[1] is not None for g in group[:-1]):
                return None             # [sel] only on the last piece of a name
            return (".".join(g[0] for g in group),) + tuple(group[-1][1:])

        whole = join(segs)
        if base is not None and base.name:
            return [whole] if whole else segs       # inside a section: a key
        splits = [[join(segs[:k]), join(segs[k:])] for k in range(1, len(segs))]
        splits = [c for c in splits if None not in c]

        def exists(cand):
            try:
                return bool(resolve(self, base, cand, every=True))
            except ConfError:
                return False

        if base is not None:
            for cand in splits:                     # an existing setting
                if exists(cand):
                    return cand
            if whole and self.root_entries and exists([whole]):
                return [whole]                      # top-level key (npmrc)
            for cand in reversed(splits):           # the longest existing section
                if exists(cand[:1]):
                    return cand
        return splits[0] if splits else segs

    def matches(self, node, sel):
        if node.kind == "section":
            return node.args == unquote(sel)    # subsections are case-sensitive
        return super().matches(node, sel)

    def new_section(self, name, sel, depth):
        if depth > 0:
            raise ConfError("INI sections cannot be nested")
        if sel and not self.subsections:
            raise ConfError(f"this format has no subsections: use '{name}' without [..]")
        return super().new_section(name, sel, depth)
