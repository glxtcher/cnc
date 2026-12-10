"""edit: the config in $EDITOR at the line PATH names, with the
application's check after it."""
import copy
import os
import shlex
import subprocess
import sys

from . import history
from .core import resolve, shown, source
from .fileio import read_text, write_atomic
from .tree import ConfError, NotFound, Part, parse_path


def node_line(fmt, files, node, target):
    """The line `node` starts on in file `target` (for the editor), or None:
    the n-th line of the file that reads like the node's first line, n
    being its position among the nodes that start that way."""
    first = next((ln.strip() for ln in (node.raw or node.text or "").split("\n") if ln.strip()),
                 None)
    rec = next((r for r in files if os.path.realpath(r.path) == os.path.realpath(target)), None)
    if not first or rec is None:
        return None
    same, stack = [], list(reversed(rec.root.children))
    while stack:
        c = stack.pop()
        if next((ln.strip() for ln in (c.raw or c.text or "").split("\n") if ln.strip()),
                None) == first:
            same.append(c)
        stack.extend(reversed(c.children or []))
    n = next((i for i, c in enumerate(same) if c is node), 0)
    hits = [i for i, ln in enumerate(read_text(target)[0].split("\n"), 1) if ln.strip() == first]
    return hits[n] if n < len(hits) else (hits[0] if hits else None)


# ------------------------------------------------- edits that were not saved
# An edit that cannot be saved (the check fails, a write fails, the editor
# fails, the text does not read) is kept, so the work is not lost:
# $CONFCTL_EDITS, else /var/lib/confctl/edits for root and
# $XDG_STATE_HOME/confctl/edits (~/.local/state) for others.  The next edit
# of the same file offers to go on with it.

def rescue_dir():
    d = os.environ.get("CONFCTL_EDITS", "")
    if d:
        return d
    if hasattr(os, "geteuid") and os.geteuid() == 0:
        return "/var/lib/confctl/edits"
    base = os.environ.get("XDG_STATE_HOME") or os.path.expanduser("~/.local/state")
    return os.path.join(base, "confctl", "edits")


def _rescue_name(path):
    """/.etc/nginx/nginx.conf -> .etc__nginx__nginx.conf"""
    return os.path.abspath(path).lstrip("/").replace("/", "__")


