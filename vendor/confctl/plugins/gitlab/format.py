"""gitlab.rb: the Ruby file GitLab's Omnibus package reads on
`gitlab-ctl reconfigure`.  It is Ruby, but a config holds only two kinds of
statement, and those are what this format reads:

    external_url 'https://gitlab.example.com'      a method call: external_url
    gitlab_rails['time_zone'] = 'UTC'              an attribute: gitlab_rails.time_zone
    nginx['listen_addresses'] = ['*', '[::]']      a list: nginx.listen_addresses[1]
    prometheus['flags'] = { ... }                  any other value: as written
    gitlab_rails['env']['TZ'] = 'UTC'              deeper keys: gitlab_rails.env.TZ

A PATH may also be written the Ruby way: gitlab_rails['time_zone'].  A key
holding dots is escaped in a PATH (a\\.b).  Values read without their
quotes; a new value is written as a Ruby literal (a string in single quotes,
numbers, true, false and nil bare, an array or hash as given; [::]:9090,
which is no Ruby, a string).  A value may span
lines (hashes, arrays, heredocs); it is kept as written.

Every other kind of Ruby (if, local variables, loops) is refused with its
line number rather than misread.  As in Ruby, the last assignment counts."""
import os
import re

from confctl.api import ConfError, Format, Node, literal_key

NAME = r"[a-z_][a-z0-9_]*"
KEY = r"""\[\s*(?:'(?:[^'\\]|\\.)*'|"(?:[^"\\]|\\.)*"|:\w+)\s*\]"""
ASSIGN = re.compile(rf"(\s*)({NAME})((?:\s*{KEY})+)(\s*=(?!=)\s*)(.*)\Z", re.S)
CALL = re.compile(rf"(\s*)({NAME})(\s*\(\s*|\s+)(.*)\Z", re.S)
ONE_KEY = re.compile(r"""'((?:[^'\\]|\\.)*)'|"((?:[^"\\]|\\.)*)"|:(\w+)""")
HEREDOC = re.compile(r"<<([~-]?)(['\"]?)([A-Za-z_]\w*)\2")
SCALAR = re.compile(r"""'(?:[^'\\]|\\.)*'|"(?:[^"\\#]|\\.|#(?!\{))*"|:\w+|"""
                    r"""-?\d[\d_]*(?:\.\d+)?(?:[eE][-+]?\d+)?(?![\w.])|"""
                    r"""(?:true|false|nil)(?!\w)""")
# the top-level names that are method calls: external_url 'x', not ['x'] =
CALLS = ("external_url", "registry_external_url", "mattermost_external_url",
         "pages_external_url", "roles", "git_data_dirs")


RB_STRING = re.compile(r"""'(?:[^'\\]|\\.)*'|"(?:[^"\\]|\\.)*\"""")


def _esc(key):
    return key.replace("\\", "\\\\").replace(".", "\\.")


def _split_name(name):
    """'gitlab_rails.env.TZ' -> ['gitlab_rails', 'env', 'TZ'] (\\. is a dot)."""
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


def _rb_unquote(v):
    """A Ruby string literal -> its text; anything else as it is."""
    v = v.strip()
    if len(v) >= 2 and v[0] == v[-1] == "'":
        return re.sub(r"\\([\\'])", r"\1", v[1:-1])
    if len(v) >= 2 and v[0] == v[-1] == '"' and "#{" not in v:
        return re.sub(r'\\(.)', lambda m: {"n": "\n", "t": "\t"}.get(m.group(1), m.group(1)),
                      v[1:-1])
    return v


def _rb_quote(v, quote="'"):
    if quote == '"':
        return '"' + v.replace("\\", "\\\\").replace('"', '\\"').replace("#{", "\\#{") + '"'
    return "'" + v.replace("\\", "\\\\").replace("'", "\\'") + "'"


def is_literal(v):
    """Is `v` a Ruby literal already (written as it is)?  An array or hash
    only when it reads as one: [::1] or [::]:9090 is text, a string."""
    v = v.strip()
    if re.fullmatch(r"-?0\d*[89]\d*", v):        # 08: no number in Ruby (octal)
        return False
    return bool(re.fullmatch(SCALAR.pattern, v) or v.startswith(("%w", "%i"))
                or (v[:1] in "[{" and _RubyValue(v).whole())
                or re.fullmatch(r"\{\{.*\}\}", v, re.S) or re.fullmatch(r"ENV\[.*\]", v)
                or re.fullmatch(r"CONFCTLCMD\d+X", v))


