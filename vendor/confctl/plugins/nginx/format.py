"""nginx: block structured "directive args { ... }" / "directive args;"."""
import re

from confctl.api import (ConfError, Format, Lines, Node, align_widths, commented_setting,
                         fmt_comment, fmt_inline, is_index, quoted_words, unquote)


def _plain_words(text):
    """Is `text` nginx words that read back as written: every quote closed,
    no ; { } outside quotes, no # starting a word (a comment)?"""
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c.isspace():
            i += 1
            continue
        if c in "#;{}":
            return False
        while i < n and not text[i].isspace():
            ch = text[i]
            if ch in "\"'":
                i += 1
                while i < n and text[i] != ch:
                    i += 2 if text[i] == "\\" else 1
                if i >= n:
                    return False            # the quote is not closed
                i += 1
            elif ch == "$" and text[i + 1:i + 2] == "{":
                k = text.find("}", i)
                if k < 0:
                    return False
                i = k + 1
            elif ch in ";{}":
                return False
            else:
                i += 1
    return True


# ------------------------------------------------------------------- nginx
# Block structured "directive args { ... }" / "directive args;".
# Every node keeps the whitespace in front of it and its original text, so
# the file is reproduced exactly; new nodes copy their siblings' indentation.

class Nginx(Format):
    ci = False
    blank_before_section = False
    unit = "    "
    inc_base = "main"                       # relative to the nginx.conf directory

    def commented_setting(self, raw, known=()):
        """'# autoindex on;'  '#ip_hash;'  '# a b;  # note'  (ends in ';')"""
        m = re.match(r"\s*(#+)\s*([A-Za-z_][\w.\-]*)(?:\s+([^#\s][^#]*?))?\s*;\s*(#.*?)?\s*$", raw)
        return (m.group(1), m.group(2), m.group(3), m.group(4) or "") if m else None

    def reformat(self, root, unit, align):
        return _fmt_nginx(self, root, unit, align)

    def encode(self, value):
        """A value as written, as nginx words; one that nginx would not read
        back as written (it's, a;b, a {b}, a #b) as one quoted string."""
        if not value or _plain_words(re.sub(r"\{\{.*?\}\}", "x", value, flags=re.S)):
            return value                    # {{ }}: a command of the shadow tree
        q = "'" if '"' in value and "'" not in value else '"'
        return q + value.replace("\\", "\\\\").replace(q, "\\" + q) + q

    def include_targets(self, parent, node):
        if node.kind == "entry" and node.name == "include" and node.value:
            return [(unquote(node.value), None)]
        return None

    def _tokens(self, text):
        """-> (kind, start, end) with kind in word | comment | { | } | ;"""
        i, n = 0, len(text)
        while i < n:
            c = text[i]
            if c.isspace():
                i += 1
            elif c == "#":
                j = text.find("\n", i)
                j = n if j < 0 else j
                yield "comment", i, j
                i = j
            elif c in "{};":
                yield c, i, i + 1
                i += 1
            else:
                j = i
                while j < n:
                    ch = text[j]
                    if ch in "\"'":
                        j += 1
                        while j < n and text[j] != ch:
                            j += 2 if text[j] == "\\" else 1
                        j += 1
                    elif ch == "$" and text[j + 1:j + 2] == "{":
                        k = text.find("}", j)
                        j = n if k < 0 else k + 1
                    elif ch.isspace() or ch in "{};":
                        break
                    else:
                        j += 1
                yield "word", i, min(j, n)
                i = j

    def parse(self, text):
        root = Node("section")
        stack, words = [root], []
        last = start = val_start = word_end = 0     # `last`: end of the previous node
        for kind, s, e in self._tokens(text):
            if kind == "word":
                if not words:
                    start = s
                elif len(words) == 1:
                    val_start = s
                words.append(text[s:e])
                word_end = e
            elif kind == "comment":
                if words:               # comment inside a statement: part of its text
                    continue
                c = Node("comment", raw=text[s:e])
                c.ws = text[last:s]
                stack[-1].children.append(c)
                last = e
            elif kind == ";":
                if not words:           # stray ';' stays in the next node's whitespace
                    continue
                n = Node("entry", words[0], value=" ".join(words[1:]))
                n.ws, n.text = text[last:start], text[start:e]
                if len(words) > 1:
                    n.pre, n.post = text[start:val_start], text[word_end:e]
                stack[-1].children.append(n)
                last, words = e, []
            elif kind == "{":
                if not words:
                    raise ConfError("nginx: '{' without a directive name")
                sec = Node("section", words[0], " ".join(words[1:]))
                sec.ws, sec.text = text[last:start], text[start:e]
                stack[-1].children.append(sec)
                stack.append(sec)
                last, words = e, []
            elif kind == "}":
                if words or len(stack) == 1:
                    raise ConfError("nginx: unbalanced '}' or missing ';'")
                stack.pop().close = text[last:s]
                last = e
        if len(stack) > 1 or words:
            raise ConfError("nginx: unexpected end of file (missing '}' or ';')")
        root.close = text[last:]
        self.unit = next((self._indent(c) for s in root.children if s.kind == "section"
                          for c in s.children if "\n" in c.ws and self._indent(c)),
                         "    ")
        return root

    def render(self, root):
        out = []

        def emit(node):
            for c in node.children:
                out.append(c.ws)
                if c.kind == "comment":
                    out.append(c.raw)
                elif c.kind == "entry":
                    out.append(c.text if c.text is not None
                               else f"{c.name}{' ' + c.value if c.value else ''};")
                elif c.kind == "section":
                    out.append(c.text if c.text is not None
                               else f"{c.name}{' ' + c.args if c.args else ''} {{")
                    emit(c)
                    out.append(c.close + "}")

        emit(root)
        out.append(root.close)
        return "".join(out)

    @staticmethod
    def _indent(node):
        return node.ws.rsplit("\n", 1)[1] if "\n" in node.ws else ""

    def _target_indent(self, root, parent):
        ch = parent.children
        pind = "" if parent is root else self._indent(parent)
        sib = next((c for c in ch if "\n" in c.ws), None)
        return pind, self._indent(sib) if sib else ("" if parent is root else pind + self.unit)

    def place(self, root, parent, pos, node):
        """A new block always has a blank line before it, unless it is the
        first statement of its block; a new setting goes on the next line."""
        ch = parent.children
        pind, ind = self._target_indent(root, parent)
        gap = "\n\n" if node.kind == "section" and pos > 0 else "\n"
        if not ch and parent is root:           # first statement of an empty file
            node.ws, root.close = "", root.close or "\n"
        elif pos < len(ch) and "\n" not in ch[pos].ws:
            node.ws, ch[pos].ws = ch[pos].ws, gap + ind   # take over its position
        else:
            node.ws = gap + ind
        ch.insert(pos, node)
        if parent is not root and "\n" not in parent.close:
            parent.close = "\n" + pind          # was '{ }' / single line block
        if node.kind == "section":
            node.close = "\n" + ind
            for c in node.children:
                c.ws = "\n" + ind + self.unit
        if node.kind == "section" and pos + 1 < len(ch) and "\n" in ch[pos + 1].ws \
                and "\n\n" not in ch[pos + 1].ws:
            ch[pos + 1].ws = "\n" + ch[pos + 1].ws        # and one after it

    # -- set PATH TEXT --text: a block as written
    def block_nodes(self, text):
        import copy
        import textwrap
        body = textwrap.dedent(text.strip("\n")).strip()
        f = copy.copy(self)
        root = f.parse(body + "\n")
        return root.children

    def _reindent(self, node, ind):
        """Indent a parsed subtree by its nesting: `ind` for the node, one
        unit more for each level below.  The indentation it was written
        with (tabs, spaces, a mix) does not count; blank lines stay."""
        def at(ws, i):
            if "\n" not in ws:
                return ws                        # on the line before it
            return "\n" * ws.count("\n") + i
        old = self._indent(node)
        node.ws = at(node.ws, ind)
        if node.text is not None and "\n" in node.text:
            first, *rest = node.text.split("\n")
            node.text = "\n".join([first] + [ind + l[len(old):] if l.startswith(old)
                                              else ind + self.unit + l.lstrip()
                                              for l in rest])
        if node.kind == "section":
            node.close = at(node.close, ind)
            for c in node.children:
                self._reindent(c, ind + self.unit)

    def place_block(self, root, parent, pos, nodes, old=None, blank=None):
        ch = parent.children
        pind, ind = self._target_indent(root, parent)
        before, after = blank or (None, None)
        for n in nodes:
            self._reindent(n, ind)

        def spaced(ws, gap):                    # ws with or without a blank line
            return ("\n\n" if gap else "\n") + ws.rsplit("\n", 1)[-1]
        if old is not None and "\n" in old.ws:  # in place of a block: its spacing
            nodes[0].ws = old.ws
        elif not ch and parent is root:         # an empty file
            nodes[0].ws, root.close = "", root.close or "\n"
        elif pos == 0 and parent is root:
            nodes[0].ws = ""
            ch[0].ws = spaced(ch[0].ws, after is not False)
        else:
            gap = pos > 0 if before is None else before and pos > 0
            nodes[0].ws = ("\n\n" if gap else "\n") + ind
            if pos < len(ch) and "\n" in ch[pos].ws:
                if after is None and "\n\n" not in ch[pos].ws:
                    ch[pos].ws = "\n" + ch[pos].ws     # a blank line after it too
                elif after is not None:
                    ch[pos].ws = spaced(ch[pos].ws, after)
        ch[pos:pos] = nodes
        if parent is not root and "\n" not in parent.close:
            parent.close = "\n" + pind

    def remove(self, root, parent, node, keep_comments):
        ch = parent.children
        lo = next(k for k, c in enumerate(ch) if c is node)
        hi = lo + 1
        while hi < len(ch) and ch[hi].kind == "comment" and "\n" not in ch[hi].ws:
            hi += 1                              # inline comment(s) after it
        if node.kind == "section" and not keep_comments:
            while (lo > 0 and "\n\n" not in ch[lo].ws and ch[lo - 1].kind == "comment"
                   and ("\n" in ch[lo - 1].ws or lo - 1 == 0)):
                lo -= 1                          # comment lines directly above
        first_ws = ch[lo].ws
        del ch[lo:hi]
        if lo < len(ch):                         # keep blank-line spacing intact
            nxt = ch[lo]
            if "\n" not in first_ws:
                nxt.ws = first_ws if "\n" not in nxt.ws or lo == 0 else nxt.ws
            elif lo == 0:                        # no blank line right after '{'
                nxt.ws = first_ws
            elif first_ws.count("\n") > nxt.ws.count("\n"):
                nxt.ws = first_ws[:first_ws.rfind("\n")] + nxt.ws[nxt.ws.rfind("\n"):]

    def _server_names(self, node):
        """The names of a server, without their quotes."""
        return [unquote(w) for c in node.children
                if c.kind == "entry" and c.name == "server_name" for w in quoted_words(c.value)]

    def matches(self, node, sel):
        sel = unquote(sel)
        if node.kind == "section":
            args = unquote(node.args)
            if args == sel or (args.split()[-1:] == [sel]):
                return True
            return node.name == "server" and sel in self._server_names(node)
        return node.value == sel or sel in (node.value or "").split()

    def sel_key(self, node):
        if node.args:
            return unquote(node.args)
        names = self._server_names(node) if node.name == "server" else []
        return names[0] if names else ""

    def sel_keys(self, node):
        if node.args:
            return [unquote(node.args)]
        return self._server_names(node) if node.name == "server" else []

    def new_section(self, name, sel, depth):
        if name == "server" and sel and not is_index(sel):
            node = Node("section", "server")
            node.children.append(Node("entry", "server_name", value=unquote(sel)))
            return node
        return super().new_section(name, sel, depth)



