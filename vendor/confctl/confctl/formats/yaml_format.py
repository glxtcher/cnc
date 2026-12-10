"""YAML as config files use it (elasticsearch.yml, opensearch.yml, ...).

Read and written line by line, so comments and layout stay:

    cluster.name: my-cluster          a key may hold dots: cluster.name
    xpack.security:                   or nest: xpack.security.enabled
      enabled: true
    discovery.seed_hosts:             a list reads as 'a, b', one item as
      - 10.0.0.1                      discovery.seed_hosts[1]
      - 10.0.0.2
    path.repo: ["/backup", "/nfs"]    a flow list reads the same way

A PATH finds a key written flat (cluster.name: x) or nested (cluster:
name: x).  A new key goes below the deepest block that exists, written
flat when the file has dotted keys (elasticsearch.yml style), else nested
(services: / cache: / image: x), since only some programs read a dotted
key as nested.
Not supported (refused with the line number): lists of mappings
('- name: x'), anchors and aliases (&a, *a, <<), several documents in one
file, and keys continued over several lines."""
import re

from ..core import Format
from ..tree import ConfError, Node, set_part, unquote, value_parts

KEY = re.compile(r"""(\s*)("(?:[^"\\]|\\.)*"|'(?:[^']|'')*'|[^\s#'"\-][^#]*?|-[^\s#][^#]*?)"""
                 r"""\s*:(?=\s|$)(.*)$""")
ITEM = re.compile(r"(\s*)-(?:\s+(.*?))?\s*$")
PLAIN_OK = re.compile(r"[^\s\-?:,\[\]{}#&*!|>'\"%@`][^#]*")
SEXAGESIMAL = re.compile(r"\d+(:\d+)+")   # 22:22 is a number in YAML 1.1: quoted


def _split_comment(text):
    """'value  # note' -> ('value', '  # note'), quotes respected."""
    quote = None
    for i, ch in enumerate(text):
        if quote:
            if ch == quote:
                quote = None
        elif ch in "\"'" and (i == 0 or text[i - 1] in " \t[,{"):
            quote = ch
        elif ch == "#" and (i == 0 or text[i - 1] in " \t"):
            j = i
            while j > 0 and text[j - 1] in " \t":
                j -= 1
            return text[:j], text[j:]
    return text.rstrip(), text[len(text.rstrip()):]


def _unquote(v):
    v = v.strip()
    if len(v) >= 2 and v[0] == v[-1] == '"':
        return re.sub(r'\\(.)', lambda m: {"n": "\n", "t": "\t"}.get(m.group(1), m.group(1)),
                      v[1:-1])
    if len(v) >= 2 and v[0] == v[-1] == "'":
        return v[1:-1].replace("''", "'")
    return v


def _quote(v):
    """A scalar as YAML: plain when that reads back the same, else quoted."""
    if v == "" or v != v.strip() or not PLAIN_OK.fullmatch(v) or ": " in v or v.endswith(":") \
            or "\n" in v or SEXAGESIMAL.fullmatch(v):
        return '"' + v.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n") + '"'
    return v


def _flow_items(v, raw=False):
    """'[a, "b c"]' -> ['a', 'b c'] (raw: ['a', '"b c"']), or None when it is
    no flat flow list."""
    v = v.strip()
    if not (v.startswith("[") and v.endswith("]")) or "[" in v[1:-1] or "{" in v[1:-1]:
        return None
    body = v[1:-1].strip()
    if not body:
        return []
    items, buf, quote = [], "", None
    for ch in body:
        if quote:
            buf += ch
            if ch == quote:
                quote = None
        elif ch in "\"'":
            quote = ch
            buf += ch
        elif ch == ",":
            items.append(buf.strip() if raw else _unquote(buf))
            buf = ""
        else:
            buf += ch
    items.append(buf.strip() if raw else _unquote(buf))
    return items


def _item(x, written):
    """A list item as YAML: as the file wrote it when it was there; a new one
    quoted like the items already there."""
    for w in written:
        if _unquote(w) == x:
            return w
    quotes = {w[0] for w in written if w[:1] in "\"'" and w[-1:] == w[:1]}
    if written and len(quotes) == 1 and all(w[:1] in quotes for w in written):
        q = quotes.pop()
        return q + (x.replace("'", "''") if q == "'" else
                    x.replace("\\", "\\\\").replace('"', '\\"')) + q
    return _quote(x)


def _hoist(sec):
    """Blank lines and comments ending a block that sit no deeper than its key
    belong after it ('path:' ... then '# --- Network ---' at column 0)."""
    out = []
    for c in sec.children:
        out.append(c)
        if c.kind != "section":
            continue
        _hoist(c)
        tail = []
        while c.children and (c.children[-1].kind == "blank" or (
                c.children[-1].kind == "comment" and
                len(c.children[-1].raw) - len(c.children[-1].raw.lstrip()) <= len(c.ws))):
            tail.insert(0, c.children.pop())
        out += tail
    sec.children[:] = out


