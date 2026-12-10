"""TOML (pyproject.toml, config.toml of containerd, gitlab-runner, ...).

Read and written line by line, so comments and layout stay:

    title = "demo"                    a key before any table: title
    [server]                          a table: server.port
    port = 8080
    [servers.alpha]                   a dotted table: servers.alpha.ip
    ip = "10.0.0.1"
    tls.enabled = true                a dotted key: servers.alpha.tls.enabled
    [[products]]                      an array of tables: products[1].name
    name = "Nail"
    tags = ["a", "b"]                 an array reads as 'a, b', one item as tags[1]

A PATH finds the table that is the longest prefix of it, and the key in
it: server.port, servers.alpha.tls.enabled.  A key with a dot is escaped
(a\\.b), or written as TOML quotes it in [..]: site["example.com"].
Values read without their quotes; a new value is written as TOML: numbers,
true, false, dates, arrays and inline tables as given, anything else a
string ("...", [::]:9090 too; quote a value to keep a number-like string:
"'1.0'").  Inline
tables, multi-line strings and arrays holding arrays or tables are one
value, kept as written.  A new key goes into the table of its path, which
is added at the end of the file when it is not there."""
import re

from ..core import Format, literal_key
from ..tree import ConfError, Node

BARE = re.compile(r"[A-Za-z0-9_-]+")
KEYPART = r"""(?:[A-Za-z0-9_-]+|"(?:[^"\\]|\\.)*"|'[^']*')"""
DOTTED = rf"{KEYPART}(?:\s*\.\s*{KEYPART})*"
ENTRY = re.compile(rf"(\s*)({DOTTED})(\s*=\s*)(.*)\Z", re.S)
HEADER = re.compile(rf"(\s*)(\[\[?)\s*({DOTTED})\s*(\]\]?)(\s*(?:#.*)?)\Z")
ONE = re.compile(rf"\s*({KEYPART})\s*(?:\.|\Z)")
DATE = r"\d{4}-\d\d-\d\d(?:[T ]\d\d:\d\d(?::\d\d(?:\.\d+)?)?(?:Z|[+-]\d\d:\d\d)?)?|\d\d:\d\d:\d\d(?:\.\d+)?"
NUMBER = (r"(?:0x[0-9A-Fa-f_]+|0o[0-7_]+|0b[01_]+|[+-]?(?:inf|nan|"
          r"(?:0|[1-9][\d_]*)(?:\.\d[\d_]*)?(?:[eE][+-]?\d[\d_]*)?))")
SCALAR = re.compile(rf'"(?:[^"\\]|\\.)*"|\'[^\']*\'|true|false|(?:{DATE})|{NUMBER}(?![\w.:-])')
ESCAPES = {"n": "\n", "t": "\t", "r": "\r", "b": "\b", "f": "\f", '"': '"', "\\": "\\"}


def _esc(key):
    return key.replace("\\", "\\\\").replace(".", "\\.")


def _key(part):
    part = part.strip()
    if part[:1] == '"':
        return _unquote(part)
    if part[:1] == "'":
        return part[1:-1]
    return part


def _name(dotted):
    """'a."b.c".d' -> 'a.b\\.c.d': the key path as one name, dots in a key escaped."""
    out, pos = [], 0
    while pos < len(dotted):
        m = ONE.match(dotted, pos)
        out.append(_esc(_key(m.group(1))))
        pos = m.end()
    return ".".join(out)


def split_name(name):
    out, buf, esc = [], "", False
    for ch in name:
        if esc:
            buf += ch
            esc = False
        elif ch == "\\":
            esc = True
        elif ch == ".":
            out.append(buf)
            buf = ""
        else:
            buf += ch
    return out + [buf]


def key_text(name):
    """A name as TOML writes it: bare keys where they may be, else quoted."""
    return ".".join(k if BARE.fullmatch(k) else _quote(k) for k in split_name(name))


