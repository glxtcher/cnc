"""The tree model every format parses into, value parts and the PATH
syntax.  Lossless: what is not changed is written back byte for byte."""
import re


class ConfError(Exception):
    pass


class NotFound(ConfError):
    pass


class CondNotMet(ConfError):
    pass


# ---------------------------------------------------------------- tree model

IMPLICIT = "implicit"   # Node.meta of a section without a header line (php conf.d files)


class Node:
    """kind: section | entry | comment | blank.

    The tree is lossless: nodes remember their original text so everything
    that is not touched is written back byte for byte.
      raw    original line (line based formats); None = regenerate it
      pre    text in front of the value (indent, key, separator) and
      post   text after it (spacing, inline comment, nginx ';'), so a
             changed value keeps the line's own style and comment
      ws     whitespace before the node (nginx)
      text   original statement / block header (nginx); None = regenerate
      close  whitespace before a block's closing brace (nginx)"""
    __slots__ = ("kind", "name", "args", "value", "children", "raw", "meta",
                 "pre", "post", "ws", "text", "close")

    def __init__(self, kind, name="", args="", value=None, raw=None, meta=None):
        self.kind, self.name, self.args, self.value = kind, name, args, value
        self.children = [] if kind == "section" else None
        self.raw, self.meta = raw, meta
        self.pre = self.post = self.text = None
        self.ws = self.close = ""

    @property
    def is_item(self):
        return self.kind in ("section", "entry")


def set_value(node, value):
    """Change an entry's value, keeping indentation, separator and comment."""
    node.value = value
    if node.pre is not None:
        node.meta = None                    # drops old continuation lines
        new = node.pre + value + node.post
        if node.raw is not None:
            node.raw = new
        if node.text is not None:
            node.text = new
    else:
        node.raw = node.text = None


# ------------------------------------------------------------ value parts
# A value made of several words is indexed:  keepalive_timeout 75 20;
#   keepalive_timeout[0] = 75,  keepalive_timeout[1] = 20
# Parts are separated by blanks, or by commas when every comma-separated
# piece is a single word (Ciphers a,b,c / sql_mode = A, B).  Quoted text is
# one part.  Colons, semicolons and slashes never split: they belong to
# URLs, paths, host:port, IPv6 addresses, times and cipher strings.

class Part(Node):
    """One part of a setting's value.  Reading gives the part without its
    quotes; writing and removing go through the setting (`base`).  A part
    of a command line (systemd Exec*) is an argument (`level` 1, base: the
    setting) or one comma-separated value of it (`level` 2, base: the
    argument); `sfx` is its selector in a printed path ([2], [1][2], ...).
    A Part whose value is None is the slot after the last part (append)."""
    __slots__ = ("base", "index", "level", "sfx")

    def __init__(self, base, index, value, level=0, sfx=""):
        super().__init__("entry", base.name, value=value)
        self.base, self.index, self.level, self.sfx = base, index, level, sfx

    @property
    def entry(self):
        """The setting this part belongs to."""
        n = self
        while isinstance(n, Part):
            n = n.base
        return n


def _words(text):
    """Spans of the blank-separated words of `text`; quotes are kept whole."""
    spans, i, n = [], 0, len(text)
    while i < n:
        if text[i].isspace():
            i += 1
            continue
        start = i
        while i < n and not text[i].isspace():
            if text[i] in "\"'":
                q, i = text[i], i + 1
                while i < n and text[i] != q:
                    i += 2 if text[i] == "\\" else 1
            i += 1
        spans.append((start, min(i, n)))
    return spans


def _commas(text):
    """Positions of the commas outside quotes."""
    out, quote = [], None
    for i, ch in enumerate(text):
        if quote:
            if ch == quote and text[i - 1] != "\\":
                quote = None
        elif ch in "\"'":
            quote = ch
        elif ch == ",":
            out.append(i)
    return out


def _quoted_words(text):
    text = text or ""
    return [text[s:e] for s, e in _words(text)]


