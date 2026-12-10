"""grep PATTERN [PATH]: the settings and blocks whose name or value holds
PATTERN, in the config with its includes (or one file, or every file of a
directory, or, without --APP, the config of every application here).  Each
match prints as a snippet, FILE:LINE: PATH: the line as it is written; with
-l as list prints it (PATH = VALUE), ready for set.

PATTERN is plain text; -E makes it a regular expression, -i ignores case,
-w matches whole words only.  --key / --value look only in names or only in
values; --comments also in comments (# PermitRootLogin yes).  -v turns it
round: the settings (or the blocks PATH names) in which PATTERN is nowhere.
-c counts, -q only answers by the exit code; -C/-A/-B N add the lines
around a match, --headers the header lines of the blocks it is in."""
import copy
import os
import re
import sys

from . import fileio
from .core import (Loaded, SKIP_FILE, child_paths, fmt_inline, index_tree, kids, list_lines,
                   one_line, resolve, shown, source)
from .fileio import read_text
from .tree import ConfError, NotFound, Part, parse_path, unquote

WIDTH = 120                     # a longer line is cut around the match
COLORS = {"file": "35", "line": "32", "sep": "36", "match": "01;31", "note": "2"}

# without --APP (every application): a match is printed with its file, -c
# leaves out the configs without a match, -o json gathers here (one array)
ALL = {"on": False, "app": None, "records": None}


def matcher(pattern, regex, ignore_case=False, word=False):
    """PATTERN as a compiled expression: plain text unless -E; -i: in any
    case; -w: only where it stands as a word of its own."""
    expr = pattern if regex else re.escape(pattern)
    if word:
        expr = rf"(?<!\w)(?:{expr})(?!\w)"
    try:
        return re.compile(expr, re.I if ignore_case else 0)
    except re.error as e:
        raise ConfError(f"grep -E '{pattern}': not a valid regular expression: {e}")


def comment_text(node):
    return next((ln.strip() for ln in (node.raw or node.text or "").split("\n") if ln.strip()),
                "")


def subjects(fmt, node, field=None, comments=False):
    """What PATTERN is looked for in: a setting's name and value (as list
    shows it), a block's name and argument (location /api, Host x); with
    --key only the name, with --value only the value.  --comments: also
    a setting's comment on its line, and comment lines: the whole line, or
    with --key / --value the name or value of a setting commented out."""
    if node.kind == "comment":
        text = comment_text(node)
        if not field:
            return [text]
        found = fmt.commented_setting(text, ())
        if not found:
            return []
        return [found[1]] if field == "key" else [found[2] or ""]
    if node.kind == "section":
        name, value = node.name, unquote(node.args.strip()) if node.args else ""
    else:
        name, value = node.name, one_line(fmt.display(node)) or ""
    out = [name] if field == "key" else [value] if field == "value" else [name, value]
    if comments and node.kind == "entry" and not field:
        note = fmt_inline(node.post).strip()
        if note:
            out.append(note)
    return out


def walk(fmt, node, prefix="", chain=(), comments=False):
    """(node, path, the blocks it is in) of every block and setting below
    `node` (and with comments=True every comment line), in the order the
    config reads them; a comment has the path of the block it is in."""
    paths = dict((id(c), p) for c, p in child_paths(fmt, node, prefix))
    for c in kids(fmt, node):
        if c.kind == "comment":
            if comments:
                yield c, prefix[:-1], chain
        elif id(c) in paths:
            yield c, paths[id(c)], chain
            if c.kind == "section":
                yield from walk(fmt, c, paths[id(c)] + ".", chain + (c,), comments)


def spans(text, subs, rx):
    """Where the matches are in a snippet: in the name or value as it
    stands in the line (so -E '^/' marks the value's start), else wherever
    PATTERN occurs in the line."""
    out = []
    for sub in subs:
        at = text.find(sub) if sub else -1
        if at >= 0:
            out += [(at + m.start(), at + m.end()) for m in rx.finditer(sub)
                    if m.end() > m.start()]
    if not out:
        out = [(m.start(), m.end()) for m in rx.finditer(text) if m.end() > m.start()]
    return sorted(set(out))


