"""The shadow tree: /.etc mirrors /etc, and what a shadow file says wins.

    /etc/nginx/nginx.conf       the real file (package default, hand edits, ...)
    /.etc/nginx/nginx.conf      only what must be true, in nginx's own format

A shadow file names settings, and each one is set in the real file where it
counts: its comments, other settings and layout stay.  A setting that
occurs several times is replaced as a whole.  {{ }} in a shadow file is
filled in before the file is read:

    worker_connections {{ sys:nproc * 1024 }};   a value, worked out here
    autoindex {{ rm }};                          remove this setting
    ssl_protocols {{ rm [0] }};                  remove its first argument
    keepalive_timeout {{ set [1] 30 }};          set its second argument
    gzip_types {{ add text/css }};               append an argument once
    location /old { {{ rm }} }                   a line of its own: the block

The commands take the selectors and options of the command line ({{ rm
[?@ =~ ssl] }}, {{ set [0] 0 --if 'sys:mem.installed < 4G' }}) and act on
the setting or block they stand in.  A file is applied as one batch:
one diff, one check by the application, one entry in the history.

CONFCTL_SHADOW and CONFCTL_ETC move the two trees (tests, chroots)."""
import contextlib
import copy
import fnmatch
import io
import os
import re
import shlex
import sys

from . import fileio
from . import services as _services
from .calc import CALC_ASSIGN, Calc, calc_tokens
from .core import (SKIP_FILE, Loaded, index_tree, list_lines, load_includes, node_paths,
                   resolve, setting_path)
from .fileio import read_text
from .sysfacts import SYS_PREFIX, system_fact
from .tree import ConfError, Part, get_parts, parse_path, unquote

COMMANDS = ("rm", "set", "add", "mod")
HEADER = re.compile(r"^\s*(?:#|;|//)\s*confctl:\s*--([\w-]+)\s*$")
TEMPLATE = re.compile(r"\{\{(.*?)\}\}", re.S)
MARK = "CONFCTLCMD"                         # a command's place, while the file is read
MARKS = re.compile(MARK + r"(\d+)X")
VALUE_OPTS = ("--if", "--unless")
INDEX = re.compile(r"(\[-?\d+\])+")


def shadow_root():
    return os.environ.get("CONFCTL_SHADOW") or "/.etc"


def etc_root():
    return os.environ.get("CONFCTL_ETC") or "/etc"


def real_of(shadow_path):
    """/.etc/nginx/nginx.conf -> /etc/nginx/nginx.conf"""
    rel = os.path.relpath(os.path.abspath(shadow_path), shadow_root())
    return os.path.join(etc_root(), rel)


def shadow_of(real_path):
    """/etc/nginx/nginx.conf -> /.etc/nginx/nginx.conf, or None (not in /etc)."""
    rel = os.path.relpath(os.path.abspath(real_path), etc_root())
    if rel.startswith(".."):
        return None
    return os.path.join(shadow_root(), rel)


in_etc = fileio.in_etc


def shadow_files():
    """Every shadow file, in path order (hidden files and backups left out)."""
    top = shadow_root()
    out = []
    for d, subdirs, names in os.walk(top):
        subdirs[:] = sorted(s for s in subdirs if not s.startswith("."))
        out += [os.path.join(d, n) for n in sorted(names) if not SKIP_FILE.search(n)]
    if fileio.OVERLAY:                      # made by the change going on, not written yet
        have = {os.path.realpath(p) for p in out}
        out += sorted(k for k in fileio.OVERLAY if k not in have and under(k, top))
    return out


# ------------------------------------------------------- which application

def header_app(text):
    """'# confctl: --ini' on the first line names the application."""
    first = text.split("\n", 1)[0]
    m = HEADER.match(first)
    return m.group(1) if m else None


def config_files(registry, app):
    """The real paths of the files of an application's default config."""
    fmt = copy.copy(registry.format_of(app))
    for cand in app.candidates():
        path = in_etc(cand)
        if not fileio.isfile(path):
            continue
        root = fmt.parse(read_text(path)[0])
        try:
            files = load_includes(fmt, Loaded(path, "", root, copy.copy(fmt)),
                                  main_config=app.is_main(path))
        except ConfError:
            files = []
        return {os.path.realpath(f.path) for f in files} | {os.path.realpath(path)}
    return set()


def app_for(registry, real, text):
    """The application a real file belongs to: the header's, else the one
    whose default files name it, else the one whose config includes it (or
    would, for a file the shadow brings: conf.d/new.conf)."""
    name = header_app(text)
    if name is not None:
        if name not in registry.apps:
            raise ConfError(f"'--{name}' in the first line: no such application "
                            "(confctl apps)")
        return registry.apps[name]
    for _, app in sorted(registry.apps.items()):
        if app.owns(real):
            return app
    apps = [a for _, a in sorted(registry.apps.items()) if a.files]
    for app in apps:
        if any(fnmatch.fnmatch(real, in_etc(os.path.expanduser(p))) for p in app.files):
            return app
    real_r = os.path.realpath(real)
    saved = fileio.OVERLAY
    if not fileio.exists(real):             # not there yet: as an empty file
        fileio.OVERLAY = dict(saved or {})
        fileio.OVERLAY[fileio._key(real)] = ""
    try:
        for app in apps:
            if real_r in config_files(registry, app):
                return app
    finally:
        fileio.OVERLAY = saved
    raise ConfError("no application reads this file (no config names or includes it): "
                    "name one in the first line of the shadow file, e.g. '# confctl: --ini'")


# ------------------------------------------------------------- templates

def _value(expr, fmt, root):
    """{{ EXPR }}: a calculation, a fact of this machine or another setting."""
    calc = Calc(fmt, root, expr)
    if calc.has_assign():
        raise ConfError(f"{{{{ {expr} }}}}: +=, -=, *=, /= would change the value again on "
                        "each apply; give the value: {{ set [0] 'sys:nproc * 2' }}")
    if calc.is_calc():
        return calc.value()
    if expr.startswith(SYS_PREFIX):
        return system_fact(expr)
    if root is not None:
        hits = resolve(fmt, root, fmt.normalize(parse_path(expr), root))
        if hits:
            n = hits[0][1]
            return n.value if isinstance(n, Part) else fmt.display(n)
    raise ConfError(f"{{{{ {expr} }}}}: not a command ({', '.join(COMMANDS)}), a "
                    "calculation, a sys: fact or a setting of the real file")