_RB_TOKEN = re.compile(r"""
    (?P<skip>\s+|\#[^\n]*)
  | (?P<label>[A-Za-z_]\w*:(?!:)|(?:'(?:[^'\\]|\\.)*'|"(?:[^"\\]|\\.)*"):(?!:))
  | (?P<str>'(?:[^'\\]|\\.)*'|"(?:[^"\\]|\\.)*")
  | (?P<pct>%[wi](?:\[[^\]]*\]|\([^)]*\)|\{[^}]*\}|<[^>]*>))
  | (?P<sym>:[A-Za-z_]\w*[?!=]?|:'(?:[^'\\]|\\.)*'|:"(?:[^"\\]|\\.)*")
  | (?P<num>-?(?:0[xX][0-9a-fA-F_]+|0[bB][01_]+|0[0-7_]*|[1-9][\d_]*)(?:\.\d[\d_]*)?
             (?:[eE][-+]?\d+)?(?![\w.]))
  | (?P<name>[A-Za-z_]\w*(?:::[A-Z]\w*)*[?!]?)
  | (?P<op>=>|\*\*|&&|\|\||[-+*/%.,()\[\]{}])
""", re.X)


class _RubyValue:
    """A small reader of the Ruby a gitlab.rb value holds: arrays, hashes,
    strings, symbols, numbers, names, method calls and arithmetic.  It only
    tells whether text is such a value, to know a literal from a string."""

    def __init__(self, text):
        self.toks, pos = [], 0
        while pos < len(text):
            m = _RB_TOKEN.match(text, pos)
            if not m:
                self.toks = None
                return
            if m.lastgroup != "skip":
                self.toks.append((m.lastgroup, m.group(0)))
            pos = m.end()
        self.i = 0

    def whole(self):
        if not self.toks:
            return False
        try:
            self.value()
        except ValueError:
            return False
        return self.i == len(self.toks)

    def peek(self):
        return self.toks[self.i] if self.i < len(self.toks) else (None, None)

    def take(self, text=None):
        kind, tok = self.peek()
        if kind is None or (text is not None and tok != text):
            raise ValueError(text)
        self.i += 1
        return kind, tok

    def value(self):
        self.term()
        while self.peek()[1] in ("+", "-", "*", "/", "%", "**", "&&", "||"):
            self.take()
            self.term()

    def term(self):
        kind, tok = self.take()
        if tok in ("[", "("):
            self.items("]" if tok == "[" else ")", self.value)
            self.calls()
        elif tok == "{":
            self.items("}", self.pair)
            self.calls()
        elif tok in ("-", "+"):
            self.term()
        elif kind in ("name", "str", "pct"):
            self.calls()
        elif kind not in ("sym", "num"):
            raise ValueError(tok)

    def calls(self):
        """ENV['X'], File.read('x'), Foo.bar(1).baz"""
        while True:
            tok = self.peek()[1]
            if tok in ("[", "("):
                self.take()
                self.items("]" if tok == "[" else ")", self.value)
            elif tok == ".":
                self.take()
                if self.take()[0] != "name":
                    raise ValueError(".")
            else:
                return

    def pair(self):
        if self.peek()[0] == "label":
            self.take()
        else:
            self.value()
            self.take("=>")
        self.value()

    def items(self, close, item):
        while self.peek()[1] != close:
            item()
            if self.peek()[1] != ",":
                break
            self.take(",")
        self.take(close)


def _split_code(line, state):
    """Walk one line of Ruby -> (code without a trailing comment, comment
    with its blanks, bracket depth change, heredoc tags opened).  `state`
    holds an open string's quote across lines."""
    depth, heredocs, i, n = 0, [], 0, len(line)
    while i < n:
        ch = line[i]
        if state.get("quote"):
            if ch == "\\":
                i += 2
                continue
            if ch == state["quote"]:
                state["quote"] = None
            i += 1
            continue
        if ch in "'\"":
            state["quote"] = ch
        elif ch == "#":
            j = i
            while j > 0 and line[j - 1] in " \t":
                j -= 1
            return line[:j], line[j:], depth, heredocs
        elif ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == "<" and line.startswith("<<", i):
            m = HEREDOC.match(line, i)
            if m:
                heredocs.append((m.group(1), m.group(3)))
                i = m.end()
                continue
        i += 1
    return line, "", depth, heredocs


