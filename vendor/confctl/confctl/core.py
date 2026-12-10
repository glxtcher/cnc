"""The engine: the base class of every format, formatting, includes,
operations (get, set, rm, list), conditions and calculations.  Nothing in
here knows a particular application: that lives in the plugins."""
import copy
import os
import re
import textwrap

from . import fileio
from .conditions import Cond, is_cond
from .fileio import read_text
from .tree import (IMPLICIT, ConfError, CondNotMet, Node, NotFound, Part, cmd_parts, cmd_remove,
                   cmd_set, cmd_slot, cmd_text, commented_key, esc_name, get_part, is_index,
                   parse_path, remove_part, seg_error, seg_groups, seg_part, seg_ups,
                   set_part, set_value, show_cmd, split_comment, unquote)


# ------------------------------------------------------------- base format

class Format:
    """A file format: parse() turns text into a tree of Nodes, render() gives
    the text back.  Everything else has a default; plugins override what
    their format does differently (see plugins/README.md)."""
    ci = True                     # key names case-insensitive?
    keywords = None               # the names the application knows (lower
                                  # case), for typo warnings; None: unknown
    lint_rules = ()               # lint rules of every app in this format, as
                                  # App.lint_rules (OpenSSH: weak ciphers)
    parts = True                  # values split into parts: name[N]
    merges = False                # same-named sections are one (INI, ssh)
    first_wins = False            # ssh: the first value counts, else the last
    lift = False                  # included files are top-level (INI, ssh)
    as_written = False            # set --literal: values in the file's own
                                  # syntax, written as given (see literal())
    inc_base = "file"             # relative includes: from the including
                                  # file's directory, or the main file's
    # set by load_includes(): include node id -> [roots]; drop-in roots
    # after the main file; load order, real parent and file of every node
    inc = tail = seq = owner = src = roots = main_root = file_rank = None

    def include_targets(self, parent, node):
        """-> [(pattern, extensions or None)] when `node` includes files."""
        return None
    root_entries = True           # may keys live outside any section?
    blank_before_section = True   # put an empty line before new sections

    def catch_all(self, node):
        """A block that must stay behind the others (ssh: Host *), so new
        blocks go in front of it."""
        return False
    flat = False                  # INI / ssh: sections are not nested and
                                  # comments above a section sit at the end of
                                  # the previous one
    fmt_indent = False            # fmt: indent the settings inside a section
    fmt_unit = "    "             # fmt: one level of indentation without --indent
    scan_exts = ()                # no include directive in the config: load the
                                  # files with these extensions from the main
                                  # file's directory tree (mysql: .cnf)
    unique_keys = False           # YAML: a key once per block; set --add
                                  # appends to its list (append_item)

    def dropins(self, path):
        """-> [(pattern, extensions or None)]: drop-in files loaded after the
        main file `path` (systemd: unit.d/*.conf)."""
        return []

    def resets(self, name):
        """Is `name` a list setting: its definitions add up in load order and
        an empty one clears what came before (systemd ExecStart=)?"""
        return False

    def command(self, name):
        """Is the value of `name` a command line, indexed by its arguments
        (systemd Exec*)?  See command lines in tree.py."""
        return False

    def commented_setting(self, raw, known=()):
        """A commented-out setting -> (marker, name, value or None, note),
        else None.  See commented_setting()."""
        return None

    def reformat(self, root, unit, align):
        """The whole file in confctl style (the fmt action)."""
        return _fmt_lines(self, root, unit, align)

    def parse(self, text):
        """-> root Node (kind "section", name "") holding the file's nodes.
        Keep every line's text in `raw` (or `text`/`ws`) so render() can give
        an untouched file back byte for byte."""
        raise NotImplementedError

    def render(self, root):
        """-> the file's text; nodes with raw=None were added or changed."""
        raise NotImplementedError

    def eq(self, a, b):
        return a.lower() == b.lower() if self.ci else a == b

    def normalize(self, segs, base=None):
        """Adjust parsed path segments to the format; `base` is the block the
        path starts from (the file's root, or a block for [?EXPR])."""
        return segs

    def matches(self, node, sel):
        if node.kind == "section":
            return unquote(node.args) == sel
        return node.value is not None and unquote(node.value) == sel

    def sel_key(self, node):
        return unquote(node.args)

    def sel_keys(self, node):
        """Candidate names for a block in printed paths, best first."""
        k = self.sel_key(node)
        return [k] if k else []

    def display(self, node):
        return "" if node.value is None else node.value

    def encode(self, value):
        return value

    def encode_setting(self, name, value):
        """The value as written for setting `name` (default: encode(value));
        for formats whose quoting depends on the setting (VCL .host = "x")."""
        return self.encode(value)

    def literal(self, node):
        """The value of a setting as `set --raw` writes it back unchanged
        (the shadow tree copies settings this way); None: as display()
        shows it.  gitlab.rb: '8080' stays a string, 8080 a number."""
        return None

    def literal_key(self, text):
        """A value as literal() gives it, in a form that two equal values
        share ('UTC' and "UTC"; not 'false' and false), for the shadow tree
        to compare; None: compare as display() shows them."""
        return None

    def block_nodes(self, text):
        """set PATH TEXT --text: TEXT, a block as the file writes it (comment
        lines above it allowed), -> [comment..., block] parsed, to go in as
        written.  None: this format cannot (the default)."""
        return None

    def place_block(self, root, parent, pos, nodes, old=None, blank=None):
        """Put the nodes of block_nodes() at `pos` in `parent`, indented
        for that place; `old`: the block they replace (its spacing stays);
        `blank`: (a blank line before it, after it), each None for the
        usual spacing."""
        raise ConfError("--text: this format cannot take a block as text")

    def whole_value(self, node):
        """Is `node`'s value one value without parts (name[N] refused)?
        TOML: inline tables, nested arrays, multi-line strings."""
        return False

    def encode_for(self, node, value):
        """`value` as written in place of setting `node`'s value (default:
        encode_setting); TOML keeps a string a string: version = "2.0"."""
        return self.encode_setting(node.name, value)

    def append_item(self, node, value):
        """set --add on a setting a format with unique_keys already has."""
        raise ConfError(f"'{node.name}' is set already and keys are unique here")

    def path_name(self, name):
        """A key name as written in printed paths: dots escaped (a\\.b) so the
        path reads back as one segment.  YAML resolves dotted names itself."""
        return esc_name(name)

    def new_entry(self, name, value, depth):
        if depth == 0 and not self.root_entries:
            raise ConfError(f"'{name}' must be inside a section (e.g. section.{name})")
        return Node("entry", name, value=value)

    def new_section(self, name, sel, depth):
        if is_index(sel):
            raise NotFound(f"no '{name}' block at index {sel}")
        return Node("section", name, unquote(sel) if sel else "")

    # -- structure keeping hooks
    def place(self, root, parent, pos, node):
        parent.children.insert(pos, node)
        self.style_new(root, parent, node)

    def style_new(self, root, parent, node):
        pass

    def remove(self, root, parent, node, keep_comments):
        """Remove `node`; a block also takes the comment lines directly above
        it (no blank line in between), which describe it."""
        ch = parent.children
        i = next(k for k, c in enumerate(ch) if c is node)
        del ch[i]
        if node.kind != "section" or keep_comments:
            return
        cont, j = parent, i - 1
        if j >= 0 and ch[j].kind == "section" and ch[j].children:
            cont = ch[j]                # INI/ssh: those lines sit in the
            j = len(cont.children) - 1  # previous block
        k = j
        while k >= 0 and cont.children[k].kind == "comment":
            k -= 1
        del cont.children[k + 1:j + 1]
        # INI/ssh: comment lines after a blank line at the block's end
        # describe the next block: they stay
        own = node.children
        m = len(own)
        while m > 0 and own[m - 1].kind == "comment":
            m -= 1
        if m == len(own) or m == 0 or own[m - 1].kind != "blank":
            return
        if cont is parent:
            at = k + 1                  # where the block (and its comments) was
            ch[at:at] = own[m:]
        else:
            if cont.children and cont.children[-1].kind != "blank":
                cont.children.append(Node("blank"))
            cont.children += own[m:]


