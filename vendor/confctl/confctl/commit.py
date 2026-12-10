"""Writing a change: locks, the changed-since-read check, the application's
own config check (nginx -t, sshd -t, ...) with rollback, backups and the
after_write hook (systemd: daemon-reload)."""
import difflib
import os
import re
import shlex
import shutil
import subprocess
import sys
import time

from . import history
from .fileio import backup_path, read_text, write_atomic
from .tree import ConfError

try:
    import fcntl
except ImportError:                         # not on Windows: no locks there
    fcntl = None

LOCK_TIMEOUT = float(os.environ.get("CONFCTL_LOCK_TIMEOUT") or 10)
CHECK_TIMEOUT = 60
SBIN = ("/usr/local/sbin", "/usr/sbin", "/sbin")


class Locks:
    """Exclusive flock(2) locks on directories, held until the process ends:
    two confctl runs changing files in the same directory wait for each
    other.  Programs that do not lock (editors, package managers) are caught
    by the check that a file did not change since it was read."""

    def __init__(self):
        self.held = {}

    def lock(self, path, timeout=LOCK_TIMEOUT):
        if fcntl is None:
            return
        d = os.path.realpath(path if os.path.isdir(path) else os.path.dirname(path) or ".")
        while not os.path.isdir(d):         # a directory still to be created
            d = os.path.dirname(d)
        if d in self.held:
            return
        try:
            fd = os.open(d, os.O_RDONLY)
        except OSError:
            return                          # cannot open it: not locked
        deadline = time.monotonic() + timeout
        while True:
            try:
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except BlockingIOError:
                if time.monotonic() >= deadline:
                    os.close(fd)
                    raise ConfError(f"another confctl is changing files in {d}; "
                                    "nothing written, try again")
                time.sleep(0.05)
            except OSError:
                os.close(fd)                # a file system without locks
                return
        self.held[d] = fd


LOCKS = Locks()
AFTER_WRITE = []        # functions called with the paths a commit wrote
BATCH = None            # a running batch (confctl.batch.Batch): changes are kept, not written


def which(name):
    """A program on PATH, or in the sbin directories (sshd, nginx for users);
    CONFCTL_SBIN: other sbin directories (the tests: none)."""
    sbin = os.environ.get("CONFCTL_SBIN", os.pathsep.join(SBIN))
    return shutil.which(name) or (shutil.which(name, path=sbin) if sbin else None)


class Check:
    """An application's check of its config: argv (it fails when it exits
    non-zero, or when its output matches `error`), or func() -> (ok, output)."""

    def __init__(self, argv=None, error=None, func=None, label=None):
        self.argv, self.error, self.func = argv, error, func
        self.label = label or shlex.join([os.path.basename(argv[0])] + list(argv[1:])) \
            if argv else (label or "the check")

    def run(self):
        if self.func is not None:
            return self.func()
        try:
            p = subprocess.run(self.argv, stdin=subprocess.DEVNULL, capture_output=True,
                               text=True, timeout=CHECK_TIMEOUT)
        except subprocess.TimeoutExpired:
            return False, f"{self.label}: no answer after {CHECK_TIMEOUT}s"
        except OSError as e:
            return False, str(e)
        out = (p.stdout + p.stderr).strip()
        bad = p.returncode != 0 or (self.error is not None and re.search(self.error, out))
        return not bad, out


def unchanged(path, data):
    """Is the file still as it was read (data '' = did not exist)?"""
    try:
        return read_text(path)[1] == data
    except FileNotFoundError:
        return data == ""
    except (OSError, UnicodeDecodeError):
        return False


def write_backup(path, data, st, suffix):
    """The file as it was before (data) next to it, as -iSUFFIX asks, with
    its mode and owner."""
    bak = backup_path(path, suffix)
    os.makedirs(os.path.dirname(bak) or ".", exist_ok=True)
    with open(bak, "w", encoding="utf-8", newline="") as f:
        f.write(data)
    if st is not None:
        os.chmod(bak, st.st_mode & 0o7777)
        try:
            os.chown(bak, st.st_uid, st.st_gid)
        except OSError:
            pass