def _array_items(v):
    """'['a', "b", 1]' -> ['a', '"b"', '1'] as written, or None when `v` is
    no flat array of scalars."""
    v = v.strip()
    if not (v.startswith("[") and v.endswith("]")):
        return None
    body = v[1:-1].strip()
    if not body:
        return []
    items, pos = [], 0
    while True:
        m = SCALAR.match(body, pos)
        if not m:
            return None
        items.append(m.group(0))
        pos = m.end()
        rest = body[pos:].lstrip()
        if not rest:
            return items
        if not rest.startswith(","):
            return None
        pos = len(body) - len(rest) + 1
        while pos < len(body) and body[pos] in " \t":
            pos += 1
        if pos == len(body):            # a trailing comma
            return items


class GitlabRb(Format):
    ci = False                  # Ruby keys are case-sensitive
    unique_keys = True          # an assignment replaces; set --add extends a list
    root_entries = True
    blank_before_section = False

    # ---------------------------------------------------------------- read
    def parse(self, text):
        lines = text.split("\n")
        if lines and lines[-1] == "":
            lines.pop()
        root = Node("section")
        i = 0
        while i < len(lines):
            line, s = lines[i], lines[i].strip()
            if not s or s.startswith("#"):
                root.children.append(Node("blank" if not s else "comment", raw=line))
                i += 1
                continue
            start, state, depth, tags, body = i, {}, 0, [], []
            while True:                     # a statement: until brackets and strings close
                code, comment, d, opened = _split_code(lines[i], state)
                depth += d
                tags += opened
                body.append(lines[i])
                i += 1
                if tags:                    # the last line is a heredoc's end, no comment
                    comment = ""
                for dash, tag in tags:      # heredoc bodies follow the line
                    while i < len(lines) and (lines[i].strip() if dash else lines[i]) != tag:
                        body.append(lines[i])
                        i += 1
                    if i == len(lines):
                        raise ConfError(f"line {start + 1}: heredoc {tag} is not closed")
                    body.append(lines[i])
                    i += 1
                tags = []
                more = depth > 0 or state.get("quote") or code.rstrip().endswith(("\\", ",", "="))
                if not more or i == len(lines):
                    break
            if depth > 0 or state.get("quote"):
                raise ConfError(f"line {start + 1}: a bracket or string is not closed")
            raw = "\n".join(body)          # a comment after the last line: not the value
            stmt, post = (raw[:len(raw) - len(comment)], comment) if comment else (raw, "")
            root.children.append(self._statement(stmt, post, raw, start + 1))
        return root

    def _statement(self, stmt, post, raw, lineno):
        m = ASSIGN.match(stmt)
        if m:
            keys = [next(g for g in k.groups() if g is not None)
                    for k in ONE_KEY.finditer(m.group(3))]
            name = ".".join([m.group(2)] + [_esc(k) for k in keys])
            head = stmt[:m.start(5)]
            value = m.group(5)
            tail = ""
        else:
            m = CALL.match(stmt)
            if not m or m.group(4).lstrip().startswith(("=", "<", "+", "-", "*", "/", ".")) \
                    or m.group(2) in ("if", "unless", "case", "while", "until", "for", "def",
                                      "class", "module", "begin", "end", "else", "elsif",
                                      "require", "require_relative", "load", "eval", "puts"):
                raise ConfError(f"line {lineno}: this Ruby is not read by confctl: "
                                f"{stmt.strip().splitlines()[0]!r} (gitlab.rb settings are "
                                "name['key'] = value or name 'value')")
            name, value, tail = m.group(2), m.group(4), ""
            if "(" in m.group(3):
                stripped = value.rstrip()
                if not stripped.endswith(")"):
                    raise ConfError(f"line {lineno}: no ')' closing {name}(")
                cut = len(stripped) - 1
                while cut > 0 and stripped[cut - 1] in " \t":
                    cut -= 1
                value, tail = value[:cut], value[cut:]
            head = stmt[:m.start(4)]
        n = Node("entry", name, value=value, raw=raw)
        n.close = head                              # how the line starts: regenerating it
        items = _array_items(value) if "\n" not in value else None
        if items is not None:                       # ['a', 'b']: reads as 'a, b'
            n.args = "array"                        # the items as written: 'a', 'b'
            n.value = ", ".join(items)
            n.meta = (tuple(items),)
            n.post = tail + post
        else:
            n.pre, n.post = head, tail + post
        return n

    # ---------------------------------------------------------------- write
    def render(self, root):
        out = []
        for c in root.children:
            out.append(c.raw if c.raw is not None else self._line(c))
        return "\n".join(out) + "\n" if out else ""

    def _line(self, c):
        if c.kind != "entry":
            return ""
        head = c.close or self.head(c.name)
        value = c.value or ""
        if c.args == "array" and not self._whole(value):
            written = c.meta[0] if c.meta else ()
            value = "[" + ", ".join(self._ruby_items(value, written)) + "]"
        return head + value + (c.post or "")

    @staticmethod
    def _whole(value):
        """A list's value given as a whole ([..], nil, a {{ }} of the shadow
        tree), not as its items ('a, b')?"""
        v = value.strip()
        return v[:1] in "[{" or v.startswith(("%w", "%i")) or v == "nil" or \
            bool(re.fullmatch(r"CONFCTLCMD\d+X|\{\{.*\}\}", v, re.S))

    def _ruby_items(self, value, written):
        """The items of a list's value, each a Ruby literal: a part set or
        added without quotes is quoted like the items there."""
        return [x if SCALAR.fullmatch(x) else self._item(_rb_unquote(x), written)
                for x in (r.strip() for r in self._raw_items(value))]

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
        return [x for x in out + [buf] if x.strip()]

    def _items(self, value):
        """A list's value -> its items without quotes."""
        return [_rb_unquote(x) for x in self._raw_items(value)]

    def _item(self, x, written):
        """An item as Ruby: as the file wrote it, else like the items there."""
        for w in written:
            if _rb_unquote(w) == x:
                return w
        if re.fullmatch(r"-?\d+(\.\d+)?|true|false|nil|:\w+", x) and (
                not written or any(not w.startswith(("'", '"')) for w in written)):
            return x
        quote = '"' if written and all(w.startswith('"') for w in written) else "'"
        return _rb_quote(x, quote)

    def head(self, name, quote="'"):
        """The start of a new line for setting `name`."""
        keys = _split_name(name)
        if len(keys) == 1:
            return f"{keys[0]} "
        return keys[0] + "".join(f"[{_rb_quote(k, quote)}]" for k in keys[1:]) + " = "

    def reformat(self, root, unit, align):
        return self.render(root)                    # Ruby is kept as written

    # --------------------------------------------------------------- values
    def display(self, node):
        if node.value is None:
            return ""
        if node.args == "array" and not self._whole(node.value):
            return ", ".join(self._items(node.value))
        v = node.value.strip()
        items = _array_items(v)
        if items is not None:
            return ", ".join(_rb_unquote(x) for x in items)
        return _rb_unquote(v)

    def whole_value(self, node):
        """Hashes, heredocs, nested arrays and values over several lines have
        no parts: they are set as a whole."""
        v = (node.value or "").strip()
        return node.args != "array" and (v[:1] in "[{" or "\n" in v or "<<" in v
                                         or v.startswith(("%w", "%i")))

    def encode(self, value):
        """A value as Ruby: literals as given, anything else a string."""
        if self.as_written or is_literal(value):
            return value.strip()
        return _rb_quote(value)

    def literal(self, node):
        """The value as Ruby, for the shadow tree: '8080' stays a string."""
        if node.args == "array" and not self._whole(node.value or ""):
            written = node.meta[0] if node.meta else ()
            return "[" + ", ".join(self._ruby_items(node.value, written)) + "]"
        return (node.value or "").strip()

    def literal_key(self, text):
        return literal_key(text, RB_STRING, _rb_unquote)

    def append_item(self, node, value):
        if node.args != "array":
            raise ConfError(f"'{node.name}' holds one value, not a list: set it instead")
        written = node.meta[0] if node.meta else ()
        items = self._ruby_items(node.value, written) if not self._whole(node.value) else \
            list(_array_items(node.value) or [])
        node.value = ", ".join(items + [self._item(value, written + tuple(items))])
        node.raw = None

    # ---------------------------------------------------------------- paths
    def normalize(self, segs, base=None):
        """gitlab_rails.time_zone, gitlab_rails['time_zone'] and
        gitlab_rails[:time_zone] are one setting: one key of the joined names."""
        keys, last = [], None
        for k, seg in enumerate(segs):
            groups = list(seg[4]) if len(seg) > 4 else ([seg[1]] if seg[1] is not None else [])
            keys.append(seg[0])
            while groups and ONE_KEY.fullmatch(groups[0].strip()):
                m = ONE_KEY.fullmatch(groups[0].strip())
                keys.append(next(g for g in m.groups() if g is not None))
                groups.pop(0)
            if groups and k < len(segs) - 1:
                return segs                 # [sel] only on the last part of a name
            last = groups
        part = None
        if len(last) > 1 and re.fullmatch(r"-?\d+", last[-1]):
            part = int(last.pop())          # name[sel][N]
        sel = last.pop(0) if last else None
        name = ".".join([keys[0]] + [_esc(k) for k in keys[1:]])
        if part is None and not last:
            return [(name, sel)]
        return [(name, sel, part, tuple(g[1:] for g in last))]

    def path_name(self, name):
        return name                         # escaped already: gitlab_rails.env.TZ

    def matches(self, node, sel):
        sel = _rb_unquote(sel)
        shown = self.display(node)
        return node.kind == "entry" and (shown == sel or sel in [p.strip() for p in
                                                                 shown.split(",")])

    def sel_key(self, node):
        return ""

    def sel_keys(self, node):
        return []

    def new_entry(self, name, value, depth):
        n = Node("entry", name, value=value)
        n.close = n.pre = self.head(name)
        n.post = ""
        if _array_items(value) is not None and "\n" not in value:
            n.args = "array"
            n.meta = (tuple(_array_items(value)),)
            n.value = ", ".join(_array_items(value))
            n.pre = None
        return n

    def new_section(self, name, sel, depth):
        raise ConfError(f"gitlab.rb has no blocks: '{name}' needs a key, e.g. {name}.KEY "
                        "or a value")

    def place(self, root, parent, pos, node):
        """Below the commented-out default of the setting (the gitlab.rb
        template has one for nearly every setting), else after the setting
        of the same top-level name (gitlab_rails, nginx, ...) whose name
        shares the most with it: smtp_tls after smtp_port."""
        ch = parent.children
        same = any(c.kind == "entry" and c.name == node.name for c in ch)
        if not same and node.kind == "entry":
            quote = next((('"' if '["' in (c.close or "") else "'") for c in ch
                          if c.kind == "entry" and "[" in (c.close or "")), "'")
            if node.raw is None:
                node.close = self.head(node.name, quote)
                if node.pre is not None:
                    node.pre = node.close
            hint = next((i for i, c in enumerate(ch) if c.kind == "comment"
                         and self.commented_name(c.raw) == node.name), None)
            top = _split_name(node.name)[0] + "."

            def shared(c):          # how much of the name it shares (smtp_ with smtp_port)
                name = c.name if c.kind == "entry" else self.commented_name(c.raw) or ""
                if not name.startswith(top) or name == node.name:
                    return 0
                return len(os.path.commonprefix([name, node.name]))
            best = max([shared(c) for c in ch if c.kind == "entry"] or [0])
            kin = [i for i, c in enumerate(ch) if c.kind == "entry" and best
                   and shared(c) == best]
            if hint is not None:
                pos = hint + 1
                while pos < len(ch) and ch[pos].kind == "comment" and \
                        self.commented_name(ch[pos].raw) is None and \
                        re.match(r"\s*#(\s{2,}\S|\s*[\]})]|\s*EOS\s*$)", ch[pos].raw):
                    pos += 1                # the commented-out value's further lines
            elif kin:
                pos = kin[-1] + 1
        ch.insert(pos, node)

    def commented_name(self, raw):
        """'# gitlab_rails['time_zone'] = 'UTC'' -> 'gitlab_rails.time_zone'."""
        m = re.match(r"\s*#+\s?(.*)$", raw or "")
        if not m:
            return None
        body = m.group(1)
        a = ASSIGN.match(body)
        if a:
            keys = [next(g for g in k.groups() if g is not None)
                    for k in ONE_KEY.finditer(a.group(3))]
            return ".".join([a.group(2)] + [_esc(k) for k in keys])
        c = re.match(rf"\s*({NAME})(?:\s+|\()['\"\[{{]", body)
        if c and c.group(1) in CALLS:
            return c.group(1)
        return None

    def commented_setting(self, raw, known=()):
        name = self.commented_name(raw)
        if name is None:
            return None
        m = re.match(r"\s*(#+)", raw)
        return (m.group(1), name, None, "")