class LineFormat(Format):
    """Shared by INI and ssh: one setting per line, `raw` keeps each line."""
    indent, sep = "", " = "
    flat = True
    fmt_empty_sep = True          # fmt: 'key =' for an empty value (ssh: 'Key')

    def fmt_header(self, node):
        """fmt: a section's header line."""
        if node.args:
            a = node.args.replace("\\", "\\\\").replace('"', '\\"')
            return f'[{node.name} "{a}"]'
        return f"[{node.name}]"

    def style_new(self, root, parent, node):
        """Copy indentation and separator from an existing entry at the same
        level, so new lines look like the ones around them."""
        if node.kind != "entry" or node.value is None:
            return
        pools = [parent.children]
        pools += [root.children] if parent is root else \
            [s.children for s in root.children if s.kind == "section"]
        tmpl = next((c for pool in pools for c in pool
                     if c.kind == "entry" and c.pre is not None and c is not node), None)
        if tmpl:
            indent = tmpl.pre[:len(tmpl.pre) - len(tmpl.pre.lstrip())]
            sep = tmpl.pre[len(indent) + len(tmpl.name):]
        else:
            indent, sep = ("" if parent is root else self.indent), self.sep
        node.pre, node.post = indent + node.name + sep, ""
        node.raw = node.pre + node.value

    def entry_line(self, line, sep_re):
        body, comment = split_comment(line, self.comments)
        m = re.match(r"(\s*)(" + sep_re + r")(.*?)(\s*)$", body)
        if not m:
            return None
        k = m.group(3)
        n = Node("entry", k, value=m.group(5), raw=line)
        n.pre = m.group(1) + k + m.group(4)
        n.post = m.group(6) + comment
        return n


# ------------------------------------------------------------- formatting
# `confctl fmt` rewrites a file in one consistent, readable style.  Order,
# settings and comments are kept; only layout changes:
#   - one statement per line, indentation of --indent per level
#   - settings that stick together (consecutive lines, no blank line or
#     block in between) have their values aligned one space after the
#     longest name of the group; a setting standing alone gets one space.
#     Commented-out settings ('# autoindex on;') are part of the group.
#     The spacing inside a value is kept as written.  --no-align: always
#     one space.
#   - comments as '# text' (one space after the marker; '#####' rulers
#     stay), commented-out settings too: '# autoindex on;'
#   - inline comments as 'value # text'
#   - at most one blank line in a row, never at the start or end of a block
#   - one blank line around every block / section; comment lines directly
#     above a block stay attached to it (the blank line goes above them)
#   - exactly one newline at the end of the file

def fmt_comment(text):
    m = re.match(r"\s*([#;]+)\s*(.*?)\s*$", text)
    if not m:
        return text.strip()
    marks, body = m.groups()
    return f"{marks} {body}" if body else marks


def norm_comment(text):
    """Comparison key for a comment: its characters without any whitespace,
    so layout changes (# ssl=on -> #ssl = on) pass but lost text does not."""
    return re.sub(r"\s+", "", text)


def fmt_inline(post):
    """Inline comment from an entry's `post` text -> ' # text' or ''."""
    post = (post or "").strip()
    return " " + fmt_comment(post) if post[:1] in ("#", ";") else ""


def commented_setting(fmt, raw, known=()):
    """A commented-out setting -> (marker, name, value or None, note), else
    None; `note` is a trailing comment ('# sendfile on; # why') or "".
    Recognised with or without a space after the marker, so a formatted
    '# name value' is found again on the next run:
      nginx  '# autoindex on;'  '#ip_hash;'  '# a b;  # note'  (ends in ';')
      INI    '# key = value'  ';key=value'  '# skip-name-resolve' (a bare
             name needs '-' or '_', so '# Logging' stays prose)
      ssh    '# Port 22'  (only OpenSSH keywords or names used in the file
             in `known`, so '# Use this host' stays prose)"""
    return fmt.commented_setting(raw, known)


class Lines:
    """Collects output lines; blank-line requests are merged so there is at
    most one in a row and none at the start of a block or of the file."""

    def __init__(self):
        self.out, self.pending, self.fresh = [], False, True

    def blank(self, force=False):
        if self.out and (force or not self.fresh):
            self.pending = True

    def add(self, line):
        if self.pending:
            self.out.append("")
        self.out.append(line.rstrip())
        self.pending = self.fresh = False

    def open_block(self):
        self.fresh, self.pending = True, False

    def close_block(self):
        self.pending = False

    def text(self):
        return "\n".join(self.out) + "\n" if self.out else ""


def align_widths(keys, breaks, align):
    """keys[i]: the name a line aligns on (None: not a setting line).
    breaks[i]: a new group starts at line i.  -> {i: column width}.
    Lines of a group share the longest name's width; a lone line, or
    any line when align is off, just gets its own width (one space)."""
    widths, run = {}, []

    def flush():
        w = max((len(keys[k]) for k in run), default=0)
        for k in run:
            widths[k] = w if align else len(keys[k])
        run.clear()

    for i, key in enumerate(keys):
        if breaks[i]:
            flush()
        if key is not None:
            run.append(i)
    flush()
    return widths


def _comments(node):
    """All comment texts of a tree, normalised, in file order."""
    out = []
    for c in node.children or []:
        if c.kind == "comment":
            out.append(norm_comment(c.raw))
        elif c.kind == "entry" and c.text and "#" in c.text:      # nginx multi-line
            out += [norm_comment(l) for l in c.text.split("\n") if l.strip().startswith("#")]
        if c.post and c.post.strip()[:1] in ("#", ";"):
            out.append(norm_comment(c.post))
        if c.kind == "section":
            out += _comments(c)
    return out


def verify_format(fmt, root, text):
    """Safety net: the formatted text must hold exactly the same settings
    (paths and values, in order) and the same comments as the original."""
    again = fmt.parse(text)
    norm = lambda lines: [" ".join(l.split()) for l in lines]   # value spacing may change
    a, b = norm(flatten(fmt, root)), norm(flatten(fmt, again))
    if a != b:
        diff = next((f"{x!r} -> {y!r}" for x, y in zip(a, b) if x != y), f"{len(a)} vs {len(b)} settings")
        raise ConfError(f"refusing to write: formatting would change a setting ({diff})")
    if sorted(_comments(root)) != sorted(_comments(again)):
        raise ConfError("refusing to write: formatting would lose or change a comment")


def reformat(fmt, root, unit, align):
    return fmt.reformat(root, unit, align)


def _fmt_lines(fmt, root, unit, align):
    """INI, git, systemd and ssh: a flat run of headers, entries, comments."""
    items, blank = [], False                  # [node, in_section, blank_before]
    for top in root.children:
        for node, insec in [(top, False)] + [(c, True) for c in (top.children or [])]:
            if node.kind == "blank":
                blank = True
            else:
                items.append([node, insec, blank, False])   # .., separator
                blank = False
    known = {it[0].name.lower() for it in items if it[0].kind == "entry"}
    csets = {i: commented_setting(fmt, it[0].raw, known) for i, it in enumerate(items)
             if it[0].kind == "comment"}
    for i, (node, *_) in enumerate(items):
        if node.kind == "section":            # prose comments directly above a
            s = i                             # header belong to it: top level,
            while s > 0 and items[s - 1][0].kind == "comment" and not items[s][2] \
                    and not csets.get(s - 1):  # blank line above them
                s -= 1
                items[s][1] = False
            items[s][2] = items[s][3] = True    # also after an empty section
    for i in range(1, len(items)):            # one blank line above every block
        if items[i][0].kind == "comment" and not csets.get(i) and \
                not (items[i - 1][0].kind == "comment" and not csets.get(i - 1)):
            items[i][2] = items[i][3] = True    # of prose comments (also right
                                                # after a [section] / Host line)

    sep = fmt.sep
    indent = unit if fmt.fmt_indent else ""

    def key(i):
        node = items[i][0]
        if node.kind == "entry" and node.value is not None and not node.meta:
            return node.name
        cs = csets.get(i)
        return cs[0] + " " + cs[1] if cs and cs[2] is not None else None

    widths = align_widths(
        [key(i) for i in range(len(items))],
        [it[2] or it[0].kind == "section" or bool(it[0].kind == "entry" and it[0].meta)
         for it in items],
        align and sep != "=")                 # systemd style Key=Value: never padded

    out = Lines()
    for i, (node, insec, blank, sep_line) in enumerate(items):
        if blank:
            out.blank(force=sep_line)
        ind = indent if insec else ""
        w = widths.get(i, 0)
        if node.kind == "comment":
            cs = csets.get(i)
            if cs:
                marks, name, value, _ = cs
                out.add(ind + marks + " " + (name if value is None else
                                             name.ljust(w - len(marks) - 1) + sep + value))
            else:
                out.add(ind + fmt_comment(node.raw))
        elif node.kind == "section":
            if node.meta != IMPLICIT:       # php conf.d: settings before any header
                out.add(fmt.fmt_header(node) + fmt_inline(node.post))
            out.open_block()
        elif node.value is None:
            out.add(ind + node.name + fmt_inline(node.post))
        else:
            first = node.value.split("\n", 1)[0]
            line = node.name.ljust(w) + (sep if first or fmt.fmt_empty_sep else "") + first
            out.add(ind + line.rstrip() + fmt_inline(node.post))
            for cont in node.meta or []:      # continuation lines
                if node.raw is not None and cont.strip() and \
                        node.raw.split("\n", 1)[0].rstrip().endswith("\\"):
                    out.add(cont.rstrip())    # backslash style: keep as written
                else:
                    out.add(ind + unit + cont.strip())
    return out.text()


