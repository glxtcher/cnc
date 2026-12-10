"""The command line: confctl --APP [FILE] ACTION [PATH] [VALUE] [options].
The help text is in usage.py, the options in args.py."""
import copy
import os
import sys

from .calc import CALC_ASSIGN, CALC_OPS, Calc, calc_in_command, calc_tokens, \
    format_quantity, is_setting, parse_quantity
from .conditions import Cond, cond_tokens
from .sysfacts import SYS_PREFIX, system_fact
from .core import (Loaded, do_rm, do_set, reindent_blocks, explain_missing, gate_ok, index_tree, kids,
                   line_index, list_lines, load_includes, locate_file, node_paths, real_parent, reformat,
                   render_part, resolve, setting_path, shown, source, verify_format)
from .complete import bash_script, complete
from . import commit as _commit
from . import report
from . import compare as _compare
from . import explain as _explain
from . import grep as _grep
from . import lint as _lint
from . import history as _history
from . import undo as _undo
from . import services as _services
from . import shadow as _shadow
from .batch import run_batch
from .commit import LOCKS, commit
from . import fileio
from .args import add_format_apps, app_file_args, build_parser, grep_args, in_place_args, \
    open_brackets
from .edit import edit_config
from .fileio import read_text, restore_style
from .plugin import load_plugins
from .tree import (CondNotMet, ConfError, NotFound, Part, cmd_parts, cmd_text, entry_text,
                   parse_path, seg_groups, show_cmd, store, strip_groups)


def scope_of(spec, files):
    """'main:PATH' (the main file: systemd's unit) or 'FILE:PATH' (one of
    the loaded files, by path or name) -> (that Loaded, PATH); else
    (None, spec)."""
    head, colon, rest = (spec or "").partition(":")
    if not colon or not head or "[" in head or not files:
        return None, spec
    if head == "main":
        return files[0], rest
    hits = [rec for rec in files
            if head in (rec.path, shown(rec.path), os.path.basename(rec.path))]
    if len(hits) > 1:
        raise ConfError(f"'{head}' is more than one loaded file: "
                        + ", ".join(shown(r.path) for r in hits) + "; give its path")
    return (hits[0], rest) if hits else (None, spec)


def scope_name(rec, files):
    """How 'FILE:PATH' names a loaded file: main, its name, or its path."""
    if rec is files[0]:
        return "main"
    name = os.path.basename(rec.path)
    same = [r for r in files if os.path.basename(r.path) == name]
    return name if len(same) == 1 else shown(rec.path)


def alone(pristine, rec):
    """A format to read one loaded file by itself (no includes, drop-ins)."""
    fmt = copy.copy(pristine)
    index_tree(fmt, [rec])
    return fmt


def hit_path(fmt, root, node, default, paths=None):
    """The full path of a result, as printed and passed back."""
    paths = paths if paths is not None else node_paths(fmt, root)
    base = node.entry if isinstance(node, Part) else node
    where = paths.get(id(base), default)
    if isinstance(node, Part) and node.level:
        return setting_path(where) + node.sfx
    if node.kind == "entry" and fmt.command(node.name):
        i = line_index(fmt, root, node)
        return setting_path(where) + ("" if i is None else f"[{i}]")
    if isinstance(node, Part):
        return where + f"[{node.index}]"
    return where


def command_calc(fmt, root, path, value):
    """set NAME[L][A] '-s malloc,1g*10': the calculations in the values of a
    command-line argument (or of each argument of a whole line) evaluated
    -> the new value, or None when there are none."""
    try:
        segs = fmt.normalize(parse_path(path), root)
    except ConfError:
        return None
    if not segs or not fmt.command(segs[-1][0]) or len(seg_groups(segs[-1])) > 2:
        return None
    return calc_in_command(fmt, root, value, len(seg_groups(segs[-1])) < 2)


def shown_value(fmt, node):
    if isinstance(node, Part):
        return node.value
    return show_cmd(entry_text(node)) if fmt.command(node.name) else fmt.display(node)


def overridden(fmt, pristine, files, hits, path):
    """The definitions of PATH in the other loaded files that the results
    override (systemd: the unit's own ExecStart under a drop-in's)
    -> ['main:PATH = value', ...]."""
    if not fmt.merges or len(files) < 2 or any(
            n.kind != "entry" for _, n in hits):
        return []
    used = {os.path.realpath(source(fmt, n)) for _, n in hits if source(fmt, n)}
    out = []
    for rec in files:
        if os.path.realpath(rec.path) in used:
            continue
        f = alone(pristine, rec)
        try:
            other = resolve(f, rec.root, f.normalize(parse_path(path), rec.root))
        except ConfError:
            continue
        for _, n in other:
            if n.kind == "entry":
                out.append(f"{scope_name(rec, files)}:{hit_path(f, rec.root, n, path)} = "
                           f"{shown_value(f, n)}")
    return out


def is_path_value(fmt, root, value):
    """Is VALUE the path of a setting (Service.ExecStart), so that it was
    probably meant as its value (@Service.ExecStart)?"""
    if not value or any(c.isspace() for c in value) or not ("." in value or "[" in value):
        return False
    try:
        return any(n.kind == "entry" for _, n in
                   resolve(fmt, root, fmt.normalize(parse_path(value), root)))
    except ConfError:
        return False