def render(text, json_like, fmt=None, root=None):
    """Fill in the {{ }} of a shadow file -> (text to read, {n: words}).  A
    command becomes a mark: in place of a value, or as a comment on a line
    of its own (that block's command)."""
    cmds, out, pos = {}, [], 0
    for m in TEMPLATE.finditer(text):
        inner = m.group(1).strip()
        try:
            words = shlex.split(inner)
        except ValueError as e:
            raise ConfError(f"{{{{ {inner} }}}}: {e}")
        start = text.rfind("\n", 0, m.start()) + 1
        end = text.find("\n", m.end())
        line = text[start:len(text) if end < 0 else end]
        out.append(text[pos:m.start()])
        if words and words[0] in COMMANDS:
            n = len(cmds)
            cmds[n] = words
            mark = f"{MARK}{n}X"
            if line.strip() == m.group(0):              # a line of its own
                if json_like:
                    raise ConfError(f"{{{{ {inner} }}}}: JSON has no lines of their own; "
                                    'write it as the value: "key": {{ rm }}')
                out.append(f"# {mark}")
            elif json_like and text[m.start() - 1:m.start()] != '"':
                out.append(f'"{mark}"')
            else:
                out.append(mark)
        else:
            out.append(_value(inner, fmt, root))
        pos = m.end()
    out.append(text[pos:])
    return "".join(out), cmds


# ------------------------------------------------------------ the merge

def _split(words):
    """A command's words -> (positional words, options)."""
    from .args import open_brackets
    pos, opts, i = [], [], 0
    while i < len(words):
        w = words[i]
        if w.startswith("[") and open_brackets(w):     # [?@ =~ ssl]: split by the shell rules
            while open_brackets(w) and i + 1 < len(words):
                i += 1
                w += " " + words[i]
            pos.append(w)
            i += 1
            continue
        if w in VALUE_OPTS and i + 1 < len(words):
            opts += words[i:i + 2]
            i += 2
            continue
        (opts if w.startswith("--") else pos).append(w)
        i += 1
    return pos, opts


def _join(base, rel):
    if not rel:
        return base
    if rel.startswith("["):
        return base + rel
    return f"{base}.{rel}" if base else rel


def _lit(fmt):
    """['--literal'] for a format whose values _set_value gives in its own
    syntax (gitlab.rb Ruby, TOML): set writes them as they are."""
    from .core import Format
    return ["--literal"] if type(fmt).literal is not Format.literal else []


def _set_value(fmt, node):
    """The value of a shadow setting as set takes it, keeping its type."""
    if getattr(fmt, "name", "") == "json" or type(fmt).__name__ == "Json":
        return node.value                   # JSON text: "8080" stays a string
    literal = fmt.literal(node)
    if literal is not None:                 # gitlab.rb: Ruby literals
        return literal
    if node.args in ("flow", "block"):      # a YAML list: written as a flow list
        items = [unquote(x.strip()) for x in node.value.split(",")] if node.value else []
        return "[" + ", ".join(x if re.fullmatch(r"[\w./:@-]+", x) and ":" not in x
                               else '"' + x.replace('"', '\\"') + '"' for x in items) + "]"
    return fmt.display(node)


