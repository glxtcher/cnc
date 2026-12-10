"""After a write: reload or restart the services that read what changed.

Every write with -i (set, mod, rm, batch, edit, undo, shadow apply) ends
with this, unless --no-reload.  Only files a service reads count: the
application's default config and its includes, a unit or drop-in in a unit
directory; `--nginx ./test.conf` reloads nothing.

A reload (systemctl reload) is gentle: nginx, haproxy, sshd and varnish
(its VCL) take a changed config that way, new ports included.  Some changes
take effect only when the program starts again, and get a restart:

- a unit file or a drop-in of a unit (ExecStart, Environment, User, ...):
  systemd applies them when the service starts.  `ExecReload`, `ExecStop`
  and the descriptions need none;
- a setting the application names in App.restart (fnmatch patterns of
  setting paths), unless App.reloadable names it (docker: most of
  daemon.json);
- for an application without such a list: a port, listen or bind setting,
  or a value with a port in it (`:8081`), which a reload does not move.

Only units that are running are touched; each one is reported (-q: only
failures).
"""
import fnmatch
import os
import re
import subprocess
import sys

NOTED = []          # (app, path, text before or None, text after or None), as written
DEPTH = 0           # nested main() calls (a shadow apply runs batches): act at the top
REGISTRY = None
WANT = QUIET = False  # --reload / -q of the command at the top

# systemd settings that act only on reload / stop or say what a unit is
NO_RESTART = {"execreload", "execstop", "execstoppost", "description", "documentation"}
PORTISH = re.compile(r"(^|[._-])(port|ports|listen|bind|address|addr)s?($|[._-])", re.I)
# :8081, [::1]:8081, 192.0.2.1:8081, host.example.com:8081 (not a time: 12:30)
PORT_VALUE = re.compile(r"(^|[\s=,\"'])(\[[0-9a-fA-F:.]*\]|\d{1,3}(\.\d{1,3}){3}"
                        r"|[\w.-]*[a-zA-Z*][\w.-]*)?:\d{2,5}(?![\d:])")


def note(app, path, before, after):
    NOTED.append((app, path, before, after))


def take():
    out, NOTED[:] = list(NOTED), []
    return out


def _settings(fmt, text):
    """{setting path: [values]} of one file's text."""
    from .core import Loaded, index_tree, list_lines, setting_path
    import copy
    f = copy.copy(fmt)
    try:
        root = f.parse(text or "")
        index_tree(f, [Loaded("x", "", root, copy.copy(f))])
        rows = list_lines(f, root, every=True, paths=True)
    except Exception:                       # unreadable: every setting counts as changed
        return None
    out = {}
    for line, node, path in rows:
        if path is not None:
            out.setdefault(setting_path(path), []).append(line)
    return out


def changed_settings(fmt, before, after):
    """The setting paths whose values differ, with their new lines (or old,
    for a removed one): {path: [lines]}; None when a text does not read."""
    a, b = _settings(fmt, before), _settings(fmt, after)
    if a is None or b is None:
        return None
    return {p: b.get(p) or a.get(p) for p in set(a) | set(b) if a.get(p) != b.get(p)}


def _name(path):
    """'Service.ExecStart[0]' -> 'ExecStart'."""
    return re.sub(r"\[[^\]]*\]", "", path).rsplit(".", 1)[-1]


def _unit_of(path):
    """/etc/systemd/system/varnish.service.d/override.conf -> 'varnish'."""
    d, base = os.path.split(path)
    unit = os.path.basename(d)[:-2] if d.endswith(".d") else base
    return unit[:-8] if unit.endswith(".service") else unit


def needs_restart(app, changes):
    """The reason a restart is needed for `changes` ({path: [lines]}) of an
    application's config, or None (a reload does)."""
    if changes is None:
        return None
    restart, reloadable = getattr(app, "restart", None), getattr(app, "reloadable", ())
    for path, lines in sorted(changes.items()):
        p = path.lower()
        if any(fnmatch.fnmatch(p, r.lower()) for r in reloadable):
            continue
        if restart is not None:
            if any(fnmatch.fnmatch(p, r.lower()) for r in restart):
                return f"{path} changed"
        elif PORTISH.search(_name(path)) or any(PORT_VALUE.search(ln) for ln in lines or ()):
            return f"{path} changed (a port)"
    return None