def commit(app, changed, opts, main, shown, say):
    """Write [(rec, new text, private)] together.  Every file must still be
    as it was read.  With a check for the application (opts.validate auto
    or yes), it runs before and after the files are written: when it held
    before and fails after, the files are put back and nothing is changed.
    say(msg): a message on stderr (unless -q).  -> [(path, how)]"""
    for rec, _, _ in changed:
        LOCKS.lock(rec.path)
    for rec, _, _ in changed:
        if not unchanged(rec.path, rec.data):
            raise ConfError(f"{shown(rec.path)} changed since confctl read it; nothing "
                            "written, run it again")
    check = None if opts.validate == "no" else app.validator(main)
    if check is None and opts.validate == "yes":
        raise ConfError(f"--validate: --{app.name} has no check of its config, or its "
                        "program is not installed; nothing written")
    before = check.run() if check is not None else None
    stats = {rec.path: (os.stat(rec.path) if os.path.exists(rec.path) else None)
             for rec, _, _ in changed}
    done = []
    try:
        for rec, new, private in changed:
            if new is None:                 # undo of a change that made the file
                os.unlink(rec.path)
                done.append((rec, "removed"))
            else:
                done.append((rec, write_atomic(rec.path, new, private, "")))
    except BaseException:
        rollback([rec for rec, _ in done], stats)
        raise
    if check is not None:
        ok, out = check.run()
        if not ok and (before[0] or opts.validate == "yes"):
            rollback([rec for rec, _ in done], stats)
            raise ConfError(f"{check.label} fails with this change, so nothing was "
                            f"changed (--no-validate writes it anyway):\n{out}")
        if not ok:
            say(f"confctl: note: {check.label} failed on the config before this change "
                "as well, so it could not check it; written")
    suffix = opts.in_place or (".bak" if opts.backup else "")
    if suffix:
        for rec, _ in done:
            if stats[rec.path] is not None:
                write_backup(os.path.realpath(rec.path), rec.data, stats[rec.path], suffix)
    history.record(app.name, main, getattr(opts, "argv", None),
                   [(rec.path, rec.data if stats[rec.path] is not None else None)
                    for rec, _ in done], undoes=getattr(opts, "undoes", None),
                   lines=getattr(opts, "batch_lines", None))
    for hook in AFTER_WRITE:                # shadow: what an apply left, remembered
        hook([rec.path for rec, _ in done])
    from . import services                  # for --reload / shadow apply: what changed
    new_of = {id(rec): new for rec, new, _ in changed}
    for rec, _ in done:
        services.note(app, rec.path, rec.data if stats[rec.path] is not None else None,
                      new_of.get(id(rec)))
    return [(rec.path, how) for rec, how in done]


def drop_empty(app, changed):
    """(rec, new, ...) -> new None for a file the app deletes when a change
    leaves it without settings (systemd: an empty drop-in)."""
    return [(c[0], None if c[1] is not None and app.remove_when_empty(c[0].path, c[1])
             else c[1]) + tuple(c[2:]) for c in changed]


def diff_lines(rec, new, shown):
    """A unified diff of one changed file (new None: the file goes)."""
    return difflib.unified_diff(
        rec.data.splitlines(True), (new or "").splitlines(True),
        "a/" + shown(rec.path).lstrip("/"),
        "/dev/null" if new is None else "b/" + shown(rec.path).lstrip("/"))


def for_terminal(lines, out=None):
    """Diff lines for a terminal: a tab drawn as the file shows it, not one
    column short behind the '+', '-' or ' ' in front.  Piped, a diff stays
    as it is (a patch)."""
    out = out or sys.stdout
    if not out.isatty():
        return lines
    return (l[0] + l[1:].expandtabs() if l[:1] in " +-" and not l.startswith(("+++", "---"))
            else l for l in lines)


def written_message(path, how, shown):
    return f"{shown(path)}: " + {"atomic": "updated", "removed": "removed"}.get(
        how, "updated (in place, to keep its links or owner)")


def rollback(recs, stats):
    """Put the files back as they were read."""
    for rec in recs:
        try:
            if stats.get(rec.path) is None:
                os.unlink(rec.path)
            else:
                write_atomic(rec.path, rec.data, False, "")
        except OSError as e:
            print(f"confctl: could not restore {rec.path}: {e}", file=sys.stderr)