def _unquote(v):
    v = v.strip()
    if v.startswith('"""') and v.endswith('"""') and len(v) >= 6:
        body = v[3:-3]
        body = body[1:] if body.startswith("\n") else body
        body = re.sub(r"\\\s*\n\s*", "", body)
        return _unescape(body)
    if v.startswith("'''") and v.endswith("'''") and len(v) >= 6:
        body = v[3:-3]
        return body[1:] if body.startswith("\n") else body
    if len(v) >= 2 and v[0] == v[-1] == '"':
        return _unescape(v[1:-1])
    if len(v) >= 2 and v[0] == v[-1] == "'":
        return v[1:-1]
    return v


def _unescape(s):
    return re.sub(r'\\(u[0-9A-Fa-f]{4}|U[0-9A-Fa-f]{8}|.)',
                  lambda m: chr(int(m.group(1)[1:], 16)) if m.group(1)[0] in "uU" and
                  len(m.group(1)) > 1 else ESCAPES.get(m.group(1), m.group(1)), s)


def _quote(v):
    return '"' + v.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n") \
        .replace("\t", "\\t") + '"'


def is_literal(v):
    """Is `v` a TOML value already (written as it is)?  An array or inline
    table only when it reads as one: [::]:9090 is text, a string."""
    v = v.strip()
    return bool(SCALAR.fullmatch(v) or re.fullmatch(r"\{\{.*\}\}|CONFCTLCMD\d+X", v, re.S)
                or (v[:1] in "[{" or v.startswith(('"""', "'''"))) and _value_end(v, 0) == len(v))


STRING = re.compile(r'"""(?:[^\\]|\\.)*?"""(?!")|\'\'\'.*?\'\'\'(?!\')|"(?:[^"\\\n]|\\.)*"|\'[^\'\n]*\'', re.S)
ATOM = re.compile(rf"(?:true|false|{DATE}|{NUMBER})(?=[\s,\]}}#]|\Z)")


def _skip(v, pos, lines):
    """Past blanks (and in an array newlines and comments)."""
    while pos < len(v):
        if v[pos] in " \t" or lines and v[pos] in "\r\n":
            pos += 1
        elif lines and v[pos] == "#":
            while pos < len(v) and v[pos] != "\n":
                pos += 1
        else:
            break
    return pos


def _value_end(v, pos):
    """Where the TOML value at `pos` ends, or -1 when there is none."""
    if pos >= len(v):
        return -1
    if v[pos] == "[":
        pos = _skip(v, pos + 1, True)
        while pos < len(v) and v[pos] != "]":
            pos = _value_end(v, pos)
            if pos < 0:
                return -1
            pos = _skip(v, pos, True)
            if pos < len(v) and v[pos] == ",":
                pos = _skip(v, pos + 1, True)
            elif pos < len(v) and v[pos] != "]":
                return -1
        return pos + 1 if pos < len(v) else -1
    if v[pos] == "{":
        pos = _skip(v, pos + 1, False)
        if v[pos:pos + 1] == "}":
            return pos + 1
        while True:
            m = re.compile(rf"{DOTTED}\s*=\s*").match(v, pos)
            if not m:
                return -1
            pos = _value_end(v, m.end())
            if pos < 0:
                return -1
            pos = _skip(v, pos, False)
            if v[pos:pos + 1] == "}":
                return pos + 1
            if v[pos:pos + 1] != ",":
                return -1
            pos = _skip(v, pos + 1, False)
    m = STRING.match(v, pos) or ATOM.match(v, pos)
    return m.end() if m else -1


def _scan(line, state):
    """One line of TOML -> (code, trailing comment, bracket depth change).
    state['quote'] holds an open string ('"', "'", '\"\"\"' or "'''")."""
    depth, i, n = 0, 0, len(line)
    while i < n:
        q = state.get("quote")
        if q:
            if q == '"' and line[i] == "\\" or q == '"""' and line[i] == "\\":
                i += 2
                continue
            if line.startswith(q, i):
                state["quote"] = None
                i += len(q)
                continue
            i += 1
            continue
        ch = line[i]
        if line.startswith('"""', i) or line.startswith("'''", i):
            state["quote"] = line[i:i + 3]
            i += 3
            continue
        if ch in "\"'":
            state["quote"] = ch
        elif ch == "#":
            j = i
            while j > 0 and line[j - 1] in " \t":
                j -= 1
            return line[:j], line[j:], depth
        elif ch in "[{":
            depth += 1
        elif ch in "]}":
            depth -= 1
        i += 1
    if state.get("quote") in ('"', "'"):
        state["quote"] = None               # a one-line string cannot go on
        state["bad"] = True
    return line, "", depth