# --------------------------------------------------------------- includes
# Files pulled in by the config itself (nginx include, ssh Include, MySQL
# !include / !includedir, git [include] path) and drop-in directories
# (systemd unit.d/*.conf, --include DIR|GLOB) are loaded with it.  Each
# file keeps its own tree and is written back only when it changed; PATHs
# see one config: nginx splices an included file in at its include line,
# INI and ssh files add their sections to the top level.  Several files
# matched by a glob or directory load in file-name order.  When a setting
# is defined more than once in sections of the same name, the one loaded
# last counts (ssh: the first, as OpenSSH reads it).

SKIP_FILE = re.compile(r"^\.|~$|\.(bak|orig|old|swp|tmp|dpkg-\w+|rpm\w+|ucf-\w+|"
                       r"save|disabled)$")


class Loaded:
    """One file of the config: path, original data, tree, its own format."""

    def __init__(self, path, data, root, fmt):
        self.path, self.data, self.root, self.fmt = path, data, root, fmt


def include_files(pattern, base, exts=None):
    """Files a pattern names (a file, a glob or a directory), sorted by name."""
    p = os.path.expanduser(pattern)
    if not os.path.isabs(p):
        p = os.path.join(base, p)
    if fileio.isdir(p):
        names = [os.path.join(p, f) for f in fileio.listdir(p)]
    else:
        names = fileio.glob(p)
    names = [f for f in names if fileio.isfile(f)
             and not SKIP_FILE.search(os.path.basename(f))
             and (exts is None or f.endswith(exts))]
    return sorted(names, key=lambda f: (os.path.basename(f), f))


def real_items(root):
    """(parent, node) of every node of one file's tree, in file order."""
    for c in root.children:
        yield root, c
        if c.kind == "section":
            yield from real_items(c)


def load_includes(fmt, main, extra=(), dropins=True, main_config=True):
    """Load the files `main` (a Loaded) includes, recursively, and the
    drop-ins; set up fmt to see them.  main_config: `main` is the app's
    main config, so without include directives its directory tree is
    loaded (fmt.scan_exts).  -> [Loaded], main first."""
    files, seen = [main], {os.path.realpath(main.path)}
    fmt.inc, fmt.tail, fmt.roots, fmt.main_root = {}, [], {id(main.root)}, main.root
    main_dir = os.path.dirname(os.path.abspath(main.path))

    def load(path, depth):
        if depth > 16:
            raise ConfError(f"{path}: includes nested too deeply")
        real = os.path.realpath(path)
        if real in seen:
            return None
        seen.add(real)
        text, data = read_text(path)
        ff = copy.copy(fmt)
        ff.inc = ff.tail = None
        try:
            rec = Loaded(path, data, ff.parse(text), ff)
        except ConfError as e:
            raise ConfError(f"{path}: {e}")
        files.append(rec)
        fmt.roots.add(id(rec.root))
        scan(rec, depth)
        return rec.root

    def scan(rec, depth):
        base = main_dir if fmt.inc_base == "main" else os.path.dirname(os.path.abspath(rec.path))
        for parent, node in real_items(rec.root):
            targets = fmt.include_targets(parent, node)
            if targets:
                roots = [load(f, depth + 1) for pat, exts in targets
                         for f in include_files(pat, base, exts)]
                fmt.inc[id(node)] = [r for r in roots if r is not None]

    scan(main, 0)
    if dropins and main_config and fmt.scan_exts and not fmt.inc:    # no include directive at all
        for f in config_tree(main.path, fmt.scan_exts):
            r = load(f, 1)
            if r is not None:
                fmt.tail.append(r)
    pats = list(extra)
    if dropins:
        pats += fmt.dropins(os.path.abspath(main.path))       # systemd unit.d/*.conf
    for pat, exts in pats:
        for f in include_files(pat, main_dir, exts):
            r = load(f, 1)
            if r is not None:
                fmt.tail.append(r)
    index_tree(fmt, files)
    return files


NO_SCAN_DIRS = {"/", "/etc", "/usr/etc", "/usr/local/etc", "/opt", "/srv", "/var", "/tmp",
                "/root", "/home", "/usr", "/usr/local"}


def config_files(fmt, app):
    """Every file of an application's config as it is used: the default
    files that exist and the files they load (includes, drop-ins, the
    directory of a main config)."""
    out = []
    for main in app.candidates():
        if not os.path.isfile(main):
            continue
        f = copy.copy(fmt)
        try:
            text, data = read_text(main)
            files = load_includes(f, Loaded(main, data, f.parse(text), copy.copy(f)),
                                  main_config=app.is_main(main))
        except (ConfError, OSError):
            continue
        out += [r.path for r in files]
    return out


def locate_file(fmt, app, name, max_depth=4):
    """A FILE that is no path from here (zz-local.cnf): look for it where the
    application keeps its config.  Next to its default files, then among
    the files its config loads, then below the default files' directories
    (not in shared ones such as /etc).  'zz-local' also finds
    'zz-local.cnf'.  -> the path; `name` itself when it is nowhere."""
    if os.path.isabs(name) or os.path.exists(name) or not app.files:
        return name
    found, seen = [], set()

    def add(p):
        if os.path.realpath(p) not in seen:
            seen.add(os.path.realpath(p))
            found.append(p)

    def wanted(p):
        base = os.path.basename(p)
        return p.endswith(os.sep + name) or (
            os.sep not in name and not SKIP_FILE.search(base)
            and os.path.splitext(base)[0] == name)

    dirs = []
    for c in app.candidates():
        d = os.path.dirname(c)
        dirs.append(d)
        if os.path.isfile(os.path.join(d, name)):
            add(os.path.join(d, name))
    if not found:
        for f in config_files(fmt, app):
            if wanted(f):
                add(f)
    if not found:
        home = os.path.realpath(os.path.expanduser("~"))
        for top in dict.fromkeys(dirs):
            real = os.path.realpath(top)
            if not os.path.isdir(top) or real in NO_SCAN_DIRS or top in NO_SCAN_DIRS \
                    or real == home:
                continue
            for d, subdirs, names in os.walk(top):
                depth = 0 if d == top else os.path.relpath(d, top).count(os.sep) + 1
                subdirs[:] = sorted(s for s in subdirs if not s.startswith(".")) \
                    if depth < max_depth else []
                for n in sorted(names):
                    if wanted(os.path.join(d, n)):
                        add(os.path.join(d, n))
    if len(found) > 1:
        raise ConfError(f"'{name}' is more than one file: " + ", ".join(found) +
                        "; give its path")
    return found[0] if found else name


def config_tree(path, exts, max_depth=4):
    """The config files (names ending in one of `exts`) in the directory of
    `path` and below it, in file-name order; backups and hidden directories
    left out.  None in shared directories (/etc, $HOME, ...), where that
    would pull in unrelated files."""
    path = os.path.abspath(path)
    top = os.path.dirname(path)
    real = os.path.realpath(top)
    if not exts or real in NO_SCAN_DIRS or top in NO_SCAN_DIRS \
            or real == os.path.realpath(os.path.expanduser("~")):
        return []
    found = []
    for d, subdirs, names in os.walk(top):
        depth = 0 if d == top else os.path.relpath(d, top).count(os.sep) + 1
        subdirs[:] = [s for s in subdirs if not s.startswith(".")] if depth < max_depth else []
        found += [os.path.join(d, n) for n in names
                  if n.endswith(tuple(exts)) and not SKIP_FILE.search(n)]
    return sorted(found, key=lambda f: (os.path.basename(f), f))


def index_tree(fmt, files):
    """Load order (fmt.seq), real parent (fmt.owner) and file (fmt.src) of
    every node."""
    fmt.owner, fmt.src, fmt.seq = {}, {}, {}
    fmt.file_rank = {rec.path: i for i, rec in enumerate(files)}
    if files and fmt.main_root is None:
        fmt.main_root = files[0].root
    for rec in files:
        for parent, node in real_items(rec.root):
            fmt.owner[id(node)], fmt.src[id(node)] = parent, rec.path

    def number(node):
        for c in kids(fmt, node):
            fmt.seq.setdefault(id(c), len(fmt.seq))
            if c.kind == "section":
                number(c)

    if files:
        number(files[0].root)