def value_parts(text):
    """-> (spans, separator) of the parts of a value text."""
    text = text or ""
    cuts = _commas(text)
    if cuts:
        spans, start = [], 0
        for c in cuts + [len(text)]:
            piece = text[start:c]
            lo = start + len(piece) - len(piece.lstrip())
            spans.append((lo, lo + len(piece.strip())))
            start = c + 1
        if all(e > s and len(_words(text[s:e])) == 1 for s, e in spans):
            return spans, text[spans[0][1]:spans[1][0]]
    spans = _words(text)
    sep = text[spans[0][1]:spans[1][0]] if len(spans) > 1 else " "
    return spans, (" " if "\n" in sep else sep)


def value_text(node):
    """The value as written in the file (nginx keeps inner spacing in text;
    an INI value continued on indented lines keeps its lines)."""
    if (node.meta and isinstance(node.meta, list) and node.raw is not None
            and node.pre is not None
            and not any(l.rstrip().endswith("\\") for l in node.raw.split("\n"))):
        return entry_text(node)
    if node.text is not None and node.pre is not None:
        return node.text[len(node.pre):len(node.text) - len(node.post)]
    return node.value or ""


def get_parts(node):
    """[Part, ...] of an entry."""
    text = value_text(node)
    return [Part(node, i, unquote(text[s:e])) for i, (s, e) in enumerate(value_parts(text)[0])]


def get_part(node, index):
    parts = get_parts(node)
    return parts[index] if -len(parts) <= index < len(parts) else None


def _open_quote(text):
    """Does `text` hold a quote it does not close (it's)?"""
    quote, i = None, 0
    while i < len(text):
        ch = text[i]
        if quote and ch == "\\":
            i += 1
        elif ch == quote:
            quote = None
        elif not quote and ch in "\"'":
            quote = ch
        i += 1
    return quote is not None


def _quote_part(old, new, sep):
    """Quote a new part when the old one was quoted or it would split."""
    q = old[:1] if len(old) >= 2 and old[0] == old[-1] and old[0] in "\"'" else None
    if q is None and (not new or any(ch.isspace() for ch in new)
                      or ("," in sep and "," in new) or any(ch in new for ch in ";{}#")
                      or _open_quote(new)):
        q = "'" if '"' in new and "'" not in new else '"'
    if q is None:
        return new
    return q + new.replace("\\", "\\\\").replace(q, "\\" + q) + q


def set_part(node, index, value):
    """Replace part `index` of an entry's value; index == count appends."""
    text = value_text(node)
    spans, sep = value_parts(text)
    if node.args in ("flow", "block"):      # a YAML list reads as 'a, b'
        sep = ", "
    if index < 0:
        index += len(spans)
    if "\n" in text:                    # one part per line: append on a new line
        gaps = [text[e:s] for (_, e), (s, _) in zip(spans, spans[1:])] or [text[:spans[0][0]]]
        if spans and "\n" in gaps[-1]:
            sep = gaps[-1]
    if index == len(spans) and index >= 0:
        new = _quote_part("", value, sep)
        end = spans[-1][1] if spans else 0
        text = text[:end] + (sep if spans else "") + new + text[end:] if spans else new
    elif 0 <= index < len(spans):
        s, e = spans[index]
        text = text[:s] + _quote_part(text[s:e], value, sep) + text[e:]
    else:
        raise NotFound(f"'{node.name}' has {len(spans)} part(s); [{index}] is out of range "
                       f"(use [{len(spans)}] to append)")
    set_value(node, text)


def remove_part(fmt, root, parent, part, keep_comments):
    """Remove one part with its separator; the last part takes the setting."""
    node = part.base
    text = value_text(node)
    spans, _ = value_parts(text)
    i = part.index % len(spans) if spans else 0
    if len(spans) <= 1:
        fmt.remove(root, parent, node, keep_comments)
        return
    if i < len(spans) - 1:
        text = text[:spans[i][0]] + text[spans[i + 1][0]:]
    else:
        text = text[:spans[i - 1][1]] + text[spans[i][1]:]
    set_value(node, text)


