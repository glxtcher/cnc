"""history and undo: the changes confctl wrote, and taking one back, as a
whole or for one setting.

    undo              the newest change (with --APP: of that application)
    undo ID           change #ID, every file of it
    undo PATH [ID]    only that setting: back to its value before the newest
                      change of it (or #ID); a set or rm on the config as it
                      is now, so later changes of other settings stay
"""
import difflib
import re
import shlex
import sys

from . import history
from .tree import ConfError, NotFound

ID_RE = re.compile(r"#?(\d+)")


class _Rec:
    def __init__(self, path, data):
        self.path, self.data = path, data


def split_args(words):
    """undo / history words -> (entry id or None, PATH or None)."""
    ids = [int(ID_RE.fullmatch(w).group(1)) for w in words if ID_RE.fullmatch(w)]
    keys = [w for w in words if not ID_RE.fullmatch(w)]
    if len(ids) > 1 or len(keys) > 1:
        raise ConfError("undo and history take a PATH, an ID (#12), or both")
    return (ids[0] if ids else None), (keys[0] if keys else None)


def pick(all_entries, entry_id):
    e = next((e for e in all_entries if e["id"] == entry_id), None)
    if e is None:
        raise NotFound(f"no change #{entry_id} in the history ({history.store()})")
    return e


def _what(e):
    if e.get("undoes"):
        return f"undo of #{e['undoes']}" + (f" ({e['key']})" if e.get("key") else "")
    return shlex.join(e["command"]) if e["command"] else "?"


# ------------------------------------------------------------- history

def history_rows(all_entries, app=None):
    undone = {}
    for e in all_entries:
        if e.get("undoes"):
            undone.setdefault(e["undoes"], []).append(e["id"])
    rows = []
    for e in all_entries:
        if app and e["app"] != app:
            continue
        rows.append({"id": e["id"], "time": e["time"], "user": e["user"], "app": e["app"],
                     "command": _what(e), "undone_by": undone.get(e["id"], []),
                     "lines": [{"line": shlex.join(ln["words"]), "changed": ln["changed"]}
                               for ln in e.get("lines") or []],
                     "files": [{"path": f["path"],
                                "change": "new" if f["before"] is None else
                                "removed" if f["after"] is None else "changed"}
                               for f in e["files"]]})
    return rows


def render_history(rows, shown):
    out = []
    for r in rows:
        note = f"   (undone by {', '.join(f'#{i}' for i in r['undone_by'])})" \
            if r["undone_by"] else ""
        out.append(f"#{r['id']:<4} {r['time']}  {r['user']}  {r['command']}{note}")
        out += [f"      | {ln['line']}" + ("   (no change)" if ln["changed"] is False else "")
                for ln in r["lines"]]
        for f in r["files"]:
            out.append(f"      {shown(f['path'])}"
                       + ("" if f["change"] == "changed" else f"  ({f['change']})"))
    return out


def entry_diff(entry, shown):
    """history ID: what the change did to each file, as a unified diff."""
    out = []
    for f in entry["files"]:
        before, after = history.before_data(entry, f), history.after_data(entry, f)
        name = shown(f["path"]).lstrip("/")
        out += difflib.unified_diff((before or "").splitlines(True),
                                    (after or "").splitlines(True),
                                    "/dev/null" if before is None else "a/" + name,
                                    "/dev/null" if after is None else "b/" + name)
    return "".join(out)


# ------------------------------------------------------- a whole change