def kids(fmt, node):
    """The children of a block as the config sees them: an include line is
    followed by what it includes (INI / ssh: at the top level)."""
    if not fmt.inc and not fmt.tail:
        return node.children
    out = []

    def splice(c):
        for r in fmt.inc.get(id(c), ()):
            out.extend(kids(fmt, r))

    is_root = id(node) in fmt.roots
    if fmt.lift and not is_root:
        return node.children
    for c in node.children:
        out.append(c)
        splice(c)
        if fmt.lift and c.kind == "section":
            for cc in c.children:
                splice(cc)
    if node is fmt.main_root:
        for r in fmt.tail:
            out.extend(kids(fmt, r))
    return out


def real_parent(fmt, parent, node):
    """The block `node` really lives in (it may come from an included file)."""
    node = node.entry if isinstance(node, Part) else node
    if fmt.owner and id(node) in fmt.owner:
        return fmt.owner[id(node)]
    return parent


def source(fmt, node):
    node = node.entry if isinstance(node, Part) else node
    return (fmt.src or {}).get(id(node), "")


def shown(path):
    """A file name for messages: relative when below the current directory."""
    rel = os.path.relpath(path)
    return path if rel.startswith("..") else rel


def load_rank(fmt, node):
    """How late a definition counts.  The file loaded last wins, and in a
    file the later line (main file first, then the included files in the
    order they load); ssh: only the reading position, of which the first
    counts."""
    node = node.entry if isinstance(node, Part) else node
    order = fmt.seq or {}
    pos = order.get(id(node), len(order) + 1)
    if fmt.first_wins:
        return pos
    ranks = fmt.file_rank or {}
    return ranks.get((fmt.src or {}).get(id(node)), len(ranks)), pos


def _merge_key(fmt, node):
    return (node.name.lower() if fmt.ci else node.name, unquote(node.args))


def effective(fmt, hits):
    """Where a setting is defined in several sections of the same name (an
    included file, a repeated [section]), keep the definition that counts:
    the one loaded last (ssh: first).  Repeated values within one section
    stay (git multivars, ssh IdentityFile, ...)."""
    if not fmt.merges:
        return hits
    if len(hits) < 2 and not any(n.kind == "entry" and not isinstance(n, Part)
                                 and fmt.resets(n.name) for _, n in hits):
        return hits

    def key(hit):
        p, n = hit
        n = n.entry if isinstance(n, Part) else n
        if n.kind != "entry":
            return None
        pk = _merge_key(fmt, p) if p is not None and p.kind == "section" and p.name else None
        return pk, n.name.lower() if fmt.ci else n.name

    groups = {}
    for h in hits:
        groups.setdefault(key(h), []).append(h)
    keep = set()
    for k, hs in groups.items():
        if k is None:
            keep.update(id(h) for h in hs)
            continue
        if not isinstance(hs[0][1], Part) and fmt.resets(hs[0][1].name):
            keep.update(id(h) for h in after_reset(fmt, hs))
            continue
        win = (min if fmt.first_wins else max)(hs, key=lambda h: load_rank(fmt, h[1]))
        home = real_parent(fmt, *win)
        keep.update(id(h) for h in hs if real_parent(fmt, *h) is home)
    return [h for h in hits if id(h) in keep]


# ------------------------------------------------------------- operations

def ups_ok(fmt, parent, ups):
    """Back-links: name[sel][?A][?B] - A must hold for the block the match is
    in (`parent`), B for the block around that, and so on."""
    if not ups:
        return True
    top = fmt.main_root if fmt.main_root is not None else parent
    chain = block_chain(fmt, top, parent) if parent is not top else []
    outward = list(reversed(chain)) + [top]
    if parent is not top and (not chain or chain[-1] is not parent):
        outward = [parent]                   # not below the top: no ancestors known
    return len(outward) >= len(ups) and all(
        Cond(fmt, expr)(outward[k]) for k, expr in enumerate(ups))


def find(fmt, parent, name, sel, kind=None, ups=()):
    if ups and not ups_ok(fmt, parent, ups):
        return []
    cands = [c for c in kids(fmt, parent)
             if c.is_item and fmt.eq(c.name, name) and (kind is None or c.kind == kind)]
    if sel is None:
        return cands
    if is_cond(sel):
        cond = Cond(fmt, sel[1:])
        return [c for c in cands if cond(c)]
    if is_index(sel):
        i = int(sel)
        return [cands[i]] if -len(cands) <= i < len(cands) else []
    return [c for c in cands if fmt.matches(c, sel)]


def part_target(fmt, parent, seg, add=False):
    """For the last path segment: -> (entries, part index) when it picks a
    part of a value, else None.  name[sel][N] always does; name[N] does
    when the block has exactly one item of that name and it is a setting."""
    if not fmt.parts:
        if seg_part(seg) is not None:
            raise ConfError("this format has no value parts; arrays are repeated names")
        return None
    name, sel = seg[0], seg[1]
    out = None
    if seg_part(seg) is not None:
        out = find(fmt, parent, name, sel, "entry", seg_ups(seg)), seg_part(seg)
    elif is_index(sel) and not add:
        same = [c for c in kids(fmt, parent) if c.is_item and fmt.eq(c.name, name)]
        if len(same) == 1 and same[0].kind == "entry":
            out = (same if ups_ok(fmt, parent, seg_ups(seg)) else []), int(sel)
    if out is not None and any(fmt.whole_value(e) for e in out[0]):
        raise ConfError(f"'{name}' is one value (a table, a nested list or text over "
                        "several lines): get or set it as a whole")
    return out


def check_double_index(fmt, parents, seg):
    """name[N][M] is only for settings repeated in a block; when the name
    occurs once per block, its parts are name[M]."""
    if seg_part(seg) is not None and is_index(seg[1]) and fmt.parts:
        counts = [sum(1 for c in kids(fmt, p) if c.is_item and fmt.eq(c.name, seg[0]))
                  for p in parents]
        if counts and max(counts) == 1:
            raise ConfError(f"'{seg[0]}' occurs once per block, so its parts are "
                            f"{seg[0]}[{seg_part(seg)}]; {seg[0]}[{seg[1]}][{seg_part(seg)}] is only "
                            "for a setting repeated in its block")


def nth(items, k):
    return [items[k]] if k is not None and -len(items) <= k < len(items) else []


def resolve(fmt, root, segs, anchor=(), every=False):
    """-> list of (parent, node); a part of a value is a Part node.
    `anchor` (blocks from the top, see block_chain) keeps the leading
    segments that name those same blocks without a selector inside them:
    with anchor [http, server#2], 'http.server.listen' is server #2's."""
    hits = [(None, root)]
    for i, seg in enumerate(segs):
        name, sel = seg[0], seg[1]
        last = i == len(segs) - 1
        if last and fmt.command(name) and (not every or seg_groups(seg)):
            return command_hits(fmt, [n for _, n in hits if n.kind == "section"], seg)
        if seg_error(seg):
            raise ConfError(seg_error(seg))
        if (i < len(anchor) and len(seg) == 2 and sel is None
                and fmt.eq(name, anchor[i].name)):
            hits = [(anchor[i - 1] if i else root, anchor[i])]
            continue
        anchor = ()
        if last:
            check_double_index(fmt, [n for _, n in hits], seg)
        nxt = []
        for _, n in hits:
            pt = part_target(fmt, n, seg) if last else None
            if pt is not None and not pt[0] and seg_part(seg) is not None:
                pt = None                   # no such setting: N-th matching block?
            if pt is None:
                found = find(fmt, n, name, sel, None if last else "section", seg_ups(seg))
                if seg_part(seg) is not None:
                    found = nth([m for m in found if m.kind == "section"], seg_part(seg))
                nxt += [(n, m) for m in found]
            else:
                nxt += [(n, p) for e in pt[0] for p in [get_part(e, pt[1])] if p is not None]
        hits = nxt
    return hits if every else effective(fmt, hits)


def after_reset(fmt, hits):
    """List settings: the definitions after the last empty one, in load order."""
    out = []
    for h in sorted(hits, key=lambda h: load_rank(fmt, h[1])):
        out = out + [h] if (h[1].value or "").strip() else []
    return out