def _served(registry, app, path, cache):
    """Does the application's service read `path`: a unit or drop-in in a
    unit directory, its default config or a file that includes?"""
    if app.owns(path):
        return True
    if registry is None or not (getattr(app, "units", ()) or getattr(app, "reload", None)):
        return False
    if app.name not in cache:
        from .shadow import config_files
        try:
            cache[app.name] = config_files(registry, app)
        except Exception:                   # a config that does not read: not known
            cache[app.name] = set()
    return os.path.realpath(path) in cache[app.name]


def plan(registry, noted):
    """What to do: [(unit or app, action, reason)], action 'restart',
    'reload' or 'run' (the application's own reload command)."""
    actions, order = {}, []

    def want(unit, action, why, app=None):
        if unit not in actions:
            order.append(unit)
            actions[unit] = (action, why, app)
        elif action == "restart" and actions[unit][0] == "reload":
            actions[unit] = (action, why, app)

    served = {}
    for app, path, before, after in noted:
        if not _served(registry, app, path, served):
            continue                        # a file of its own: no service reads it
        fmt = registry.format_of(app) if registry is not None else None
        changes = changed_settings(fmt, before, after) if fmt is not None else None
        if getattr(app, "name", "") == "systemd":
            names = None if changes is None else {_name(p) for p in changes}
            which = sorted(n for n in (names or ()) if n.lower() not in NO_RESTART)
            if names is None or which:
                want(_unit_of(path), "restart",
                     (", ".join(which) if which else "the unit") + " changed; systemd applies "
                     "a unit's settings when the service starts")
            continue
        if getattr(app, "reload", None):
            want("app:" + app.name, "run", "", app)
            continue
        why = needs_restart(app, changes)
        for unit in getattr(app, "units", ()) or ():
            if why:
                want(unit, "restart", why + ": a reload does not apply it")
            else:
                want(unit, "reload", "")
    return [(u,) + actions[u] for u in order]


def systemctl():
    import shlex
    return shlex.split(os.environ.get("CONFCTL_SYSTEMCTL") or "systemctl")


def act(registry, noted, quiet=False):
    """Reload or restart the running units for what was written."""
    from .commit import which
    for unit, action, why, app in plan(registry, noted):
        if action == "run":
            if not which(app.reload[0]):
                continue                    # not installed here: nothing to do
            label = " ".join(app.reload)
            r = subprocess.run([which(app.reload[0])] + list(app.reload[1:]),
                               capture_output=True, text=True, stdin=subprocess.DEVNULL)
            if r.returncode:
                out = (r.stderr or r.stdout).strip().splitlines()
                print(f"confctl: {label} failed:\n" + "\n".join(out[-20:]), file=sys.stderr)
            elif not quiet:
                print(f"confctl: ran {label}", file=sys.stderr)
            continue
        try:
            active = subprocess.run(systemctl() + ["is-active", "--quiet", unit],
                                    capture_output=True, stdin=subprocess.DEVNULL)
        except OSError:                     # no systemctl here
            if not quiet:
                print(f"confctl: {unit}: not {action}ed (no {systemctl()[0]} here)",
                      file=sys.stderr)
            continue
        if active.returncode:
            if not quiet:
                print(f"confctl: {unit} is not running: not {action}ed "
                      "(it reads the change when it starts)", file=sys.stderr)
            continue
        r = subprocess.run(systemctl() + [action, unit], capture_output=True, text=True,
                           stdin=subprocess.DEVNULL)
        if r.returncode:
            print(f"confctl: systemctl {action} {unit} failed: "
                  f"{(r.stderr or r.stdout).strip()}", file=sys.stderr)
        elif not quiet:
            print(f"confctl: {action}ed {unit}" + (f": {why}" if why else ""),
                  file=sys.stderr)