def undo_entry(registry, opts, entry_id, shown, say, commit):
    """undo [ID]: every file of the change back as it was.  Without -i only
    the diff."""
    all_entries = history.entries()
    if entry_id is not None:
        e = pick(all_entries, entry_id)
    else:
        mine = [x for x in all_entries if not opts.app or x["app"] == opts.app]
        e = history.latest_to_undo(mine)
        if e is None:
            raise NotFound("nothing to undo in the history" + (f" of --{opts.app}" if opts.app
                                                              else ""))
    problems = history.conflicts(e, all_entries)
    if problems:
        raise ConfError(f"#{e['id']} cannot be undone:\n  " + "\n  ".join(problems)
                        + f"\nthe files as they were before #{e['id']} are in {e['dir']}")
    app = registry.apps.get(e["app"])
    if app is None:
        raise ConfError(f"#{e['id']} changed the config of --{e['app']}, which is not "
                        f"installed now; the files as they were are in {e['dir']}")
    changed = []
    for f in e["files"]:
        now = history.current(f["path"])
        changed.append((_Rec(f["path"], now if now is not None else ""),
                        history.before_data(e, f), app.is_private(f["path"])))
    say(f"undo #{e['id']}: {_what(e)}  ({e['time']})")
    if opts.dry_run or opts.in_place is None:
        for rec, new, _ in changed:
            name = shown(rec.path).lstrip("/")
            print("".join(difflib.unified_diff(
                rec.data.splitlines(True), (new or "").splitlines(True),
                "a/" + name, "b/" + name)), end="")
        say("confctl: dry run, nothing written (add -i to write)")
        return opts.changed_exit
    opts.undoes = e["id"]
    written = commit(app, changed, opts, e["main"], shown, say)
    err = app.after_write([p for p, _ in written])     # systemd: also a removed drop-in
    for p, how in written:
        say(f"{shown(p)}: {'removed' if how == 'removed' else 'restored'}")
    if err:
        raise ConfError(err)
    return opts.changed_exit


# ------------------------------------------------------------ one setting

def key_changes(all_entries, app, files, view, path):
    """The changes of setting PATH, newest first: [(entry, before, after)],
    before / after the values PATH had (None: not there; a block as
    block_value(), so a change inside it counts).  files: real paths of the config's files; view(overrides) ->
    PATH's values with these files read from the given data."""
    out = []
    for e in reversed(all_entries):
        if e["app"] != app or not any(f["path"] in files for f in e["files"]):
            continue
        before = view({f["path"]: history.before_data(e, f) or "" for f in e["files"]})
        after = view({f["path"]: history.after_data(e, f) or "" for f in e["files"]})
        if before != after:
            out.append((e, before, after))
    return out


def block_value(settings):
    """A block among the values of a PATH: {'block': [[path, value], ...]}
    with the settings in it (path relative to the block; value None: an
    empty block in it)."""
    return {"block": [[p, v] for p, v in settings]}


def _is_block(v):
    return isinstance(v, dict)


def _block_text(v, width=70):
    """{ listen 80; server_name example.com; ... (7 settings) }"""
    items = [p if x is None else f"{p} {x}" for p, x in v["block"]]
    text = "; ".join(items)
    if len(text) > width:
        text = text[:width].rsplit(";", 1)[0] + f"; ... ({len(items)} settings)"
    return "{ " + text + " }" if items else "{ }"


def _shown(values):
    if not values:
        return "(not set)"
    return ", ".join(_block_text(v) if _is_block(v) else v for v in values)


def block_changes(before, after):
    """What changed inside a block: ['root: /srv/www -> /srv/site',
    '+ gzip on', '- autoindex on']."""
    def group(v):
        out = {}
        for p, x in v["block"]:
            out.setdefault(p, []).append(x)
        return out
    a, b = group(before), group(after)
    show = lambda p, xs: ", ".join(p if x is None else f"{p} {x}" for x in xs)
    out = []
    for p in list(a) + [p for p in b if p not in a]:
        if p not in b:
            out.append("- " + show(p, a[p]))
        elif p not in a:
            out.append("+ " + show(p, b[p]))
        elif a[p] != b[p]:
            out.append(f"{p}: " + ", ".join("{}" if x is None else x for x in a[p]) + " -> "
                       + ", ".join("{}" if x is None else x for x in b[p]))
    return out