def command_lines(fmt, parents, name):
    """(parent, entry) of the lines of command setting `name` that count."""
    seen, out = set(), []
    for p in parents:
        for c in kids(fmt, p):
            if c.kind == "entry" and fmt.eq(c.name, name) and id(c) not in seen:
                seen.add(id(c))
                out.append((p, c))
    return after_reset(fmt, out) if fmt.resets(name) else out


def _pick(fmt, items, sel):
    """items: [(parent, node, selector)]; sel: N, ?EXPR or a value."""
    if is_index(sel):
        return nth(items, int(sel))
    if is_cond(sel):
        cond = Cond(fmt, sel[1:])
        return [it for it in items if cond(it[1])]
    want = unquote(sel)
    return [it for it in items if show_cmd(cmd_text(it[1])) == want]


def command_hits(fmt, parents, seg, slot=False):
    """A command setting (systemd Exec*):  NAME  the lines that count;
    NAME[L] a line, NAME[L][A] an argument of it, NAME[L][A][V] one
    comma-separated value of that.  Lines are counted among those that
    count (an empty 'ExecStart=' is none), so NAME[0][A] is the same part
    however many lines there are.  Each [..] is an index, [?EXPR] (@ is the
    line, argument or value) or a value.  slot=True: an index one past the
    last argument or value is the place to append one."""
    name, groups = seg[0], list(seg_groups(seg))
    lines = command_lines(fmt, parents, name)
    if not groups or not lines:
        return lines if not groups else []
    levels = ["line", "arg", "value"]
    if len(groups) > len(levels):
        raise ConfError(f"'{name}' is a command line: {name}[LINE][ARG][VALUE], "
                        f"not {len(groups)} [..]")
    cur = [(p, n, "") for p, n in lines]
    for k, (g, level) in enumerate(zip(groups, levels)):
        if level == "line":
            cur = _pick(fmt, [(p, n, f"[{i}]") for i, (p, n) in enumerate(lines)], g)
            continue
        nxt = []
        for p, n, pre in cur:
            parts = cmd_parts(n, pre)
            got = _pick(fmt, [(p, x, x.sfx) for x in parts], g)
            if not got and slot and k == len(groups) - 1 and is_index(g) \
                    and int(g) == len(parts):
                x = cmd_slot(n, pre)
                got = [(p, x, x.sfx)]
            nxt += got
        cur = nxt
    return [(p, n) for p, n, _ in cur]


def line_index(fmt, root, entry, path=None):
    """The [LINE] of a command setting's line among the lines that count,
    or None.  path: the setting's path (default: as node_paths names it)."""
    path = setting_path(path or node_paths(fmt, root).get(id(entry), entry.name))
    lines = [n for _, n in resolve(fmt, root, fmt.normalize(parse_path(path), root))]
    return next((i for i, n in enumerate(lines) if n is entry), None)


def seg_text(seg):
    """A parsed path segment written out again."""
    groups = seg_groups(seg) if len(seg) > 4 else (
        ((seg[1],) if seg[1] is not None else ()) + tuple("?" + u for u in seg_ups(seg))
        + ((str(seg_part(seg)),) if seg_part(seg) is not None else ()))
    return esc_name(seg[0]) + "".join(f"[{g}]" for g in groups)


def _cmd_seg(name, groups):
    groups = tuple(groups)
    if not groups:
        return (name, None)
    return (name, groups[0]) if len(groups) == 1 else (name, groups[0], None, (), groups, None)


def explain_missing(fmt, root, path):
    """Why PATH finds nothing: the first step that comes up empty, and what
    is there instead -> a sentence, or None."""
    try:
        segs = fmt.normalize(parse_path(path), root)
        for i, seg in enumerate(segs):
            name, head = seg[0], segs[:i]
            where = ".".join(seg_text(s) for s in head) or "the top level"
            if not resolve(fmt, root, head + [(name, None)], every=True):
                return f"there is no '{name}' in {where}"
            if resolve(fmt, root, segs[:i + 1], every=True):
                continue
            groups = seg_groups(seg)
            if fmt.command(name) and i == len(segs) - 1 and groups:
                levels = ("line", "argument", "value")
                for k in range(1, len(groups) + 1):
                    if resolve(fmt, root, head + [_cmd_seg(name, groups[:k])]):
                        continue
                    above = head + [_cmd_seg(name, groups[:k - 1])]
                    have = [n for _, n in resolve(fmt, root, above)]
                    text = ".".join(seg_text(s) for s in above)
                    shown = "; ".join(show_cmd(cmd_text(n)) for n in have[:3])
                    if len(shown) > 100:
                        shown = shown[:97] + "..."
                    if k == 3 and not shown:
                        return f"{text} has no value (a flag)"
                    return (f"{text} has no {levels[k - 1]} [{groups[k - 1]}]"
                            + (f"; it is: {shown}" if shown else ""))
            return f"no '{name}' in {where} matches {seg_text(seg)[len(esc_name(name)):]}"
    except ConfError:
        return None
    return None


def part_order(hits):
    """Hits with the parts of a command line from the last to the first, so
    a change does not move the parts still to come."""
    def chain(n):
        out = []
        while isinstance(n, Part):
            out.insert(0, n.index)
            n = n.base
        return out
    if not any(isinstance(n, Part) and n.level for _, n in hits):
        return hits
    return sorted(hits, key=lambda h: chain(h[1]), reverse=True)


def insert(fmt, root, parent, node):
    """Put a new node where it belongs: next to settings of the same name,
    right below a commented-out default ('#Port 22'), else after the last
    setting of the block; new blocks go to the end."""
    ch = parent.children
    end = len(ch)
    while end > 0 and ch[end - 1].kind == "blank":
        end -= 1
    if node.kind == "entry":
        same = [i for i, c in enumerate(ch) if c.kind == "entry" and fmt.eq(c.name, node.name)]
        first_sec = next((i for i, c in enumerate(ch) if c.kind == "section"), None)
        entries = [i for i, c in enumerate(ch) if c.kind == "entry"
                   and (first_sec is None or i < first_sec)]
        hint = next((i for i, c in enumerate(ch) if commented_key(fmt, c, node.name)), None)
        if same:
            pos = same[-1] + 1
        elif hint is not None:
            pos = hint + 1
        elif entries:
            pos = entries[-1] + 1
        elif first_sec is not None:
            pos = first_sec
        else:
            pos = end
            j = end                         # comment lines after a blank line
            while j > 0 and ch[j - 1].kind == "comment":
                j -= 1                      # describe the next block
            if j < end and j > 0 and ch[j - 1].kind == "blank":
                pos = j - 1
        while pos < len(ch) and ch[pos].kind == "comment" and ch[pos].ws \
                and "\n" not in ch[pos].ws:
            pos += 1                        # stay behind an inline comment
    else:
        last = ch[end - 1] if end > 0 else None
        while last is not None and last.kind == "section" and last.children:
            last = last.children[-1]
        tail = end
        while tail > 0 and ch[tail - 1].kind == "section" and fmt.catch_all(ch[tail - 1]):
            tail -= 1
        if tail < end:                      # in front of the catch-all block(s)
            fmt.place(root, parent, tail, node)
            if tail > 0 and ch[tail - 1].kind == "section":
                prev = ch[tail - 1].children
                k = len(prev)               # its comment lines stay above it
                while k > 0 and prev[k - 1].kind == "comment":
                    k -= 1
                moved, prev[k:] = prev[k:], []
            else:
                moved = []
            node.children += [Node("blank")] + moved
            return
        if fmt.blank_before_section and last is not None and last.kind != "blank":
            ch.insert(end, Node("blank"))
            end += 1
        pos = end
    fmt.place(root, parent, pos, node)


def collapse(fmt, sections, last=None, every=False):
    """INI / ssh: sections of the same name (and argument) are one section;
    set works in the one holding the setting that counts, else in the last
    (ssh: first) of them.  `last` is the setting's path segment: with a
    selector (key[?EXPR], key[value]) only sections holding a matching value
    count, and every=True (--all) keeps all of those."""
    groups = {}
    for sec in sections:
        groups.setdefault(_merge_key(fmt, sec), []).append(sec)
    out = []
    rank = lambda sec: load_rank(fmt, sec)
    pick = min if fmt.first_wins else max
    for g in groups.values():
        if len(g) == 1:
            out.append(g[0])
            continue
        if last is None:
            has = []
        elif last[1] is not None or seg_ups(last):
            has = [sec for sec in g if find(fmt, sec, last[0], last[1], "entry", seg_ups(last))]
            if has and every:
                out.extend(has)
                continue
        else:
            has = [sec for sec in g if any(
                c.kind == "entry" and fmt.eq(c.name, last[0]) for c in sec.children)]
        out.append(pick(has or g, key=rank))
    return out