def cut(text, marks):
    """A long line: the part around the first match, '...' for the rest
    -> (text, the marks moved along)."""
    if len(text) <= WIDTH:
        return text, marks
    mid = (marks[0][0] + marks[0][1]) // 2 if marks else 0
    start = max(0, min(mid - WIDTH // 2, len(text) - WIDTH))
    pre = "..." if start else ""
    out = pre + text[start:start + WIDTH] + ("..." if start + WIDTH < len(text) else "")
    moved = [(max(a, start) - start + len(pre), min(b, start + WIDTH) - start + len(pre))
             for a, b in marks if b > start and a < start + WIDTH]
    return out, moved


def snippet(node, rx):
    """The line of `node` as written that holds the match (a value over
    several lines: that line) -> (text, its offset from the node's first
    line).  JSON keeps no lines: "name": value, as JSON writes it."""
    if node.kind == "comment":
        return comment_text(node), 0
    own = node.raw or node.text
    if own is None:
        tail = "{" if node.kind == "section" else one_line(node.value or "")
        return f'"{node.name}": {tail}', 0
    lines = [(i, ln.strip()) for i, ln in enumerate(own.split("\n")) if ln.strip()]
    if not lines:
        return "", 0
    if node.kind == "section":              # a block: its header line
        return lines[0][1], lines[0][0]
    i, text = next(((i, t) for i, t in lines if rx.search(t)), lines[0])
    return text, i


class Search:
    """The matches in one config (a Loaded file with its includes)."""

    def __init__(self, fmt, root, files, default_file, rx, opts):
        self.fmt, self.root, self.files, self.rx, self.opts = fmt, root, files, rx, opts
        self.default_file = default_file
        self.hidden = 0                     # matches in definitions overridden
        self.hits = []                      # (node, path, overridden, the blocks it is in)
        self.paths = {}                     # id(block) -> its path, for --headers
        field = getattr(opts, "field", None)
        comments = getattr(opts, "comments", False)
        invert = getattr(opts, "invert", False)
        counts = {id(r[1]) for r in list_lines(fmt, root)}
        listed = {id(r[1]): r[2] or r[0].split(" = ", 1)[0]
                  for r in list_lines(fmt, root, every=opts.all, paths=True)
                  if r[1].kind == "entry"}
        keep = None
        if opts.path:
            found = resolve(fmt, root, fmt.normalize(parse_path(opts.path), root))
            if not found:
                raise NotFound(f"'{opts.path}' not found in {shown(default_file)}")
            keep = [id(n.entry if isinstance(n, Part) else n) for _, n in found]
        nodes = list(walk(fmt, root, comments=comments))
        has = set()                         # -v: the blocks with a match inside
        for node, path, chain in nodes:
            if node.kind == "section":
                self.paths[id(node)] = path
            if node.kind != "comment":
                path = listed.get(id(node), path)
            over = node.kind == "entry" and id(node) not in counts
            inside = keep is None or id(node) in keep or any(id(a) in keep for a in chain)
            if not any(s and rx.search(s) for s in subjects(fmt, node, field, comments)):
                continue
            if invert:
                if not over or opts.all:
                    has.add(id(node))
                    has.update(id(a) for a in chain)
            elif inside:
                if over and not opts.all:
                    self.hidden += 1
                    continue
                self.hits.append((node, path, over, chain))
        if invert:      # with PATH: the blocks or settings it names; else every setting
            for node, path, chain in nodes:
                over = node.kind == "entry" and id(node) not in counts
                if (id(node) in keep if keep is not None else node.kind == "entry") \
                        and id(node) not in has and (not over or opts.all):
                    path = listed.get(id(node), path)
                    self.hits.append((node, path, over, chain))

    def records(self, lines):
        return [rec for rec, _, _ in self.rows(lines)]

    def rows(self, lines):
        """-> [(record, where the matches are in its text, what render()
        needs besides: the file, the headers of the blocks it is in)]."""
        out = []
        invert = getattr(self.opts, "invert", False)
        field = getattr(self.opts, "field", None)
        comments = getattr(self.opts, "comments", False)
        before, after = context_of(self.opts)
        for node, path, over, chain in self.hits:
            f, line = lines.line(self.fmt, node, self.default_file)
            text, off = snippet(node, self.rx)
            rec = {"path": path or None, "file": shown(f), "line": line + off if line else None}
            if node.kind == "entry":
                rec["value"] = self.fmt.display(node)
            elif node.kind == "section":
                rec["block"] = True
            else:
                rec["comment"] = True
            rec["text"] = text
            if self.opts.all:
                rec["overridden"] = over
            heads = []
            if getattr(self.opts, "headers", False):
                for a in chain:
                    hf, hl = lines.line(self.fmt, a, self.default_file)
                    heads.append({"path": self.paths.get(id(a)), "file": shown(hf),
                                  "line": hl, "text": snippet(a, self.rx)[0], "id": id(a)})
                rec["headers"] = [{k: v for k, v in h.items() if k != "id"} for h in heads]
            if (before or after) and rec["line"]:
                rec["context"] = [{"line": n, "text": t}
                                  for n, t in around(f, rec["line"], before, after)]
            marks = [] if invert else spans(text, subjects(self.fmt, node, field, comments),
                                            self.rx)
            out.append((rec, marks, {"real": f, "heads": heads, "id": id(node),
                                     "block": node.kind == "section"}))
        return out

    def list_rows(self, tag):
        """-l: the matches as list prints them; a block with its settings."""
        keep = {id(n) for n, _, _, _ in self.hits}
        return [tag(node) + line for line, node in
                list_lines(self.fmt, self.root, keep=keep, inside=False, every=self.opts.all)]

    def list_records(self, lines):
        from . import report
        keep = {id(n) for n, _, _, _ in self.hits}
        return report.list_records(self.fmt, self.root, self.files, lines, self.default_file,
                                   shown, keep, self.opts.all)


def context_of(opts):
    """-C N, -A N, -B N -> (lines before, lines after)."""
    c = getattr(opts, "context", None) or 0
    b, a = getattr(opts, "before_context", None), getattr(opts, "after_context", None)
    return (c if b is None else b), (c if a is None else a)


_TEXTS = {}


def file_lines(path):
    key = os.path.realpath(path)
    if key not in _TEXTS:
        try:
            lines = read_text(path)[0].split("\n")
        except (OSError, UnicodeDecodeError):
            lines = []
        _TEXTS[key] = lines[:-1] if lines and lines[-1] == "" else lines
    return _TEXTS[key]


def around(path, line, before, after):
    """The lines of `path` around `line` -> [(number, text)], `line` left out."""
    lines = file_lines(path)
    lo, hi = max(1, line - before), min(len(lines), line + after)
    return [(n, lines[n - 1]) for n in range(lo, hi + 1) if n != line]


def use_color(opts=None):
    """--color=always|never; auto (the default): in a terminal, unless
    NO_COLOR is set or TERM is dumb."""
    when = getattr(opts, "color", None) or "auto"
    if when != "auto":
        return when == "always"
    return sys.stdout.isatty() and not os.environ.get("NO_COLOR") and \
        os.environ.get("TERM") != "dumb"


def paint(text, what, color):
    return f"\033[{COLORS[what]}m{text}\033[m" if color and text else text


def highlight(text, marks, color):
    """The matches in `text` in bold red, as grep shows them."""
    if not color:
        return text
    out, pos = [], 0
    for a, b in marks:
        if a >= pos:
            out += [text[pos:a], paint(text[a:b], "match", True)]
            pos = b
    return "".join(out) + text[pos:]


def match_line(r, marks, color):
    """FILE:LINE: PATH: the line as written (overridden ones say so)."""
    where = paint(r["file"], "file", color)
    if r["line"]:
        where += paint(":", "sep", color) + paint(str(r["line"]), "line", color)
    note = "  " + paint("(overridden)", "note", color) if r.get("overridden") else ""
    path = f" {r['path']}{paint(':', 'sep', color)}" if r["path"] else ""
    return f"{where}{paint(':', 'sep', color)}{path} " \
           f"{highlight(*cut(r['text'], marks), color)}{note}"


def side_line(file, line, text, color, path=None):
    """A line that is no match, as grep -C prints it: FILE-LINE- text; a
    block's header (--headers) with its path: FILE-LINE- PATH: header."""
    where = paint(file, "file", color)
    if line:
        where += paint("-", "sep", color) + paint(str(line), "line", color)
    path = f" {path}{paint(':', 'sep', color)}" if path else ""
    return f"{where}{paint('-', 'sep', color)}{path} {cut(text, [])[0]}".rstrip()


def render(rows, color=False, before=0, after=0):
    """The text output: each match as match_line(); with --headers the
    header lines of the blocks it is in that the match before it was not
    in, and with -C/-A/-B the lines around it, the groups of lines apart
    as grep separates them, by '--'."""
    out, shown_heads = [], []

    def heads(rows, skip=lambda h: False):
        nonlocal shown_heads
        lines, ids = [], []
        for _, _, x in rows:
            for h in x.get("heads", ()):
                if h["id"] not in shown_heads and h["id"] not in ids and not skip(h):
                    ids.append(h["id"])
                    lines.append(side_line(h["file"], h["line"], h["text"], color, h["path"]))
            shown_heads = [h["id"] for h in x.get("heads", ())] + (
                [x["id"]] if x.get("block") else [])
        return lines

    rows = [(row[0], row[1], row[2] if len(row) > 2 else {}) for row in rows]
    if not (before or after):
        for row in rows:
            out += heads([row])
            out.append(match_line(row[0], row[1], color))
        return out
    groups = []
    for row in rows:
        r, _, x = row
        real = os.path.realpath(x.get("real") or r["file"])
        g = groups[-1] if groups else None
        if not r["line"]:
            groups.append({"rows": [row], "real": None})
            continue
        lo, hi = max(1, r["line"] - before), r["line"] + after
        if g and g["real"] == real and lo <= g["hi"] + 1 and r["line"] > g["last"]:
            g["hi"], g["last"] = max(g["hi"], hi), r["line"]
            g["rows"].append(row)
        else:
            groups.append({"rows": [row], "real": real, "file": r["file"], "lo": lo,
                           "hi": hi, "last": r["line"]})
    for n, g in enumerate(groups):
        if n:
            out.append(paint("--", "sep", color))
        if g["real"] is None:
            out += heads(g["rows"])
            out.append(match_line(g["rows"][0][0], g["rows"][0][1], color))
            continue
        text = file_lines(g["real"])
        hi = min(g["hi"], len(text))
        out += heads(g["rows"], lambda h: h["file"] == g["file"] and h["line"] and
                     g["lo"] <= h["line"] <= hi)
        at = {}
        for row in g["rows"]:
            at.setdefault(row[0]["line"], []).append(row)
        for ln in range(g["lo"], max(hi, g["last"]) + 1):
            if ln in at:
                out += [match_line(r, m, color) for r, m, _ in at[ln]]
            elif ln <= len(text):
                out.append(side_line(g["file"], ln, text[ln - 1], color))
    return out


def dir_files(top, max_depth=8):
    """The files below directory `top`, as grep -r reads them: in name
    order, without hidden directories and backups (*~, *.bak, ...)."""
    found = []
    for d, subdirs, names in os.walk(top):
        depth = 0 if d == top else os.path.relpath(d, top).count(os.sep) + 1
        subdirs[:] = sorted(s for s in subdirs if not s.startswith(".")) \
            if depth < max_depth else []
        found += [os.path.join(d, n) for n in sorted(names)
                  if not n.startswith(".") and not SKIP_FILE.search(n)]
    return [f for f in found if fileio.isfile(f)]


def searches_in_dir(pristine, top, rx, opts, warn):
    """A directory: each of its files read by itself (no includes), in the
    application's format; files that do not read as one are left out."""
    out = []
    for path in dir_files(top):
        fmt = copy.copy(pristine)
        try:
            text, data = read_text(path)
            root = fmt.parse(text)
        except UnicodeDecodeError:
            warn(f"{shown(path)}: left out: not a text file")
            continue
        except (ConfError, OSError, ValueError) as e:
            warn(f"{shown(path)}: left out: {str(e).splitlines()[0] if str(e) else 'unreadable'}")
            continue
        files = [Loaded(path, data, root, copy.copy(fmt))]
        index_tree(fmt, files)
        try:
            out.append(Search(fmt, root, files, path, rx, opts))
        except NotFound:                    # PATH is not in this file
            continue
    return out


def emit(searches, opts, rx):
    """Print every search's matches -> the exit code: 0 found, 1 none."""
    from . import report
    found = any(s.hits for s in searches)
    if opts.quiet:                          # -q: the exit code is the answer
        return 0 if found else 1
    many = len(searches) > 1 or ALL["on"]
    if opts.count:
        counts = [(shown(s.default_file), len(s.hits)) for s in searches
                  if s.hits or not ALL["on"]]
        if opts.json:
            recs = [{"file": f, "count": n} for f, n in counts]
            if not many:
                recs = {"count": counts[0][1] if counts else 0}
            if ALL["on"]:
                ALL["records"] += [dict(r, app=ALL["app"]) for r in recs]
            else:
                report.emit(recs)
        else:
            for f, n in counts:
                print(f"{f}:{n}" if many else n)
        return 0 if found else 1
    if opts.json:
        recs = []
        for s in searches:
            lines = report.Lines(s.files)
            recs += s.list_records(lines) if opts.as_list else s.records(lines)
        if ALL["on"]:
            ALL["records"] += [dict(r, app=ALL["app"]) for r in recs]
        else:
            report.emit(recs)
    elif opts.as_list:
        for s in searches:
            tag = (lambda n, s=s: f"{shown(source(s.fmt, n) or s.default_file)}: ") \
                if opts.files or many else (lambda n: "")
            for row in s.list_rows(tag):
                print(row)
    else:
        color = use_color(opts)
        before, after = context_of(opts)
        rows = []
        for s in searches:
            rows += s.rows(report.Lines(s.files))
        for line in render(rows, color, before, after):
            print(line)
    hidden = sum(s.hidden for s in searches)
    if hidden and not opts.json:
        sys.stdout.flush()
        print(f"confctl: {hidden} more in definitions that are overridden "
              f"(--all shows them)", file=sys.stderr)
    return 0 if found else 1


def installed(registry):
    """The applications whose config is on this machine: a default file in
    /etc (or the home directory), or its shadow file in /.etc."""
    from . import shadow as _shadow
    out = []
    for name, app in sorted(registry.apps.items()):
        if not app.files:
            continue
        for cand in app.candidates():
            spath = _shadow.shadow_of(cand)
            if fileio.isfile(cand) or (spath and fileio.isfile(spath)):
                out.append(name)
                break
    return out


def every_app(registry, main, opts, argv):
    """grep without --APP: each installed application's config in turn, as
    confctl --APP grep ... reads it (its includes, the shadow tree over
    /etc).  -> 0 when anything matched, 1 when nothing did, 2 when nothing
    did and a config could not be read."""
    from . import report
    names = installed(registry)
    if not names:
        if not opts.quiet:
            print("confctl: no application's config is on this machine (confctl apps)",
                  file=sys.stderr)
        return 1
    saved = dict(ALL)
    ALL.update(on=True, records=[] if opts.json else None)
    rc, errors = 1, 0
    try:
        for name in names:
            ALL["app"] = name
            code = main([f"--{name}"] + argv)
            if code == 0:
                rc = 0
                if opts.quiet:
                    break
            elif code != 1:
                errors += 1
        if opts.json:
            report.emit(ALL["records"])
    finally:
        ALL.clear()
        ALL.update(saved)
    return 2 if rc and errors else rc
