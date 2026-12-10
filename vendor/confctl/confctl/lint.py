"""lint: what in a config does not do what it seems to.

    overridden   a definition another one overrides (a later file or section
                 of the same name; ssh: an earlier one), so it has no effect
    repeated     a name given twice in one block where the application keeps
                 only one (App.repeatable lists the names that may repeat)
    unknown      a name the application does not know (Format.keywords)
    deprecated, insecure, advice
                 the application's rules (App.lint_rules): a name, and a
                 regular expression its value matches (None: any value)
"""
import re

from .core import kids, list_lines, one_line, resolve, setting_path, similar
from .tree import ConfError, parse_path

KINDS = ("insecure", "deprecated", "unknown", "overridden", "repeated", "advice")


def _norm(name):
    return (name or "").lower().replace("-", "_")


def _blocks(fmt, root):
    """Every block, the top included."""
    out, stack = [], [root]
    while stack:
        n = stack.pop()
        out.append(n)
        stack.extend(c for c in kids(fmt, n) if c.kind == "section")
    return out


def lint(app, fmt, root, where):
    """-> findings [{"kind", "node", "message"}], `where(node)` naming a
    node for messages (its path, file and line)."""
    found, flagged = [], set()

    def add(kind, node, message):
        found.append({"kind": kind, "node": node, "message": message})
        flagged.add(id(node))

    rows = list_lines(fmt, root, every=True, paths=True)
    settings = [(node, path) for _, node, path in rows if path is not None]

    if fmt.merges:                          # definitions that do not count, as get
        done = set()                        # and set see them
        for _, path in settings:
            key = setting_path(path)
            if key in done:
                continue
            done.add(key)
            try:
                segs = fmt.normalize(parse_path(key), root)
                every = [n for _, n in resolve(fmt, root, segs, every=True)]
                counting = [n for _, n in resolve(fmt, root, segs)]
            except ConfError:
                continue
            if not counting:
                continue
            ids = {id(n) for n in counting}
            w = where(counting[0])
            at = f"{w['file']}:{w['line']}" if w.get("line") else w["file"]
            win = ", ".join(one_line(shown_value(fmt, n)) for n in counting)
            for node in every:
                if id(node) not in ids and node.kind == "entry" and not (
                        fmt.resets(node.name) and not (node.value or "").strip()):
                    # (systemd 'ExecStart=' clears the unit's lines: it is needed)
                    add("overridden", node, f"has no effect: {key} = {win} at {at} counts")

    overridden = set(flagged)               # no effect: the rules do not apply
    rules = [(kind, _norm(name), re.compile(rx, re.I) if rx else None, msg)
             for kind, name, rx, msg in tuple(fmt.lint_rules or ()) + tuple(app.lint_rules or ())]
    for node, path in settings:
        if id(node) in overridden:
            continue
        value = fmt.display(node) or ""
        full = _norm(re.sub(r"\[[^\]]*\]", "", path).replace("\\", ""))
        for kind, name, rx, msg in rules:
            # a dotted rule name is the end of the path: YAML writes
            # xpack.security.enabled as one key or as nested blocks
            # '*:_authtoken': the end of the name (npm //HOST/:_authToken)
            if (_norm(node.name) == name or ("." in name and (full == name or full.endswith(
                    "." + name))) or (name.startswith("*") and _norm(node.name).endswith(
                    name[1:]))) and (rx is None or rx.search(value)):
                add(kind, node, msg)

    if app.repeatable is not None:          # the same name twice in one block
        may = {_norm(n) for n in app.repeatable}
        for block in _blocks(fmt, root):
            seen = {}
            for c in block.children:
                if c.kind == "entry" and c.name and _norm(c.name) not in may:
                    seen.setdefault(_norm(c.name), []).append(c)
            for same in seen.values():
                if len(same) < 2:
                    continue
                keep = same[0] if fmt.first_wins else same[-1]
                w = where(keep)
                for c in same:
                    if c is not keep and id(c) not in flagged:
                        add("repeated", c, f"given again in the same block; only the "
                            f"{'first' if fmt.first_wins else 'last'} counts "
                            f"(line {w.get('line') or '?'}: {shown_value(fmt, keep)})")

    known = fmt.keywords
    if known:
        pool = sorted(known)
        for node, _ in settings:
            if id(node) in flagged or node.name.lower() in known:
                continue
            close = next((k for k in pool if similar(k, node.name)), None)
            add("unknown", node, "no keyword the application knows"
                + (f"; did you mean '{close}'?" if close else ""))

    order = {k: i for i, k in enumerate(KINDS)}
    return sorted(found, key=lambda f: order.get(f["kind"], len(KINDS)))   # stable: file order


SECRET = re.compile(r"token|passw|secret|_auth$|requirepass|masterauth|api.?key", re.I)
NO_SECRET_NAME = re.compile(r"(file|path|dir|authentication|prompt|policy)$", re.I)
NO_SECRET_VALUE = re.compile(r"(yes|no|true|false|on|off|none|\$\{.*)", re.I)


def shown_value(fmt, node):
    """A finding's value; a secret (a token or password that is no
    ${VARIABLE}) as ***, so lint output can go into a CI log."""
    value = fmt.display(node)
    name = node.name or ""
    if value and SECRET.search(name) and not NO_SECRET_NAME.search(name) \
            and not NO_SECRET_VALUE.fullmatch(value.strip()):
        return "***"
    return value


def records(fmt, findings, where):
    out = []
    for f in findings:
        rec = dict(where(f["node"]))
        rec.update(kind=f["kind"], message=f["message"],
                   value=shown_value(fmt, f["node"]) if f["node"].kind == "entry" else None)
        out.append(rec)
    return out


def render(recs):
    out = []
    for r in recs:
        loc = r["file"] + (f":{r['line']}" if r.get("line") else "")
        value = f" = {one_line(r['value'])}" if r.get("value") else ""
        out.append(f"{loc}: {r['kind']}: {r['path']}{value}: {r['message']}")
    return out