class Plan:
    """What one shadow file asks of its real file: batch lines."""

    def __init__(self, registry, shadow_path, real=None):
        self.shadow = shadow_path
        self.real = real or real_of(shadow_path)
        text = read_text(shadow_path)[0]
        self.app = app_for(registry, self.real, text)
        pristine = registry.format_of(self.app)
        self.rfmt = copy.copy(pristine)
        exists = fileio.isfile(self.real)
        self.rroot = self.rfmt.parse(read_text(self.real)[0] if exists else "")
        # each shadow file mirrors one real file: that file alone, not what it includes
        index_tree(self.rfmt, [Loaded(self.real, "", self.rroot, copy.copy(self.rfmt))])
        json_like = type(pristine).__name__ == "Json"
        if header_app(text):                    # JSON has no comments: the header goes
            text = text.split("\n", 1)[1] if "\n" in text else ""
        if json_like and not text.strip():
            text = "{}"
        rendered, self.cmds = render(text, json_like, self.rfmt, self.rroot)
        self.state = load_state().get(os.path.realpath(self.real), {})
        self.index_rms = []                     # (rm target, its setting): see _command
        self.sfmt = copy.copy(pristine)
        try:
            self.sroot = self.sfmt.parse(rendered)
        except ConfError as e:
            raise ConfError(f"{shadow_path}: {e}")
        index_tree(self.sfmt, [Loaded(shadow_path, "", self.sroot, copy.copy(self.sfmt))])
        self.lines = self._lines()

    def real_hits(self, path):
        try:
            return resolve(self.rfmt, self.rroot,
                           self.rfmt.normalize(parse_path(path), self.rroot))
        except ConfError:
            return []

    def _command(self, base, words, block):
        """{{ CMD ... }} at `base` (a setting, or a block for a line of its own)."""
        cmd, (pos, opts) = words[0], _split(words[1:])
        where = f"{{{{ {shlex.join(words)} }}}} at {base or 'the top'}"
        if cmd == "rm":
            if len(pos) > 1:
                raise ConfError(f"{where}: rm takes one [selector] or name")
            target = _join(base, pos[0] if pos else "")
            if not target:
                raise ConfError(f"{where}: the whole file cannot be removed")
            if pos and INDEX.fullmatch(pos[0]):     # by position: once, not on each apply
                self.index_rms.append((target, base))
                if target in self.state and \
                        self.state[target] == setting_text(self.rfmt, self.rroot, base):
                    return []
            return [["rm", target, "--all"] + opts] if self.real_hits(target) else []
        if cmd in ("set", "mod"):
            if not pos:
                raise ConfError(f"{where}: {cmd} needs a VALUE")
            rel, value = (pos[0], pos[1:]) if len(pos) > 1 else ("", pos)
            if value and any(t in CALC_ASSIGN for t in calc_tokens(" ".join(value))):
                raise ConfError(f"{where}: +=, -=, *=, /= would change the value again on "
                                "each apply; give the new value")
            return [["set", _join(base, rel)] + value + opts]
        if cmd == "add":
            if len(pos) != 1 or block:
                raise ConfError(f"{where}: add takes one VALUE, in place of a setting's value")
            hits = [n for _, n in self.real_hits(base) if not isinstance(n, Part)]
            if not hits:
                return [["set", base, pos[0]] + opts]
            if pos[0] in [p.value for p in get_parts(hits[0])]:
                return []                       # there already: added once
            return [["set", f"{base}[{len(get_parts(hits[0]))}]", pos[0]] + opts]
        raise ConfError(f"{where}: unknown command")

    def _new_blocks(self, paths):
        """The blocks of the shadow file that the real file does not have:
        -> ({id of every node in them}, [set PATH TEXT --text lines]).  Such
        a block goes in as written, its comments and blank lines with it,
        when the format can (nginx) and no {{ command }} is in it."""
        from .core import Format
        fmt, skip, out = self.sfmt, set(), []
        if type(fmt).block_nodes is Format.block_nodes:
            return skip, out

        def ids(n):
            yield id(n)
            for c in n.children or []:
                yield from ids(c)

        def walk(node):
            ch = node.children or []
            for i, c in enumerate(ch):
                if c.kind != "section":
                    continue
                path = paths.get(id(c), c.name)
                sel = re.search(r"\[([^\]]*)\]$", path)
                text = self._block_text(ch, i)
                if (sel and re.fullmatch(r"-?\d+", sel.group(1))) or MARKS.search(text) \
                        or self.real_hits(path):
                    walk(c)
                    continue
                skip.update(ids(c))
                out.append(["set", path, text, "--text", "--new"] + self._anchor(ch, i, paths))
                self._placed.add(id(c))

        self._placed = set()
        walk(self.sroot)
        return skip, out

    def _anchor(self, siblings, i, paths):
        """Where the new block siblings[i] goes in the real file, as in the
        shadow file: --after the setting or block before it there (one the
        real file has, or a new block put in before it), else --before the
        one after it; --spacing: the blank lines around it in the shadow
        file.  [] when neither is in the real file: where a new block goes."""
        def usable(c):
            if c.kind not in ("entry", "section") or id(c) not in paths:
                return None
            path = paths[id(c)]
            if c.kind == "entry":
                if MARKS.search(c.value or ""):         # {{ rm }} and the like
                    return None
                path = setting_path(path)
            elif re.search(r"\[-?\d+\]$", path):      # by position: maybe another
                return None
            return path if id(c) in self._placed or self.real_hits(path) else None

        k = i                                           # its comment lines
        while k > 0 and siblings[k - 1].kind == "comment" and "\n\n" not in siblings[k].ws \
                and "\n" in siblings[k - 1].ws + "\n":
            k -= 1
        nxt = next((c for c in siblings[i + 1:] if "\n" in c.ws), None)
        gap = lambda c: "-" if c is None else "1" if "\n\n" in c.ws else "0"
        spacing = ["--spacing", gap(siblings[k] if k else None) + gap(nxt)]
        for j in range(k - 1, -1, -1):
            path = usable(siblings[j])
            if path:
                return ["--after", path] + spacing
        for j in range(i + 1, len(siblings)):
            path = usable(siblings[j])
            if path:
                return ["--before", path] + spacing
        return []

    def _block_text(self, siblings, i):
        """A block of the shadow file as written, with the comment lines
        right above it (no blank line between)."""
        from .tree import Node
        k = i
        while k > 0 and siblings[k - 1].kind == "comment" and "\n\n" not in siblings[k].ws \
                and "\n" in siblings[k - 1].ws + "\n":
            k -= 1
        tmp = Node("section")
        tmp.children = [copy.deepcopy(n) for n in siblings[k:i + 1]]
        first = tmp.children[0]
        first.ws = first.ws.rsplit("\n", 1)[-1]        # its own indentation, for dedent
        tmp.close = ""
        return self.sfmt.render(tmp)

    def _lines(self):
        fmt, root = self.sfmt, self.sroot
        paths = node_paths(fmt, root)
        lines, removed, blocks_with_cmds = [], set(), set()
        copied, block_lines = self._new_blocks(paths)

        def walk(node, base):
            for c in node.children or []:
                if c.kind == "comment" and MARKS.search(c.raw or ""):
                    n = int(MARKS.search(c.raw).group(1))
                    new = self._command(base, self.cmds[n], True)
                    blocks_with_cmds.add(base)
                    if self.cmds[n][0] == "rm" and len(self.cmds[n]) == 1:
                        removed.add(base)
                    lines.extend(new)
                elif c.kind == "section" and id(c) not in copied:
                    walk(c, paths.get(id(c), c.name))

        walk(root, "")
        settings = {}
        for row in list_lines(fmt, root, every=True, paths=True):
            line, node, path = row
            if id(node) in copied:                      # goes in as written
                continue
            if path is None:                            # an empty block
                bpath = line[:-3]
                if bpath not in blocks_with_cmds:
                    settings.setdefault(bpath, None)
                continue
            m = MARKS.search(node.value or "") if node.kind == "entry" else None
            if m:
                words = self.cmds[int(m.group(1))]
                target = setting_path(path)
                if words[0] == "rm" and len(words) == 1:
                    removed.add(target)
                lines.extend(self._command(target, words, False))
                continue
            settings.setdefault(setting_path(path), []).append(_set_value(fmt, node))
        out = []
        for path, values in settings.items():
            if path in removed:
                raise ConfError(f"'{path}' is both set and removed")
            if any(path.startswith(r + ".") for r in removed if r):
                continue                # in a block {{ rm }} removes: it only names the block
            out += self._set_lines(path, values)
        return block_lines + out + lines

    def _set_lines(self, path, values):
        hits = [n for _, n in self.real_hits(path) if not isinstance(n, Part)]
        if values is None:                              # an empty block: it must exist
            return [] if hits else [["set", path]]
        fmt = self.rfmt
        if _lit(fmt):                   # gitlab.rb, TOML: 'false' is no false
            have = [fmt.literal_key(fmt.literal(n)) for n in hits if n.kind == "entry"]
            want = [fmt.literal_key(v) for v in values]
        else:
            norm = lambda v: " ".join(unquote(v).split())
            have = [norm(fmt.display(n)) for n in hits if n.kind == "entry"]
            want = [norm(fmt.display(_probe(fmt, v))) for v in values]
        if have == want:
            return []
        if len(values) == 1 and len(hits) <= 1:
            return [["set", path, values[0], "--raw"] + _lit(self.rfmt)]
        out = [["rm", path, "--all"]] if hits else []
        for k, v in enumerate(values):
            out.append(["set", path, v, "--raw"] + _lit(self.rfmt) + (["--add"] if k else []))
        return out

    def script(self):
        return "".join(shlex.join(w) + "\n" for w in self.lines)


