"""Shell completion: what can follow on a confctl command line, taken from
the config itself.  bash calls `confctl __complete LINE WORD` (see
completion.bash, printed by `confctl --bash-completion`):

    LINE    the command line up to the cursor (COMP_LINE[:COMP_POINT])
    WORD    the word readline completes ($2: after '=' or ':', unquoted)

The answer is a mode line, then one candidate per line.  The mode names
what bash adds itself: 'files' (file names), 'dirs', and 'nospace' when a
candidate is only the start of a path (http.server[example.com].)."""
import argparse
import copy
import os

from .sysfacts import SYS_NAMES
from .core import (Loaded, flatten, index_tree, load_includes, locate_file,
                   node_paths, resolve, setting_path)
from . import fileio
from .fileio import read_text
from .tree import Part, cmd_parts, parse_path

ACTIONS = ("get", "set", "mod", "rm", "list", "grep", "show", "test", "fmt", "edit", "batch", "explain",
           "diff", "lint", "history", "undo", "shadow", "apps")
PATH_ACTIONS = ("get", "set", "mod", "rm", "list", "show", "test", "edit", "explain",
                "history", "undo")
VALUE_OPTS = ("--include", "--indent", "--if", "--unless", "-o", "--output", "--changed-exit",
              "--context", "--before-context", "--after-context", "--color", "--colour",
              "-C", "-A", "-B")
INDENTS = ("2", "4", "8", "tab")
SPECIAL = set(" \t\n'\"\\$`&;|()<>!*?{}#~")
ALWAYS = ("ini", "json", "yaml", "toml")      # --NAME FILE: offered on every machine


def split_line(line):
    """Split like the shell, leniently: -> (words, open quote or None).  The
    last word is the one being completed ('' after a blank)."""
    words, cur, quote, started, i = [], "", None, False, 0
    while i < len(line):
        c = line[i]
        if quote == "'":
            if c == "'":
                quote = None
            else:
                cur += c
        elif quote == '"':
            if c == '"':
                quote = None
            elif c == "\\" and line[i + 1:i + 2] in ('"', "\\", "$", "`"):
                i += 1
                cur += line[i]
            else:
                cur += c
        elif c in " \t\n":
            if started:
                words.append(cur)
                cur, started = "", False
            i += 1
            continue
        elif c in "'\"":
            quote = c
        elif c == "\\" and i + 1 < len(line):
            i += 1
            cur += line[i]
        else:
            cur += c
        started = True
        i += 1
    words.append(cur)
    return words, quote


def boundaries(path):
    """Positions of the dots that separate the segments of a PATH."""
    out, depth, quote, i = [], 0, None, 0
    while i < len(path):
        c = path[i]
        if quote:
            if c == quote:
                quote = None
        elif c in "\"'" and depth:
            quote = c
        elif c == "\\":
            i += 1
        elif c == "[":
            depth += 1
        elif c == "]":
            depth -= 1
        elif c == "." and not depth:
            out.append(i)
        i += 1
    return out


def segments(path, flat=False):
    cuts = boundaries(path)[:1] if flat else boundaries(path)
    return [path[a + 1:b] for a, b in zip([-1] + cuts, cuts + [len(path)])]


def bare(seg):
    """server[example.com][1] -> server"""
    return seg[:seg.index("[")] if "[" in seg[1:] else seg


def flat_segments(paths, cur):
    """INI, ssh: a path is 'section.key' or a top-level 'key', and dots in
    names need no escape: 'PHP.l' -> 'PHP.ldap.max_links', 'P' -> 'PHP.'."""
    out = set()
    for p in paths:
        segs = [x.replace("\\.", ".") for x in segments(p, True)]
        if len(segs) == 2 and cur.startswith(segs[0] + "."):
            full = segs[0] + "." + segs[1]
            if full.startswith(cur):
                out.add(full)
        elif len(segs) == 2:
            if (segs[0] + ".").startswith(cur):
                out.add(segs[0] + ".")
        elif segs[0].startswith(cur):
            out.add(segs[0])
    return out


