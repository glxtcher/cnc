"""--systemd: units, edited the way systemd intends.

    confctl --systemd varnish get                 the unit with its drop-ins, as
                                                  systemctl cat shows them
    confctl --systemd varnish mod Service.LimitNOFILE 65536
                                                  -> /etc/systemd/system/
                                                     varnish.service.d/override.conf
    confctl --systemd varnish/zz-local mod ...    -> .../varnish.service.d/
                                                     zz-local-override.conf
    confctl --systemd zz-local mod ...            the unit whose drop-in that is
    confctl --systemd ./app.service set ...       a file path: that file itself

A unit name reads the unit file and every drop-in that applies to it (in
/etc, /run and /usr/lib, UNIT.d/, TYPE.d/ and the template's), and writes
every change into one drop-in below /etc/systemd/system, never into the
vendor unit.  A list setting such as ExecStart gets the empty 'ExecStart='
that clears the unit's own first.  An Exec* command line is indexed by its
line and argument (Service.ExecStart[0][1], Service.ExecStart[0][?@ =~ ^-a][0]);
changing one copies the command lines into the drop-in first.  After each write: systemctl
daemon-reload.  SYSTEMD_UNIT_PATH sets the unit directories (the first is
written to) and CONFCTL_SYSTEMCTL the systemctl command."""
import glob
import os
import shlex
import subprocess

from confctl.api import App, ConfError, Ini, Layout, NotFound, fileio

UNIT_DIRS = ["/etc/systemd/system", "/run/systemd/system", "/usr/local/lib/systemd/system",
             "/usr/lib/systemd/system", "/lib/systemd/system"]
SYSTEMD_DIRS = ["/etc/systemd/", "/run/systemd/", "/usr/local/lib/systemd/",
                "/usr/lib/systemd/", "/lib/systemd/", "~/.config/systemd/"]
SUFFIXES = (".service", ".socket", ".timer", ".mount", ".automount", ".swap", ".target",
            ".path", ".slice", ".scope", ".device")
RESET_FIRST = ("Exec", "Listen")        # list settings: a drop-in value adds to the
                                        # unit's, 'Key=' empty clears them first


class Systemd(Ini):
    """Key=Value, no settings outside a [Section].  Exec* values are command
    lines, indexed by line and argument:  Service.ExecStart[0][1] = -a :80"""

    def dropins(self, path):
        return [(path + ".d", (".conf",))]

    def resets(self, name):
        return name.startswith(RESET_FIRST)

    def command(self, name):
        return name.startswith("Exec")


def unit_dirs():
    env = os.environ.get("SYSTEMD_UNIT_PATH")
    if not env:
        return list(UNIT_DIRS)
    dirs = [d for d in env.split(":") if d]
    return dirs + UNIT_DIRS if env.endswith(":") else dirs


def systemctl():
    return shlex.split(os.environ.get("CONFCTL_SYSTEMCTL") or "systemctl")


def unit_name(name):
    return name if name.endswith(SUFFIXES) else name + ".service"


def template_of(unit):
    """getty@tty1.service -> getty@.service, else None."""
    stem, dot, suffix = unit.rpartition(".")
    return stem.split("@", 1)[0] + "@." + suffix if "@" in stem and not stem.endswith("@") \
        else None


def fragment(unit):
    """The unit file: the first unit directory that has it (or its template)."""
    for name in filter(None, (unit, template_of(unit))):
        for d in unit_dirs():
            p = os.path.join(d, name)
            if os.path.lexists(p):
                if os.path.realpath(p) == "/dev/null":
                    raise ConfError(f"{unit} is masked ({p} -> /dev/null)")
                return p
    return None


def dropins(unit):
    """The drop-ins that apply to `unit`, in the order systemd reads them:
    by file name; a file in an earlier directory hides one of its name in
    a later directory."""
    names = [unit.rpartition(".")[2] + ".d", (template_of(unit) or "") + ".d", unit + ".d"]
    found = {}
    for d in unit_dirs():
        for n in names:
            if n == ".d":
                continue
            for p in sorted(fileio.glob(os.path.join(d, n, "*.conf"))):
                found.setdefault(os.path.basename(p), p)
    return [found[k] for k in sorted(found)]


def stem_of(name):
    return name[:-5] if name.endswith(".conf") else name


def target(unit, name):
    """The drop-in that changes go to: override.conf, or NAME-override.conf
    (an existing NAME.conf is used as it is)."""
    d = os.path.join(unit_dirs()[0], unit + ".d")
    if not name:
        return os.path.join(d, "override.conf")
    stem = stem_of(name)
    if not (stem == "override" or stem.endswith("-override")) and \
            fileio.isfile(os.path.join(d, stem + ".conf")):
        return os.path.join(d, stem + ".conf")
    if not (stem == "override" or stem.endswith("-override")):
        stem += "-override"
    return os.path.join(d, stem + ".conf")


def find_dropin(name):
    """The units that have a drop-in named NAME (.conf, -override.conf)."""
    stem = stem_of(name)
    hits = {}
    for d in unit_dirs():
        for f in (stem + ".conf", stem + "-override.conf"):
            for p in sorted(fileio.glob(os.path.join(d, "*.d", f))):
                unit = os.path.basename(os.path.dirname(p))[:-2]
                if unit.endswith(SUFFIXES):
                    hits.setdefault(unit, p)
    return sorted(hits.items())