def ensure(fmt, root, segs, opts, last=None):
    parents = [root]
    for depth, seg in enumerate(segs):
        name, sel = seg[0], seg[1]
        if seg_error(seg):
            raise ConfError(seg_error(seg))
        nxt = []
        for p in parents:
            found = find(fmt, p, name, sel, "section", seg_ups(seg))
            nxt += found if seg_part(seg) is None else nth(found, seg_part(seg))
        if fmt.merges and len(nxt) > 1:
            nxt = collapse(fmt, nxt, last if depth == len(segs) - 1 else None,
                           getattr(opts, "all", False))
        if not nxt:
            if is_cond(sel) or seg_ups(seg) or seg_part(seg) is not None:
                raise NotFound(f"no '{name}' block matches [{sel}]"
                               + "".join(f"[?{u}]" for u in seg_ups(seg)))
            for p in parents:
                n = fmt.new_section(name, sel, depth)
                insert(fmt, root, p, n)
                nxt.append(n)
        parents = nxt
    if getattr(opts, "gate", None):
        parents = [p for p in parents if gate_ok(fmt, root, opts, p)]
        if not parents:
            raise CondNotMet("condition not met")
    if len(parents) > 1 and not opts.all:
        raise ConfError(f"path matches {len(parents)} blocks; narrow it with [selector]/[N] "
                        "or pass --all")
    return parents


def block_chain(fmt, root, node):
    """The blocks from the top down to `node` (itself included when it is a
    block; a part counts as its setting), as the config sees them."""
    node = node.entry if isinstance(node, Part) else node
    path = []

    def walk(n):
        for c in kids(fmt, n):
            if c is node:
                path.append(c)
                return True
            if c.kind == "section":
                path.append(c)
                if walk(c):
                    return True
                path.pop()
        return False

    walk(root)
    return [b for b in path if b.kind == "section"]


def gate_ok(fmt, root, opts, node):
    """--if / --unless for one target.  Condition paths that walk the same
    blocks as the target (same names, no selector) stay inside the target's
    blocks: set http.server.server_name[1] x --if 'http.server.listen =~ ssl'
    changes only the servers that listen on ssl."""
    chain = block_chain(fmt, root, node) if node is not root else []
    return all(cond(root, chain) == want for cond, want in opts.gate)


def all_names(fmt, root, kind):
    """Every name of `kind` (entry or section) anywhere in the config."""
    out, stack = set(), [root]
    while stack:
        n = stack.pop()
        for c in kids(fmt, n):
            if c.kind == kind and c.name:
                out.add(c.name)
            if c.kind == "section":
                stack.append(c)
    return out


def first_new(fmt, root, segs):
    """The first segment of a set path that the config does not have yet:
    (name, kind), or None when every name is there."""
    parents = [root]
    for i, seg in enumerate(segs):
        kind = "entry" if i == len(segs) - 1 else "section"
        found = [c for p in parents for c in kids(fmt, p)
                 if c.kind == kind and fmt.eq(c.name, seg[0])]
        if not found:
            return seg[0], kind
        parents = [c for c in found if c.kind == "section"]
    return None


def edit_distance(a, b):
    """Edits (insert, delete, change, swap two neighbours) from a to b."""
    prev2, prev = None, list(range(len(b) + 1))
    for i, ca in enumerate(a, 1):
        cur = [i] + [0] * len(b)
        for j, cb in enumerate(b, 1):
            cur[j] = min(prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (ca != cb))
            if i > 1 and j > 1 and ca == b[j - 2] and a[i - 2] == cb:
                cur[j] = min(cur[j], prev2[j - 2] + 1)
        prev2, prev = prev, cur
    return prev[-1]


def similar(a, b):
    """Does one name look like a typo of the other: one edit in a short
    name, two in one of 9 letters or more, or only the case differs?  Names
    of 3 letters or less, and names that differ only in their numbers
    (web01, web02, name2), do not."""
    a, b = a.lower(), b.lower()
    if a == b:
        return True
    if min(len(a), len(b)) <= 3 or re.sub(r"\d+", "", a) == re.sub(r"\d+", "", b):
        return False
    return edit_distance(a, b) <= (2 if min(len(a), len(b)) >= 9 else 1)


def vet_new_name(fmt, root, segs, opts):
    """set creating a name the config does not have anywhere: warn when it
    looks like a typo of a name it has (or the application knows), or the
    application does not know it; --strict refuses, --new means it."""
    if getattr(opts, "new", False):
        return
    new = first_new(fmt, root, segs)
    if new is None:
        return
    name, kind = new
    if any(fmt.eq(n, name) for n in all_names(fmt, root, kind)):
        return                              # used elsewhere in the config
    known = fmt.keywords if kind == "entry" else None
    if known and name.lower() in known:
        return
    pool = sorted(all_names(fmt, root, kind)) + sorted(known or ())
    close = next((n for n in pool if similar(n, name)), None)
    what = "setting" if kind == "entry" else "block"
    msg = f"'{name}' is a new {what}: the config has none of that name"
    if known:
        msg += " and it is no keyword the application knows"
    if close:
        msg += f"; did you mean '{close}'?"
    if getattr(opts, "strict", False):
        raise ConfError(msg + " (--strict: nothing changed; --new adds it)")
    if close or known:
        warn = getattr(opts, "warn", None)
        if warn:
            warn(msg + " (--new: it is meant)")


def literal_key(text, string, unquote):
    """Format.literal_key for a format whose literals are code with quoted
    strings (Ruby, TOML): each string as its text in one kind of quotes,
    blanks and # comments outside strings dropped."""
    import json
    out, pos, n = [], 0, len(text)
    while pos < n:
        ch = text[pos]
        m = string.match(text, pos) if ch in "'\"" else None
        if m:
            out.append(json.dumps(unquote(m.group(0))))
            pos = m.end()
        elif ch == "#":
            while pos < n and text[pos] != "\n":
                pos += 1
        else:
            if not ch.isspace():
                out.append(ch)
            pos += 1
    return "".join(out)


def do_set(fmt, root, path, value, opts):
    fmt.as_written = bool(getattr(opts, "literal", False))
    segs = fmt.normalize(parse_path(path), root)
    if getattr(opts, "text", False):
        set_block_text(fmt, root, segs, path, value, opts)
        return
    if not seg_groups(segs[-1]) or not fmt.command(segs[-1][0]):
        vet_new_name(fmt, root, segs, opts)
    if value is None:                       # only make sure the block exists
        name = segs[-1][0]
        for _, p in resolve(fmt, root, segs[:-1]):
            if not isinstance(p, Part) and find(fmt, p, name, None, "entry"):
                raise ConfError(f"'{path}' is a setting, not a block: give it a VALUE")
        try:
            ensure(fmt, root, segs, opts)
        except NotFound:
            raise
        except ConfError as e:
            raise ConfError(f"{e}: '{path}' is no block, give it a VALUE") from None
        return
    name, sel = segs[-1][0], segs[-1][1]
    if fmt.command(name) and seg_groups(segs[-1]):
        # a part of a command line: its lines may be in any section of that
        # name (a unit and its drop-ins), so every one is looked at
        parents = [n for _, n in resolve(fmt, root, segs[:-1], every=True)
                   if n.kind == "section"] if len(segs) > 1 else [root]
        if getattr(opts, "gate", None):
            parents = [p for p in parents if gate_ok(fmt, root, opts, p)]
            if not parents:
                raise CondNotMet("condition not met")
        set_command(fmt, root, parents, segs, path, value, opts)
        return
    parents = ensure(fmt, root, segs[:-1], opts, segs[-1])
    if seg_error(segs[-1]):
        raise ConfError(seg_error(segs[-1]))
    check_double_index(fmt, parents, segs[-1])
    encoded = fmt.encode_setting(name, value)
    for p in parents:
        pt = part_target(fmt, p, segs[-1], opts.add)
        if pt is not None:                  # name[N] / name[sel][N]: a part
            entries, idx = pt
            if not entries:
                raise NotFound(f"no value '{name}[{sel}]'")
            if len(entries) > 1 and not opts.all:
                raise ConfError(f"'{path}' matches {len(entries)} values; pick one with "
                                "[N] or pass --all")
            for e in entries:
                set_part(e, idx, value)
            continue
        existing = find(fmt, p, name, sel, "entry", seg_ups(segs[-1]))
        if fmt.resets(name) and sel is None:     # 'ExecStart=' clears: not a value
            existing = [e for _, e in after_reset(fmt, [(p, e) for e in existing])]
        if fmt.merges and len(existing) > 1:      # the definition that counts
            existing = [e for _, e in effective(fmt, [(p, e) for e in existing])]
        if opts.add and existing and fmt.unique_keys:      # YAML: append to the list
            for e in existing:
                fmt.append_item(e, value)
            continue
        if opts.add or not existing:
            if not opts.add and (is_index(sel) or is_cond(sel) or seg_ups(segs[-1])):
                raise NotFound(f"no value '{name}[{sel}]'")
            insert(fmt, root, p, new_keyed_entry(fmt, name, sel, value, encoded, len(segs) - 1))
            continue
        if len(existing) > 1 and not opts.all:
            raise ConfError(f"'{path}' has {len(existing)} values; pick one with [N], "
                            "replace each with --all, or append with --add")
        for e in existing:
            set_value(e, fmt.encode_for(e, value))