def _probe(fmt, value):
    """A setting node holding `value` as set would write it (for comparing)."""
    from .tree import Node
    n = Node("entry", "x", value=fmt.encode_setting("x", value))
    return n


# ----------------------------------------------------------- the actions

def plans(registry, app=None):
    """A Plan for each shadow file (of one application), or errors."""
    out, errors = [], []
    for path in shadow_files():
        if app is not None:                 # another application's file: not read
            try:
                if app_for(registry, real_of(path), read_text(path)[0]).name != app:
                    continue
            except (ConfError, OSError, ValueError):
                continue
        try:
            plan = Plan(registry, path)
        except (ConfError, OSError, ValueError) as e:
            e = str(e)
            errors.append(e if e.startswith(path) else f"{path}: {e}")
            continue
        if app is None or plan.app.name == app:
            out.append(plan)
    return out, errors


def run_plan(main, plan, opts, quiet=False):
    """The plan as a batch on its real file -> (exit code, output)."""
    from . import batch as _batch
    from . import history
    argv = [f"--{plan.app.name}", plan.real, "batch", "-", "--changed-exit", "3",
            "--no-include"]
    if opts.in_place is not None and not opts.dry_run:
        argv.append("-i" + (opts.in_place or ""))
    if opts.quiet or quiet:
        argv.append("-q")
    if getattr(opts, "validate", None) == "no":
        argv.append("--no-validate")
    if plan.index_rms:                      # what it will leave, for the state
        _simulate(main, [plan])
    old_stdin, old_ctx, old_flag = sys.stdin, history.CONTEXT, _batch.SHADOW
    sys.stdin = io.StringIO(plan.script())
    history.CONTEXT = (opts.argv, None, None)
    _batch.SHADOW = True
    out = io.StringIO()
    try:
        with contextlib.redirect_stdout(out) if quiet else contextlib.nullcontext():
            rc = main(argv)
    finally:
        sys.stdin, history.CONTEXT, _batch.SHADOW = old_stdin, old_ctx, old_flag
    return rc, out.getvalue()


def run(registry, main, opts, shown):
    """confctl [--APP] shadow apply|status|list"""
    sub = opts.path or "status"
    if sub not in ("apply", "status", "list", "enable", "disable"):
        raise ConfError(f"shadow {sub}: use shadow apply, status, list, enable or disable")
    if sub in ("enable", "disable"):
        return enable(opts, shown) if sub == "enable" else disable(opts, shown)
    if not os.path.isdir(shadow_root()):
        if not opts.quiet:
            print(f"confctl: there is no shadow tree yet ({shadow_root()}); "
                  "confctl --APP edit starts one", file=sys.stderr)
        return 0
    todo, errors = plans(registry, opts.app)
    for e in errors:
        print(f"confctl: {e}", file=sys.stderr)
    if sub == "list":
        for p in todo:
            line = f"{shown(p.shadow)} -> {shown(p.real)}  (--{p.app.name})"
            print(line)
        return 2 if errors else 0
    if sub == "status":
        drift = drifted(main, todo, opts, errors)
        if opts.json:
            from . import report
            report.emit({"drift": [p.real for p in drift],
                         "in_step": [p.real for p in todo if p not in drift]})
        elif not opts.quiet:
            for p in drift:
                print(f"drift: {shown(p.real)}  (shadow: {shown(p.shadow)})")
            if not drift:
                print("in step: every real file is as its shadow says", file=sys.stderr)
        return 2 if errors else 1 if drift else 0
    worst, changed, written = 0, False, []              # apply
    for p in todo:
        if not p.lines:
            continue
        rc, _ = run_plan(main, p, opts)
        if rc == 3:
            changed = True
            written.append(p.app)
        elif rc:
            worst = 2
    if errors:
        worst = 2
    if opts.in_place is not None and not opts.dry_run:
        noted = _services.take()            # what the apply wrote: reload or restart
        if written and not getattr(opts, "no_reload", False):
            _services.act(registry, noted, opts.quiet)
        if os.path.exists(unit_path(PATH_UNIT)):
            sync_watch(opts)
    if not changed and not worst and not opts.quiet:
        print("shadow: no change", file=sys.stderr)
    elif changed and (opts.in_place is None or opts.dry_run) and not opts.quiet:
        print("confctl: dry run, nothing written (add -i to write)", file=sys.stderr)
    return worst or (opts.changed_exit if changed else 0)


def drifted(main, todo, opts, errors=None):
    """The plans whose real file is not as the shadow says."""
    out = []
    for p in todo:
        if not p.lines:
            continue
        rc, _ = run_plan(main, p, _DryOpts(opts), quiet=True)
        if rc == 3:
            out.append(p)
        elif rc and errors is not None:
            errors.append(p.shadow)
    return out


def systemctl():
    return shlex.split(os.environ.get("CONFCTL_SYSTEMCTL") or "systemctl")


# --------------------------------------------- shadow enable: systemd units

PATH_UNIT, SERVICE_UNIT = "confctl-shadow.path", "confctl-shadow.service"


def unit_path(name):
    return os.path.join(in_etc("/etc/systemd/system"), name)


def _program():
    me = os.path.abspath(sys.argv[0])
    if os.access(me, os.X_OK) and not me.endswith(".py"):
        return shlex.quote(me)
    return f"{shlex.quote(sys.executable)} -m confctl"


def _watch_dirs():
    top = shadow_root()
    out = [top]
    for d, subdirs, _ in os.walk(top):
        subdirs[:] = sorted(x for x in subdirs if not x.startswith("."))
        out += [os.path.join(d, x) for x in subdirs]
    return out


def path_unit_text():
    watch = "".join(f"PathChanged={d}\n" for d in _watch_dirs())
    return ("# made by confctl shadow enable: it follows the directories of the shadow tree\n"
            "[Unit]\nDescription=Apply the confctl shadow tree when it changes\n\n"
            f"[Path]\n{watch}Unit={SERVICE_UNIT}\n\n[Install]\nWantedBy=multi-user.target\n")


