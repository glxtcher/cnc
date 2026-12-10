#!/usr/bin/env python3
"""Golden regression run: thousands of read-only confctl commands (list,
grep, fmt, get, rm, show, set, test; never -i) over the files in fixtures/, with
their output and exit codes in one text, compared with expected.txt.

    python3 tests/golden/run.py            compare; print a diff, exit 1 when it differs
    python3 tests/golden/run.py --update   write expected.txt from this run

Look at the diff before --update: every change in it must be meant.
The commands run in-process (confctl.cli.main), in a copy of fixtures/;
its path is written as FIXTURES/ in the output, and @FIXTURES@ in a fixture
(an absolute include) becomes that path."""
import contextlib
import difflib
import io
import os
import re
import shutil
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, ROOT)

from confctl.cli import main  # noqa: E402

SPECS = [
    "--nginx f/nginx.conf", "--nginx a/n.orig", "--nginx ka/orig", "--nginx bl/nginx.conf",
    "--nginx sn/nginx.conf", "--nginx qs/nginx.conf", "--nginx mad/nginx.conf",
    "--nginx inc/ngx/nginx.conf", "--nginx ifp/nginx.conf", "--nginx inc/cyc/nginx.conf",
    "--nginx ix/nginx.conf",
    "--ssh f/ssh_config", "--ssh ifp/ssh_config", "--ssh ix/ssh_config", "--sshd a/sshd",
    "--sshd inc/ssh/sshd_config",
    "--git f/gitconfig", "--git inc/git/gitconfig", "--git ix/g", "--git php/g",
    "--systemd f/demo.service", "--systemd inc/sd/app.service", "--systemd ix/a.service",
    "--systemd a/u.service",
    "--docker f/d.json", "--docker ix/d.json",
    "--pip f/pip.conf", "--pip inc/pip/pip.conf", "--npm php/npmrc",
    "--mysql mdb/orig", "--mysql inc/my/my.cnf", "--mysql mdeb/my.orig", "--mysql ifp/m.cnf",
    "--mysql ix/m.cnf",
    "--ini php/php.ini", "--ini php/dot.ini", "--ini f/crlf.ini", "--ini mdb/orig",
    "--json f/d.json",
]

EXTRA = [
    ["--nginx", "f/nginx.conf", "set", "http.keepalive_timeout += 5"],
    ["--nginx", "f/nginx.conf", "set",
     "http.server.location[?@ =~ mobileconfig][?server_name =~ example.com].try_files", "x",
     "--all"],
    ["--nginx", "mad/nginx.conf", "get", "http.server.location[?@ =~ mobileconfig]"],
    ["--nginx", "sn/nginx.conf", "get", "http.server.server_name[0]"],
    ["--nginx", "f/nginx.conf", "set", "http.server[new.example.com].listen", "80"],
    ["--nginx", "f/nginx.conf", "set", "http.server.server_name[1]", "www.x", "--all", "--if",
     "http.server.server_name[1] =~ .in"],
    ["--ssh", "f/ssh_config", "set", "Host[new].User", "bob"],
    ["--ssh", "f/ssh_config", "set", "Port", "2222"],
    ["--ssh", "f/ssh_config", "rm", "Host[?User == root]", "--all"],
    ["--sshd", "inc/ssh/sshd_config", "set", "PasswordAuthentication", "yes"],
    ["--sshd", "inc/ssh/sshd_config", "set", "PasswordAuthentication", "no", "--if",
     "PasswordAuthentication is true"],
    ["--git", "f/gitconfig", "set", "remote.origin.url", "git@x:y"],
    ["--git", "f/gitconfig", "set", "alias.co", "checkout"],
    ["--systemd", "inc/sd/app.service", "set", "Service.Restart", "always"],
    ["--systemd", "f/demo.service", "set", "Unit.After", "network.target", "--add"],
    ["--mysql", "mdeb/my.orig", "set", "mysqld.bind-address", "127.0.0.1,10.0.4.1"],
    ["--mysql", "mdeb/my.orig", "set", "mysqld.bind-address[?@ =~ 127]", "1.1.1.1"],
    ["--mysql", "mdeb/my.orig", "get", "mysqld"],
    ["--mysql", "inc/my/my.cnf", "set", "mysqld.innodb_log_file_size",
     "mysqld.innodb_buffer_pool_size / 4"],
    ["--mysql", "inc/my/my.cnf", "set", "mysqld.port += 4"],
    ["--mysql", "inc/my/my.cnf", "set", "newsec.key", "1"],
    ["--docker", "f/d.json", "set", "log-opts.max-size", '"10m"'],
    ["--docker", "f/d.json", "set", "dns", "1.1.1.1", "--add"],
    ["--npm", "php/npmrc", "set", "//registry.npmjs.org/:_authToken", "xyz"],
    ["--ini", "php/php.ini", "set", "PHP.max_execution_time", "30s * 2"],
    ["--ini", "php/php.ini", "test", "PHP.ldap.max_links < 0"],
    ["--pip", "inc/pip/pip.conf", "--include", "inc/pip/pip.d", "list", "--files"],
    ["--nginx", "inc/ngx/nginx.conf", "--no-include", "list"],
    ["apps"],
]


