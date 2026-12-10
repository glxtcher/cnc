#!/usr/bin/env python3
"""Builds the example pages: examples/<app>.md from examples/src/<app>.py.

Every command on a page really runs, and the output shown is its output:
the app's sample config (examples/configs/<app>/) is copied to where the
application keeps it (/etc/nginx/nginx.conf, ~/.ssh/config, ...) below a
temporary root, and the commands of a page run there one after another, so
each one sees what the ones before it changed.

    python3 examples/build.py            write the pages
    python3 examples/build.py --check    exit 1 when a page is not up to date
    python3 examples/build.py nginx git  only these pages

A spec (examples/src/<app>.py) holds TITLE, INTRO, FILES {path: text},
DEFAULTS {app: default file}, ENV {variable: value, {root} the sandbox}
and LEVELS [(title, text, [step])], a step a
dict: title, cmd (what the reader types; pipes and heredocs run in bash),
why (bullets on its options), note, out (output to show instead of
running it: for programs not installed here), rc (the exit code expected).
"""
import contextlib
import difflib
import glob
import importlib.util
import io
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, ROOT)

from confctl import commit  # noqa: E402
from confctl.cli import main  # noqa: E402
from confctl.commit import LOCKS  # noqa: E402

# The pages must not depend on what is installed where they are built: no
# 'sshd -t', 'php -c', 'git config' runs before a write, and no '--effective'
# asks a real program (the pages that show those give their output as 'out').
commit.which = lambda name: None

SYS_FACTS = ("nproc=8,cpus=8,mem.installed=16G,mem.total=16000M,mem.available=11G,"
             "swap.total=2G,swap.free=2G")


def needs_shell(cmd):
    """Pipes, redirections, heredocs, ; && or $ outside quotes."""
    if "\n" in cmd or not cmd.startswith("confctl "):
        return True
    lex = shlex.shlex(cmd, posix=True, punctuation_chars=True)
    try:
        return any(t and set(t) <= set("|;&<>()") for t in lex) or re.search(
            r"(^|[^'\\])\$", re.sub(r"'[^']*'", "", cmd)) is not None
    except ValueError:
        return True