def service_unit_text():
    env = "".join(f"Environment={k}={shlex.quote(os.environ[k])}\n"
                  for k in ("CONFCTL_SHADOW", "CONFCTL_ETC") if os.environ.get(k))
    return ("# made by confctl shadow enable\n"
            "[Unit]\nDescription=Apply the confctl shadow tree to /etc\n"
            "Before=multi-user.target\n\n"
            f"[Service]\nType=oneshot\n{env}"
            f"ExecStart={_program()} shadow apply -i -q\n\n"
            "[Install]\nWantedBy=multi-user.target\n")


def _write_unit(name, text):
    path = unit_path(name)
    if fileio.isfile(path) and read_text(path)[0] == text:
        return False
    fileio.write_atomic(path, text, False, "")
    return True


def _systemctl(*args, check=True):
    import subprocess
    r = subprocess.run(systemctl() + list(args), capture_output=True, text=True)
    if r.returncode and check:
        raise ConfError(f"systemctl {' '.join(args)}: {(r.stderr or r.stdout).strip()}")
    return r.returncode


def enable(opts, shown):
    """shadow enable: a path unit watches the shadow tree, a service applies it
    (at boot too)."""
    try:
        os.makedirs(shadow_root(), exist_ok=True)
        _write_unit(SERVICE_UNIT, service_unit_text())
        _write_unit(PATH_UNIT, path_unit_text())
    except OSError as e:
        raise ConfError(read_only_hint(e, e.filename or shadow_root()))
    _systemctl("daemon-reload")
    _systemctl("enable", "--now", PATH_UNIT)
    _systemctl("enable", SERVICE_UNIT)
    if not opts.quiet:
        print(f"confctl: {shown(shadow_root())} is applied when it changes and at boot "
              f"({PATH_UNIT}, {SERVICE_UNIT})", file=sys.stderr)
    return 0


def disable(opts, shown):
    """shadow disable: the units go; the shadow tree stays."""
    _systemctl("disable", "--now", PATH_UNIT, SERVICE_UNIT, check=False)
    gone = False
    for name in (PATH_UNIT, SERVICE_UNIT):
        if os.path.exists(unit_path(name)):
            os.unlink(unit_path(name))
            gone = True
    if gone:
        _systemctl("daemon-reload")
    if not opts.quiet:
        print("confctl: the shadow tree is no longer applied by itself "
              "(confctl shadow apply -i does it)", file=sys.stderr)
    return 0


def sync_watch(opts):
    """The path unit watches every directory of the shadow tree: new ones
    are added (and gone ones dropped) after an apply."""
    if _write_unit(PATH_UNIT, path_unit_text()):
        _systemctl("daemon-reload", check=False)
        _systemctl("restart", PATH_UNIT, check=False)


class _DryOpts:
    """The options of a run that only looks (shadow status)."""

    def __init__(self, opts):
        self.in_place, self.dry_run, self.quiet = None, True, True
        self.validate, self.argv = "no", opts.argv



# -------------------------------------------- /.etc and /etc as one config

ROUTE_OFF = False       # inside a shadow step: each file is only itself
BLOCK_RM = "CONFCTLBLOCKRM"             # a block's {{ rm }} line, while it is written
BLOCK_RM_LINE = re.compile(r"^([ \t]*)" + BLOCK_RM + r"\b.*$", re.M)


def under(path, top):
    path, top = os.path.realpath(path), os.path.realpath(top)
    return path == top or path.startswith(top.rstrip(os.sep) + os.sep)


def mode_for(opts, path, layout=None):
    """How a command treats its file: 'shadow' (a file under /.etc: its {{ }}
    stay as they are), 'real' (/etc/... named: that file alone), 'combined'
    (an /etc file with its shadow on top), or None (neither tree)."""
    p = os.path.abspath(os.path.expanduser(path))
    if under(p, shadow_root()):
        return "shadow"
    if ROUTE_OFF or layout is not None or not under(p, etc_root()):
        return None
    if opts.file and os.path.isabs(os.path.expanduser(opts.file)):
        return "real"
    if os.path.isdir(shadow_root()) or opts.action == "edit":     # edit starts the tree
        return "combined"
    return None


def mask(text, json_like):
    """A shadow file to read and change as a config: each {{ }} becomes a
    mark -> (text, {mark: the {{ }} it stands for})."""
    table, out, pos = {}, [], 0
    for m in TEMPLATE.finditer(text):
        mark = f"{MARK}{len(table)}X"
        start = text.rfind("\n", 0, m.start()) + 1
        end = text.find("\n", m.end())
        alone = text[start:len(text) if end < 0 else end].strip() == m.group(0)
        out.append(text[pos:m.start()])
        if alone and not json_like:
            table[f"# {mark}"] = m.group(0)
            out.append(f"# {mark}")
        elif json_like and text[m.start() - 1:m.start()] != '"':
            table[f'"{mark}"'] = m.group(0)
            out.append(f'"{mark}"')
        else:
            table[mark] = m.group(0)
            out.append(mark)
        pos = m.end()
    out.append(text[pos:])
    return "".join(out), table


def unmask(text, table):
    """The marks of mask() back to their {{ }}; a block's rm line as {{ rm }}."""
    for mark in sorted(table, key=len, reverse=True):
        text = text.replace(mark, table[mark])
    return BLOCK_RM_LINE.sub(lambda m: m.group(1) + "{{ rm }}", text)


@contextlib.contextmanager
def steps():
    """Run confctl commands as steps of a change: no routing, no notes."""
    global ROUTE_OFF
    from . import batch as _batch
    old = ROUTE_OFF, _batch.SHADOW
    ROUTE_OFF, _batch.SHADOW = True, True
    try:
        yield
    finally:
        ROUTE_OFF, _batch.SHADOW = old


def _run(main, argv):
    err = io.StringIO()
    with contextlib.redirect_stderr(err):
        try:
            rc = main(argv)
        except SystemExit as e:
            rc = e.code if isinstance(e.code, int) else 2
    if rc:
        msg = err.getvalue().strip().replace("confctl: ", "") or f"exit {rc}"
        raise ConfError(f"{shlex.join(argv[2:])}: {msg}")