def next_segments(paths, cur):
    """Complete the segment `cur` ends in, from the paths whose leading
    segments match the ones typed (a bare name matches every block of it):
    'http.se' -> 'http.server.', 'http.server[example.com].', ..."""
    cuts = boundaries(cur)
    head = cur[:cuts[-1] + 1] if cuts else ""
    done, part = segments(head[:-1]) if head else [], cur[len(head):]
    out = set()
    for p in paths:
        segs = segments(p)
        if len(segs) <= len(done) or any(d not in (s, bare(s)) for d, s in zip(done, segs)):
            continue
        seg, more = segs[len(done)], len(segs) > len(done) + 1
        for c in {seg, bare(seg)}:
            if c.startswith(part):
                out.add(head + c + ("." if more else ""))
    return out


class Line:
    """What the words before the cursor say: application, FILE, action, the
    positional words after the action, --include / --no-include."""

    def __init__(self, registry, words):
        self.app = self.file = self.action = None
        self.pos, self.include, self.no_include = [], [], False
        self.bare_app = False               # the last word is --APP, no FILE yet
        i = 0
        while i < len(words):
            w = words[i]
            name = w[2:].split("=", 1)[0] if w.startswith("--") else None
            if w == "--":
                self.pos += words[i + 1:] if self.action else []
                break
            if name in registry.apps:
                self.app, self.file = name, None
                self.bare_app = i == len(words) - 1 and "=" not in w
                if "=" in w:
                    self.file = w.split("=", 1)[1] or None
                elif i + 1 < len(words) and self.is_file(words[i + 1]):
                    self.file = words[i + 1]
                    i += 1
            elif w in VALUE_OPTS:
                if w == "--include" and i + 1 < len(words):
                    self.include.append(words[i + 1])
                i += 1
            elif w.startswith("--include="):
                self.include.append(w.split("=", 1)[1])
            elif w == "--no-include":
                self.no_include = True
            elif w.startswith("-"):
                pass
            elif self.action is None:
                if w in ACTIONS:
                    self.action = w
            else:
                self.pos.append(w)
            i += 1

    def is_file(self, word):
        return (not word.startswith("-") and word not in ACTIONS
                and (self.action is None or os.path.exists(os.path.expanduser(word))))


def load(registry, line, alone=False):
    """-> (format, root of the loaded config) or None; alone=True: the main
    file by itself (main:PATH, systemd: the unit without its drop-ins)."""
    loaded = load_files(registry, line, alone)
    return loaded and loaded[:2]


def load_files(registry, line, alone=False):
    """load(), and the real paths of the files read: (fmt, root, paths)."""
    app = registry.apps[line.app]
    fmt = copy.copy(registry.format_of(app))
    layout = app.layout(line.file)                  # systemd: unit + drop-ins
    extra = []
    if layout is not None:
        path, extra = layout.read[0], [(p, None) for p in layout.read[1:]]
    elif line.file:
        path = locate_file(fmt, app, os.path.expanduser(line.file))
    elif app.files:
        path = app.default_file()
    else:
        return None
    if not fileio.isfile(path):
        return None
    old, data = read_text(path)
    root = fmt.parse(old)
    files = [Loaded(path, data, root, copy.copy(fmt))]
    if line.no_include:
        index_tree(fmt, files)
    else:
        files = load_includes(fmt, files[0], [(x, None) for x in line.include] + extra,
                              dropins=layout is None,
                              main_config=layout is None and app.is_main(path))
    if alone:
        fmt = copy.copy(registry.format_of(app))
        index_tree(fmt, files[:1])
    paths = {os.path.realpath(f.path) for f in files}
    if layout is not None:
        paths.add(os.path.realpath(layout.write))
    return fmt, root, paths


def history_paths(registry, line):
    """undo / history: {setting path: [ids of the changes, newest first]} for
    the settings this config's history changed, removed ones too; and the
    format, for completing the paths segment by segment."""
    from . import history
    from .compare import settings
    loaded = load_files(registry, line)
    if loaded is None:
        return None, {}
    fmt, _, real = loaded

    def view(over):
        saved = fileio.OVERLAY
        fileio.OVERLAY = {fileio._key(p): d for p, d in over.items()}
        try:
            got = load(registry, line)
            return settings(*got) if got else {}
        finally:
            fileio.OVERLAY = saved

    out = {}
    for e in reversed(history.entries()):
        files = [f for f in e["files"] if f["path"] in real]
        if e["app"] != line.app or not files:
            continue
        before = view({f["path"]: history.before_data(e, f) or "" for f in files})
        after = view({f["path"]: history.after_data(e, f) or "" for f in files})
        for k in dict.fromkeys(list(before) + list(after)):
            b, a = before.get(k, (None, None)), after.get(k, (None, None))
            if b[1] != a[1]:
                out.setdefault(a[0] or b[0], []).append(e["id"])
    return fmt, out