class Yaml(Format):
    ci = False
    blank_before_section = False
    unique_keys = True
    unit = "  "
    dotted = False                  # the file writes keys flat: new ones go flat too

    # ---------------------------------------------------------------- read
    def parse(self, text):
        lines = text.split("\n")
        if lines and lines[-1] == "":
            lines.pop()
        root = Node("section")
        root.ws = ""
        stack = [(-1, root)]                    # (indent of the key, block)
        i = 0
        while i < len(lines):
            line = lines[i]
            s = line.strip()
            if s in ("---", "...") and any(c.kind != "blank" and c.kind != "comment"
                                           for c in root.children):
                raise ConfError(f"line {i + 1}: files of several YAML documents are not supported")
            if not s or s.startswith("#") or s in ("---", "..."):
                stack[-1][1].children.append(Node("blank" if not s else "comment", raw=line))
                i += 1
                continue
            m = KEY.match(line)
            if not m:
                what = "lists of mappings" if ITEM.match(line) else "this line"
                raise ConfError(f"line {i + 1}: {what} cannot be read as config YAML")
            ind = len(m.group(1))
            while stack[-1][0] >= ind:
                stack.pop()
            parent = stack[-1][1]
            if parent is not root and ind <= stack[-1][0]:
                raise ConfError(f"line {i + 1}: bad indentation")
            key = _unquote(m.group(2)) if m.group(2)[:1] in "\"'" else m.group(2).strip()
            value, post = _split_comment(m.group(3).strip())
            head = line[:len(line) - len(m.group(3))]    # '  key:'
            if value[:1] in ("&", "*") or key == "<<":
                raise ConfError(f"line {i + 1}: YAML anchors and aliases are not supported")
            i += 1
            if value in ("|", ">", "|-", ">-", "|+", ">+"):     # block scalar
                body = []
                while i < len(lines) and (not lines[i].strip()
                                          or len(lines[i]) - len(lines[i].lstrip()) > ind):
                    body.append(lines[i])
                    i += 1
                while body and not body[-1].strip():         # trailing blanks: siblings
                    body.pop()
                    i -= 1
                n = Node("entry", key, value=("\n" if value[0] == "|" else " ").join(
                    b.strip() for b in body), raw="\n".join([line] + body))
                n.ws, n.args = m.group(1), "scalar"
                parent.children.append(n)
                continue
            if value:
                n = Node("entry", key, value=value, raw=line)
                n.ws = m.group(1)
                if _flow_items(value) is not None:          # [a, b]: reads as 'a, b'
                    n.value = ", ".join(_flow_items(value))
                    n.args, n.post = "flow", post            # regenerated when changed
                    n.meta = [None, _flow_items(value, raw=True)]
                else:
                    n.pre, n.post = line[:len(line) - len(m.group(3))] + \
                        m.group(3)[:len(m.group(3)) - len(m.group(3).lstrip())], post
                parent.children.append(n)
                continue
            # 'key:' alone: a block, a list, or an empty value
            j = i
            while j < len(lines) and (not lines[j].strip() or lines[j].lstrip().startswith("#")):
                j += 1
            nxt = lines[j] if j < len(lines) else ""
            nind = len(nxt) - len(nxt.lstrip())
            if nxt.strip() and ITEM.match(nxt) and nind >= ind:          # block list
                raw, items, written, k = [line], [], [], i
                while k < len(lines):
                    ln = lines[k]
                    st = ln.strip()
                    if not st or st.startswith("#"):
                        k += 1
                        continue
                    im = ITEM.match(ln)
                    if not im or len(ln) - len(ln.lstrip()) != nind:
                        break
                    item, _ = _split_comment(im.group(2) or "")
                    if item[:1] in ("&", "*"):
                        raise ConfError(f"line {k + 1}: YAML anchors and aliases are not supported")
                    if KEY.match(" " * (nind + 2) + item) and not item[:1] in "\"'[{":
                        raise ConfError(f"line {k + 1}: lists of mappings are not supported")
                    items.append(_unquote(item))
                    written.append(item.strip())
                    raw.extend(lines[i:k + 1])
                    i = k = k + 1
                n = Node("entry", key, value=", ".join(items), raw="\n".join(raw))
                n.ws, n.args, n.post = m.group(1), "block", post
                n.meta = [" " * nind, written]                # where the items go, as written
                parent.children.append(n)
            elif nxt.strip() and nind > ind:                              # nested block
                sec = Node("section", key, "", raw=line)
                sec.ws, sec.post = m.group(1), post
                parent.children.append(sec)
                stack.append((ind, sec))
            else:                                                         # empty value
                n = Node("entry", key, value="", raw=line)
                n.ws = m.group(1)
                n.pre, n.post = head + " ", post
                parent.children.append(n)
        _hoist(root)
        self.dotted = self._has_dots(root)
        self.unit = next((c.ws for s in root.children if s.kind == "section"
                          for c in s.children if c.kind in ("entry", "section") and c.ws),
                         "  ")
        return root

    def _has_dots(self, node):
        return any(c.kind in ("entry", "section") and ("." in c.name or
                                                      (c.kind == "section" and self._has_dots(c)))
                   for c in node.children)

    def display(self, node):
        if node.value is None:
            return ""
        if node.args in ("flow", "block", "scalar"):
            return node.value
            return node.value
        return _unquote(node.value)

    def encode(self, value):
        v = value.strip()
        if (v.startswith("[") and v.endswith("]")) or (v.startswith("{") and v.endswith("}")):
            return v                                    # a flow list / map as given
        return _quote(value)

    # --------------------------------------------------------------- write
    def render(self, root):
        out = []

        def emit(node, depth):
            for c in node.children:
                if c.raw is not None:
                    out.append(c.raw)
                else:
                    out.append(self._line(c, depth))
                if c.kind == "section":
                    emit(c, depth + 1)

        emit(root, 0)
        return "\n".join(out) + "\n" if out else ""

    def _line(self, c, depth):
        ind = c.ws if c.ws is not None else self.unit * depth
        key = c.name if re.fullmatch(r"[^\s#:'\"\[\]{},&*!|>%@`][^#:]*", c.name) else \
            '"' + c.name.replace('"', '\\"') + '"'
        if c.kind == "blank":
            return ""
        if c.kind == "section":
            return f"{ind}{key}:"
        post = c.post or ""
        if c.args in ("flow", "block"):
            items = [p.strip() for p in c.value.split(",")] if c.value.strip() else []
            if c.value.strip().startswith("["):         # a flow list given as such
                return f"{ind}{key}: {c.value.strip()}{post}"
            written = c.meta[1] if c.meta and len(c.meta) > 1 else []
            items = [_item(_unquote(x), written) for x in items]
            if c.args == "flow" or not items:
                return f"{ind}{key}: [{', '.join(items)}]{post}"
            item_ind = (c.meta[0] if c.meta and c.meta[0] else ind + self.unit)
            return "\n".join([f"{ind}{key}:{post}"] + [f"{item_ind}- {x}" for x in items])
        if c.args == "scalar":
            return f"{ind}{key}: {_quote(c.value)}"
        return f"{ind}{key}: {c.value}{post}".rstrip()

    def reformat(self, root, unit, align):
        return self.render(root)                    # kept as written

    # ------------------------------------------------------------ paths
    def normalize(self, segs, base=None):
        """cluster.name finds 'cluster.name: x' and 'cluster: / name: x':
        each step takes the longest run of segments that names a key there."""
        if base is None:
            return segs
        out, node, i = [], base, 0
        while i < len(segs):
            kids = node.children if node is not None else []
            for k in range(len(segs) - i, 0, -1):
                group = segs[i:i + k]
                if any(len(g) != 2 or g[1] is not None for g in group[:-1]):
                    continue
                name = ".".join(g[0] for g in group)
                hit = next((c for c in kids if c.kind in ("entry", "section")
                            and c.name == name), None)
                if hit is not None:
                    out.append((name,) + tuple(group[-1][1:]))
                    node = hit if hit.kind == "section" else None
                    i += k
                    break
            else:                           # nothing there: one flat key (new)
                rest = segs[i:]
                if self.dotted and all(len(g) == 2 and g[1] is None for g in rest[:-1]):
                    out.append((".".join(g[0] for g in rest),) + tuple(rest[-1][1:]))
                else:
                    out += rest
                break
        return out

    def append_item(self, node, value):
        if node.args not in ("flow", "block"):
            raise ConfError(f"'{node.name}' holds one value, not a list: set it instead")
        set_part(node, len(value_parts(node.value)[0]) if node.value else 0, value)

    def path_name(self, name):
        return name                         # normalize() reads cluster.name back

    def matches(self, node, sel):
        sel = unquote(sel)
        return node.kind == "entry" and (self.display(node) == sel or
                                         sel in [p.strip() for p in self.display(node).split(",")])

    def sel_key(self, node):
        return ""

    def sel_keys(self, node):
        return []

    def new_section(self, name, sel, depth):
        if sel:
            raise ConfError(f"YAML keys take no [selector]: '{name}[{sel}]'")
        return Node("section", name, "")

    def place(self, root, parent, pos, node):
        sib = next((c for c in parent.children if c.kind in ("entry", "section")), None)
        if sib is not None and sib.ws is not None:
            node.ws = sib.ws
        else:
            node.ws = "" if parent is root else (parent.ws or "") + self.unit
        parent.children.insert(pos, node)
        if node.kind == "entry" and node.value is not None:
            items = None
            v = node.value.strip()
            if v.startswith("[") and v.endswith("]"):
                items = _flow_items(v)
            if items is not None:
                node.args, node.value = "flow", ", ".join(items)