def _apply_plans(main, todo):
    """Each plan's lines on its real file, in the batch going on."""
    with steps():
        for p in todo:
            for words in p.lines:
                _run(main, [f"--{p.app.name}", p.real] + words + ["-q", "--no-include"])
            note_applied(p)


def app_plans(registry, app):
    todo, errors = plans(registry, app.name)
    if errors:
        raise ConfError(errors[0])
    return todo


def _simulate(main, todo):
    """Run plans in a batch of their own that is never written."""
    from . import batch as _batch
    from . import commit as _commit
    old = fileio.OVERLAY, _commit.BATCH
    fileio.OVERLAY, _commit.BATCH = {}, _batch.Batch()
    try:
        _apply_plans(main, todo)
    finally:
        fileio.OVERLAY, _commit.BATCH = old


@contextlib.contextmanager
def combined(registry, main, app):
    """Read /etc as it is with the shadow files of `app` applied."""
    from . import batch as _batch
    from . import commit as _commit
    old = fileio.OVERLAY, _commit.BATCH
    overlay = dict(old[0] or {})
    fileio.OVERLAY, _commit.BATCH = overlay, _batch.Batch()
    try:
        _apply_plans(main, app_plans(registry, app))
    finally:
        fileio.OVERLAY, _commit.BATCH = old
    fileio.OVERLAY = overlay
    try:
        yield
    finally:
        fileio.OVERLAY = old[0]


def _segments(path):
    """'a.b[x.y].c' -> ['a', 'b[x.y]', 'c']: dots inside [ ] are no split."""
    out, cur, depth, quote = [], "", 0, None
    for ch in path:
        if quote:
            quote = None if ch == quote else quote
        elif ch in "'\"" and depth:
            quote = ch
        elif ch == "[":
            depth += 1
        elif ch == "]":
            depth -= 1
        elif ch == "." and not depth:
            out.append(cur)
            cur = ""
            continue
        cur += ch
    return out + [cur]


def _values(fmt, root):
    """{setting path: [values as set takes them]} (None: an empty block)."""
    out = {}
    for line, node, path in list_lines(fmt, root, every=True, paths=True):
        if path is None:
            out.setdefault(line[:-3], None)
        else:
            out.setdefault(setting_path(path), []).append(_set_value(fmt, node))
    return out


def _resolves(fmt, root, path):
    try:
        return bool(resolve(fmt, root, fmt.normalize(parse_path(path), root)))
    except ConfError:
        return False


def shadow_lines(pristine, old, new, has=lambda path: True):
    """What a shadow file must say so that its real file turns from `old`
    into `new` (both texts with the shadow applied) -> batch lines.
    has(PATH): does the shadow file name PATH already?"""
    fa, fb = copy.copy(pristine), copy.copy(pristine)
    ra, rb = fa.parse(old), fb.parse(new)
    index_tree(fa, [Loaded("old", "", ra, copy.copy(fa))])
    index_tree(fb, [Loaded("new", "", rb, copy.copy(fb))])
    va, vb = _values(fa, ra), _values(fb, rb)
    out, gone = [], []
    for path, values in vb.items():
        if va.get(path, "-") == values:
            continue
        if values is None:
            out.append(["set", path, "--new"])
            continue
        if len(values) > 1 and has(path):
            out.append(["rm", path, "--all"])
        for k, v in enumerate(values):
            out.append(["set", path, v, "--raw"] + _lit(pristine) + ["--new"]
                       + (["--add"] if k else []))
    for path in va:
        if path in vb or any(path.startswith(g + ".") or path.startswith(g + "[")
                             for g in gone):
            continue
        segs = _segments(path)
        block = next((".".join(segs[:i]) for i in range(1, len(segs))
                      if _resolves(fa, ra, ".".join(segs[:i]))
                      and not _resolves(fb, rb, ".".join(segs[:i]))), None)
        if block is not None:
            gone.append(block)
            if type(pristine).__name__ in ("Json", "Yaml"):    # one key, one block:
                out += [["rm", block, "--all"]] if has(block) else []   # key: {{ rm }}
                out.append(["set", block, "{{ rm }}", "--raw", "--new"])
            else:                                       # a line of its own in it
                out.append(["set", f"{block}.{BLOCK_RM}", "x", "--raw", "--new"])
        else:
            out += [["rm", path, "--all"]] if has(path) else []
            out.append(["set", path, "{{ rm }}", "--raw", "--new"])
    return out


def _has(pristine, spath):
    """-> has(PATH) for the shadow file as it is now (its {{ }} as marks)."""
    if not fileio.isfile(spath):
        return lambda path: False
    fmt = copy.copy(pristine)
    root = fmt.parse(mask(read_text(spath)[0], type(pristine).__name__ == "Json")[0])
    index_tree(fmt, [Loaded(spath, "", root, copy.copy(fmt))])
    return lambda path: _resolves(fmt, root, path)


def _drop_block_rm(app, pristine, spath, path):
    """A setting set in a block the shadow file removes: the block stays,
    so its {{ rm }} line goes."""
    from . import commit as _commit
    if not fileio.isfile(spath):
        return
    old, data = read_text(spath)
    text, table = mask(old, type(pristine).__name__ == "Json")
    fmt = copy.copy(pristine)
    root = fmt.parse(text)
    rec = Loaded(spath, data, root, fmt)
    index_tree(fmt, [rec])
    segs, dropped = _segments(path), False
    for i in range(1, len(segs)):
        try:
            hits = resolve(fmt, root, fmt.normalize(parse_path(".".join(segs[:i])), root))
        except ConfError:
            break
        is_rm = (lambda mark: table.get(mark, "").replace(" ", "") == "{{rm}}")
        for parent, node in hits:
            if node.kind == "entry" and parent is not None and (
                    is_rm(node.value or "") or is_rm(unquote(node.value or ""))):
                parent.children.remove(node)            # key: {{ rm }} (JSON, YAML)
                dropped = True
                continue
            keep = [c for c in node.children or []
                    if not (c.kind == "comment" and is_rm((c.raw or "").strip()))]
            if len(keep) != len(node.children or []):
                node.children[:] = keep
                dropped = True
    if dropped:
        _commit.BATCH.collect([rec], [(rec, unmask(fmt.render(root), table))], app)


def _texts(paths):
    return {k: read_text(k)[0] if fileio.isfile(k) else None for k in paths}


