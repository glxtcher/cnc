"""--json: results as JSON for scripts (jq), with the file and line each
one comes from."""
import json
import os
import sys

from .core import list_lines, node_paths, render_part, real_parent, source
from .fileio import read_text
from .tree import Part


def _first(node):
    return next((ln.strip() for ln in (node.raw or node.text or "").split("\n") if ln.strip()),
                None)


class Lines:
    """The line each node starts on in its file: the n-th line that reads
    like the node's first line, n being its place among the nodes that
    start that way (one pass per file)."""

    def __init__(self, files):
        self.files, self.maps = files, {}

    def _map(self, rec):
        key = os.path.realpath(rec.path)
        if key not in self.maps:
            seen, out, stack = {}, {}, list(reversed(rec.root.children))
            order = []
            while stack:
                c = stack.pop()
                t = _first(c)
                if t:
                    order.append((c, t, seen.get(t, 0)))
                    seen[t] = seen.get(t, 0) + 1
                stack.extend(reversed(c.children or []))
            where = {}
            try:
                text = read_text(rec.path)[0]
            except OSError:
                text = ""
            stripped = [ln.strip() for ln in text.split("\n")]
            for i, ln in enumerate(stripped, 1):
                where.setdefault(ln, []).append(i)
            loose = {}                  # a block on one line: 'location / { root x; }'
            for c, t, k in order:
                hits = where.get(t)
                if not hits:
                    if t not in loose:
                        loose[t] = [i for i, ln in enumerate(stripped, 1) if ln.startswith(t)] \
                            or [i for i, ln in enumerate(stripped, 1) if t in ln]
                    hits = loose[t]
                out[id(c)] = hits[k] if k < len(hits) else None
            self.maps[key] = out
        return self.maps[key]

    def line(self, fmt, node, default_file):
        f = source(fmt, node) or default_file
        rec = next((r for r in self.files
                    if os.path.realpath(r.path) == os.path.realpath(f)), None)
        return f, (self._map(rec).get(id(node)) if rec is not None else None)


def hit_record(fmt, root, files, parent, node, path, lines, paths, hit_path, default_file,
               shown):
    base = node.entry if isinstance(node, Part) else node
    f, line = lines.line(fmt, base, default_file)
    rec = {"path": hit_path(fmt, root, node, path, paths), "file": shown(f), "line": line}
    if isinstance(node, Part):
        rec["value"] = node.value
    elif node.kind == "entry":
        rec["value"] = fmt.display(node)
    else:
        rec["block"] = True
        rec["text"] = render_part(fmt, node, real_parent(fmt, parent, node))
    return rec


def list_records(fmt, root, files, lines, default_file, shown, keep=None, every=False):
    out = []
    for text, node, path in list_lines(fmt, root, keep=keep, inside=keep is None,
                                       every=every, paths=True):
        f, line = lines.line(fmt, node, default_file)
        if node.kind == "entry":
            out.append({"path": path or text.split(" = ", 1)[0], "value": fmt.display(node),
                        "file": shown(f), "line": line})
        else:
            out.append({"path": path or text, "block": True, "file": shown(f), "line": line})
    return out


def emit(data):
    json.dump(data, sys.stdout, indent=2, ensure_ascii=False)
    sys.stdout.write("\n")


__all__ = ["Lines", "emit", "hit_record", "list_records", "node_paths"]
