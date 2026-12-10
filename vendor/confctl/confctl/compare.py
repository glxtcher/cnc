"""diff: two configs compared setting by setting, not line by line: order,
blank lines, comments, quoting and spacing do not count, and an included
file counts where it is included."""
import re

from .core import list_lines, one_line, resolve
from .tree import parse_path, unquote


def _key(fmt, path):
    """A setting's path without the [N] of a repeated setting, so its values
    are compared as a group; names as the format compares them."""
    path = re.sub(r"\[-?\d+\]$", "", path)
    return path.lower() if fmt.ci else path


def _same(a, b):
    """Values that read the same: quotes and runs of blanks do not count."""
    norm = (lambda v: " ".join(unquote(v or "").split()))
    return norm(a) == norm(b)


def settings(fmt, root, path=None):
    """{key: (path, [values])} of what counts in the config, in order;
    an empty block has the value None.  path: only below the blocks or
    settings PATH names."""
    keep, inside = None, True
    if path:
        hits = resolve(fmt, root, fmt.normalize(parse_path(path), root))
        keep, inside = {id(n) for _, n in hits}, False
    out = {}
    for line, node, p in list_lines(fmt, root, keep=keep, inside=inside, paths=True):
        if id(node) in (fmt.inc or ()):     # an include line: its files count instead
            continue
        if p is None:                       # an empty block: 'path {}'
            p, value = line[:-3], None
        else:
            value = one_line(fmt.display(node))
        k = _key(fmt, p)
        out.setdefault(k, (re.sub(r"\[-?\d+\]$", "", p), []))[1].append(value)
    return out


def _empty_with_settings_beside(k, mine, other):
    """An empty block on one side while the other has settings in it: the
    settings tell the difference, the block itself is no change."""
    if k not in mine or k in other or mine[k][1] != [None]:
        return False
    return any(o.startswith(k + ".") or o.startswith(k + "[") for o in other)


def _order(a, b):
    """The keys of both, in a's order; those only in b after the key that
    comes before them in b."""
    keys = list(a)
    for i, k in enumerate(b):
        if k in a:
            continue
        prev = next((p for p in reversed(list(b)[:i]) if p in keys), None)
        if prev is None:                    # first in b: after its block, if a has it
            prev = next((p for p in reversed(keys)
                         if k.startswith(p + ".") or k.startswith(p + "[")), None)
        keys.insert(keys.index(prev) + 1 if prev is not None else 0, k)
    return keys


def compare(fmt_a, root_a, fmt_b, root_b, path=None):
    """-> [{"path", "change": "changed"|"removed"|"added", "old", "new"}]:
    what b has differently from a ("removed": only a has it)."""
    a, b = settings(fmt_a, root_a, path), settings(fmt_b, root_b, path)
    out = []
    for k in _order(a, b):
        if _empty_with_settings_beside(k, a, b) or _empty_with_settings_beside(k, b, a):
            continue
        if k not in b:
            for v in a[k][1]:
                out.append({"path": a[k][0], "change": "removed", "old": v})
        elif k not in a:
            for v in b[k][1]:
                out.append({"path": b[k][0], "change": "added", "new": v})
        else:
            va, vb = a[k][1], b[k][1]
            if len(va) == len(vb) and all(_same(x, y) for x, y in zip(va, vb)):
                continue
            if len(va) == 1 and len(vb) == 1:
                out.append({"path": a[k][0], "change": "changed", "old": va[0], "new": vb[0]})
                continue
            left = list(vb)                 # repeated: the values each has alone
            for v in va:
                m = next((x for x in left if _same(x, v)), None)
                if m is None:
                    out.append({"path": a[k][0], "change": "removed", "old": v})
                else:
                    left.remove(m)
            for v in left:
                out.append({"path": a[k][0], "change": "added", "new": v})
            if not any(r["path"] == a[k][0] for r in out):
                out.append({"path": a[k][0], "change": "order", "old": ", ".join(va),
                            "new": ", ".join(vb)})
    return out


def _v(v):
    return "{}" if v is None else v


def render(rows, name_a, name_b):
    """The differences as text lines: '- PATH = OLD', '+ PATH = NEW' and
    '~ PATH = OLD -> NEW'."""
    if not rows:
        return []
    out = [f"--- {name_a}", f"+++ {name_b}"]
    for r in rows:
        if r["change"] == "removed":
            out.append(f"- {r['path']} = {_v(r['old'])}")
        elif r["change"] == "added":
            out.append(f"+ {r['path']} = {_v(r['new'])}")
        elif r["change"] == "order":
            out.append(f"~ {r['path']}: the same values in another order: "
                       f"{r['old']} -> {r['new']}")
        else:
            out.append(f"~ {r['path']} = {_v(r['old'])} -> {_v(r['new'])}")
    return out