def _fmt_nginx(fmt, root, unit, align):
    out = Lines()

    def inline(ch, k):                # comment on the same line as what precedes it
        return ch[k].kind == "comment" and k > 0 and "\n" not in ch[k].ws

    def multi(c):
        return c.kind == "entry" and c.text is not None and "\n" in c.text.strip()

    def value_text(c):                # the arguments as written (inner spacing kept)
        if c.pre is not None and c.text is not None:
            return c.text[len(c.pre):len(c.text) - len(c.post)]
        return c.value

    def walk(node, depth):
        ch, ind = node.children, unit * depth
        n = len(ch)
        start = 1 if (node is not root and n and ch[0].kind == "comment"
                      and "\n" not in ch[0].ws) else 0     # comment after '{'
        bb = ["\n\n" in c.ws for c in ch]
        csets = {i: commented_setting(fmt, c.raw) for i, c in enumerate(ch)
                 if c.kind == "comment" and i >= start and not inline(ch, i)}
        for i, c in enumerate(ch):
            if c.kind != "section":
                continue
            s = i                             # blank above the block and the
            while s > start and ch[s - 1].kind == "comment" and not bb[s] \
                    and not inline(ch, s - 1) and not csets.get(s - 1):
                s -= 1                        # prose comments attached to it
            bb[s] = True
            j = i + 1
            while j < n and inline(ch, j):
                j += 1
            if j < n:
                bb[j] = True                  # ... and below it
        prev = None                           # one blank line above every block
        for i in range(start, n):             # of prose comments (not right
            if inline(ch, i):                 # after '{': Lines drops that one)
                continue
            prose = ch[i].kind == "comment" and not csets.get(i)
            if prose and prev is not None and not prev:
                bb[i] = True
            prev = prose

        def key(i):
            c = ch[i]
            if c.kind == "entry" and c.value and not multi(c):
                return c.name
            cs = csets.get(i)
            return cs[0] + " " + cs[1] if cs and cs[2] is not None else None

        widths = align_widths([key(i) for i in range(n)],
                              [bb[i] or ch[i].kind == "section" or multi(ch[i]) for i in range(n)],
                              align)

        for i in range(start, n):
            c = ch[i]
            if inline(ch, i):
                continue
            if bb[i]:
                out.blank()
            j, tail = i + 1, ""
            while j < n and inline(ch, j):
                tail += " " + fmt_comment(ch[j].raw)
                j += 1
            w = widths.get(i, 0)
            if c.kind == "comment":
                cs = csets.get(i)
                if cs:
                    marks, name, value, note = cs
                    line = marks + " " + (name.ljust(w - len(marks) - 1) + " " + value
                                          if value else name) + ";" + fmt_inline(note)
                else:
                    line = fmt_comment(c.raw)
                out.add(ind + line + tail)
            elif c.kind == "entry":
                if multi(c):                  # multi-line directive: keep its
                    lines = [l.strip() for l in c.text.strip().split("\n") if l.strip()]
                    lines = [fmt_comment(l) if l.startswith("#") else l for l in lines]
                    out.add(ind + lines[0])   # line breaks, normalise indentation
                    for l in lines[1:-1]:
                        out.add(ind + unit + l)
                    out.add(ind + unit + lines[-1] + tail)
                elif c.value:
                    out.add(ind + c.name.ljust(w) + " " + value_text(c) + ";" + tail)
                else:
                    out.add(ind + c.name + ";" + tail)
            else:
                head = c.name + (" " + " ".join(c.args.split()) if c.args else "")
                kids = c.children
                head_c = (" " + fmt_comment(kids[0].raw)) if (
                    kids and kids[0].kind == "comment" and "\n" not in kids[0].ws) else ""
                if len(kids) == (1 if head_c else 0):
                    out.add(ind + head + " {}" + head_c + tail)
                    continue
                out.add(ind + head + " {" + head_c)
                out.open_block()
                walk(c, depth + 1)
                out.close_block()
                out.add(ind + "}" + tail)

    walk(root, 0)
    return out.text()