def write_through(registry, main, app, opts, shown, change_report):
    """set / rm / mod on /etc with a shadow tree: the command runs on the
    config as the shadow makes it, what it changed is written into the
    shadow file of each file it changed, and the shadow is applied: both
    files in one change (one diff, one check, one history entry)."""
    from . import batch as _batch
    from . import commit as _commit
    own = _commit.BATCH is None
    if own:
        overlay, batch = {}, _batch.Batch()
        fileio.OVERLAY, _commit.BATCH = overlay, batch
    overlay, batch = fileio.OVERLAY, _commit.BATCH
    pristine = registry.format_of(app)
    try:
        todo = app_plans(registry, app)
        _apply_plans(main, todo)                        # the config as it counts
        before = _texts(overlay)
        with steps():
            if getattr(opts, "template", False):
                _template(main, app, opts)
            else:
                rc = main(opts.argv[1:])                # the command itself
                if rc:
                    return rc
        if not getattr(opts, "template", False):
            for k, new in _texts(overlay).items():
                old = before.get(k)
                if old is None and k in batch.orig:
                    old = batch.orig[k][1].lstrip("\ufeff").replace("\r\n", "\n")
                if old == new or not under(k, etc_root()):
                    continue
                lines = shadow_lines(pristine, old or "", new or "",
                                     _has(pristine, shadow_of(k)))
                with steps():
                    for words in lines:
                        if words[0] == "set":
                            _drop_block_rm(app, pristine, shadow_of(k), words[1])
                        _run(main, [f"--{app.name}", shadow_of(k)] + words + ["-q"])
        for k, (path, data, _) in batch.orig.items():   # the real files as they were,
            if under(k, etc_root()):                    # then the shadow on them
                overlay[k] = data
        _apply_plans(main, app_plans(registry, app))
    finally:
        if own:
            fileio.OVERLAY, _commit.BATCH = None, None
    if not own:
        return 0

    def say(msg):
        if not opts.quiet:
            print(msg, file=sys.stderr)
    try:
        return _batch.finish(app, opts, batch, overlay, shown, change_report, say)
    except OSError as e:
        raise ConfError(read_only_hint(e, e.filename or shadow_root()))


def _template(main, app, opts):
    """set PATH EXPR --template: {{ EXPR }} goes into the shadow file."""
    if opts.action not in ("set", "mod") or opts.value is None:
        raise ConfError("--template applies to set PATH VALUE")
    m = re.match(r"^(.*)\[(-?\d+)\]$", opts.path)
    real = os.path.abspath(opts.real_path)
    if m:
        path, value = m.group(1), "{{ set [%s] %s }}" % (m.group(2), shlex.quote(opts.value))
    else:
        path, value = opts.path, "{{ %s }}" % opts.value
    _run(main, [f"--{app.name}", shadow_of(real), "set", path, value, "--raw", "--new", "-q"])


def pinned(registry, real, path):
    """The shadow file that decides the setting PATH of the real file, or None."""
    spath = shadow_of(real)
    if spath is None or not fileio.isfile(spath):
        return None
    try:
        plan = Plan(registry, spath, real)
    except ConfError:
        return None
    names = set(_values(plan.sfmt, plan.sroot)) | {w[1] for w in plan.lines if len(w) > 1}
    path = setting_path(path)
    return spath if any(path == n or path.startswith(n + ".") or path.startswith(n + "[")
                        for n in names) else None


def unmasked_output(main, opts, path, fmt_name):
    """Run a reading command on a shadow file; its output with {{ }} again."""
    table = mask(read_text(path)[0], fmt_name == "Json")[1]
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        rc = main(opts.argv[1:])
    sys.stdout.write(unmask(out.getvalue(), table))
    return rc


# ------------------------------------------------------------------ edit

def _preview(registry, main, app, spath, data, new):
    """The shadow file as `new` and the shadow applied, not written ->
    (batch, overlay, [(rec, text, private)] of what changes)."""
    from . import batch as _batch
    from . import commit as _commit
    old = fileio.OVERLAY, _commit.BATCH
    overlay, batch = {}, _batch.Batch()
    fileio.OVERLAY, _commit.BATCH = overlay, batch
    try:
        rec = _batch._Rec(spath, data)
        batch.collect([rec], [(rec, new)], app)
        Plan(registry, spath)                       # reads, and its commands make sense
        _apply_plans(main, app_plans(registry, app))
    finally:
        fileio.OVERLAY, _commit.BATCH = old
    batch.main = real_of(spath)
    changed = [(_batch._Rec(p, d), overlay[k], priv)
               for k, (p, d, priv) in batch.orig.items() if overlay[k] != d]
    return batch, overlay, changed


def edit_shadow(registry, main, app, opts, spath, shown, change_report):
    """edit: the shadow file in the editor, as a copy; when the editor
    quits, confctl reads it, shows what it changes and asks before it saves
    and applies it."""
    from . import batch as _batch
    from .commit import diff_lines, for_terminal
    from .edit import ask, editor, forget, mixed_indent, rescue, resume, say_rescued
    import subprocess
    import shutil
    import tempfile
    exists = fileio.isfile(spath)
    old, data = read_text(spath) if exists else ("", "")
    line = None
    if opts.path and exists:
        line = _line_of(registry.format_of(app), old, opts.path)
    start, kept = resume(spath)             # an edit that was not saved: go on with it?
    tmpdir = tempfile.mkdtemp(prefix="confctl-edit-")
    tmp = os.path.join(tmpdir, os.path.basename(spath))
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(old if start is None else start)
    say = (lambda msg: None) if opts.quiet else (lambda msg: print(msg, file=sys.stderr))
    new = old

    def keep():                             # not saved: the work is not lost
        if new != old and new != start:
            got = rescue(spath, new)
            say_rescued(got, spath)
            if got and got != kept:
                forget(spath, kept)         # the new one goes on from it
        elif kept:
            say(f"confctl: the edit stays kept in {kept}")

    def saved():                            # rc says how it went, not whether it wrote
        return fileio.isfile(spath) and read_text(spath)[0] == new
    try:
        while True:
            rc = subprocess.call(editor() + ([f"+{line}"] if line else []) + [tmp])
            with open(tmp, encoding="utf-8", newline="") as f:
                new = f.read()
            if rc:
                say(f"confctl: the editor exited with {rc}: nothing saved")
                keep()
                return rc
            if new == old:
                say(f"{shown(spath)}: no change")
                return 0
            try:
                batch, overlay, changed = _preview(registry, main, app, spath, data, new)
            except (ConfError, ValueError) as e:
                print(f"confctl: {shown(spath)}: {e}", file=sys.stderr)
                if ask("[e]dit again, [n]o: drop the change? [e] ").startswith("e"):
                    continue
                say("nothing saved")
                keep()
                return 2
            for rec, text, _ in changed:
                sys.stdout.writelines(for_terminal(diff_lines(rec, text, shown)))
            sys.stdout.flush()
            hint = mixed_indent(new)
            if hint:
                say(f"confctl: {shown(spath)}: {hint}")
            answer = ask("save? [y]es [e]dit again [n]o [y] ", "y")
            if answer.startswith("e"):
                continue
            if answer.startswith("n"):
                say("nothing saved")
                return 1
            opts.in_place, opts.dry_run = "", False
            try:
                rc = _batch.finish(app, opts, batch, overlay, shown, change_report, say)
            except BaseException:
                if not saved():
                    keep()
                raise
            if saved():                         # also with --changed-exit, a failed reload
                forget(spath, kept)
            else:
                keep()                          # the check failed: nothing was written
            return rc
    except OSError as e:
        keep()
        raise ConfError(read_only_hint(e, e.filename or spath))
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)