def reference(fmt, root, value, files=(), pristine=None, said=None):
    """set PATH @OTHER: the value of setting OTHER (the value that counts;
    @main:OTHER / @FILE:OTHER: the value in that file alone), else None when
    '@...' is a value of its own (a word that names nothing in the config:
    nginx @location, systemd ExecStart=@/bin/x)."""
    if value and value.lstrip("@").startswith(SYS_PREFIX) and len(calc_tokens(value)) == 1:
        return system_fact(value.lstrip("@"))           # sys:nproc / @sys:nproc
    if not value or value[0] != "@" or len(value) < 2:
        return None
    ref = value[1:]
    rec, inner = scope_of(ref, list(files))
    said = said or value                    # as the user wrote it, for messages
    if rec is not None:
        fmt, root, ref = alone(pristine, rec), rec.root, inner
        hits = resolve(fmt, root, fmt.normalize(parse_path(ref), root))
        if not hits:
            raise NotFound(f"'{said}': no setting '{ref}' in {shown(rec.path)} "
                           f"(--raw stores '{said}' as text)")
    try:
        segs = fmt.normalize(parse_path(ref), root)
        hits = resolve(fmt, root, segs)
    except ConfError:
        if rec is not None:
            raise
        return None
    if not hits:
        head = parse_path(ref)[0][0]
        if any(c.is_item and fmt.eq(c.name, head) for c in kids(fmt, root)):
            raise NotFound(f"'{said}': no setting '{ref}' (--raw stores '{said}' as text)")
        return None
    if len(hits) > 1:
        raise ConfError(f"'{said}': '{ref}' has {len(hits)} values; pick one with [N]")
    node = hits[0][1]
    if node.kind == "section":
        raise ConfError(f"'{said}': '{ref}' is a block, not a setting")
    if isinstance(node, Part):
        return cmd_text(node) if node.level else node.value
    return entry_text(node) if fmt.command(node.name) else fmt.display(node)


def command_rows(fmt, root, hits):
    """list on a command line (systemd Exec*): a line lists its arguments,
    an argument its comma-separated values -> ['PATH = value', ...]."""
    paths, out = node_paths(fmt, root), []
    for parent, node in hits:
        entry = node.entry if isinstance(node, Part) else node
        base = setting_path(paths.get(id(entry), entry.name))
        if isinstance(node, Part):
            pre = node.sfx
        else:
            i = line_index(fmt, root, entry, base)
            pre = f"[{0 if i is None else i}]"
        parts = cmd_parts(node, pre)
        for x in parts or [node]:
            sfx = x.sfx if isinstance(x, Part) else pre
            out.append(f"{base}{sfx} = {x.value if isinstance(x, Part) else fmt.display(x)}")
    return out


def pick_file(app, opts, fmt):
    if opts.file and not os.path.isabs(os.path.expanduser(opts.file)) and \
            _shadow.under(os.getcwd(), _shadow.shadow_root()):
        return os.path.abspath(opts.file)   # in /.etc: a path from here, a shadow file
    if opts.file:                           # a bare name: where the app keeps it
        return locate_file(fmt, app, os.path.expanduser(opts.file))
    if not app.files:
        raise ConfError(f"--{app.name} needs a FILE: confctl --{app.name} FILE ...")
    return app.default_file()


def change_report(changed, written):
    """--json for set/rm/fmt/batch: which files change, with their diffs."""
    return {"changed": True, "written": written, "files": [
        {"file": shown(rec.path), "diff": "".join(_commit.diff_lines(rec, new, shown))}
        for rec, new in changed]}


def show_explanation(opts, fmt, root, files, path, layout):
    """explain PATH | EXPR | CONDITION: each step, and what it finds."""
    lines = report.Lines(files) if files else None
    paths = node_paths(fmt, root) if fmt is not None else None

    def where(node):
        base = node.entry if isinstance(node, Part) else node
        f, line = lines.line(fmt, base, path)
        return {"path": hit_path(fmt, root, node, path, paths), "file": shown(f), "line": line}

    d = _explain.explain(fmt, root, opts.path, where)
    if fmt is not None and len(files) > 1 and not opts.json:
        d.setdefault("files", [shown(f.path) for f in files])
    if opts.json:
        report.emit(d)
    elif not opts.quiet:
        if d.get("files"):
            print("files read: " + ", ".join(d["files"]))
        print("\n".join(_explain.render(d)))
    if d["kind"] == "condition":
        return 0 if d["result"] else 1
    return 1 if d.get("not_found") else 0


def load_other(app, pristine, other, opts):
    """diff: the OTHER config, with its own includes -> (fmt, root, name)."""
    fmt = copy.copy(pristine)
    if other == "-":
        text = data = sys.stdin.read()
        name = "(stdin)"
    else:
        name, other = other, os.path.expanduser(other)
        if not fileio.exists(other):
            raise NotFound(f"{name}: file does not exist")
        text, data = read_text(other)
    root = fmt.parse(text)
    rec = Loaded(name, data, root, copy.copy(fmt))
    if other != "-" and not opts.no_include:
        load_includes(fmt, rec, [(x, None) for x in opts.include], dropins=True,
                      main_config=app.is_main(other))
    else:
        index_tree(fmt, [rec])
    return fmt, root, name


def show_diff(app, pristine, fmt, root, files, opts):
    """diff OTHER [PATH]: the settings OTHER has differently; exit 1 when
    there are differences, as diff does."""
    fmt_b, root_b, name_b = load_other(app, pristine, opts.other, opts)
    rows = _compare.compare(fmt, root, fmt_b, root_b, opts.path)
    name_a = shown(files[0].path)
    if opts.json:
        report.emit({"a": name_a, "b": shown(name_b) if name_b != "(stdin)" else name_b,
                     "differences": rows})
    elif not opts.quiet:
        for line in _compare.render(rows, name_a, name_b):
            print(line)
    return 1 if rows else 0


def show_lint(app, fmt, root, files, path, opts):
    """lint: findings as FILE:LINE: KIND: PATH = VALUE: what is wrong;
    exit 1 when there are any."""
    lines, paths = report.Lines(files), node_paths(fmt, root)

    def where(node):
        f, line = lines.line(fmt, node, path)
        return {"path": hit_path(fmt, root, node, path, paths), "file": shown(f), "line": line}

    recs = _lint.records(fmt, _lint.lint(app, fmt, root, where), where)
    if opts.json:
        report.emit(recs)
    elif not opts.quiet:
        for line in _lint.render(recs):
            print(line)
    return 1 if recs else 0


