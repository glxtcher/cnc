"""Plugin support: every application confctl knows is a plugin.

A plugin is a directory holding an __init__.py with a function

    def register(confctl):
        confctl.add_app(App(name="php", description="PHP php.ini",
                            files=["/etc/php.ini"], format="php"))
        confctl.add_format("php", PhpIni())        # optional

`confctl` is the Registry below.  An application becomes the --NAME option;
its format is a Format instance or the name of a registered one ("ini",
"json", or one another plugin adds).  Plugins load from these directories,
in this order; a later plugin with the same application or format name
replaces an earlier one:

    <confctl>/plugins                  the built-in plugins
    /etc/confctl/plugins
    ~/.config/confctl/plugins          ($XDG_CONFIG_HOME/confctl/plugins)
    $CONFCTL_PLUGIN_PATH               directories separated by ':'

A plugin that fails to load, or whose files anyone may write to, is left
out with a warning; the others still work."""
import glob
import importlib.util
import os
import re
import sys

from .core import Format
from .formats import Directives, Ini, Json, Toml, Yaml
from .tree import ConfError

API_VERSION = 1           # a plugin may set CONFCTL_API to the version it needs
BUILTIN_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.realpath(__file__))),
                           "plugins")
NAME_RE = re.compile(r"[a-z][a-z0-9-]*\Z")


def _natural(text):
    return [int(t) if t.isdigit() else t for t in re.split(r"(\d+)", text)]


class Layout:
    """How an application's config is read and written when that is not
    one file with its includes (App.layout): systemd reads a unit with all
    its drop-ins and writes every change into one override file."""

    def __init__(self, read, write, edit=None):
        self.read = list(read)      # the files in the order they apply; the
                                    # first is the main one (it must exist)
        self.write = write          # the only file changes go to (created
                                    # when missing, with its directory)
        self.edit = edit            # argv for the edit action, or a function
                                    # returning it (None: the editor on `write`)