def set_block_text(fmt, root, segs, path, text, opts):
    """set PATH TEXT --text: the block PATH names becomes TEXT, as written:
    added where a new block goes, or in place of the block that is there."""
    name, sel = segs[-1][0], segs[-1][1]
    nodes = fmt.block_nodes(text)
    if nodes is None:
        raise ConfError("--text: this format cannot take a block as text")
    blocks = [n for n in nodes if n.kind == "section"]
    if len(blocks) != 1 or nodes[-1] is not blocks[0] or \
            any(n.kind not in ("comment", "blank") for n in nodes[:-1]):
        raise ConfError("--text: TEXT must be one block, comment lines above it allowed")
    block = blocks[0]
    if not fmt.eq(block.name, name) or (sel is not None and not is_index(sel)
                                        and not fmt.matches(block, sel)):
        raise ConfError(f"--text: the block in TEXT is no '{path}'")
    parents = ensure(fmt, root, segs[:-1], opts)
    for p in parents:
        there = find(fmt, p, name, sel, "section", seg_ups(segs[-1]))
        if len(there) > 1:
            raise ConfError(f"'{path}' matches {len(there)} blocks; narrow it with [selector]")
        mine = copy.deepcopy(nodes) if len(parents) > 1 else nodes
        if there:                           # in its place: what was above it
            home = real_parent(fmt, p, there[0])   # goes too when TEXT brings comments
            idx = next(i for i, c in enumerate(home.children) if c is there[0])
            before = {id(c) for c in home.children[:idx]}
            fmt.remove(root, home, there[0], len(nodes) == 1)
            pos = sum(1 for c in home.children if id(c) in before)
            fmt.place_block(root, home, pos, mine, there[0])
        else:
            pos, blank = sibling_pos(fmt, root, p, opts)
            if pos is None:
                pos = block_pos(fmt, p)
            fmt.place_block(root, p, pos, mine, blank=blank)


def sibling_pos(fmt, root, parent, opts):
    """--after/--before SIBLING: where in `parent` the new block goes, and
    its spacing (--spacing) -> (position, (blank line before, after)), or
    (None, None) when there is no such sibling: then where a new block
    goes.  After SIBLING: past its inline comments; before it: above the
    comment lines right above it."""
    after, before = getattr(opts, "after", None), getattr(opts, "before", None)
    spacing = getattr(opts, "spacing", None) or "--"
    if not re.fullmatch(r"[01-]{2}", spacing):
        raise ConfError("--spacing: two of 1, 0 or - (a blank line before, after)")
    blank = tuple(None if x == "-" else x == "1" for x in spacing)
    if not (after or before):
        return None, None
    ch = parent.children
    try:
        hits = resolve(fmt, root, fmt.normalize(parse_path(after or before), root))
    except ConfError:
        return None, None
    mine = {id(n) for _, n in hits if not isinstance(n, Part)}
    at = [i for i, c in enumerate(ch) if id(c) in mine]
    if not at:
        return None, None
    if after:
        pos = at[-1] + 1
        while pos < len(ch) and ch[pos].kind == "comment" and "\n" not in ch[pos].ws:
            pos += 1                            # its inline comment
        return pos, blank
    pos = at[0]
    while pos > 0 and ch[pos - 1].kind == "comment" and "\n\n" not in ch[pos].ws \
            and ("\n" in ch[pos - 1].ws or pos - 1 == 0):
        pos -= 1                                # the comment lines above it
    return pos, blank


def reindent_blocks(fmt, root, path):
    """fmt PATH: each block PATH names put back in its place as its own text,
    as set --text does: indented by its nesting, everything else (spacing
    of values, comments, the rest of the file) as written."""
    if type(fmt).block_nodes is Format.block_nodes:
        raise ConfError("fmt PATH: this format formats a whole file only (fmt without PATH)")
    blocks = [(p, n) for p, n in resolve(fmt, root, fmt.normalize(parse_path(path), root))
              if not isinstance(n, Part) and n.kind == "section" and n is not root]
    if not blocks:
        raise NotFound(f"fmt: '{path}' names no block")
    for p, block in blocks:
        tmp = Node("section")
        own = copy.deepcopy(block)
        own.ws = own.ws.rsplit("\n", 1)[-1]        # its own indentation, for dedent
        tmp.children, tmp.close = [own], ""
        nodes = fmt.block_nodes(textwrap.dedent(fmt.render(tmp)))
        home = real_parent(fmt, p, block)
        idx = next(i for i, c in enumerate(home.children) if c is block)
        before = {id(c) for c in home.children[:idx]}
        fmt.remove(root, home, block, True)
        pos = sum(1 for c in home.children if id(c) in before)
        fmt.place_block(root, home, pos, nodes, block)


def block_pos(fmt, parent):
    """Where a new block goes in `parent`: after the last statement, in
    front of a catch-all block (ssh: Host *)."""
    ch = parent.children
    end = len(ch)
    while end > 0 and ch[end - 1].kind == "blank":
        end -= 1
    while end > 0 and ch[end - 1].kind == "section" and fmt.catch_all(ch[end - 1]):
        end -= 1
    return end


def new_keyed_entry(fmt, name, sel, value, encoded, depth):
    """A new setting for name[sel]: when the value does not hold the word sel
    picks it by, that word goes in front (server[web4] '10.0.0.4:80' writes
    'server web4 10.0.0.4:80'), so the path finds the new line."""
    node = fmt.new_entry(name, encoded, depth)
    if sel is None or is_index(sel) or is_cond(sel) or fmt.matches(node, sel):
        return node
    keyed = fmt.new_entry(name, fmt.encode_setting(name, f"{unquote(sel)} {value}"), depth)
    return keyed if fmt.matches(keyed, sel) else node


def set_command(fmt, root, parents, segs, path, value, opts):
    """set on a command line: a line, an argument or a value of one is
    replaced; an index one past the last appends one; --add puts the new
    one right after the one the path picks."""
    hits = command_hits(fmt, parents, segs[-1], slot=True)
    groups = seg_groups(segs[-1])
    if not hits and len(groups) == 1 and is_index(groups[0]):
        lines = command_lines(fmt, parents, segs[-1][0])
        if int(groups[0]) == len(lines):            # NAME[count]: a new line
            if lines:
                hits, opts.add = [lines[-1]], True
            else:
                home = parents[-1]
                insert(fmt, root, home, fmt.new_entry(segs[-1][0], value, len(segs) - 1))
                return
    if not hits:
        raise NotFound(f"'{path}' not found")
    if len(hits) > 1 and not opts.all:
        raise ConfError(f"'{path}' matches {len(hits)} parts; narrow it or pass --all")
    for parent, node in part_order(hits):
        if isinstance(node, Part):
            cmd_set(node, value, after=opts.add and node.value is not None)
        elif opts.add:
            home = real_parent(fmt, parent, node)
            pos = next(i for i, c in enumerate(home.children) if c is node) + 1
            fmt.place(root, home, pos, fmt.new_entry(node.name, value, len(segs) - 1))
        else:
            set_value(node, value)


def do_rm(fmt, root, path, opts):
    """Removes every definition: also those an included file overrides."""
    hits = resolve(fmt, root, fmt.normalize(parse_path(path), root), every=True)
    if not hits:
        raise NotFound(f"'{path}' not found")
    if getattr(opts, "gate", None):
        hits = [(p, n) for p, n in hits if gate_ok(fmt, root, opts, n)]
        if not hits:
            raise CondNotMet("condition not met")
    homes = {}                              # one definition per section / file
    for parent, node in hits:
        home = id(real_parent(fmt, parent, node)) if fmt.merges else 0
        homes[home] = homes.get(home, 0) + 1
    if max(homes.values()) > 1 and not opts.all:
        raise ConfError(f"'{path}' matches {len(hits)} items; narrow it or pass --all")
    for parent, node in part_order(hits):
        home = real_parent(fmt, parent, node)
        if isinstance(node, Part) and node.level:
            cmd_remove(node)
        elif isinstance(node, Part):
            remove_part(fmt, root, home, node, opts.keep_comments)
        else:
            fmt.remove(root, home, node, opts.keep_comments)