def offered_apps(registry):
    """The --NAME completion offers: the applications whose config is on
    this machine (App.present), and the generic formats of ALWAYS.  The
    others still work when typed."""
    out = set()
    for name, app in registry.apps.items():
        try:
            if name in ALWAYS or app.present():
                out.add(f"--{name}")
        except OSError:
            continue
    return out


def file_names(registry, line):
    """FILE names for --APP: those of the application's config files."""
    app = registry.apps[line.app]
    return set(app.file_names(copy.copy(registry.format_of(app))))


def command_paths(fmt, root):
    """Command lines (systemd Exec*): -> (their paths as printed by
    node_paths, the paths of their arguments and values)."""
    raw, out = set(), set()
    for row in flatten(fmt, root, nodes=True):
        if len(row) == 3 and fmt.command(row[1].name):
            raw.add(row[2])
            base = setting_path(row[2])
            out.add(base)
            lines = [n for _, n in resolve(fmt, root, fmt.normalize(parse_path(base), root))]
            for i, n in enumerate(lines):
                pre = f"[{i}]"
                out.add(base + pre)
                for a in cmd_parts(n, pre):
                    out.add(base + a.sfx)
                    out.update(base + v.sfx for v in cmd_parts(a, a.sfx))
    return raw, out


def paths_of(registry, line, cur):
    if cur.startswith("main:"):                     # main:PATH: the main file alone
        return {"main:" + p for p in paths_of_file(registry, line, cur[5:], True)}
    out = paths_of_file(registry, line, cur)
    if cur and "main:".startswith(cur):
        out.add("main:")
    if cur.startswith("sys:"):
        out |= {"sys:" + n for n in SYS_NAMES}      # facts of this machine
    elif cur and "sys:".startswith(cur):
        out.add("sys:")
    return out


def paths_of_file(registry, line, cur, alone=False):
    loaded = load(registry, line, alone) if line.app else None
    if loaded is None:
        return set()
    fmt, root = loaded
    paths = {p for p in node_paths(fmt, root).values()
             if not segments(p, fmt.flat)[-1].startswith("!")}     # mysql !includedir
    raw, cmds = command_paths(fmt, root)
    typed = cur.rsplit(".", 1)[-1].count("[")       # one [..] level at a time; a
    step = cur.endswith("]") or cur in cmds         # whole name or [..] steps in
    paths = (paths - raw) | {p for p in cmds if p.rsplit(".", 1)[-1].count("[") <= typed
                             or (step and p.startswith(cur if cur.endswith("]") else cur + "[")
                                 and p.rsplit(".", 1)[-1].count("[") == typed + 1)}
    return flat_segments(paths, cur) if fmt.flat else next_segments(paths, cur)


def values_of(registry, line, path):
    loaded = load(registry, line) if line.app else None
    if loaded is None:
        return set()
    fmt, root = loaded
    out = set()
    for _, n in resolve(fmt, root, fmt.normalize(parse_path(path), root)):
        if isinstance(n, Part):
            out.add(n.value)
        elif n.kind == "entry":
            out.add(fmt.display(n))
    return out