class App:
    """An application: the --NAME option, where its config usually is and
    how to read it.  Use it as it is, App(name=..., ...), or subclass it to
    change default_file() or is_private()."""
    name = ""             # the option: --name (default: the plugin directory)
    description = ""      # one line for --help and `confctl apps`
    files = ()            # default files; ~ is expanded, globs allowed; the
                          # first that exists is used (glob: highest version)
    format = "ini"        # Format instance or the name of a registered format
    private = False       # create a new file with mode 600 (keys, passwords)
    argument = "FILE"     # what --name takes, for help (systemd: UNIT or FILE)
    validate = None       # the application's own check of its config, run
                          # before and after a write: argv with {file} for
                          # the main file, e.g. ["nginx", "-t", "-q", "-c",
                          # "{file}"]; it fails when it exits non-zero
    validate_error = None # ... or when its output matches this regex (php)
    effective = None      # argv with {file} that prints how the application
                          # reads the config, its defaults included (sshd -T);
                          # effective_text() turns that into the app's format
    repeatable = None     # lint: the names that may be given more than once
                          # in one block (None: do not check)
    lint_rules = ()       # lint: (kind, name, regex or None, message), kind
                          # insecure, deprecated or advice: a setting of that
                          # name whose value the regex finds (None: any value)
    units = ()            # systemd units that serve this config: shadow apply
                          # (and --reload) reloads the active ones after it
                          # changed the config (systemctl reload), or
                          # restarts them (see restart), e.g. ("ssh", "sshd")
    restart = None        # settings (fnmatch patterns of paths) whose change
                          # needs a restart, not a reload; None: a port,
                          # listen or bind setting, or a value with :PORT;
                          # () when a reload applies every change
    reloadable = ()       # ... except these (docker: debug, labels, ...)
    reload = None         # argv shadow apply runs instead, after it changed
                          # the config, e.g. ["gitlab-ctl", "reconfigure"];
                          # nothing when the program is not installed
    plugin = None         # the plugin directory (set when it registers)

    def __init__(self, **settings):
        for k, v in settings.items():
            if k.startswith("_") or k == "plugin" or not hasattr(type(self), k) \
                    or callable(getattr(type(self), k)):
                raise TypeError(f"App has no setting {k!r}")
            setattr(self, k, v)

    def candidates(self):
        """The default files, in the order they are tried."""
        out = []
        from .fileio import in_etc
        for p in self.files:
            p = in_etc(os.path.expanduser(p))
            if glob.has_magic(p):
                out += sorted(glob.glob(p), key=_natural, reverse=True)
            else:
                out.append(p)
        return out

    def default_file(self):
        """The file to work on when --NAME is given no FILE."""
        files = self.candidates()
        if not files:
            raise ConfError(f"--{self.name} needs a FILE: confctl --{self.name} FILE ...")
        from . import fileio
        return next((p for p in files if fileio.exists(p)), files[0])

    def present(self):
        """Is this application's config on this machine?  For completion,
        which offers only these --NAME: a default file exists, or the
        directory one goes in (/etc/redis, ~/.ssh), unless that directory
        is shared by many programs (/etc, ~, ~/.config)."""
        from . import fileio
        shared = {os.path.realpath(p) for p in (
            fileio.in_etc("/etc"), "/", "/usr/local/etc", os.path.expanduser("~"),
            os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config"))}
        for p in self.files:
            p = fileio.in_etc(os.path.expanduser(p))
            if glob.glob(p) if glob.has_magic(p) else fileio.exists(p):
                return True
            d = os.path.dirname(p)
            dirs = glob.glob(d) if glob.has_magic(d) else [d] if os.path.isdir(d) else []
            if any(os.path.isdir(x) and os.path.realpath(x) not in shared for x in dirs):
                return True
        return False

    def layout(self, spec):
        """FILE as given after --NAME (None without one) -> a Layout when the
        application reads and writes its config its own way, else None (the
        file, its includes and drop-ins; changes where the setting is)."""
        return None

    def override_steps(self, path, value, add, here, elsewhere):
        """set with a Layout: how to write `value` for `path` into the write
        file.  here: the values the write file has for it; elsewhere: True
        when another file defines it.  -> [(path, value, add)]."""
        return [(path, value, add)]

    def remove_when_empty(self, path, text):
        """Is `path` a file confctl should delete rather than write when a
        change leaves `text` without settings?  (systemd: a drop-in)"""
        return False

    def owns(self, path):
        """Is the real file `path` this application's even though no default
        file names it?  (systemd: a unit or drop-in in a unit directory;
        shadow apply asks this for a file without a header)"""
        return False

    def after_write(self, paths):
        """Called after `paths` were written (also by edit).  -> an error
        message, or None (systemd: systemctl daemon-reload)."""
        return None

    def file_names(self, fmt):
        """FILE names to complete after --NAME: the files of the config."""
        from .core import config_files
        return sorted({os.path.basename(f) for f in config_files(fmt, self)})

    def is_main(self, path):
        """Is `path` the application's main config (my.cnf, php.ini), whose
        directory is loaded when it has no include directive?  Default: its
        name is the name of one of the default files.  A file named on its
        own (mariadb.conf.d/50-server.cnf) is worked on alone."""
        names = {os.path.basename(os.path.expanduser(f)) for f in self.files}
        return os.path.basename(path) in names

    def validator(self, main):
        """The check to run for a change to the config whose main file is
        `main` (for another file of it the default file is checked, which
        includes it): a commit.Check, or None (none, or its program is not
        installed).  Override it for a check that is not one command."""
        from .commit import Check, which
        if not self.validate:
            return None
        prog = which(self.validate[0])
        if not prog:
            return None
        if not self.is_main(main) and self.files:
            main = self.default_file()
        return Check([prog] + [a.replace("{file}", main) for a in self.validate[1:]],
                     self.validate_error)

    def effective_text(self, output):
        """The output of `effective` as a config in the app's format."""
        return output

    def effective_view(self, main):
        """--effective: (label, text) of the config as the application
        itself reads it.  Raises when it cannot be asked here."""
        import subprocess
        from .commit import which
        if not self.effective:
            raise ConfError(f"--effective: confctl does not know how to ask {self.name} "
                            "for its effective config")
        prog = which(self.effective[0])
        if not prog:
            raise ConfError(f"--effective needs {self.effective[0]}, which is not installed here")
        if not self.is_main(main) and self.files:
            main = self.default_file()
        argv = [prog] + [a.replace("{file}", main) for a in self.effective[1:]]
        label = " ".join([self.effective[0]] + argv[1:])
        try:
            p = subprocess.run(argv, capture_output=True, text=True, timeout=60,
                               stdin=subprocess.DEVNULL)
        except (OSError, subprocess.TimeoutExpired) as e:
            raise ConfError(f"{label}: {e}")
        if p.returncode != 0:
            raise ConfError(f"{label} failed:\n{(p.stderr or p.stdout).strip()}")
        return label, self.effective_text(p.stdout)

    def is_private(self, path):
        """Should a new file at `path` be created with mode 600?"""
        return self.private


class Registry:
    """What plugins add to; passed to each plugin's register()."""
    api_version = API_VERSION

    def __init__(self):
        self.formats = {"ini": Ini(indent_cont=True), "json": Json(), "yaml": Yaml(),
                        "toml": Toml(), "directives": Directives()}
        self.apps = {}
        self.warnings = []
        self._plugin = None

    def add_format(self, name, fmt):
        """Offer `fmt` (a Format instance) to apps, and as --NAME FILE when no
        application has its name."""
        if not isinstance(fmt, Format):
            raise TypeError("add_format() takes a Format instance")
        if not NAME_RE.match(name):
            raise ValueError(f"bad format name {name!r}")
        self.formats[name] = fmt

    def add_app(self, app):
        """Add an application: the --NAME option."""
        if not isinstance(app, App):
            raise TypeError("add_app() takes an App")
        if not app.name and self._plugin:
            app.name = os.path.basename(self._plugin)
        if not NAME_RE.match(app.name or ""):
            raise ValueError(f"bad application name {app.name!r} (use a-z, 0-9 and -)")
        app.plugin = self._plugin
        self.apps[app.name] = app

    def format_of(self, app):
        """The Format instance an application uses."""
        if isinstance(app.format, Format):
            return app.format
        if app.format not in self.formats:
            raise ConfError(f"--{app.name}: unknown format {app.format!r}")
        return self.formats[app.format]

    def format_name(self, app):
        if isinstance(app.format, Format):
            return next((n for n, f in self.formats.items() if f is app.format), app.name)
        return app.format

    def builtin(self, app):
        return app.plugin is not None and \
            os.path.dirname(os.path.realpath(app.plugin)) == os.path.realpath(BUILTIN_DIR)

    def warn(self, text):
        self.warnings.append(text)


def plugin_dirs():
    config = os.environ.get("XDG_CONFIG_HOME") or os.path.join(os.path.expanduser("~"), ".config")
    dirs = [BUILTIN_DIR, "/etc/confctl/plugins", os.path.join(config, "confctl", "plugins")]
    dirs += [d for d in os.environ.get("CONFCTL_PLUGIN_PATH", "").split(os.pathsep) if d]
    return dirs


def _unsafe(path):
    """Why a plugin must not be loaded (anyone may change its code), or None."""
    check = [os.path.dirname(path), path]
    for top, subdirs, names in os.walk(path):
        subdirs[:] = [d for d in subdirs if d != "__pycache__"]
        check += [os.path.join(top, d) for d in subdirs]
        check += [os.path.join(top, n) for n in names if n.endswith(".py")]
    for p in check:
        st = os.stat(p)
        if st.st_mode & 0o002 and not (os.path.isdir(p) and st.st_mode & 0o1000):
            return f"{p} is writable by everyone"
    return None


def _load_one(reg, path, modname):
    spec = importlib.util.spec_from_file_location(
        modname, os.path.join(path, "__init__.py"), submodule_search_locations=[path])
    mod = importlib.util.module_from_spec(spec)
    sys.modules[modname] = mod              # lets the plugin import its own modules
    try:
        spec.loader.exec_module(mod)
        need = getattr(mod, "CONFCTL_API", API_VERSION)
        if need > API_VERSION:
            raise ConfError(f"needs plugin API {need}, this confctl has {API_VERSION}")
        if not callable(getattr(mod, "register", None)):
            raise ConfError("has no register(confctl) function")
        saved = dict(reg.formats), dict(reg.apps)
        reg._plugin = path
        try:
            mod.register(reg)
        except BaseException:
            reg.formats, reg.apps = saved   # all or nothing
            raise
        finally:
            reg._plugin = None
    except BaseException:
        del sys.modules[modname]
        raise


def load_plugins(dirs=None):
    """-> Registry with every plugin found in `dirs` (default: plugin_dirs())."""
    reg = Registry()
    seen = set()
    for n, d in enumerate(plugin_dirs() if dirs is None else dirs):
        d = os.path.realpath(os.path.expanduser(d))
        if d in seen or not os.path.isdir(d):
            continue
        seen.add(d)
        for entry in sorted(os.listdir(d)):
            path = os.path.join(d, entry)
            if entry.startswith((".", "_")) or not os.path.isfile(os.path.join(path, "__init__.py")):
                continue
            try:
                why = _unsafe(path)
                if why:
                    reg.warn(f"plugin {path} not loaded: {why}")
                    continue
                _load_one(reg, path, f"confctl_plugin_{n}_" + re.sub(r"\W", "_", entry))
            except Exception as e:
                reg.warn(f"plugin {path} not loaded: {type(e).__name__}: {e}")
    for name, app in list(reg.apps.items()):
        try:
            reg.format_of(app)
        except ConfError as e:
            reg.warn(f"plugin {app.plugin}: {e}")
            del reg.apps[name]
    return reg