def child_paths(fmt, node, prefix=""):
    """Yield (child, path) for the blocks and settings directly in `node`.
    Each path selects exactly that child: a block is named by its argument
    (Host pattern, location, server_name, subsection) when that is unique
    among its siblings, else by that and its position among the blocks
    sharing it (server[example.com][1]), else by its position [N]."""
    items = [c for c in kids(fmt, node) if c.is_item]
    name = (lambda c: c.name.lower()) if fmt.ci else (lambda c: c.name)

    def key(c):                 # INI / ssh: same-named sections are one, and
        if not fmt.merges:      # a setting repeats only within its section
            return name(c)
        if c.kind == "section":
            return name(c), "section"
        return name(c), id(real_parent(fmt, node, c))

    def ident(c):
        return _merge_key(fmt, c) if fmt.merges and c.kind == "section" else id(c)

    counts, seen, idents = {}, {}, {}
    for c in items:
        if ident(c) not in idents.setdefault(key(c), set()):
            idents[key(c)].add(ident(c))
            counts[key(c)] = counts.get(key(c), 0) + 1
    done = {}
    for c in items:
        if ident(c) in done:
            idx = done[ident(c)]
        else:
            idx = seen.get(key(c), 0)
            seen[key(c)] = idx + 1
            if fmt.merges and c.kind == "section":
                done[ident(c)] = idx
        seg = fmt.path_name(c.name)
        if c.kind == "section":
            sk = next((k for k in fmt.sel_keys(c)
                       if k and "]" not in k and not k.startswith("?") and
                       len({ident(x) for x in items
                            if key(x) == key(c) and fmt.matches(x, k)}) == 1),
                      None)
            keys = [k for k in fmt.sel_keys(c) if k and "]" not in k and not k.startswith("?")]
            if sk:
                seg += f'["{sk}"]' if is_index(sk) else f"[{sk}]"
            elif keys:                      # shared name: server[example.com][1]
                k = keys[0]
                same = []
                for x in items:
                    if key(x) == key(c) and fmt.matches(x, k) and ident(x) not in same:
                        same.append(ident(x))
                if ident(c) in same:
                    seg += (f'["{k}"]' if is_index(k) else f"[{k}]") + f"[{same.index(ident(c))}]"
                elif counts[key(c)] > 1:     # its name does not select it: position
                    seg += f"[{idx}]"
            elif counts[key(c)] > 1:
                seg += f"[{idx}]"
        elif counts[key(c)] > 1:
            seg += f"[{idx}]"
        yield c, prefix + seg


def node_paths(fmt, node, prefix=""):
    """{id(node): path} for every block and setting below `node`."""
    out = {}
    for c, path in child_paths(fmt, node, prefix):
        out[id(c)] = path
        if c.kind == "section":
            out.update(node_paths(fmt, c, path + "."))
    return out


def one_line(value):
    """A value continued over several lines (a '\\' at the end, or indented
    lines: pip, my.cnf) as one line, for list and lint: one setting per line.
    The words are the same, so the line can be pasted into set."""
    if not value or "\n" not in value:
        return value
    parts = [p.strip() for p in value.split("\n")]
    parts = [p[:-1].rstrip() if p.endswith("\\") else p for p in parts]
    return " ".join(p for p in parts if p)


def flatten(fmt, node, prefix="", keep=None, inside=True, nodes=False):
    """Yield 'path = value' lines.  With `keep` (a set of node ids) only lines
    at or below those nodes are produced, but with their full real path.
    nodes=True yields (line, node[, path]) instead."""
    for c, path in child_paths(fmt, node, prefix):
        here = inside or (keep is not None and id(c) in keep)
        if c.kind == "section":
            if any(x.is_item for x in kids(fmt, c)):
                yield from flatten(fmt, c, path + ".", keep, here, nodes)
            elif here:
                yield (f"{path} {{}}", c) if nodes else f"{path} {{}}"
        elif here:
            line = f"{path} = {one_line(fmt.display(c))}"
            yield (line, c, path) if nodes else line


def list_lines(fmt, root, keep=None, inside=True, every=False, paths=False):
    """(line, node) for list: where a setting is defined in several
    same-named sections, only the one that counts (every=True: all).
    paths=True: (line, node, the setting's path or None)."""
    rows = list(flatten(fmt, root, keep=keep, inside=inside, nodes=True))
    cut = (lambda r: (r[0], r[1], r[2] if len(r) > 2 else None)) if paths else (lambda r: r[:2])
    if every or not fmt.merges:
        return [cut(r) for r in rows]
    rows = list_settings(fmt, rows)
    rank = lambda r: load_rank(fmt, r[1])
    best = {}
    for r in rows:
        if len(r) == 3:
            cur = best.get(r[2])
            if cur is None or (rank(r) < rank(cur) if fmt.first_wins else rank(r) > rank(cur)):
                best[r[2]] = r
    out, shown = [], set()
    for r in rows:
        if len(r) == 2:
            if r[0] not in shown:
                shown.add(r[0])
                out.append(cut(r))
        elif best[r[2]] is r:
            out.append(cut(r))
    return out


def setting_path(path):
    """'Service.ExecStart[1]' -> 'Service.ExecStart'."""
    return re.sub(r"\[-?\d+\]$", "", path)


def list_settings(fmt, rows):
    """List settings (systemd ExecStart): only the lines after the last
    empty one count; they are numbered among themselves (NAME when there is
    one, NAME[0], NAME[1], ... when there are several)."""
    groups = {}
    for r in rows:
        if len(r) == 3 and r[1].kind == "entry" and fmt.resets(r[1].name):
            groups.setdefault(setting_path(r[2]), []).append(r)
    if not groups:
        return rows
    shown = {}
    for key, rs in groups.items():
        kept = [h[1] for h in after_reset(fmt, [(None, r[1]) for r in rs])]
        for i, n in enumerate(kept):
            one = len(kept) == 1 and not fmt.command(n.name)    # Exec*: always [LINE]
            shown[id(n)] = key if one else f"{key}[{i}]"
    out = []
    for r in rows:
        if len(r) == 3 and id(r[1]) in shown:
            out.append((f"{shown[id(r[1])]} = {fmt.display(r[1])}", r[1]))
        elif not (len(r) == 3 and r[1].kind == "entry" and fmt.resets(r[1].name)):
            out.append(r)
    return out


def _comment_run(items, end):
    """Start of the run of comment nodes ending just before index `end`."""
    i = end
    while i > 0 and items[i - 1].kind == "comment":
        i -= 1
    return i


def leading_comments(fmt, parent, node):
    """The comment lines directly above a block (no blank line between),
    which describe it.  INI / ssh keep them at the end of the previous
    section; nginx as siblings."""
    if parent is None or node.kind != "section":
        return []
    ch = parent.children
    i = next((k for k, c in enumerate(ch) if c is node), None)
    if i is None:
        return []
    if not fmt.flat:                    # nginx: siblings in front of the block
        run = []
        for c in reversed(ch[:i]):
            nxt = run[0] if run else node
            if c.kind != "comment" or nxt.ws.count("\n") != 1 or \
                    ("\n" not in c.ws and c is not ch[0]):
                break
            run.insert(0, c)
        return run
    if i > 0 and ch[i - 1].kind == "section":
        prev = ch[i - 1].children
        return prev[_comment_run(prev, len(prev)):]
    return ch[_comment_run(ch, i):i]


def without_next_comments(fmt, parent, node):
    """INI / ssh: a section without the comment lines at its end that sit
    directly above the next section (they belong to that one)."""
    if parent is None or node.kind != "section" or not fmt.flat:
        return node
    ch = parent.children
    i = next((k for k, c in enumerate(ch) if c is node), None)
    if i is None or i + 1 >= len(ch) or ch[i + 1].kind != "section":
        return node
    cut = _comment_run(node.children, len(node.children))
    if cut == len(node.children):
        return node
    part = copy.copy(node)
    part.children = node.children[:cut]
    return part


def render_part(fmt, node, parent=None):
    """A block as text, with the comment lines directly above it and
    without those that belong to the next block."""
    tmp = Node("section")
    tmp.children = leading_comments(fmt, parent, node) + \
        [without_next_comments(fmt, parent, node)]
    return textwrap.dedent(fmt.render(tmp).strip("\n"))
