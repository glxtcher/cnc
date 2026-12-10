"""batch: several commands as one change.  Each line is a confctl command
without the application (set PATH VALUE, rm PATH, test EXPR, ...); every
line sees what the lines before it changed, nothing is written until the
last line ran, and then every changed file is written together: one diff,
one check of the application, one after_write (systemd: daemon-reload).
A line that fails, or a test that is false, stops the batch and nothing is
written."""
import os
import shlex
import sys

from . import commit as _commit
from . import fileio, report
from .tree import ConfError

LINE_ACTIONS = ("set", "mod", "rm", "test", "get", "show", "list", "grep", "fmt")
SHADOW = False          # shadow apply: its lines are generated, so no note per line


def writes(words):
    """Does a batch line change files (set, rm, fmt, mod with a value)?"""
    if words[0] in ("set", "rm", "fmt"):
        return True
    return words[0] == "mod" and len([w for w in words[1:] if not w.startswith("-")]) > 1


class Batch:
    """What the lines changed: real path -> (path, data as read, private)."""

    def __init__(self):
        self.orig, self.main = {}, None

    def collect(self, files, changed, app):
        if self.main is None:
            self.main = files[0].path
        for rec, new in changed:
            k = fileio._key(rec.path)
            if k not in self.orig:
                self.orig[k] = (rec.path, rec.data, rec is files[0] and app.is_private(rec.path))
            fileio.OVERLAY[k] = new


class _Rec:
    def __init__(self, path, data):
        self.path, self.data = path, data


def script_lines(text):
    """-> [(line number, words)]: shell quoting, # comments, a backslash at
    the end of a line continues it, and so does a quote opened at the start
    of a word: a value over several lines (set PATH '...' --text).  A quote
    inside a word left open (it's) is an error on its line, not the start
    of a value that takes in the next lines."""
    out, buf, start = [], "", None
    for n, line in enumerate(text.split("\n"), 1):
        if start is None:
            start = n
        if line.rstrip().endswith("\\") and not line.rstrip().endswith("\\\\"):
            buf += line.rstrip()[:-1] + " "
            continue
        buf += line
        try:
            words = shlex.split(buf, comments=True)
        except ValueError as e:
            at = _open_quote(buf) if "quotation" in str(e) else None
            if at is not None and at > 0 and not buf[at - 1].isspace():
                raise ConfError(f"line {start + buf.count(chr(10), 0, at)}: the quote in "
                                f"{_word_at(buf, at)!r} is not closed (quote the value, or "
                                f"escape it: it\\'s)")
            if at is not None and n < len(text.split("\n")):
                buf += "\n"                # a quoted value goes on (a block as text)
                continue
            raise ConfError(f"line {start}: {e}")
        if words:
            out.append((start, words))
        buf, start = "", None
    return out


def _open_quote(text):
    """Where the quote that is still open at the end of `text` starts (as
    shlex reads it: '...' plain, "..." with \\ escapes, # comments), or None."""
    quote, at, i, n = None, None, 0, len(text)
    while i < n:
        ch = text[i]
        if quote:
            if quote == '"' and ch == "\\":
                i += 1
            elif ch == quote:
                quote = None
        elif ch == "\\":
            i += 1
        elif ch in "'\"":
            quote, at = ch, i
        elif ch == "#" and (i == 0 or text[i - 1].isspace()):
            while i < n and text[i] != "\n":
                i += 1
        i += 1
    return at if quote else None


def _word_at(text, at):
    s = at
    while s > 0 and not text[s - 1].isspace():
        s -= 1
    e = text.find("\n", at)
    return text[s:e if e >= 0 else len(text)].split()[0]


def inherited(opts):
    """Options of the batch command that every line gets."""
    out = []
    for inc in opts.include:
        out += ["--include", inc]
    for flag, on in (("--no-include", opts.no_include), ("--strict", opts.strict),
                     ("--keep-comments", opts.keep_comments), ("--no-align", not opts.align)):
        if on:
            out.append(flag)
    if opts.indent is not None:
        out += ["--indent", opts.indent]
    return out