def store(fmt, node, value):
    """Write a computed value to an entry or a part of one."""
    if isinstance(node, Part) and node.level:
        cmd_set(node, value)
    elif isinstance(node, Part):
        set_part(node.base, node.index, value)
    else:
        set_value(node, fmt.encode_for(node, value))



# --------------------------------------------------------- command lines
# The value of a systemd Exec* setting is a command line, indexed by its
# arguments:  [0] the command (with its - @ : + ! prefixes), then each
# argument: an option together with its value ('-a :80', '--port 80',
# '--port=80'), a flag ('-F') or a plain word.  A word that starts with '-'
# takes the next word as its value unless that starts with '-' too; after
# '--' every word stands alone.  The value of an argument is indexed again
# by its comma-separated pieces:  -s malloc,256m  ->  [0] malloc, [1] 256m.
# Words are separated by blanks and line continuations (backslash at the
# end of a line); quoted text is one word.  Parts read and write the text as
# written, so the file keeps its own quoting and line breaks.

def entry_text(node):
    """An entry's value as written, continuation lines with their indent."""
    if node.meta and node.raw is not None and node.pre is not None:
        first = node.raw.split("\n", 1)[0]
        body = first[len(node.pre):]
        if node.post and body.endswith(node.post):
            body = body[:-len(node.post)]
        return body + "\n" + "\n".join(node.meta)
    return value_text(node)


def _cmd_words(text):
    """Spans of the words of a command line."""
    spans, i, n = [], 0, len(text)
    while i < n:
        if text[i].isspace():
            i += 1
            continue
        if text[i] == "\\" and (i + 1 == n or text[i + 1] in "\r\n"):
            i += 1                                  # line continuation
            continue
        start = i
        while i < n and not text[i].isspace():
            if text[i] == "\\":
                if i + 1 == n or text[i + 1] in "\r\n":
                    break
                i += 2
                continue
            if text[i] in "\"'":
                q, i = text[i], i + 1
                while i < n and text[i] != q:
                    i += 2 if text[i] == "\\" else 1
            i += 1
        if i > start:
            spans.append((start, min(i, n)))
    return spans


def _is_option(word):
    return len(word) > 1 and word[0] == "-" and re.fullmatch(r"-\d[\d.]*", word) is None


def cmd_spans(text):
    """Spans of the arguments of a command line (see above)."""
    words, out, i, plain = _cmd_words(text), [], 0, False
    while i < len(words):
        s, e = words[i]
        w = text[s:e]
        if i == 0 or plain or not _is_option(w):
            out.append((s, e))
        elif w == "--":
            out.append((s, e))
            plain = True
        elif "=" not in w and i + 1 < len(words) and \
                not _is_option(text[words[i + 1][0]:words[i + 1][1]]):
            out.append((s, words[i + 1][1]))
            i += 1
        else:
            out.append((s, e))
        i += 1
    return out


def _arg_value(text, index):
    """Span of the value of an argument (its own text): the word after the
    option, after '=' in --opt=value, the whole of a plain word; None for a
    flag."""
    words = _cmd_words(text)
    if len(words) > 1:
        return words[-1]
    if not words:
        return None
    s, e = words[0]
    w = text[s:e]
    if index and _is_option(w):
        if w.startswith("--") and "=" in w:
            return s + w.index("=") + 1, e
        return None
    return s, e


def _value_spans(text, index):
    """Spans of the comma-separated pieces of an argument's value."""
    v = _arg_value(text, index)
    if v is None:
        return None
    s, e = v
    spans, start = [], s
    for c in [s + k for k in _commas(text[s:e])] + [e]:
        spans.append((start, c))
        start = c + 1
    return spans