def version():
    try:
        out = subprocess.run(systemctl() + ["--version"], capture_output=True, text=True,
                             timeout=10).stdout
        return int(out.split()[1])
    except (OSError, ValueError, IndexError, subprocess.SubprocessError):
        return 0


class SystemdApp(App):
    def present(self):
        """A system with systemd: one of its unit directories exists."""
        return any(os.path.isdir(d) for d in unit_dirs())

    def layout(self, spec):
        if spec is None:
            raise ConfError("--systemd needs a unit or a file: --systemd varnish, "
                            "--systemd varnish/zz-local, --systemd ./app.service")
        if os.path.exists(os.path.expanduser(spec)) or spec.startswith(("/", "./", "../", "~")):
            return None                             # a file path (also a new one): that file
        unit, _, name = spec.partition("/")
        if "/" in name or not unit:
            raise ConfError(f"'{spec}': give UNIT, UNIT/DROPIN or a file path")
        unit = unit_name(unit)
        frag = fragment(unit)
        if frag is None and not name:               # a drop-in's name: its unit
            hits = find_dropin(spec)
            if len(hits) > 1:
                raise ConfError(f"'{spec}' is a drop-in of several units: " +
                                ", ".join(u for u, _ in hits) + "; give UNIT/" + spec)
            if not hits:
                raise NotFound(f"no unit {unit} and no drop-in named {spec} "
                               f"(looked in {', '.join(unit_dirs())})")
            unit, path = hits[0]
            frag = fragment(unit)
            write = path
        else:
            write = target(unit, name)
        if frag is None:
            raise NotFound(f"unit {unit} not found (looked in {', '.join(unit_dirs())})")
        read = [frag] + [p for p in dropins(unit) if p != frag]
        stem = stem_of(os.path.basename(write))

        def edit():
            if stem == "override":
                return systemctl() + ["edit", unit]
            if version() >= 253:                    # systemctl edit --drop-in
                return systemctl() + ["edit", f"--drop-in={stem}", unit]
            return None                             # older: the editor on the file

        return Layout(read, write, edit)

    def override_steps(self, path, value, add, here, elsewhere):
        key = path.rsplit(".", 1)[-1]
        if add or "[" in key or not key.startswith(RESET_FIRST):
            return [(path, value, add)]
        if not here and elsewhere:                  # clear the unit's list first
            return [(path, "", False), (path, value, True)]
        return [(path, value, add)]                 # after 'ExecStart=': replaced

    def remove_when_empty(self, path, text):
        """A drop-in (UNIT.d/NAME.conf) with nothing but section headers left
        is deleted; one with comments is kept."""
        if not (os.path.basename(os.path.dirname(path)).endswith(".d")
                and path.endswith(".conf")):
            return False
        return all(not ln.strip() or (ln.strip().startswith("[") and ln.strip().endswith("]"))
                   for ln in text.splitlines())

    def owns(self, path):
        """A unit (DIR/x.service) or a drop-in (DIR/x.service.d/y.conf) in a
        unit directory."""
        real = os.path.realpath(path)
        for d in unit_dirs():
            d = os.path.realpath(fileio.in_etc(os.path.expanduser(d))).rstrip("/") + "/"
            if not real.startswith(d):
                continue
            rest = real[len(d):].split("/")
            if len(rest) == 1 and rest[0].endswith(SUFFIXES):
                return True
            if len(rest) == 2 and rest[0].endswith(tuple(x + ".d" for x in SUFFIXES)) \
                    and rest[1].endswith(".conf"):
                return True
        return False

    def after_write(self, paths):
        dirs = [os.path.realpath(os.path.expanduser(d)) for d in unit_dirs() + SYSTEMD_DIRS]
        if not any(os.path.realpath(p).startswith(tuple(d.rstrip("/") + "/" for d in dirs))
                   for p in paths):
            return None                             # a unit file elsewhere: no reload
        cmd = systemctl() + ["daemon-reload"]
        try:
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        except (OSError, subprocess.SubprocessError) as e:
            return f"{' '.join(cmd)} failed: {e}"
        if r.returncode:
            return f"{' '.join(cmd)} failed: {(r.stderr or r.stdout).strip()}"
        return None

    def file_names(self, fmt):
        units = set()
        for d in unit_dirs():
            units.update(os.path.basename(p) for p in glob.glob(os.path.join(d, "*"))
                         if p.endswith(SUFFIXES))
            for p in glob.glob(os.path.join(d, "*.d", "*.conf")):
                unit = os.path.basename(os.path.dirname(p))[:-2]
                if unit.endswith(SUFFIXES):
                    units.add(unit[:-8] if unit.endswith(".service") else unit)
                    units.add(f"{unit[:-8] if unit.endswith('.service') else unit}/"
                              f"{stem_of(os.path.basename(p))}")
        return sorted(u[:-8] if u.endswith(".service") else u for u in units)


def register(confctl):
    confctl.add_format("systemd", Systemd(sep="=", root_entries=False))
    confctl.add_app(SystemdApp(name="systemd", description="systemd unit or unit file",
                               format="systemd", argument="UNIT[/DROPIN] or FILE"))