def _line_of(pristine, text, path):
    """The line of the shadow file that names PATH, or None."""
    fmt = copy.copy(pristine)
    masked = mask(text, type(pristine).__name__ == "Json")[0]
    try:
        root = fmt.parse(masked)
        index_tree(fmt, [Loaded("shadow", "", root, copy.copy(fmt))])
        hits = resolve(fmt, root, fmt.normalize(parse_path(path), root))
    except ConfError:
        return None
    if not hits:
        return None
    node = hits[0][1].entry if isinstance(hits[0][1], Part) else hits[0][1]
    first = next((ln.strip() for ln in (node.raw or node.text or "").split("\n") if ln.strip()),
                 None)
    lines = [ln.strip() for ln in masked.split("\n")]
    return lines.index(first) + 1 if first in lines else None


def read_only_hint(e, path):
    """An OSError writing the shadow tree, said plainly."""
    import errno
    if e.errno == errno.EROFS:
        return (f"{path}: the file system is read-only (an image-based system?); keep the "
                "shadow tree where it can be written and name it: "
                "CONFCTL_SHADOW=/var/lib/confctl/etc")
    return f"{path}: {e.strerror or e}"


def lint_with_drift(registry, main, app, opts, shown):
    """lint on the combined view, and a 'drift' finding for each real file
    that is not as its shadow says."""
    import json
    out = io.StringIO()
    with combined(registry, main, app), steps(), contextlib.redirect_stdout(out):
        rc = main(opts.argv[1:])
    drift = [{"file": shown(p.real), "line": None, "path": "", "kind": "drift", "value": None,
              "message": f"not as {shown(p.shadow)} says: confctl shadow apply -i"}
             for p in drifted(main, app_plans(registry, app), opts)]
    if opts.json:
        recs = json.loads(out.getvalue() or "[]") + drift
        from . import report
        report.emit(recs)
    else:
        sys.stdout.write(out.getvalue())
        if not opts.quiet:
            for d in drift:
                print(f"{d['file']}: drift: {d['message']}")
    return 1 if drift else rc


# -------------------------------------- what position-based commands left

# {{ rm [0] }} removes the first word, and on the next apply the first word
# would be another one.  So the setting as an apply left it is remembered,
# and the command runs again only when the setting is not as it was left
# (a package update brought a new value).
PENDING = {}            # real path -> {rm target: setting text}, until written


def state_file():
    if os.environ.get("CONFCTL_SHADOW_STATE"):
        return os.environ["CONFCTL_SHADOW_STATE"]
    hist = os.environ.get("CONFCTL_HISTORY", "")
    if hist and hist.lower() not in ("off", "no", "0", "none", "false"):
        return os.path.join(os.path.dirname(hist.rstrip("/")), "shadow-state.json")
    if hasattr(os, "geteuid") and os.geteuid() == 0:
        return "/var/lib/confctl/shadow-state.json"
    base = os.environ.get("XDG_STATE_HOME") or os.path.expanduser("~/.local/state")
    return os.path.join(base, "confctl", "shadow-state.json")


def load_state():
    import json
    try:
        with open(state_file(), encoding="utf-8") as f:
            data = json.load(f)
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def setting_text(fmt, root, path):
    """A setting's lines as text (several: joined), or None when it is not there."""
    try:
        hits = resolve(fmt, root, fmt.normalize(parse_path(path), root))
    except ConfError:
        return None
    lines = [fmt.display(n) for _, n in hits if not isinstance(n, Part) and n.kind == "entry"]
    return "\n".join(lines) if lines else None


def note_applied(plan):
    """After a plan ran on its real file (in the batch going on): what its
    position-based commands left, kept until the file is written."""
    if not plan.index_rms:
        return
    fmt = copy.copy(plan.rfmt)
    text = read_text(plan.real)[0] if fileio.isfile(plan.real) else ""
    root = fmt.parse(text)
    index_tree(fmt, [Loaded(plan.real, "", root, copy.copy(fmt))])
    PENDING[os.path.realpath(plan.real)] = {t: setting_text(fmt, root, b)
                                            for t, b in plan.index_rms}


def _written(paths):
    """commit wrote these files: keep what the applies in them left."""
    import json
    keys = [os.path.realpath(p) for p in paths if os.path.realpath(p) in PENDING]
    if not keys:
        return
    state = load_state()
    for k in keys:
        state.setdefault(k, {}).update(PENDING.pop(k))
    path = state_file()
    try:
        os.makedirs(os.path.dirname(path), mode=0o700, exist_ok=True)
        fileio.write_atomic(path, json.dumps(state, indent=1, sort_keys=True) + "\n",
                            True, "")
    except OSError as e:
        print(f"confctl: warning: {path}: {e.strerror or e}", file=sys.stderr)


def _register():
    from . import commit as _commit
    if _written not in _commit.AFTER_WRITE:
        _commit.AFTER_WRITE.append(_written)


_register()
