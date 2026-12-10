"""JSON files (Docker daemon.json and the like)."""
import json
import re

from ..core import Format
from ..tree import ConfError, Node, Part, unquote


# -------------------------------------------------------------------- JSON
# Objects -> sections, scalars -> entries, arrays -> repeated names.
# Key order and the file's indentation style are kept.

class Json(Format):
    ci = False
    parts = False                 # arrays are repeated names already
    blank_before_section = False
    indent = 2

    def reformat(self, root, unit, align):
        self.indent, self.inline = unit, {}     # fmt: every object and array opened up
        return self.render(root)

    def parse(self, text):
        data = json.loads(text) if text.strip() else {}
        if not isinstance(data, dict):
            raise ConfError("top-level JSON value must be an object")
        m = re.search(r"\n([ \t]+)\S", text)
        if m:
            self.indent = m.group(1)
        elif text.strip():
            self.indent = None                  # single-line file stays compact
        self.inline = {}                        # objects / arrays written on one line
        flags = iter(_one_line_flags(text))
        root = Node("section")
        if text.strip():
            self.inline[id(root)] = next(flags)
        self._fill(root, data, flags)
        return root

    def _fill(self, parent, d, flags):
        for k, v in d.items():
            islist = isinstance(v, list)
            if islist:
                self.inline[(id(parent), k)] = next(flags)
            if islist and not v:
                parent.children.append(Node("entry", k, value="[]"))
                continue
            for item in (v if islist else [v]):
                if isinstance(item, dict):
                    n = Node("section", k, meta=islist)
                    self.inline[id(n)] = next(flags)
                    self._fill(n, item, flags)
                else:
                    _skip(item, flags)          # a list in a list: kept as one value
                    n = Node("entry", k, value=json.dumps(item, ensure_ascii=False), meta=islist)
                parent.children.append(n)

    # -- writing: the layout of each object and array is kept; new ones open up

    def render(self, root):
        unit = " " * self.indent if isinstance(self.indent, int) else self.indent
        return self._object(root, 0, unit, self.indent is None) + "\n"

    def _object(self, node, level, unit, inline):
        groups = {}
        for c in node.children:
            if c.is_item:
                groups.setdefault(c.name, []).append(c)
        inline = inline or self.inline.get(id(node), False)
        items = []
        for k, g in groups.items():
            key = json.dumps(k, ensure_ascii=False) + ": "
            if len(g) > 1 or g[0].meta:         # an array
                one = inline or self.inline.get((id(node), k), False)
                vals = []
                for c in g:
                    if c.kind == "section":
                        vals.append(self._object(c, level + 1, unit, one))
                        continue
                    v = json.loads(c.value)
                    if isinstance(v, list) and not c.meta:   # set --add '[..]': its items
                        vals += [json.dumps(x, ensure_ascii=False) for x in v]
                    else:
                        vals.append(json.dumps(v, ensure_ascii=False))
                items.append(key + _wrap("[", "]", vals, level + 1, unit, one))
            elif g[0].kind == "section":
                items.append(key + self._object(g[0], level + 1, unit, inline))
            else:
                items.append(key + json.dumps(json.loads(g[0].value), ensure_ascii=False))
        return _wrap("{", "}", items, level, unit, inline)

    def encode(self, value):
        try:
            return json.dumps(json.loads(value), ensure_ascii=False)
        except ValueError:
            return json.dumps(value, ensure_ascii=False)

    def display(self, node):
        if isinstance(node, Part):
            return node.value
        v = json.loads(node.value)
        return v if isinstance(v, str) else json.dumps(v, ensure_ascii=False)

    def matches(self, node, sel):
        sel = unquote(sel)
        if node.kind == "section":
            return any(c.kind == "entry" and self.display(c) == sel for c in node.children)
        return self.display(node) == sel

    def sel_key(self, node):
        return ""

    def new_section(self, name, sel, depth):
        if sel:
            raise ConfError(f"cannot create JSON object '{name}[{sel}]'; create '{name}' first")
        return Node("section", name)


def _wrap(open_, close, items, level, unit, inline):
    if not items:
        return open_ + close
    if inline or unit is None:
        pad = " " if inline == PADDED else ""
        return open_ + pad + ", ".join(items) + pad + close
    pad = "\n" + unit * (level + 1)
    return open_ + pad + ("," + pad).join(items) + "\n" + unit * level + close


PADDED = "padded"          # a one-line object or array with blanks inside: { "a": 1 }


def _one_line_flags(text):
    """For each object and array, in the order they open: is it written on
    one line?  False, True, or PADDED for '{ ... }'."""
    flags, stack, i, n = [], [], 0, len(text)
    while i < n:
        c = text[i]
        if c == '"':
            i += 1
            while i < n and text[i] != '"':
                i += 2 if text[i] == "\\" else 1
        elif c in "{[":
            stack.append((len(flags), i))
            flags.append(False)
        elif c in "}]" and stack:
            k, start = stack.pop()
            one = "\n" not in text[start:i]
            flags[k] = PADDED if one and i > start + 1 and text[start + 1] == " " \
                and text[i - 1] == " " else one
        i += 1
    return flags


def _skip(value, flags):
    """Use up the flags of the objects and arrays inside a kept value."""
    if isinstance(value, dict):
        next(flags)
        for v in value.values():
            _skip(v, flags)
    elif isinstance(value, list):
        next(flags)
        for v in value:
            _skip(v, flags)