def load_spec(name):
    spec = importlib.util.spec_from_file_location(f"example_{name}",
                                                  os.path.join(HERE, "src", f"{name}.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class Sandbox:
    """A temporary root with the spec's files where the apps keep them."""

    def __init__(self, spec):
        self.root = tempfile.mkdtemp(prefix="confctl-examples-")
        self.home = os.path.join(self.root, "root")
        self.defaults = getattr(spec, "DEFAULTS", {})
        os.makedirs(self.home)
        for path, text in spec.FILES.items():
            real = self.real(path)
            os.makedirs(os.path.dirname(real), exist_ok=True)
            with open(real, "w", encoding="utf-8") as f:   # absolute includes: in here
                f.write(re.sub(r"(?<![\w.~])/etc/", self.root + "/etc/", text))
        self.bin = os.path.join(self.root, "bin")
        os.makedirs(self.bin)
        shim = os.path.join(self.bin, "confctl")
        with open(shim, "w") as f:
            f.write(f"#!{sys.executable}\nimport sys\nsys.path.insert(0, {HERE!r})\n"
                    "import build\nsys.exit(build.shim())\n")
        os.chmod(shim, 0o755)
        self.env = {
            "HOME": self.home, "XDG_CONFIG_HOME": os.path.join(self.home, ".config"),
            "XDG_STATE_HOME": os.path.join(self.home, ".local", "state"),
            "CONFCTL_PLUGIN_PATH": "", "CONFCTL_SYS": SYS_FACTS,
            "CONFCTL_HISTORY": os.path.join(self.root, "var", "lib", "confctl", "history"),
            "SYSTEMD_UNIT_PATH": os.path.join(self.root, "etc", "systemd", "system") + ":"
            + os.path.join(self.root, "usr", "lib", "systemd", "system"),
            "CONFCTL_SYSTEMCTL": "true", "CONFCTL_EDITOR": "true", "SUDO_USER": "",
            "EXAMPLES_ROOT": self.root,
            "EXAMPLES_DEFAULTS": json.dumps(self.defaults),
            "PATH": self.bin + os.pathsep + os.environ.get("PATH", ""),
        }
        self.env.update({k: v.format(root=self.root)        # the spec's own (shadow:
                         for k, v in getattr(spec, "ENV", {}).items()})  # CONFCTL_ETC)

    def real(self, path):
        if path.startswith("~/"):
            return os.path.join(self.home, path[2:])
        return self.root + path

    def clean(self):
        if os.environ.get("EXAMPLES_KEEP"):     # to look at a failed run
            print(f"kept {self.root}", file=sys.stderr)
            return
        shutil.rmtree(self.root, ignore_errors=True)


def rewrite(argv, root, defaults):
    """The command the reader types -> the one that runs in the sandbox:
    /etc/... that exists there points into it, and --APP without FILE
    gets the sandbox's copy of the app's default file."""
    out = []
    for i, a in enumerate(argv):
        if a.startswith("/") and os.path.lexists(root + a):
            a = root + a
        out.append(a)
        app = a[2:] if a.startswith("--") else None
        if app in defaults:
            nxt = argv[i + 1] if i + 1 < len(argv) else ""
            if not (nxt.startswith("/") or nxt.startswith("~") or "/" in nxt
                    or nxt.endswith((".conf", ".cnf", ".ini", ".cfg"))):
                out.append(root + defaults[app])
    return out


def shim():
    """confctl inside bash steps: the same rewriting, then the real one."""
    root = os.environ["EXAMPLES_ROOT"]
    defaults = json.loads(os.environ["EXAMPLES_DEFAULTS"])
    return main(rewrite(sys.argv[1:], root, defaults))


def run_inline(argv, box, stdin=""):
    out = io.StringIO()
    old_env = {k: os.environ.get(k) for k in box.env}
    old_cwd, old_stdin = os.getcwd(), sys.stdin
    os.environ.update(box.env)
    os.chdir(box.home)
    sys.stdin = io.StringIO(stdin)
    try:
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            try:
                rc = main(rewrite(argv[1:], box.root, box.defaults))
            except SystemExit as e:
                rc = e.code if isinstance(e.code, int) else (0 if e.code is None else 1)
    finally:
        for fd in LOCKS.held.values():              # as when the process ends
            os.close(fd)
        LOCKS.held.clear()
        sys.stdin = old_stdin
        os.chdir(old_cwd)
        for k, v in old_env.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
    return out.getvalue(), rc


def run_shell(cmd, box):
    def mapped(m):
        p = m.group(1)
        top = "/" + p.split("/")[1]         # also a file the command makes
        return box.root + p if os.path.isdir(box.root + top) else p
    cmd = re.sub(r"(?<=[\s'\"=])(/(?:etc|\.etc|usr|var|srv)/[^\s'\"|;&)<>]*)", mapped, cmd)
    env = dict(os.environ, **box.env, PYTHONUNBUFFERED="1")   # stdout and stderr as printed
    p = subprocess.run(["bash", "-c", cmd], cwd=box.home, env=env, capture_output=False,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    return p.stdout, p.returncode


def fake_clock(box):
    """History entries get a fixed time and user, so the pages do not change."""
    d = box.env["CONFCTL_HISTORY"]
    for meta in glob.glob(os.path.join(d, "*", "meta.json")):
        with open(meta) as f:
            m = json.load(f)
        m["time"] = f"2026-12-09 10:{m['id'] * 3 % 60:02d}:{m['id'] * 7 % 60:02d}"
        m["user"] = "root"
        with open(meta, "w") as f:
            json.dump(m, f)


def tidy(text, box):
    for app, path in box.defaults.items():
        text = text.replace(f"--{app} {box.root}{path} ", f"--{app} ")
        text = text.replace(f"--{app} {box.root}{path}'", f"--{app}'")
        text = text.replace(f"'--{app}', '{box.root}{path}', ", f"'--{app}', ")
    text = text.replace(box.home + "/", "~/").replace(box.home, "~")
    text = text.replace(box.root, "")
    return text


def fence(lang, body):
    ticks = "````" if "```" in body else "```"
    return f"{ticks}{lang}\n{body.rstrip()}\n{ticks}\n"


def build(name):
    spec = load_spec(name)
    box = Sandbox(spec)
    md = [f"# {spec.TITLE}\n", spec.INTRO.strip() + "\n"]
    md.append("**How to read the examples:** each level builds on the one before, "
              "and the commands run one after another on the same files, so each "
              "one sees what the ones before it changed. The output under each "
              "command is what it prints. Commands without `-i` only show a diff "
              "and change nothing.\n")
    toc = []
    body = []
    try:
        for n, (title, text, steps) in enumerate(spec.LEVELS, 1):
            anchor = re.sub(r"[^a-z0-9 -]", "", f"level {n} {title}".lower()).replace(" ", "-")
            toc.append(f"{n}. [{title}](#{anchor})")
            body.append(f"## Level {n}: {title}\n")
            if text:
                body.append(text.strip() + "\n")
            for k, step in enumerate(steps, 1):
                body.append(f"### {n}.{k} {step['title']}\n")
                if step.get("before"):
                    body.append(step["before"].strip() + "\n")
                cmd = step["cmd"].strip()
                if "out" in step:
                    out, rc = step["out"], step.get("rc", 0)
                else:
                    if needs_shell(cmd):
                        out, rc = run_shell(cmd, box)
                    else:
                        out, rc = run_inline(shlex.split(cmd), box, step.get("stdin", ""))
                    fake_clock(box)
                    out = tidy(out, box)
                    want = step.get("rc", 0)
                    if rc != want:
                        raise SystemExit(f"{name} {n}.{k} {cmd!r}: exit {rc}, expected "
                                         f"{want}:\n{out}")
                shown = "\n".join("$ " + ln if i == 0 else "  " + ln
                                  for i, ln in enumerate(cmd.split("\n")))
                if out.strip():
                    shown += "\n" + out.rstrip("\n")
                if rc:
                    shown += f"\n(exit {rc})"
                body.append(fence("console", shown))
                if step.get("why"):
                    body.append("\n".join(f"- {w}" for w in step["why"]) + "\n")
                if step.get("note"):
                    body.append(step["note"].strip() + "\n")
        configs = [p for p in spec.FILES]
        md.append("## Contents\n")
        md.append("\n".join(toc) + "\n")
        md.append("## The config these examples start from\n")
        md.append(f"The files are in [configs/{name}/](configs/{name}/); here they are "
                  "where the application keeps them.\n")
        for p in configs:
            lang = {"json": "json", "yml": "yaml", "yaml": "yaml"}.get(p.rsplit(".", 1)[-1], "")
            md.append(f"<details><summary><code>{p}</code></summary>\n\n"
                      + fence(lang, spec.FILES[p]) + "\n</details>\n")
        md += body
    finally:
        box.clean()
    return "\n".join(md)


def config_files(name):
    spec = load_spec(name)
    out = {}
    for path, text in spec.FILES.items():
        rel = ("home" + path[1:]) if path.startswith("~/") else path.lstrip("/")
        out[os.path.join("configs", name, rel)] = text
    return out


def anchor(heading):
    """The id GitHub gives a heading."""
    return re.sub(r"[^\w\- ]", "", heading.strip().lower()).replace(" ", "-")


def build_index(texts):
    """examples/README.md from src/_index.py; texts: {page: markdown}."""
    spec = load_spec("_index")
    steps = {}
    for page, text in texts.items():
        for m in re.finditer(r"^### (\d+\.\d+) (.*)$", text, re.M):
            steps[(page, m.group(1))] = (m.group(2), anchor(f"{m.group(1)} {m.group(2)}"))
    md = [spec.INTRO.strip() + "\n", "## The pages\n", "| Page | What it shows |", "|---|---|"]
    for page, what in spec.PAGES:
        title = texts[page].split("\n", 1)[0].lstrip("# ").strip()
        md.append(f"| [{title}]({page}.md) | {what} |")
    md.append("\n## Where each option is shown\n")
    md.append("Each link goes to the step that shows it.\n")
    for group, rows in spec.FEATURES:
        md += [f"### {group}\n", "| What | Examples |", "|---|---|"]
        for what, refs in rows:
            links = []
            for ref in refs:
                page, num = ref.split()
                if (page, num) not in steps:
                    raise SystemExit(f"_index: {what}: there is no step {ref}")
                title, a = steps[(page, num)]
                links.append(f"[{page} {num}]({page}.md#{a} \"{title.replace(chr(34), '')}\")")
            md.append(f"| {what} | {', '.join(links)} |")
        md.append("")
    return "\n".join(md).rstrip() + "\n"


def main_build(argv):
    check = "--check" in argv
    every = sorted(os.path.splitext(f)[0] for f in os.listdir(os.path.join(HERE, "src"))
                   if f.endswith(".py") and not f.startswith("_"))
    names = [a for a in argv if not a.startswith("-")] or every
    stale, texts = [], {}
    for name in every:
        if name not in names:
            with open(os.path.join(HERE, f"{name}.md"), encoding="utf-8") as f:
                texts[name] = f.read()
    for name in names + ["README"]:
        if name == "README":
            pages = {"README.md": build_index(texts)}
        else:
            texts[name] = build(name)
            pages = {f"{name}.md": texts[name]}
            pages.update(config_files(name))
        for rel, text in pages.items():
            path = os.path.join(HERE, rel)
            try:
                with open(path, encoding="utf-8") as f:
                    old = f.read()
            except OSError:
                old = ""
            if old == text:
                continue
            if check:
                diff = list(difflib.unified_diff(old.splitlines(True), text.splitlines(True),
                                                 f"examples/{rel}", "this build"))
                stale.append(rel + "\n" + "".join(diff[:60]).rstrip()
                             + ("\n    ..." if len(diff) > 60 else ""))
            else:
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, "w", encoding="utf-8") as f:
                    f.write(text)
                print(f"wrote examples/{rel}")
    if stale:
        print("not up to date (run python3 examples/build.py):\n  " + "\n  ".join(stale))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main_build(sys.argv[1:]))
