"""'keyword arguments' lines: redis.conf, haproxy.cfg and the like.

    maxmemory 2gb                 a setting: the first word is its name
    save 900 1                    names may repeat (save[0], save[900])
    include /etc/redis/local.conf

Some files group their lines under section keywords; a section runs until
the next one (haproxy):

    defaults
        timeout connect 5s        defaults.timeout[connect][1] -> 5s
    backend web
        server web1 10.0.0.1:80 check
                                  backend[web].server[web1][1] -> 10.0.0.1:80
"""
import re

from ..core import LineFormat
from ..tree import ConfError, Node, split_comment, unquote


class Directives(LineFormat):
    indent, sep, comments = "    ", " ", "#"
    lift = True                   # an included file's lines are top-level
    fmt_indent = True             # fmt: lines inside a section indented
    fmt_empty_sep = False         # fmt: a bare keyword stays bare

    def __init__(self, sections=(), include=None, ci=True, merges=None, scan_exts=()):
        """sections: keywords that open a section (none: a flat file);
        include: the keyword whose arguments name files to load;
        merges: same-named sections are one / the last definition counts
        (default: for flat files)."""
        self.sections = {(s.lower() if ci else s): s for s in sections}
        self.include = include
        self.ci = ci
        self.merges = (not sections) if merges is None else merges
        self.root_entries = not sections
        self.scan_exts = tuple(scan_exts)

    def _key(self, name):
        return name.lower() if self.ci else name

    def include_targets(self, parent, node):
        if (self.include and node.kind == "entry" and node.value
                and self._key(node.name) == self._key(self.include)):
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
            n = self.entry_line(line, r"(\S+)(\s+)")
            if n is None:                       # a bare keyword: 'daemon'
                n = Node("entry", split_comment(s, "#")[0].strip(), value="", raw=line)
            if self._key(n.name) in self.sections:
                cur = Node("section", n.name, n.value, raw=line)
                cur.post = n.post                # a comment on the header line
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
            return f"{n.name} {n.args}".rstrip()
        return f"{indent}{n.name} {n.value}".rstrip()

    def fmt_header(self, node):
        return f"{node.name} {' '.join(node.args.split())}".rstrip()

    def commented_setting(self, raw, known=()):
        """'# maxmemory 2gb': only names the file uses elsewhere (`known`),
        so a comment in prose stays prose."""
        m = re.match(r"\s*(#+)\s*([A-Za-z][\w.-]*)\s+(\S.*?)\s*$", raw)
        if not m or m.group(2).lower() not in known:
            return None
        return m.groups() + ("",)

    def matches(self, node, sel):
        """A section by its name (backend[web]); a setting by its value or
        any word of it (server[web1], timeout[connect], save[900])."""
        sel = unquote(sel)
        if node.kind == "section":
            return node.args == sel or node.args.split()[:1] == [sel]
        return node.value == sel or sel in (node.value or "").split()

    def sel_key(self, node):
        return node.args.split()[0] if node.args else ""

    def sel_keys(self, node):
        return node.args.split()[:1]

    def new_section(self, name, sel, depth):
        key = self._key(name)
        if depth > 0 or key not in self.sections:
            if not self.sections:
                raise ConfError(f"this format has no sections; '{name}' needs a VALUE")
            raise ConfError(f"sections are top-level and start with one of: "
                            f"{', '.join(sorted(self.sections.values()))}")
        return super().new_section(self.sections[key], sel, depth)