def candidates(registry, parser, words, cur):
    """-> (modes, candidates) for completing `cur` after `words`."""
    line = Line(registry, words)
    prev = words[-1] if words else None
    opt = cur[2:].split("=", 1)[0] if cur.startswith("--") and "=" in cur else None
    if opt is not None:                                     # --nginx=FILE, --indent=4
        if opt in registry.apps:
            line.app = opt
            return {"files"}, {f"--{opt}={n}" for n in file_names(registry, line)}
        if opt == "include":
            return {"files", "dirs"}, set()
        if opt == "indent":
            return set(), {f"--indent={n}" for n in INDENTS}
        if opt == "output":
            return set(), {"--output=text", "--output=json"}
        if opt in ("if", "unless"):
            cond = cur[len(opt) + 3:]
            return ({"nospace"}, set() if " " in cond else
                    {f"--{opt}={p}" for p in paths_of(registry, line, cond)})
        return set(), set()
    if cur.startswith("-"):
        names = {s for a in parser._actions for s in a.option_strings
                 if s.startswith("--") and a.help != argparse.SUPPRESS}
        names -= {f"--{n}" for n in registry.apps}          # one application only,
        if not line.app:                                    # and one that is here
            names |= offered_apps(registry)
        return set(), {n for n in names if n not in ("--help",)} | {"-i", "-n", "-q"} | (
            {"-l", "-E", "-w", "-v", "-c", "-C", "-A", "-B"} if line.action == "grep" else set())
    if prev == "--include":
        return {"files", "dirs"}, set()
    if prev == "--indent":
        return set(), set(INDENTS)
    if prev in ("-o", "--output"):
        return set(), {"text", "json"}
    if prev in ("--color", "--colour"):
        return set(), {"always", "never", "auto"}
    if prev == "--changed-exit":
        return set(), set()
    if prev in ("--if", "--unless"):                       # a condition: its first path
        return {"nospace"}, set() if " " in cur else paths_of(registry, line, cur)
    if line.bare_app:                               # --mysql <TAB>: FILE or action
        names = file_names(registry, line)
        return {"files"}, names | (set() if line.action else set(ACTIONS) - {"apps"})
    if line.action is None:
        return set(), set(ACTIONS) - {"apps"} if line.app else \
            {"apps", "shadow"} | offered_apps(registry)
    if line.action == "shadow" and not line.pos:
        return set(), {"apply", "status", "list", "enable", "disable"}
    if line.action in ("batch", "diff") and not line.pos:     # batch SCRIPT, diff OTHER
        return {"files"}, {"-"}
    if line.action in ("diff", "grep") and len(line.pos) == 1:  # diff OTHER PATH, grep PAT PATH
        return {"nospace"}, paths_of(registry, line, cur)
    if line.action in ("undo", "history") and len(line.pos) < 2:
        fmt, changed = history_paths(registry, line) if line.app else (None, {})
        if not line.pos:                    # the settings that have a history
            paths = set(changed)
            return {"nospace"}, (flat_segments(paths, cur) if fmt is not None and fmt.flat
                                 else next_segments(paths, cur))
        return set(), {str(i) for i in changed.get(line.pos[0], [])}  # PATH ID
    if line.action in PATH_ACTIONS and (not line.pos or line.action == "test"):
        return {"nospace"}, paths_of(registry, line, cur)
    if line.action in ("set", "mod") and len(line.pos) == 1:
        if cur.startswith("@"):                     # @PATH: another setting's value
            refs = paths_of(registry, line, cur[1:]) | {"main:"}
            return {"nospace"}, {"@" + p for p in refs}
        facts = {"sys:" + n for n in SYS_NAMES} if cur.startswith("sys:") else set()
        return set(), values_of(registry, line, line.pos[0]) | facts
    return set(), set()


def escape(word):
    return "".join("\\" + c if c in SPECIAL else c for c in word)


def complete(registry, parser, argv):
    """confctl __complete LINE [WORD]: print the mode line and candidates."""
    line = argv[0] if argv else ""
    words, quote = split_line(line)
    words, cur = words[1:-1], words[-1]                     # without 'confctl'
    rlword = argv[1] if len(argv) > 1 else cur
    try:
        modes, cands = candidates(registry, parser, words, cur)
    except Exception:                                       # never break the shell
        modes, cands = set(), set()
    cands = sorted(c for c in cands if c.startswith(cur))
    if any(c.endswith((".", "[", "=")) for c in cands):
        modes = modes | {"nospace"}
    pre = cur[:len(cur) - len(rlword)] if rlword and cur.endswith(rlword) else ""
    if pre:                                                 # readline replaces only the
        cands = [c[len(pre):] for c in cands if c.startswith(pre)]   # part after = or :
    print(" ".join(sorted(modes)) or "-")
    for c in cands:
        print(c if quote else escape(c))
    return 0


def bash_script():
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "completion.bash")) as f:
        return f.read()