def history_or_undo(registry, opts):
    """history [ID] / undo [ID]: whole changes (with --APP: of that app)."""
    say = (lambda msg: None) if opts.quiet else (lambda msg: print(msg, file=sys.stderr))
    if opts.action == "undo":
        return _undo.undo_entry(registry, opts, opts.entry, shown, say, commit)
    entries = _history.entries()
    rows = [r for r in _undo.history_rows(entries, opts.app)
            if opts.entry is None or r["id"] == opts.entry]
    if opts.entry is not None:              # one change in full: with its diff
        entry = _undo.pick(entries, opts.entry)
        if not rows:                        # another app's change
            rows = _undo.history_rows([entry])
        rows[0]["diff"] = _undo.entry_diff(entry, shown)
    if opts.json:
        report.emit(rows)
    else:
        for line in _undo.render_history(rows, shown):
            print(line)
        if opts.entry is not None:
            sys.stdout.write(rows[0]["diff"])
    return 0


def _as_set(fmt, node, literal):
    lit = fmt.literal(node) if literal and not isinstance(node, Part) else None
    return lit if lit is not None else shown_value(fmt, node)


def key_undo(app, pristine, path, extra, layout, files, opts):
    """undo PATH [ID] / history PATH: one setting."""
    def view(over, literal=False):
        """PATH's values with the files in `over` read from that data;
        literal=True: as the file writes them, where the format says
        (gitlab.rb '8080' with its quotes), for undo to set back."""
        saved = fileio.OVERLAY
        fileio.OVERLAY = {fileio._key(p): d for p, d in over.items()}
        try:
            fmt = copy.copy(pristine)
            exists = fileio.exists(path)
            root = fmt.parse(read_text(path)[0] if exists else "")
            recs = [Loaded(path, "", root, copy.copy(fmt))]
            if exists and not opts.no_include:
                load_includes(fmt, recs[0], [(x, None) for x in opts.include] + extra,
                              dropins=layout is None,
                              main_config=layout is None and app.is_main(path))
            else:
                index_tree(fmt, recs)
            hits = resolve(fmt, root, fmt.normalize(parse_path(opts.path), root))
        finally:
            fileio.OVERLAY = saved
        return [_undo.block_value(
            [(p if p is not None else line[:-3], None if p is None else shown_value(fmt, x))
             for line, x, p in list_lines(fmt, n, every=True, paths=True)])
                if n.kind == "section" else _as_set(fmt, n, literal) for _, n in hits] or None

    real = {os.path.realpath(f.path) for f in files}
    if layout is not None:
        real.add(os.path.realpath(layout.write))
    entries = _history.entries()
    if opts.action == "history":
        rows = _undo.key_history(opts, opts.path, entries, real, view)
        if opts.json:
            report.emit(rows)
        else:
            for line in _undo.render_key_history(rows, opts.path):
                print(line)
        return 0

    def run(words):
        flags = ([f"--in-place={opts.in_place}"] if opts.in_place is not None else []) + \
            (["-n"] if opts.dry_run else []) + (["-q"] if opts.quiet else []) + \
            ({"yes": ["--validate"], "no": ["--no-validate"]}.get(opts.validate, [])) + \
            (["-o", "json"] if opts.json else []) + \
            (["--no-include"] if opts.no_include else []) + \
            [w for inc in opts.include for w in ("--include", inc)] + \
            (["--changed-exit", str(opts.changed_exit)] if opts.changed_exit else [])
        return main([f"--{app.name}"] + ([opts.file] if opts.file else []) + words + flags)

    return _undo.undo_key(opts, opts.path, opts.entry, entries, real, view, run)


def facts_only(opts):
    """get / mod / show / test whose words are only sys: facts, numbers and
    operators (a fact alone, or a calculation or comparison): answered
    without a config file."""
    if opts.action not in ("get", "show", "mod", "test", "explain") or not opts.path \
            or (opts.action not in ("test", "explain") and opts.value is not None):
        return False
    cond = opts.action == "test" or (opts.action == "explain"
                                     and _explain.kind_of(opts.path) == "condition")
    try:
        toks = cond_tokens(opts.path) if cond else \
            [("word", t) for t in calc_tokens(opts.path)]
    except ConfError:
        return False
    words = [v for k, v in toks if k == "word" and v not in CALC_OPS + ("(", ")")
             and v not in ("and", "or", "not", "is", "true", "false", "number", "empty")]
    ops = not cond and any(v in CALC_OPS for _, v in toks)
    return bool(words) and (ops or any(w.startswith(SYS_PREFIX) for w in words)) and all(
        w.startswith(SYS_PREFIX) or parse_quantity(w) is not None for w in words)


def main(argv=None):
    """confctl ARGS -> exit code; at the top (not a batch line or a shadow
    apply's run), --reload then reloads or restarts what the writes need."""
    top = _services.DEPTH == 0
    _services.DEPTH += 1
    try:
        rc = _main(argv)
    finally:
        _services.DEPTH -= 1
    if top:
        noted = _services.take()
        if noted and _services.WANT:
            _services.act(_services.REGISTRY, noted, _services.QUIET)
        _services.WANT = False
    return rc