def _items(v):
    """'[1, "a", ]' over one or several lines -> (items as written, layout),
    or None when it is no array of scalars (arrays, tables, comments in it)."""
    v = v.strip()
    if not (v.startswith("[") and v.endswith("]")):
        return None
    body = v[1:-1]
    items, pos = [], 0
    while True:
        while pos < len(body) and body[pos] in " \t\r\n":
            pos += 1
        if pos == len(body):
            break
        m = SCALAR.match(body, pos)
        if not m:
            return None
        items.append(m.group(0))
        pos = m.end()
        while pos < len(body) and body[pos] in " \t\r\n":
            pos += 1
        if pos == len(body):
            break
        if body[pos] != ",":
            return None
        pos += 1
    lines = body.split("\n")
    if len(lines) > 1:                      # one item per line: keep that layout
        ind = next((l[:len(l) - len(l.lstrip())] for l in lines if l.strip()), "    ")
        comma = body.rstrip().endswith(",")
        return items, (ind, comma, lines[-1])
    return items, None


class Toml(Format):
    ci = False
    flat = True                     # tables do not nest: [a.b] is the block 'a.b'
    unique_keys = True              # a key once per table; set --add extends an array
    blank_before_section = True

    # ---------------------------------------------------------------- read
    def parse(self, text):
        lines = text.split("\n")
        if lines and lines[-1] == "":
            lines.pop()
        root = cur = Node("section")
        i = 0
        while i < len(lines):
            line, s = lines[i], lines[i].strip()
            if not s or s.startswith("#"):
                cur.children.append(Node("blank" if not s else "comment", raw=line))
                i += 1
                continue
            h = HEADER.match(line)
            if h:
                cur = Node("section", _name(h.group(3)), "", raw=line)
                cur.close = "[[" if h.group(2) == "[[" else "["
                cur.post = h.group(5)
                root.children.append(cur)
                i += 1
                continue
            start, state, depth, body = i, {}, 0, []
            while True:                     # a value may go on over several lines
                code, comment, d = _scan(lines[i], state)
                if state.pop("bad", False):
                    raise ConfError(f"line {i + 1}: a string is not closed")
                depth += d
                body.append(lines[i])
                i += 1
                if (depth <= 0 and not state.get("quote")) or i == len(lines):
                    break
            if depth > 0 or state.get("quote"):
                raise ConfError(f"line {start + 1}: a bracket or string is not closed")
            raw = "\n".join(body)
            stmt, post = (raw[:len(raw) - len(comment)], comment) if len(body) == 1 \
                else (raw, "")
            m = ENTRY.match(stmt)
            if not m or not m.group(4).strip():
                raise ConfError(f"line {start + 1}: not TOML: {s!r}")
            n = Node("entry", _name(m.group(2)), value=m.group(4), raw=raw)
            n.pre, n.post = stmt[:m.start(4)], post
            got = _items(m.group(4))
            if got is not None:             # an array: reads as 'a, b'
                n.args, n.value, n.meta = "array", ", ".join(got[0]), (tuple(got[0]), got[1])
                n.pre = None
                n.close = stmt[:m.start(4)]
            cur.children.append(n)
        return root

    # --------------------------------------------------------------- write
    def render(self, root):
        out = []
        for n in root.children:
            out.append(self._line(n))
            if n.kind == "section":
                out.extend(self._line(c) for c in n.children)
        return "\n".join(out) + "\n" if out else ""

    def _line(self, c):
        if c.raw is not None:
            return c.raw
        if c.kind == "blank":
            return ""
        if c.kind == "section":
            o = c.close or "["
            return f"{o}{key_text(c.name)}{']]' if o == '[[' else ']'}{c.post or ''}"
        if c.kind != "entry":
            return c.raw or ""
        if c.args == "array":
            head = c.close or f"{key_text(c.name)} = "
            return head + self._array(c) + (c.post or "")
        return (c.pre if c.pre is not None else f"{key_text(c.name)} = ") + (c.value or "") \
            + (c.post or "")

    @staticmethod
    def _whole(value):
        """An array's value given as a whole ([..], a {{ }}), not as items."""
        v = value.strip()
        return v[:1] in "[{" or bool(re.fullmatch(r"CONFCTLCMD\d+X|\{\{.*\}\}", v, re.S))

    def _array(self, c):
        if self._whole(c.value or ""):
            return c.value.strip()
        written, layout = (c.meta or ((), None))[:2]
        items = [x if SCALAR.fullmatch(x) else self._item(x, written)
                 for x in self._raw_items(c.value or "")]
        if layout and items:                # one item per line, as the file had it
            ind, comma, last = layout
            close = last if not last.strip() else ""
            return "[\n" + ",\n".join(ind + x for x in items) + ("," if comma else "") + \
                "\n" + close + "]"
        return "[" + ", ".join(items) + "]"

    def _raw_items(self, value):
        out, buf, quote = [], "", None
        for ch in value:
            if quote:
                buf += ch
                if ch == quote and buf[-2:-1] != "\\":
                    quote = None
            elif ch in "\"'":
                quote = ch
                buf += ch
            elif ch == ",":
                out.append(buf)
                buf = ""
            else:
                buf += ch
        return [x.strip() for x in out + [buf] if x.strip()]

    def _item(self, x, written):
        """An item as TOML: as the file wrote it, else like the items there."""
        x = _unquote(x)
        for w in written:
            if _unquote(w) == x and w[:1] in "\"'":
                return w
        if SCALAR.fullmatch(x) and not x.startswith(("'", '"')) and (
                not written or any(w[:1] not in "\"'" for w in written)):
            return x
        if written and all(w.startswith("'") for w in written) and "'" not in x \
                and "\n" not in x:
            return "'" + x + "'"
        return _quote(x)

    def reformat(self, root, unit, align):
        return self.render(root)                    # kept as written

    # -------------------------------------------------------------- values
    def display(self, node):
        if node.value is None:
            return ""
        if node.args == "array" and not self._whole(node.value):
            return ", ".join(_unquote(x) for x in self._raw_items(node.value))
        v = node.value.strip()
        got = _items(v)
        if got is not None:
            return ", ".join(_unquote(x) for x in got[0])
        return _unquote(v)

    def encode(self, value):
        """A value as TOML: TOML values as given, anything else a string."""
        if self.as_written or is_literal(value):
            return value.strip()
        return _quote(value)

    def whole_value(self, node):
        v = (node.value or "").strip()
        return node.args != "array" and (v[:1] in "[{" or v.startswith(('"""', "'''")))

    def encode_for(self, node, value):
        """In place of a string, a value stays a string unless it is given in
        TOML quotes or as [..] / {..}: version = "1.0" -> "2.0", not 2.0."""
        old = (node.value or "").strip()
        v = value.strip()
        if not self.as_written and node.args != "array" and old[:1] in "\"'" \
                and v[:1] not in "\"'[{" \
                and not re.fullmatch(r"\{\{.*\}\}|CONFCTLCMD\d+X", v, re.S):
            return _quote(value)
        return self.encode(value)

    def literal(self, node):
        """The value as TOML, for the shadow tree: "8080" stays a string."""
        if node.args == "array":
            return self._array(node)
        return (node.value or "").strip()

    def literal_key(self, text):
        return literal_key(text, STRING, _unquote)

    def append_item(self, node, value):
        if node.args != "array":
            raise ConfError(f"'{node.name}' holds one value, not an array: set it instead")
        written = (node.meta or ((),))[0]
        items = self._raw_items(node.value) if not self._whole(node.value) else \
            list((_items(node.value) or ([],))[0])
        node.value = ", ".join(items + [self._item(value, tuple(written) + tuple(items))])
        node.raw = None

    # --------------------------------------------------------------- paths
    def normalize(self, segs, base=None):
        """server.port: the table 'server', key 'port'.  The table is the
        longest prefix that names one; the rest is one (dotted) key.
        servers["beta.example"].ip is servers.beta\\.example.ip."""
        out = []
        for seg in segs:
            groups = list(seg[4]) if len(seg) > 4 else ([seg[1]] if seg[1] is not None else [])
            if not groups or not re.fullmatch(r'"(?:[^"\\]|\\.)*"|\'[^\']*\'', groups[0]):
                out.append(seg)
                continue
            out.append((seg[0], None))
            while groups and re.fullmatch(r'"(?:[^"\\]|\\.)*"|\'[^\']*\'', groups[0]):
                key, groups = _key(groups.pop(0)), groups
                out.append((key, None))
            if groups:                          # [N] / [?EXPR] after the keys
                part = int(groups.pop()) if len(groups) > 1 and \
                    re.fullmatch(r"-?\d+", groups[-1]) else None
                sel = groups.pop(0) if groups else None
                ups = tuple(g[1:] for g in groups)
                out[-1] = (out[-1][0], sel) if part is None and not ups else \
                    (out[-1][0], sel, part, ups)
        return self._join(out, base)

    def _join(self, segs, base):
        names = [_esc(s[0]) for s in segs]
        whole = lambda part: (".".join(names[part]),)
        if base is not None and base.name:                  # inside a table: a key
            if any(len(s) > 1 and s[1] is not None for s in segs[:-1]):
                return segs
            return [whole(slice(None)) + tuple(segs[-1][1:])]
        root = base
        tables = {c.name for c in (root.children if root is not None else [])
                  if c.kind == "section"}
        if ".".join(names) in tables and not any(len(s) > 1 and s[1] is not None
                                                 for s in segs[:-1]):
            return [(".".join(names),) + tuple(segs[-1][1:])]       # the table itself
        for k in range(len(segs) - 1, 0, -1):
            if any(len(s) > 1 and s[1] is not None for s in segs[:k - 1] + segs[k:-1]):
                continue
            t = ".".join(names[:k])
            if t in tables:
                return [(t,) + tuple(segs[k - 1][1:]), whole(slice(k, None)) + tuple(segs[-1][1:])]
        if any(len(s) > 1 and s[1] is not None for s in segs[:-1]):
            return segs
        name = ".".join(names)
        keys = {c.name for c in (root.children if root is not None else [])
                if c.kind == "entry"}
        prefix = ".".join(names[:-1])
        if len(segs) == 1 or name in keys or any(k.startswith(prefix + ".") for k in keys):
            return [(name,) + tuple(segs[-1][1:])]       # a key before any table
        return [(prefix, None), (names[-1],) + tuple(segs[-1][1:])]  # a new table

    def path_name(self, name):
        return name                         # escaped already: normalize reads it back

    def matches(self, node, sel):
        if node.kind == "section":
            return False
        sel = _unquote(sel)
        shown = self.display(node)
        return shown == sel or sel in [p.strip() for p in shown.split(",")]

    def sel_key(self, node):
        return ""

    def sel_keys(self, node):
        return []

    def new_entry(self, name, value, depth):
        n = Node("entry", name, value=value)
        n.pre, n.post = f"{key_text(name)} = ", ""
        got = _items(value) if "\n" not in value else None
        if got is not None:
            n.args, n.value, n.meta = "array", ", ".join(got[0]), (tuple(got[0]), None)
            n.close, n.pre = n.pre, None
        return n

    def new_section(self, name, sel, depth):
        if sel is not None:
            raise ConfError(f"'{name}[{sel}]': a new table takes no [selector]; "
                            "for a new [[{name}]] add it to the file")
        n = Node("section", name, "")
        n.close = "["
        return n