def undo_key(opts, path, entry_id, all_entries, files, view, run):
    """undo PATH [ID]: PATH back to its value before its newest change (or
    #ID), as a set / rm through run(words) (dry run without -i)."""
    changes = key_changes(all_entries, opts.app, files, view, path)
    if entry_id is None:                # step back: no undo, nothing undone yet
        undone = {e["undoes"] for e in all_entries
                  if e.get("undoes") and (not e.get("key") or e["key"] == path)}
        changes = [c for c in changes if not c[0].get("undoes") and c[0]["id"] not in undone]
    else:
        changes = [c for c in changes if c[0]["id"] == entry_id]
        if not changes:
            raise NotFound(f"#{entry_id} did not change '{path}'")
    if not changes:
        raise NotFound(f"nothing to undo for '{path}' in the history ({history.store()})")
    e, before, after = changes[0]
    now = view({})
    if any(_is_block(v) for v in (before or []) + (after or [])):
        raise ConfError(f"'{path}' is a block: undo #{e['id']} takes back the whole change")
    if now == before:
        raise ConfError(f"'{path}' is {_shown(now)} already, as before #{e['id']}")
    if now != after:
        raise ConfError(f"'{path}' changed since #{e['id']} set it to {_shown(after)}: it is "
                        f"{_shown(now)} now; before #{e['id']} it was {_shown(before)}")
    if before and len(before) > 1:
        raise ConfError(f"'{path}' had {len(before)} values before #{e['id']}: "
                        f"{_shown(before)}; set them with set and set --add")
    if before:                          # as the file wrote it: '8080' stays a string
        old = view({f["path"]: history.before_data(e, f) or "" for f in e["files"]}, True)
        words = ["set", path, old[0], "--raw", "--literal"]
    else:
        words = ["rm", path, "--all"]
    history.CONTEXT = (getattr(opts, "argv", None), e["id"], path)
    try:
        if not opts.quiet:
            print(f"confctl: undo #{e['id']} for {path}: {_shown(after)} -> {_shown(before)}"
                  f"  ({_what(e)}, {e['time']})", file=sys.stderr)
        return run(words)
    finally:
        history.CONTEXT = None


def _batch_line(e, path):
    """': set PATH VALUE': the line of a batch that names PATH, when one does."""
    hits = [ln["words"] for ln in e.get("lines") or [] if ln["changed"] and
            len(ln["words"]) > 1 and (ln["words"][1] == path or
                                      ln["words"][1].startswith(path + " "))]
    return ": " + "; ".join(shlex.join(w) for w in hits) if hits else ""


def key_history(opts, path, all_entries, files, view):
    """history PATH: the changes of that setting, oldest first."""
    rows = []
    for e, before, after in reversed(key_changes(all_entries, opts.app, files, view, path)):
        rows.append({"id": e["id"], "time": e["time"], "user": e["user"],
                     "command": _what(e) + _batch_line(e, path), "before": before,
                     "after": after})
    return rows


def _blocks_diff(before, after):
    """PATH names blocks before and after: the blocks that went, came or
    changed (one changed block: what changed in it)."""
    gone, came = list(before), []
    for v in after:
        if v in gone:
            gone.remove(v)
        else:
            came.append(v)
    if len(gone) == len(came) == 1:
        return ("in the block: " if len(after) == 1 else "in a block: ") + \
            "; ".join(block_changes(gone[0], came[0]))
    return "; ".join(["- " + _block_text(v) for v in gone] + ["+ " + _block_text(v) for v in came])


def render_key_history(rows, path):
    out = []
    for r in rows:
        b, a = r["before"] or [], r["after"] or []
        if b and a and all(_is_block(v) for v in b + a):
            what = _blocks_diff(b, a)
        else:
            what = f"{_shown(r['before'])} -> {_shown(r['after'])}"
        out.append(f"#{r['id']:<4} {r['time']}  {r['user']}  {path}: {what}   ({r['command']})")
    return out