def rescue(path, text):
    """Keep `text`, an edit of `path` that was not saved -> where it is (or
    None when it cannot be kept)."""
    import time
    d = rescue_dir()
    kept = rescued(path)
    if kept and read_text(kept[0])[0] == text:
        return kept[0]                      # kept already
    try:
        os.makedirs(d, mode=0o700, exist_ok=True)
        keep = os.path.join(d, time.strftime("%Y%m%d-%H%M%S-") + _rescue_name(path))
        fd = os.open(keep, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        with os.fdopen(fd, "w", encoding="utf-8", newline="") as f:
            f.write(text)
        return keep
    except OSError as e:
        print(f"confctl: warning: the edit could not be kept in {d}: {e.strerror or e}",
              file=sys.stderr)
        return None


def rescued(path):
    """The kept edits of `path`, the newest first."""
    d, name = rescue_dir(), _rescue_name(path)
    try:
        names = os.listdir(d)
    except OSError:
        return []
    return sorted((os.path.join(d, n) for n in names if n[16:] == name), reverse=True)


def forget(path, upto):
    """The edit kept in `upto` is saved (or kept anew): it goes, and so do
    the older kept edits of `path`, which it took over."""
    if not upto:
        return
    for k in rescued(path):
        if os.path.basename(k) <= os.path.basename(upto):
            try:
                os.unlink(k)
            except OSError:
                pass


def say_rescued(keep, path):
    if keep:
        print(f"confctl: your edit is kept in {keep}; the next 'edit' of {shown(path)} "
              "offers to go on with it", file=sys.stderr)


def resume(path):
    """Before an edit: a kept edit of `path` -> its text when the user goes
    on with it (the file is then removed once saved), else None."""
    kept = rescued(path)
    if not kept:
        return None, None
    stamp = os.path.basename(kept[0])[:15]
    when = f"{stamp[:4]}-{stamp[4:6]}-{stamp[6:8]} {stamp[9:11]}:{stamp[11:13]}"
    answer = ask(f"confctl: an edit of {shown(path)} from {when} was not saved "
                 f"({kept[0]}): go on with it? [y]es [n]o [d]elete it [y] ", "y")
    if answer.startswith("d"):
        for k in kept:
            os.unlink(k)
        return None, None
    if not answer.startswith("y"):
        return None, None
    return read_text(kept[0])[0], kept[0]


def ask(question, default="e"):
    """An answer from the terminal, lower case; an empty line is `default`.
    With no terminal the answer is 'k' (keep)."""
    try:
        with open("/dev/tty") as tty:
            sys.stderr.write(question)
            sys.stderr.flush()
            return tty.readline().strip().lower() or default
    except OSError:
        return "k"


def editor():
    """The editor command: $CONFCTL_EDITOR, $VISUAL, $EDITOR, else nano,
    where the Tab key puts in 4 spaces (as confctl indents)."""
    for var in ("CONFCTL_EDITOR", "VISUAL", "EDITOR"):
        if os.environ.get(var, "").strip():
            return shlex.split(os.environ[var])
    return ["nano", "--tabstospaces", "--tabsize=4"]


def mixed_indent(text):
    """A note when some lines are indented with tabs and others with
    spaces: they look alike in an editor and not in a diff."""
    tabs, spaces = [], []
    for n, l in enumerate(text.split("\n"), 1):
        lead = l[:len(l) - len(l.lstrip(" \t"))]
        if lead and l.strip():
            (tabs if "\t" in lead else spaces).append(n)
    if not tabs or not spaces:
        return None
    few, how, rest = (tabs, "a tab", "spaces") if len(tabs) <= len(spaces) \
        else (spaces, "spaces", "tabs")
    where = ", ".join(map(str, few[:8])) + (", ..." if len(few) > 8 else "")
    return (f"line{'s' if len(few) > 1 else ''} {where}: indented with {how}, "
            f"the others with {rest}")


def edit_config(app, fmt, root, files, path, layout, opts):
    """edit [PATH]: the editor (see editor()) on the file, at the
    line where PATH is; systemd units: systemctl edit."""
    cmd = layout.edit() if layout is not None and callable(layout.edit) else \
        layout.edit if layout is not None else None
    if cmd:
        if not opts.quiet:
            print("confctl: " + " ".join(cmd), file=sys.stderr)
        return subprocess.call(cmd)                 # it reloads systemd itself
    target, line = (layout.write if layout is not None else path), None
    if opts.path and layout is None:
        hits = resolve(fmt, root, fmt.normalize(parse_path(opts.path), root))
        if not hits:
            raise NotFound(f"'{opts.path}' not found in {path}")
        node = hits[0][1].entry if isinstance(hits[0][1], Part) else hits[0][1]
        target = source(fmt, node) or path
        line = node_line(fmt, files, node, target)
    cmd = editor()
    before = read_text(target)[1] if os.path.exists(target) else None
    check = None if opts.validate == "no" else app.validator(files[0].path)
    passed = check.run()[0] if check is not None else False
    made = None
    if layout is not None and not os.path.isdir(os.path.dirname(target)):
        made = os.path.dirname(target)              # a new drop-in directory
        os.makedirs(made)
    while True:
        rc = subprocess.call(cmd + ([f"+{line}"] if line else []) + [target])
        after = read_text(target)[1] if os.path.exists(target) else None
        if after == before or check is None:
            break
        ok, out = check.run()
        if ok or not passed:
            break
        print(f"confctl: {check.label} fails with this change:\n{out}", file=sys.stderr)
        answer = ask("(e)dit again, (k)eep it as it is, (u)ndo the change? [e] ")
        if answer.startswith("k"):
            break
        if answer.startswith("u"):              # as it was before; the edit is kept
            say_rescued(rescue(target, read_text(target)[0]), target)
            if before is None:
                os.unlink(target)
            else:
                write_atomic(target, before, False, "")
            print(f"{shown(target)}: change undone", file=sys.stderr)
            return 1
    if made and after is None:
        os.rmdir(made)                              # nothing saved: leave no trace
    if after == before:
        if not opts.quiet:
            print(f"{shown(target)}: no change", file=sys.stderr)
        return rc
    try:
        copy.copy(fmt).parse(read_text(target)[0])
    except ConfError as e:
        print(f"confctl: warning: {shown(target)} does not read back: {e}", file=sys.stderr)
    history.record(app.name, files[0].path, getattr(opts, "argv", None), [(target, before)])
    if not opts.quiet:
        print(f"{shown(target)}: updated", file=sys.stderr)
    from . import services                      # --reload: what changed
    services.note(app, target, before, read_text(target)[0] if os.path.exists(target) else None)
    err = app.after_write([target])
    if err:
        print(f"confctl: {err}", file=sys.stderr)
        return 2
    return rc