def show_cmd(text):
    """A part as shown: line continuations joined to one blank."""
    return re.sub(r"[ \t]*\\\r?\n\s*", " ", text)


def cmd_text(node):
    """The text of a setting, an argument or a value, as it is now."""
    if not isinstance(node, Part):
        return entry_text(node)
    text = cmd_text(node.base)
    spans = (_value_spans(text, node.base.index) or []) if isinstance(node.base, Part) \
        else cmd_spans(text)
    if node.index >= len(spans):
        raise ConfError(f"'{node.value}' is gone: a change before this one moved it")
    s, e = spans[node.index]
    return text[s:e]


def cmd_parts(node, prefix=""):
    """The arguments of a setting (Part level 1), or the comma-separated
    values of an argument (level 2); `prefix` is the selector of `node`."""
    text = cmd_text(node)
    if isinstance(node, Part):
        spans, level = _value_spans(text, node.index) or [], 2
    else:
        spans, level = cmd_spans(text), 1
    out = []
    for i, (s, e) in enumerate(spans):
        out.append(Part(node, i, show_cmd(text[s:e]), level, f"{prefix}[{i}]"))
    return out


def cmd_slot(node, prefix=""):
    """The place after the last part of `node` (append)."""
    n = len(cmd_parts(node))
    return Part(node, n, None, 2 if isinstance(node, Part) else 1, f"{prefix}[{n}]")


def _cmd_store(node, text):
    if isinstance(node, Part):
        cmd_set(node, text)
    else:
        set_value(node, text)


def _layout(node):
    """-> (text of the container, spans of its parts, separator for a new part)."""
    text = cmd_text(node)
    if isinstance(node, Part):
        spans = _value_spans(text, node.index)
        if spans is None:
            raise ConfError(f"'{show_cmd(text)}' takes no value")
        return text, spans, ","
    spans = cmd_spans(text)
    sep = text[spans[-2][1]:spans[-1][0]] if len(spans) > 1 else " "
    return text, spans, sep


def cmd_set(part, value, after=False):
    """Replace a part, append at the slot (value None), or with after=True
    put a new part right after it."""
    base = part.base
    text, spans, sep = _layout(base)
    if part.value is None or after:
        at = spans[part.index][1] if part.value is not None else (spans[-1][1] if spans else 0)
        if not spans:
            text = value
        else:
            text = text[:at] + sep + value + text[at:]
    else:
        s, e = spans[part.index]
        text = text[:s] + value + text[e:]
    _cmd_store(base, text)


def cmd_remove(part):
    """Remove a part with the separator in front of it (behind it for the
    first value of an argument)."""
    base = part.base
    text, spans, _ = _layout(base)
    i = part.index
    if isinstance(base, Part):
        if len(spans) == 1:
            raise ConfError(f"'{part.value}' is the only value of '{base.value}': "
                            f"remove the argument {base.sfx} instead")
    elif i == 0:
        raise ConfError(f"[0] is the command '{part.value}': remove the setting instead")
    if i == 0:
        text = text[:spans[0][0]] + text[spans[1][0]:]
    else:
        text = text[:spans[i - 1][1]] + text[spans[i][1]:]
    _cmd_store(base, text)


def split_comment(s, chars):
    """-> (body, inline comment including the blanks before it).  A comment
    starts at an unquoted comment char that follows whitespace."""
    if not chars:
        return s, ""
    quoted = False
    for i, ch in enumerate(s):
        if ch == '"' and (i == 0 or s[i - 1] != "\\"):
            quoted = not quoted
        elif ch in chars and not quoted and i > 0 and s[i - 1] in " \t":
            j = i
            while j > 0 and s[j - 1] in " \t":
                j -= 1
            return s[:j], s[j:]
    return s, ""


def commented_key(fmt, node, name):
    """Is `node` a commented-out setting such as '#Port 22' for `name`?"""
    if node.kind != "comment" or node.raw is None:
        return False
    m = re.match(r"\s*[#;]+\s*([^\s=:;#]+)(\s*=|\s+\S|;|\s*$)", node.raw)
    return bool(m) and fmt.eq(m.group(1), name)



