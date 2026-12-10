"""The history of the changes confctl wrote, for `history` and `undo`.

Every write (set, mod, rm, fmt, batch, edit, undo) keeps the files as they
were before in a numbered entry:

    STORE/N/meta.json     id, time, user, command, app, main file, undoes
                          (and key: undo PATH), files: [{path, before and
                          saved (file names, or null: it did not exist
                          before / after), after (sha256 or null)}]
    STORE/N/K.before      the K-th file as it was before
    STORE/N/K.after       ... and as the change left it

STORE is $CONFCTL_HISTORY (off: no history), else /var/lib/confctl/history
for root and $XDG_STATE_HOME/confctl/history (~/.local/state) for others.
Only the newest $CONFCTL_HISTORY_KEEP entries (100) are kept.  The store
and its files are readable by their owner alone: configs hold secrets."""
import hashlib
import json
import os
import shutil
import sys
import time

KEEP_DEFAULT = 100
CONTEXT = None      # undo PATH runs a set: (argv, undoes, key) of the undo, for its entry


def store():
    """The history directory, or None when it is turned off."""
    d = os.environ.get("CONFCTL_HISTORY", "")
    if d.lower() in ("off", "no", "0", "none", "false"):
        return None
    if d:
        return d
    if hasattr(os, "geteuid") and os.geteuid() == 0:
        return "/var/lib/confctl/history"
    base = os.environ.get("XDG_STATE_HOME") or os.path.expanduser("~/.local/state")
    return os.path.join(base, "confctl", "history")


def _keep():
    try:
        return max(1, int(os.environ.get("CONFCTL_HISTORY_KEEP") or KEEP_DEFAULT))
    except ValueError:
        return KEEP_DEFAULT


def digest(data):
    return None if data is None else hashlib.sha256(data.encode("utf-8")).hexdigest()


def current(path):
    """The file's data now, or None when it does not exist."""
    try:
        with open(path, encoding="utf-8", newline="") as f:
            return f.read()
    except FileNotFoundError:
        return None


def _user():
    try:
        import pwd
        name = pwd.getpwuid(os.geteuid()).pw_name
    except (ImportError, KeyError, AttributeError):
        name = os.environ.get("USER") or "?"
    sudo = os.environ.get("SUDO_USER")
    return f"{name} (sudo: {sudo})" if sudo and sudo != name else name


def _ids(d):
    try:
        return sorted(int(n) for n in os.listdir(d) if n.isdigit())
    except OSError:
        return []


def record(app, main, argv, changes, undoes=None, lines=None):
    """Keep a change: changes = [(path, data before or None)], the files
    already written.  -> the entry's id, or None (no history).  Failing to
    keep it is a warning, never an error: the change is made."""
    d = store()
    if d is None or not changes:
        return None
    key = None
    if CONTEXT is not None:
        argv, undoes, key = CONTEXT
    try:
        os.makedirs(d, mode=0o700, exist_ok=True)
        from .commit import LOCKS
        LOCKS.lock(os.path.join(d, "x"))
        n = (_ids(d) or [0])[-1] + 1
        entry = os.path.join(d, str(n))
        os.mkdir(entry, 0o700)
        files = []
        def keep(name, data):
            if data is None:
                return None
            fd = os.open(os.path.join(entry, name), os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
            with open(fd, "w", encoding="utf-8", newline="") as f:
                f.write(data)
            return name

        for k, (path, before) in enumerate(changes, 1):
            after = current(path)
            files.append({"path": os.path.realpath(path), "before": keep(f"{k}.before", before),
                          "saved": keep(f"{k}.after", after), "after": digest(after)})
        meta = {"id": n, "time": time.strftime("%Y-%m-%d %H:%M:%S"), "user": _user(),
                "command": list(argv or []), "cwd": os.getcwd(), "app": app, "main": main,
                "undoes": undoes, "key": key, "files": files}
        if lines:                           # a batch: its lines, and if each changed a file
            meta["lines"] = [{"words": list(w), "changed": c} for w, c in lines]
        fd = os.open(os.path.join(entry, "meta.json"), os.O_WRONLY | os.O_CREAT | os.O_EXCL,
                     0o600)
        with open(fd, "w", encoding="utf-8") as f:
            json.dump(meta, f, indent=1)
        for old in _ids(d)[:-_keep()]:
            shutil.rmtree(os.path.join(d, str(old)), ignore_errors=True)
        return n
    except OSError as e:
        print(f"confctl: warning: the change is made, but not kept in the history "
              f"({d}): {e}", file=sys.stderr)
        return None


def entries():
    """Every entry, oldest first (meta dicts with 'dir')."""
    d = store()
    out = []
    for n in _ids(d) if d else []:
        try:
            with open(os.path.join(d, str(n), "meta.json"), encoding="utf-8") as f:
                meta = json.load(f)
        except (OSError, ValueError):
            continue
        meta["dir"] = os.path.join(d, str(n))
        out.append(meta)
    return out


def _saved(entry, name):
    if name is None:
        return None
    with open(os.path.join(entry["dir"], name), encoding="utf-8", newline="") as fh:
        return fh.read()


def before_data(entry, f):
    """A file's data before the entry's change, or None (it did not exist)."""
    return _saved(entry, f["before"])


def after_data(entry, f):
    """A file's data as the entry's change left it, or None (none)."""
    return _saved(entry, f.get("saved"))


def latest_to_undo(all_entries):
    """The newest change that is no undo and was not undone yet."""
    undone = {e["undoes"] for e in all_entries if e.get("undoes") and not e.get("key")}
    for e in reversed(all_entries):
        if not e.get("undoes") and e["id"] not in undone:
            return e
    return None


def conflicts(entry, all_entries):
    """Why the entry cannot be undone as it is: its files changed since it
    wrote them -> [message], empty when it can."""
    out = []
    for f in entry["files"]:
        if digest(current(f["path"])) == f["after"]:
            continue
        later = [e["id"] for e in all_entries if e["id"] > entry["id"]
                 and any(g["path"] == f["path"] for g in e["files"])]
        if later:
            out.append(f"{f['path']} was changed again by "
                       + ", ".join(f"#{i}" for i in later) + ": undo "
                       + ("that" if len(later) == 1 else "those") + " first")
        else:
            out.append(f"{f['path']} changed since #{entry['id']} wrote it (not by confctl)")
    return out