def run_batch(main, app, opts, shown, change_report):
    """confctl --APP [FILE] batch [SCRIPT|-] [-i ...] -> exit code"""
    src = opts.path or "-"
    try:
        text = sys.stdin.read() if src == "-" else open(os.path.expanduser(src)).read()
    except OSError as e:
        raise ConfError(f"batch: {e}")
    lines = script_lines(text)
    head = [f"--{app.name}"] + ([opts.file] if opts.file else [])

    def say(msg):
        if not opts.quiet:
            print(msg, file=sys.stderr)

    batch, overlay = Batch(), {}
    fileio.OVERLAY, _commit.BATCH = overlay, batch
    done = []                               # (words, changed: True/False/None)
    try:
        for n, words in lines:
            if words[0] not in LINE_ACTIONS:
                raise ConfError(f"line {n}: '{words[0]}' is not a batch command; there are: "
                                + ", ".join(LINE_ACTIONS))
            if words[0] != "grep" and any(   # grep -i: ignore case
                    w in ("-i", "--in-place", "-n", "--dry-run") or w.startswith("-i")
                    and not w.startswith("--") for w in words[1:]):
                raise ConfError(f"line {n}: -i and -n go on the batch command, not on a line")
            argv = head + words + inherited(opts) + (
                ["-q"] if words[0] in ("set", "mod", "rm", "fmt", "test") else [])
            before = dict(overlay)
            try:
                rc = main(argv)
            except SystemExit as e:             # a usage error of the line
                rc = e.code if isinstance(e.code, int) else 2
            done.append((words, (overlay != before) if writes(words) else None))
            if rc:
                what = "is false" if words[0] == "test" and rc == 1 else "failed"
                print(f"confctl: batch line {n} ({shlex.join(words)}) {what}: nothing "
                      "written", file=sys.stderr)
                return rc
    finally:
        fileio.OVERLAY, _commit.BATCH = None, None
    return finish(app, opts, batch, overlay, shown, change_report, say,
                  [(n, words, did) for (n, _), (words, did) in zip(lines, done)])


def finish(app, opts, batch, overlay, shown, change_report, say, done=None):
    """Write what a batch changed: one diff, one check, one history entry.
    done: [(line number, words, changed)] for the notes and the history."""
    changed = [(_Rec(path, data), overlay[k], private)
               for k, (path, data, private) in batch.orig.items()
               if k in overlay and overlay[k] != data]
    changed = _commit.drop_empty(app, changed)
    if changed and not SHADOW:
        for n, words, did in done or ():
            if did is False:
                say(f"batch: line {n} ({shlex.join(words)}): no change")
    if not changed:
        if opts.json:
            report.emit({"changed": False, "written": False, "files": []})
        if not SHADOW and done is not None:
            say("batch: no change")
        return 0
    if opts.dry_run or opts.in_place is None:
        if opts.json:
            report.emit(change_report([(r, n) for r, n, _ in changed], False))
            return opts.changed_exit
        for rec, new, _ in changed:
            sys.stdout.writelines(_commit.for_terminal(_commit.diff_lines(rec, new, shown)))
        if not opts.dry_run and not SHADOW:
            say("confctl: dry run, nothing written (add -i to write)")
        return opts.changed_exit
    if done is not None:
        opts.batch_lines = [(words, did) for _, words, did in done]   # kept in the history
    written = _commit.commit(app, changed, opts, batch.main, shown, say)
    if opts.json:
        report.emit(change_report([(r, n) for r, n, _ in changed], True))
    for p, how in written:
        say(_commit.written_message(p, how, shown))
    err = app.after_write([p for p, _ in written])
    if err:
        print(f"confctl: {err}", file=sys.stderr)
        return 2
    return opts.changed_exit