def unquote(s):
    s = (s or "").strip()
    if len(s) >= 2 and s[0] == s[-1] and s[0] in "\"'":
        return s[1:-1]
    return s


def is_index(sel):
    return sel is not None and re.fullmatch(r"-?\d+", sel) is not None


def parse_path(path):
    parts, buf, depth, esc = [], "", 0, False
    for ch in path:
        if esc:
            buf += ch
            esc = False
            continue
        if ch == "\\" and depth == 0:
            esc = True
            continue
        if ch == "[":
            depth += 1
        elif ch == "]":
            depth -= 1
        if ch == "." and depth == 0:
            parts.append(buf)
            buf = ""
        else:
            buf += ch
    parts.append(buf)
    segs = []
    for k, p in enumerate(parts):
        m = re.match(r"[^\[\]]+", p)
        if not m:
            raise ConfError(f"bad path segment {p!r} in {path!r}")
        groups, rest = [], p[m.end():]
        while rest:
            end = _bracket_end(rest)
            if end is None:
                raise ConfError(f"bad path segment {p!r} in {path!r}")
            groups.append(rest[1:end])
            rest = rest[end + 1:]
        more, part, err = groups[1:], None, None
        if more and is_index(more[-1]):
            part = int(more.pop())          # blocks: N-th match; settings: a part
        if any(not g.startswith("?") for g in more):
            # only a command line (systemd Exec*) takes this: [arg][value]
            err = (f"bad path segment {p!r} in {path!r}: after [sel] only "
                   "[?EXPR] (tested on the enclosing block) and a final [N] "
                   "(a part of the value) may follow")
            part, more = None, []
        ups = tuple(g[1:] for g in more)
        name = m.group(0)
        sel = groups[0] if groups else None
        if len(groups) > 1:
            segs.append((name, sel, part, ups, tuple(groups), err))
        else:
            segs.append((name, sel) if part is None and not ups else (name, sel, part, ups))
    return segs


def seg_groups(seg):
    """All the [..] of a segment, in order."""
    if len(seg) > 4:
        return seg[4]
    return (seg[1],) if seg[1] is not None else ()


def seg_error(seg):
    """Why the segment is no valid path except for a command line."""
    return seg[5] if len(seg) > 5 else None


def strip_groups(path):
    """The path without the [..] of its last segment: 'a.b[1][?x]' -> 'a.b'."""
    depth, cut, esc = 0, None, False
    for i, ch in enumerate(path):
        if esc:
            esc = False
        elif ch == "\\" and depth == 0:
            esc = True
        elif ch == "[":
            if depth == 0 and cut is None:
                cut = i
            depth += 1
        elif ch == "]":
            depth -= 1
        elif ch == "." and depth == 0:
            cut = None
    return path[:cut] if cut is not None else path


def seg_part(seg):
    """name[sel][N]: N, else None.  On a setting it is a part of the value,
    on blocks the N-th block sel matches: server[example.com][1]."""
    return seg[2] if len(seg) > 2 else None


def seg_ups(seg):
    """name[sel][?A][?B]: conditions on the enclosing block (A), the block
    around that (B), ..."""
    return seg[3] if len(seg) > 3 else ()


def _bracket_end(text):
    """Index of the ']' closing the '[' at text[0] (nesting and quotes
    respected), or None."""
    if not text.startswith("["):
        return None
    depth, quote = 0, None
    for i, ch in enumerate(text):
        if quote:
            if ch == quote:
                quote = None
        elif ch in "\"'" and i > 0 and text[i - 1] in "[ =!~<>(,":
            quote = ch
        elif ch == "[":
            depth += 1
        elif ch == "]":
            depth -= 1
            if depth == 0:
                return i
    return None


def esc_name(name):
    return name.replace(".", "\\.")