def call(argv):
    """-> (stdout and stderr as written, stdout alone, exit code)"""
    both, alone = io.StringIO(), io.StringIO()

    class Tee(io.StringIO):
        def write(self, s):
            alone.write(s)
            return both.write(s)

    with contextlib.redirect_stdout(Tee()), contextlib.redirect_stderr(both):
        try:
            rc = main(list(argv))
        except SystemExit as e:
            rc = e.code if isinstance(e.code, int) else (0 if e.code is None else 1)
    return both.getvalue(), alone.getvalue(), rc


def run(fixtures):
    out = []

    def r(*argv):
        text, _, rc = call(argv)
        out.append(f"### {' '.join(argv)}\n{text}rc={rc}\n")

    for spec in SPECS:
        a = spec.split()
        r(*a, "list")
        r(*a, "list", "--all", "--files")
        r(*a, "fmt")
        r(*a, "fmt", "--no-align", "--indent", "tab")
        r(*a, "fmt", "--check")
        r(*a, "grep", "-E", ".")
        r(*a, "grep", "-E", "[0-9]", "-l", "--all", "--files")
        text, _, _ = call(a + ["list", "--paths"])
        out.append(f"### paths {spec}\n{text}")
        for p in [ln.strip() for ln in text.split("\n") if ln.strip()]:
            r(*a, "get", p)
            r(*a, "rm", p)
            r(*a, "show", p)
        _, listed, _ = call(a + ["list"])
        names = [ln.split(" = ", 1)[0] for ln in listed.split("\n") if " = " in ln][:12]
        for p in " ".join(names).split():
            r(*a, "get", p)
            r(*a, "get", p, "--files")
            r(*a, "set", p, "NEWVAL")
            r(*a, "set", p, "NEWVAL", "--add")
            r(*a, "rm", p)
            r(*a, "get", f"{p}[0]")
            r(*a, "set", f"{p}[1]", "X")
            r(*a, "test", f"exists {p}")
            r(*a, "set", p, "NEWVAL", "--fmt")
    for argv in EXTRA:
        r(*argv)
    text = "".join(out)
    for form in (fixtures + os.sep, re.escape(fixtures + os.sep)):
        text = text.replace(form, "FIXTURES/")
    return text


@contextlib.contextmanager
def _tmpdir():
    """A temporary directory with no digit in its name: grep [0-9] must not
    match the path of the fixtures, whatever name it gets."""
    tmp = tempfile.mkdtemp(prefix="confctl-golden-")
    while re.search(r"\d", os.path.basename(tmp)):
        os.rmdir(tmp)
        tmp = tempfile.mkdtemp(prefix="confctl-golden-")
    try:
        yield tmp
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def golden():
    """Run over a fresh copy of fixtures/ -> the output."""
    with _tmpdir() as tmp:
        fixtures = os.path.realpath(os.path.join(tmp, "fixtures"))
        shutil.copytree(os.path.join(HERE, "fixtures"), fixtures, symlinks=True)
        for d, _, names in os.walk(fixtures):       # absolute includes: @FIXTURES@/...
            for n in names:
                f = os.path.join(d, n)
                with open(f, encoding="utf-8", newline="") as fh:
                    text = fh.read()
                if "@FIXTURES@" in text:
                    with open(f, "w", encoding="utf-8", newline="") as fh:
                        fh.write(text.replace("@FIXTURES@", fixtures))
        env = {k: os.environ.get(k) for k in ("SYSTEMD_UNIT_PATH", "CONFCTL_SYSTEMCTL",
                                              "CONFCTL_PLUGIN_PATH", "XDG_CONFIG_HOME", "HOME",
                                              "CONFCTL_HISTORY")}
        old = os.getcwd()
        try:
            os.environ["HOME"] = os.environ["XDG_CONFIG_HOME"] = tmp   # no user plugins
            os.environ["CONFCTL_PLUGIN_PATH"] = ""
            os.environ["CONFCTL_HISTORY"] = "off"
            os.environ["SYSTEMD_UNIT_PATH"] = os.path.join(tmp, "units")
            os.environ["CONFCTL_SYSTEMCTL"] = "true"
            os.chdir(fixtures)
            return run(fixtures)
        finally:
            os.chdir(old)
            for k, v in env.items():
                if v is None:
                    os.environ.pop(k, None)
                else:
                    os.environ[k] = v


def main_():
    expected = os.path.join(HERE, "expected.txt")
    text = golden()
    if "--update" in sys.argv[1:]:
        with open(expected, "w", newline="") as f:
            f.write(text)
        print(f"{expected}: {text.count(chr(10))} lines written")
        return 0
    with open(expected, newline="") as f:
        want = f.read()
    if text == want:
        print("golden: same output")
        return 0
    sys.stdout.writelines(difflib.unified_diff(want.splitlines(True), text.splitlines(True),
                                               "expected.txt", "this run"))
    return 1


if __name__ == "__main__":
    sys.exit(main_())