def _main(argv=None):
    registry = load_plugins()
    if _services.DEPTH == 1:
        _services.REGISTRY = registry
    generic = add_format_apps(registry)
    parser = build_parser(registry)
    argv = list(sys.argv[1:] if argv is None else argv)
    if argv[:1] == ["__complete"]:          # for the shell: see complete.py
        return complete(registry, parser, argv[1:])
    if argv == ["--bash-completion"]:
        sys.stdout.write(bash_script())
        return 0
    for w in registry.warnings:
        print(f"confctl: warning: {w}", file=sys.stderr)
    old = next((a for a in argv[:argv.index("--") if "--" in argv else None]
                if a in ("-f", "--file", "--format") or a.startswith(("--file=", "--format="))),
               None)
    if old:
        parser.error(f"{old.split('=')[0]} is gone: give the FILE after the application "
                     "(--nginx FILE) or use the format as one (--ini FILE)")
    opts = parser.parse_intermixed_args(app_file_args(in_place_args(grep_args(argv)), registry.apps,
                                                      set(parser._option_string_actions)))
    opts.json = opts.output == "json"
    if _services.DEPTH == 1:
        _services.WANT, _services.QUIET = not opts.no_reload, opts.quiet
    opts.argv, opts.undoes = ["confctl"] + argv, None
    if opts.backup and opts.in_place is None:
        parser.error("--backup needs -i (or use -i.bak)")

    if opts.action == "shadow":            # /.etc over /etc: needs no --APP
        try:
            return _shadow.run(registry, main, opts, shown)
        except ConfError as e:
            print(f"confctl: {e}", file=sys.stderr)
            return 2
    if opts.action == "apps":
        wn = max([9] + [len(n) for n in registry.apps])
        wf = max([8] + [len(registry.format_name(a)) for a in registry.apps.values()])
        for name, app in sorted(registry.apps.items()):
            where = "" if registry.builtin(app) or name in generic \
                else f"  [plugin {app.plugin}]"
            print(f"--{name:<{wn}} {registry.format_name(app):<{wf}} {app.description:<34} "
                  f"{', '.join(app.files) or f'({app.argument} required)'}{where}")
        return 0
    if opts.action in ("set", "rm", "test", "explain") and not opts.path:
        parser.error(f"{opts.action} needs " + ("a condition" if opts.action == "test" else
                                                 "a PATH, a calculation or a condition"
                                                 if opts.action == "explain" else "a PATH"))
    if opts.action == "diff":       # diff OTHER [PATH]
        if not opts.path:
            parser.error("diff needs the OTHER file to compare with (- reads stdin)")
        opts.other, opts.path, opts.value = opts.path, " ".join(opts.value) or None, []
    if opts.action == "grep":       # grep PATTERN [PATH]
        if opts.path is None:
            parser.error("grep needs a PATTERN: grep PATTERN [PATH]")
        opts.pattern, opts.path, opts.value = opts.path, " ".join(opts.value) or None, []
    grep_only = [name for name, on in (
        ("-l", opts.as_list), ("-E", opts.regex), ("--ignore-case", opts.ignore_case),
        ("-w", opts.word), ("-v", opts.invert), ("-c", opts.count),
        ("--comments", opts.comments), ("--" + str(opts.field), opts.field),
        ("-C", opts.context is not None), ("-B", opts.before_context is not None),
        ("-A", opts.after_context is not None), ("--headers", opts.headers),
        ("--color", opts.color)) if on]
    if grep_only and opts.action != "grep":
        parser.error(f"{grep_only[0]} only applies to grep")
    if opts.action == "grep":
        if opts.in_place is not None:
            parser.error("grep writes nothing: there -i means ignore case "
                         "(-i SUFFIX and --in-place do not apply)")
        if any(n is not None and n < 0 for n in (opts.context, opts.before_context,
                                                  opts.after_context)):
            parser.error("-C, -A and -B take a number of lines (0 or more)")
        shapes = [n for n, on in (("-l", opts.as_list), ("-c", opts.count)) if on]
        if len(shapes) > 1:
            parser.error("-l and -c do not go together")
        around = opts.context or opts.before_context or opts.after_context or opts.headers
        if around and shapes:
            parser.error(f"-C, -A, -B and --headers do not go with {shapes[0]}")
        if not opts.app:            # grep without --APP: every application's config
            if opts.path:
                parser.error("grep PATTERN PATH needs the application: "
                             "confctl --APP grep PATTERN PATH")
            return _grep.every_app(registry, main, opts, argv)
    if opts.action == "test":       # allow an unquoted condition over several args
        opts.path, opts.value = " ".join([opts.path] + opts.value), []
    if opts.path and opts.value and open_brackets(opts.path):
        for k in range(1, len(opts.value) + 1):     # [?@ =~ x] unquoted: the shell split
            joined = " ".join([opts.path] + opts.value[:k])     # it; joined only when
            if not open_brackets(joined):                       # that closes the [..]
                opts.path, opts.value = joined, opts.value[k:]
                break
    if opts.action in ("undo", "history"):  # [ID] [PATH]
        try:
            opts.entry, opts.path = _undo.split_args(
                ([opts.path] if opts.path else []) + opts.value)
            opts.value = []
            if opts.path is None:
                return history_or_undo(registry, opts)
        except ConfError as e:
            print(f"confctl: {e}", file=sys.stderr)
            return 2
        if not opts.app:
            parser.error(f"{opts.action} PATH needs the application: "
                         f"confctl --APP {opts.action} PATH")
    if opts.value and opts.action not in ("set", "mod", "get", "explain"):
        parser.error("only 'set' and 'mod' take a VALUE")
    if opts.action in ("get", "explain"):   # get EXPR: the words after PATH belong to it
        opts.path = " ".join([opts.path] + opts.value) if opts.path else None
        opts.value = None
    else:                           # set: several words only for a calculation
        opts.nwords = len(opts.value)
        opts.value = " ".join(opts.value) if opts.value else None
    if not opts.app and facts_only(opts):
        try:                        # sys: facts alone need no application
            if opts.action == "explain":
                return show_explanation(opts, None, None, None, None, None)
            if opts.action == "test":
                ok = Cond(None, opts.path)(None)
                if opts.json:
                    report.emit({"result": ok})
                elif not opts.quiet:
                    print("true" if ok else "false")
                return 0 if ok else 1
            calc = Calc(None, None, opts.path)
            value = calc.value() if calc.is_calc() else system_fact(opts.path)
            if opts.json:
                report.emit({"expression": opts.path, "value": value})
            else:
                print(value)
            return 0
        except ConfError as e:
            print(f"confctl: {e}", file=sys.stderr)
            return 2
    if not opts.app:
        parser.error("choose an application, e.g. --git, or a format and a file: --ini FILE")
    if (opts.if_ or opts.unless) and opts.action not in ("get", "show", "set", "mod", "rm"):
        parser.error("--if/--unless only apply to get, show, set, mod and rm")
    if opts.fmt and opts.action not in ("set", "mod", "rm"):
        parser.error("--fmt applies to set, mod and rm; use the fmt action to format a file")
    if opts.effective and opts.action not in ("get", "show", "list", "grep", "test", "explain",
                                              "mod", "lint"):
        parser.error("--effective only reads: get, show, list, grep, test, explain, lint")
    if opts.paths and opts.action != "list":
        parser.error("--paths only applies to list")
    if opts.check and opts.action != "fmt":
        parser.error("--check only applies to fmt")
    if opts.files and opts.action not in ("get", "mod", "list", "grep"):
        parser.error("--files only applies to get, mod, list and grep -l")
    if opts.indent is None:
        opts.unit = None                    # the format's own (Format.fmt_unit)
    elif opts.indent == "tab":
        opts.unit = "\t"
    elif opts.indent.isdigit() and int(opts.indent) <= 16:
        opts.unit = " " * int(opts.indent)
    else:
        parser.error("--indent takes a number of spaces (0-16) or 'tab'")

    app = registry.apps[opts.app]
    if opts.action == "batch":
        try:
            return run_batch(main, app, opts, shown, change_report)
        except ConfError as e:
            print(f"confctl: {e}", file=sys.stderr)
            return 2
    fmt = registry.format_of(app)
    pristine = copy.copy(fmt)               # loading sets state on a format
    path = opts.file or "?"
    try:
        if opts.action == "grep":
            rx = _grep.matcher(opts.pattern, opts.regex, opts.ignore_case, opts.word)
            top = os.path.expanduser(opts.file) if opts.file else None
            if top and fileio.isdir(top) and not opts.effective:
                warn = (lambda msg: None) if opts.quiet else \
                    (lambda msg: print(f"confctl: {msg}", file=sys.stderr))
                return _grep.emit(_grep.searches_in_dir(pristine, top, rx, opts, warn), opts, rx)
        layout = app.layout(opts.file)      # systemd: unit + drop-ins, one override
        if layout is not None:
            path, extra = layout.read[0], [(p, None) for p in layout.read[1:]]
        else:
            path, extra = pick_file(app, opts, fmt), []
        # /.etc over /etc: reads see the shadow applied, changes go into it
        mode = _shadow.mode_for(opts, path, layout)
        opts.real_path = path
        writes = opts.action in ("set", "rm") or (
            opts.action == "mod" and (opts.value is not None or opts.add or opts.fmt))
        if opts.template and mode not in ("combined", "shadow"):
            raise ConfError("--template writes {{ VALUE }} into a shadow file: name the "
                            f"setting of {_shadow.etc_root()}/... without the path, or "
                            f"give the file under {_shadow.shadow_root()}")
        if opts.action == "edit" and mode == "combined" and opts.file and \
                not os.path.isabs(os.path.expanduser(opts.file)):
            raise ConfError(f"edit {opts.file}: give the file as an absolute path: "
                            f"{_shadow.shadow_of(path)} (its shadow) or {path} (the real "
                            f"file); a relative path works from inside {_shadow.shadow_root()}")
        if opts.action == "edit" and mode in ("combined", "shadow") and not _shadow.ROUTE_OFF:
            spath = path if mode == "shadow" else _shadow.shadow_of(path)
            return _shadow.edit_shadow(registry, main, app, opts, os.path.abspath(spath),
                                       shown, change_report)
        if mode == "combined" and writes:
            return _shadow.write_through(registry, main, app, opts, shown, change_report)
        if mode == "combined" and opts.action == "lint":
            return _shadow.lint_with_drift(registry, main, app, opts, shown)
        if mode == "combined" and opts.action not in ("fmt", "edit", "undo", "history"):
            with _shadow.combined(registry, main, app), _shadow.steps():
                return main(opts.argv[1:])
        if mode == "real" and writes and opts.path:
            pin = _shadow.pinned(registry, path, opts.path)
            if pin and opts.strict:
                raise ConfError(f"'{opts.path}' is set by the shadow file {shown(pin)} "
                                "(--strict: nothing changed; change it there, or leave out "
                                "the path to change both)")
            if pin and not opts.quiet:
                print(f"confctl: warning: '{opts.path}' is set by the shadow file "
                      f"{shown(pin)}: the next 'confctl shadow apply' sets it back",
                      file=sys.stderr)
        if mode == "shadow" and not writes and opts.action != "edit" and not _shadow.ROUTE_OFF \
                and fileio.isfile(path):    # what it shows: {{ }}, not the marks
            with _shadow.steps():
                return _shadow.unmasked_output(main, opts, path, type(pristine).__name__)
        if getattr(opts, "text", False):
            if opts.action != "set" or opts.value is None or not opts.path:
                raise ConfError("--text: set PATH TEXT, TEXT the whole block PATH names")
            opts.raw = True                 # the block as written, never a calculation
        if mode == "shadow" and opts.template and opts.value is not None:
            opts.value, opts.raw = "{{ %s }}" % opts.value, True
        if opts.in_place is not None and not opts.dry_run and \
                opts.action in ("set", "mod", "rm", "fmt"):
            LOCKS.lock(path)                # another confctl writing here waits
            if layout is not None:
                LOCKS.lock(layout.write)
        exists = fileio.exists(path)
        if not exists and opts.action not in ("set", "test", "edit"):
            raise NotFound(f"{path}: file does not exist")
        if opts.effective:                  # the application's own view of it
            if opts.action == "mod" and (opts.value is not None or opts.add or opts.fmt):
                raise ConfError("--effective only reads; mod with a VALUE changes the file")
            path, old = app.effective_view(path)
            data, exists, opts.no_include = old, False, True
        else:
            old, data = read_text(path) if exists else ("", "")
        masks = None
        if mode == "shadow":                # a shadow file: its {{ }} kept as marks
            old, masks = _shadow.mask(old, type(pristine).__name__ == "Json")
            opts.no_include = True
        root = fmt.parse(old)
        files = [Loaded(path, data, root, copy.copy(fmt))]
        if exists and not opts.no_include:
            files = load_includes(fmt, files[0], [(x, None) for x in opts.include] + extra,
                                  dropins=layout is None,
                                  main_config=layout is None and app.is_main(path))
        else:
            index_tree(fmt, files)

        # main:PATH / FILE:PATH reads that file alone (systemd: the unit
        # without its drop-ins); changes always go where they belong
        scope, inner = scope_of(opts.path, files) if opts.path else (None, None)
        if scope is not None:
            if opts.action in ("set", "rm", "fmt", "edit") or (
                    opts.action == "mod" and (opts.value is not None or opts.add)):
                where = shown(layout.write) if layout is not None else "the file it is in"
                raise ConfError(f"'{opts.path}' only reads {shown(scope.path)}; changes go to "
                                f"{where}: give the PATH without '{opts.path[:-len(inner)]}' "
                                f"(its value: @{opts.path})")
            fmt, root, files, path, opts.path = alone(pristine, scope), scope.root, [scope], \
                scope.path, inner

        if opts.action == "explain":
            return show_explanation(opts, fmt, root, files, path, layout)
        if opts.action == "diff":
            return show_diff(app, pristine, fmt, root, files, opts)
        if opts.action == "lint":
            return show_lint(app, fmt, root, files, path, opts)
        if opts.action == "grep":
            return _grep.emit([_grep.Search(fmt, root, files, path, rx, opts)], opts, rx)
        if opts.action in ("undo", "history"):
            return key_undo(app, pristine, path, extra, layout, files, opts)

        if opts.path and opts.path.startswith(SYS_PREFIX) and opts.action != "test" \
                and len(calc_tokens(opts.path)) == 1:
            if opts.action in ("get", "show") or (opts.action == "mod" and opts.value is None):
                if opts.json:                       # get sys:nproc: a fact of this machine
                    report.emit({"expression": opts.path, "value": system_fact(opts.path)})
                else:
                    print(system_fact(opts.path))
                return 0
            raise ConfError(f"'{opts.path}' is a fact of this machine, not a setting: use it "
                            f"in a VALUE (set KEY '{opts.path} * 2') or a condition")

        if opts.action == "edit":
            return edit_config(app, fmt, root, files, path, layout, opts)

        def tag(node):                      # --files: say which file it is in
            return f"{shown(source(fmt, node) or path)}: " if opts.files else ""

        if opts.action == "test":
            ok = Cond(fmt, opts.path)(root)
            if opts.json:
                report.emit({"result": ok})
            elif not opts.quiet:
                print("true" if ok else "false")
            return 0 if ok else 1

        def file_header(f, first):          # '# File: PATH': stderr, so stdout
            sys.stdout.flush()              # holds only the config text
            sys.stderr.write(("" if first else "\n") + f"# File: {shown(f)}\n#\n\n")
            sys.stderr.flush()

        if opts.action == "mod":            # get or set, whichever the words ask for
            opts.action = "set"
            if opts.value is None and not (opts.add or opts.fmt):
                if opts.path is None:
                    opts.action = "get"                 # mod: the whole config
                elif not opts.raw and any(t in CALC_OPS + CALC_ASSIGN
                                          for t in calc_tokens(opts.path)):
                    if not Calc(fmt, root, opts.path).has_assign():
                        opts.action = "get"             # mod 'a.size / 4': the result
                elif resolve(fmt, root, fmt.normalize(parse_path(opts.path), root)):
                    opts.action = "get"                 # mod PATH: what is there

        # --if / --unless: checked for each target (gate_ok), so a condition
        # on the same blocks as the target picks the targets it holds for;
        # get / show (and mod without VALUE) only show the targets it passes
        opts.warn = lambda msg: print(f"confctl: warning: {msg}", file=sys.stderr)
        opts.gate = [(Cond(fmt, expr), want)
                     for expr, want in ((opts.if_, True), (opts.unless, False)) if expr is not None]

        if opts.action == "get" and opts.path and not opts.raw:
            calc = Calc(fmt, root, opts.path)
            if calc.has_assign():
                raise ConfError("get does not change the file; use set for +=, -=, *=, /=")
            if calc.is_calc() and opts.gate:
                raise ConfError("--if/--unless do not apply to a calculation")
            if calc.is_calc():
                if opts.json:
                    report.emit({"expression": opts.path, "value": calc.value()})
                else:
                    print(calc.value())
                return 0
        if opts.action in ("get", "show", "list"):
            if opts.path:
                hits = resolve(fmt, root, fmt.normalize(parse_path(opts.path), root))
                if not hits:
                    raise NotFound(f"'{opts.path}' not found in {path}")
            else:
                hits = [(None, root)]
            if opts.gate:
                hits = [(p, n) for p, n in hits
                        if gate_ok(fmt, root, opts, n.entry if isinstance(n, Part) else n)]
                if not hits:
                    if not opts.quiet:
                        print(f"{shown(path)}: condition not met", file=sys.stderr)
                    return 1
            if opts.json and not (opts.action == "list" and opts.paths):
                lines = report.Lines(files)
                if opts.action == "list" or hits[0][1] is root:
                    keep = None if hits[0][1] is root else {
                        id(n.entry if isinstance(n, Part) else n) for _, n in hits}
                    report.emit(report.list_records(fmt, root, files, lines, path, shown,
                                                    keep, opts.all))
                else:
                    paths = node_paths(fmt, root)
                    report.emit([report.hit_record(fmt, root, files, p, n, opts.path, lines,
                                                   paths, hit_path, path, shown)
                                 for p, n in hits])
                return 0
            if opts.action == "list" and opts.paths:
                paths = node_paths(fmt, root)
                if opts.path:
                    out = [paths.get(id(node), opts.path) for _, node in hits]
                    if opts.json:
                        report.emit(out)
                    else:
                        print("\n".join(out))
                else:                       # whole file: every block, in file order
                    blocks = {}
                    stack = [root]
                    while stack:
                        for c in kids(fmt, stack.pop()):
                            if c.kind == "section":
                                blocks[id(c)] = c
                                stack.append(c)
                    printed = []
                    for nid, p in paths.items():
                        line = tag(blocks[nid]) + p if nid in blocks else None
                        if line and line not in printed:
                            printed.append(line)
                    if opts.json:
                        report.emit(printed)
                    elif printed:
                        print("\n".join(printed))
                return 0
            if opts.action == "list" and opts.path and all(
                    n.kind == "entry" and fmt.command(n.entry.name if isinstance(n, Part) else n.name)
                    and (not isinstance(n, Part) or n.level) for _, n in hits):
                for line in command_rows(fmt, root, hits):
                    print(line)
                return 0
            if opts.action == "list" and not any(isinstance(n, Part) for _, n in hits):
                if hits[0][1] is root:
                    rows = list_lines(fmt, root, every=opts.all)
                else:
                    rows = list_lines(fmt, root, keep={id(n) for _, n in hits},
                                      inside=False, every=opts.all)
                for line, node in rows:
                    print(tag(node) + line)
                return 0
            # several matches: each one's full path (which names its parents,
            # e.g. the server_name of a location's server) as a comment on
            # stderr, so stdout stays the plain values / blocks
            heads = not opts.quiet and hits[0][1] is not root and (
                len(hits) > 1 or (opts.files and hits[0][1].kind == "section"))
            paths = node_paths(fmt, root) if heads else {}
            last = None                     # get/show: '# File: PATH' whenever the
            for parent, node in hits:       # file the next result comes from changes
                if (opts.action in ("get", "show") and node is not root
                        and not (opts.quiet or opts.files)):
                    f = source(fmt, node) or path
                    if f != last:
                        file_header(f, last is None)
                        last = f
                if heads:
                    where = hit_path(fmt, root, node, opts.path, paths)
                    src = f"{shown(source(fmt, node) or path)}: " if opts.files else ""
                    sys.stdout.flush()
                    print(f"# {src}{where}", file=sys.stderr, flush=True)
                if isinstance(node, Part):
                    print(tag(node) + (f"{opts.path} = {node.value}"
                                       if opts.action == "list" else node.value))
                elif node is root:          # no PATH: the whole config, each file
                    for k, rec in enumerate(files):  # after a '# File: PATH' header
                        if not opts.quiet:
                            file_header(rec.path, k == 0)
                        sys.stdout.write(rec.fmt.render(rec.root))
                elif node.kind == "entry" and opts.action == "get":
                    print(tag(node) + fmt.display(node))
                else:
                    print(render_part(fmt, node, real_parent(fmt, parent, node)))
            if opts.action == "get" and opts.path and not opts.quiet:
                notes = overridden(fmt, pristine, files, hits, opts.path)
                if notes:                   # what the result overrides: stderr
                    sys.stdout.flush()
                    print("\n".join(["#", "# overridden:"] + [f"#   {n}" for n in notes]),
                          file=sys.stderr, flush=True)
            return 0

        if opts.action == "set" and opts.value is not None and not opts.raw:
            ref = reference(fmt, root, opts.value, files, pristine)   # set PATH @OTHER
            if ref is None and scope_of(opts.value, files)[0] is not None:
                # main:OTHER / FILE:OTHER as a value means its value, as with @
                ref = reference(fmt, root, "@" + opts.value, files, pristine, opts.value)
            elif ref is None and not opts.quiet and is_path_value(fmt, root, opts.value):
                print(f"confctl: note: '{opts.value}' is stored as text; for the value of "
                      f"that setting use @{opts.value}", file=sys.stderr)
            if ref is not None:
                opts.value, opts.raw = ref, True

        steps = None
        if layout is not None and opts.action in ("set", "rm", "fmt"):
            # every change goes into the layout's write file (systemd: the
            # override); the config as it is used decides --if and the values
            if opts.gate:
                if not all(cond(root, []) == want for cond, want in opts.gate):
                    raise CondNotMet("condition not met")
                opts.gate = []
            mfmt, mroot, wpath = fmt, root, layout.write
            segs = fmt.normalize(parse_path(opts.path), root) if opts.path else None
            if opts.action == "set" and not opts.raw:
                v = opts.value
                inplace = (v is None and any(t in CALC_OPS + CALC_ASSIGN
                                             for t in calc_tokens(opts.path))) or \
                    (v is not None and calc_tokens(f"{opts.path} {v}")[1:2]
                     in ([op] for op in CALC_ASSIGN))
                calc = Calc(fmt, root, v) if v is not None and not inplace else None
                if inplace or (calc is not None and calc.is_calc() and calc.assigns):
                    raise ConfError("+=, -=, *=, /= change a value where it is; here every "
                                    f"change goes to {shown(wpath)}: use set KEY 'KEY + N'")
                if calc is not None and calc.is_calc():
                    opts.value, opts.raw = calc.value(), True
                elif calc is not None:
                    got = command_calc(fmt, root, opts.path, v)
                    if got is not None:
                        opts.value, opts.raw = got, True
            elsewhere = segs is not None and any(
                os.path.realpath(source(fmt, n.entry if isinstance(n, Part) else n) or path)
                != os.path.realpath(wpath) for _, n in resolve(fmt, root, segs))
            # a part of a command line the write file does not have yet: the
            # lines that count now are copied there first, then changed
            whole = strip_groups(opts.path) if segs and fmt.command(segs[-1][0]) \
                and seg_groups(segs[-1]) else None
            counting = [entry_text(n) for _, n in resolve(fmt, root, fmt.normalize(
                parse_path(whole), root))] if whole else []
            fmt = copy.copy(pristine)
            wexists = fileio.exists(wpath)
            wold, wdata = read_text(wpath) if wexists else ("", "")
            root = fmt.parse(wold)
            files = [Loaded(wpath, wdata, root, copy.copy(fmt))]
            index_tree(fmt, files)
            path = wpath
            copied = []
            wsegs = fmt.normalize(parse_path(whole), root) if whole else None
            if counting and not resolve(fmt, root, wsegs):
                there = [fmt.display(n) for _, n in resolve(fmt, root, wsegs, every=True)]
                copied = app.override_steps(whole, counting[0], False, there, True) + \
                    [(whole, ln, True) for ln in counting[1:]]
            if opts.action == "set" and opts.value is not None:
                here = [fmt.display(n) if not isinstance(n, Part) else n.value
                        for _, n in resolve(fmt, root, fmt.normalize(parse_path(opts.path), root),
                                            every=True)]
                steps = copied + app.override_steps(opts.path, opts.value, opts.add, here,
                                                    elsewhere)
            if opts.action == "rm" and copied:
                add = opts.add
                for p, v, a in copied:
                    opts.add = a
                    do_set(fmt, root, p, v, opts)
                opts.add = add
            elif opts.action == "rm" and not resolve(
                    fmt, root, fmt.normalize(parse_path(opts.path), root)) and elsewhere:
                where = sorted({shown(source(mfmt, n) or "?") for _, n in resolve(mfmt, mroot, segs)})
                raise ConfError(f"'{opts.path}' is set in {', '.join(where)}, not in {shown(wpath)}; "
                                "set it here to override it ('KEY=' empty clears a list)")

        if opts.action == "set":
            value = opts.value

            def apply_assigns(calc, key=None, result=None):
                """Write the +=, -=, *=, /= updates of an evaluated Calc."""
                changed = {}
                todo = [a for a in calc.assigns if gate_ok(fmt, root, opts, a[1])]
                if key is None and calc.assigns and not todo:
                    raise CondNotMet("condition not met")
                for word, node, q, rest in todo:
                    new = format_quantity(q, calc.decimals, calc.pin) + rest
                    store(fmt, node, new)       # a part (name[0]) keeps its old text
                    changed[word] = new if isinstance(node, Part) else fmt.display(node)
                if key is not None:
                    changed[key] = result
                if not opts.quiet:
                    for word, val in changed.items():
                        print(f"{word} = {val}", file=sys.stderr)

            # in place: set 'mysqld.port += 4'  /  set mysqld.port += 4 (no KEY)
            expr = None
            if not opts.raw:
                if value is None:
                    if any(t in CALC_OPS + CALC_ASSIGN for t in calc_tokens(opts.path)):
                        expr = opts.path
                elif calc_tokens(f"{opts.path} {value}")[1:2] in ([op] for op in CALC_ASSIGN):
                    expr = f"{opts.path} {value}"
            if expr is not None:
                calc = Calc(fmt, root, expr)
                if not calc.has_assign():
                    first = next((t for t in calc.toks if t not in CALC_OPS + ("(", ")")), "PATH")
                    raise ConfError(f"'{expr}' names no setting to store the result in: use "
                                    f"set KEY '{expr}', or an assignment such as "
                                    f"'{first} += 4'")
                if not calc.is_calc():
                    calc._run(dry=True)             # raises the syntax error
                calc.value()
                apply_assigns(calc)
            else:
                if value is not None and not opts.raw:
                    calc = Calc(fmt, root, value)
                    if calc.is_calc():
                        value = calc.value()
                        if calc.assigns:
                            apply_assigns(calc, opts.path, value)
                    elif calc.has_assign():
                        calc._run(dry=True)         # raises the syntax error
                    elif command_calc(fmt, root, opts.path, value) is not None:
                        value = command_calc(fmt, root, opts.path, value)
                    elif opts.nwords > 1 or (len(calc.toks) > 1
                                             and is_setting(fmt, root, calc.toks[0])):
                        raise ConfError(f"'{value}' is not a valid calculation; check the "
                                        "operators, or use --raw to store it as text")
                for p, v, add in steps or [(opts.path, value, opts.add)]:
                    opts.add = add
                    do_set(fmt, root, p, v, opts)
        elif opts.action == "rm":
            do_rm(fmt, root, opts.path, opts)
        elif opts.action == "fmt" and opts.path:    # one block, re-indented
            reindent_blocks(fmt, root, opts.path)

        # every file of the config that changed is written (fmt: all of them)
        changed = []
        for rec in files:
            new = restore_style(rec.fmt.render(rec.root), rec.data)
            if masks is not None and rec is files[0]:
                new = _shadow.unmask(new, masks)
            whole = (opts.action == "fmt" and not opts.path) or (opts.fmt and new != rec.data)
            if whole:
                new = restore_style(reformat(rec.fmt, rec.root,
                                                     opts.unit or rec.fmt.fmt_unit, opts.align),
                                    rec.data, False)
            if whole or opts.action == "fmt":       # fmt PATH: checked the same way
                try:
                    verify_format(rec.fmt, rec.root, new.lstrip("\ufeff").replace("\r\n", "\n"))
                except ConfError as e:
                    raise ConfError(f"{rec.path}: {e}")
            if new != rec.data:
                changed.append((rec, new))
        if _commit.BATCH is not None:       # a batch line: kept for the end
            _commit.BATCH.collect(files, changed, app)
            return 0
        changed = _commit.drop_empty(app, changed)
        if opts.check:
            if changed and not opts.quiet:
                for rec, _ in changed:
                    print(f"{shown(rec.path)}: not formatted (run: confctl fmt)", file=sys.stderr)
            return 1 if changed else 0
        if not changed:
            if opts.json:
                report.emit({"changed": False, "written": False, "files": []})
            elif not opts.quiet:
                print(f"{path}: no change", file=sys.stderr)
            return 0
        if opts.dry_run or opts.in_place is None:
            if opts.json:
                report.emit(change_report(changed, False))
                return opts.changed_exit
            for rec, new in changed:
                sys.stdout.writelines(_commit.for_terminal(_commit.diff_lines(rec, new, shown)))
            if not opts.dry_run and not opts.quiet:
                print("confctl: dry run, nothing written (add -i to write)", file=sys.stderr)
            return opts.changed_exit

        def say(msg):
            if not opts.quiet:
                print(msg, file=sys.stderr)
        written = commit(app, [(rec, new, rec is files[0] and app.is_private(rec.path))
                               for rec, new in changed], opts, files[0].path, shown, say)
        for p, how in written:
            say(_commit.written_message(p, how, shown))
        if opts.json:
            report.emit(change_report(changed, True))
        err = app.after_write([rec.path for rec, _ in changed])     # systemd: daemon-reload
        if err:
            print(f"confctl: {err}", file=sys.stderr)
            return 2
        return opts.changed_exit
    except CondNotMet:
        if not opts.quiet:
            print(f"{shown(path)}: condition not met, nothing changed", file=sys.stderr)
        return 0
    except NotFound as e:
        print(f"confctl: {e}", file=sys.stderr)
        why = explain_missing(fmt, root, opts.path) if opts.path and "root" in locals() \
            and not opts.quiet and not str(e).startswith("no '") else None
        if why:
            print(f"confctl: {why}", file=sys.stderr)
        return 1
    except (ConfError, ValueError, OSError) as e:
        print(f"confctl: {e}", file=sys.stderr)
        return 2
