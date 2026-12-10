"""The options of the command line, and the rewriting of its words before
argparse sees them (-i as in sed, --APP FILE, a [..] the shell split)."""
import argparse
import os

from .plugin import App
from .usage import HELP


ACTIONS = ("get", "set", "mod", "rm", "list", "grep", "show", "test", "fmt", "edit", "batch",
           "explain", "diff", "lint", "history", "undo", "shadow", "apps")
VALUE_OPTS = ("--include", "--indent", "--after", "--before", "--spacing", "--if", "--unless",
              "-o", "--output", "--changed-exit", "--context", "--before-context", "--after-context", "--color")  # take the next word
# grep's own short options, as grep has them: grep -iw, -vc, -C2.  Only for
# grep: elsewhere -i writes in place and -v, -w, -c are VALUEs (set KEY -v)
GREP_FLAGS = {"i": "--ignore-case", "w": "--word-regexp", "v": "--invert-match",
              "c": "--count", "q": "-q", "l": "-l", "E": "-E", "n": None}
GREP_NUMS = {"C": "--context", "A": "--after-context", "B": "--before-context"}
COLOR_WHEN = ("always", "never", "auto")


def add_format_apps(registry):
    """Every format without an application of its name becomes one with no
    default file: --ini FILE, --yaml FILE, --json FILE.  -> their names."""
    out = set()
    for name in sorted(registry.formats):
        if name not in registry.apps:
            registry.apps[name] = App(name=name, description=f"any {name} file",
                                      format=name, files=[])
            out.add(name)
    return out


class AppOption(argparse.Action):
    """--APP [FILE]: app_file_args() has made it --APP=FILE or --APP=."""

    def __call__(self, parser, ns, value, option_string=None):
        if getattr(ns, "app", None) not in (None, self.const):
            parser.error(f"--{self.const}: only one application at a time "
                         f"(--{ns.app} is given too)")
        ns.app, ns.file = self.const, value or None


def open_brackets(path):
    """Does PATH end inside a [..] (outside quotes)?"""
    depth, quote = 0, None
    for i, ch in enumerate(path):
        if quote:
            if ch == quote:
                quote = None
        elif ch in "\"'" and i > 0 and path[i - 1] in "[ =!~<>(,":
            quote = ch
        elif ch == "[":
            depth += 1
        elif ch == "]":
            depth -= 1
    return depth > 0


def is_option(word, known):
    """Is `word` one of confctl's options (or an abbreviation / -iSUFFIX)?"""
    if word in known or word[:2] in known and not word.startswith("--"):
        return True
    head = word.split("=", 1)[0]
    return word.startswith("--") and any(k.startswith(head) for k in known if k.startswith("--"))


def app_file_args(argv, apps, known=()):
    """The word after --APP is its FILE unless it is an action or an
    option, and, once the action has been given, unless no such file
    exists: confctl --php /x/php.ini get PHP.y, confctl get PHP.y --php.
    After the action a word that starts with '-' but is no option of
    confctl is a VALUE (set Service.ExecStart[0][1] -v); '--' makes any word
    one (set KEY -- -n)."""
    out, vals, seen_action, n = [], [], False, 0
    while n < len(argv):
        a = argv[n]
        if a == "--":
            return out + ["--"] + vals + argv[n + 1:]
        if seen_action and known and a.startswith("-") and len(a) > 1 \
                and a[2:].split("=", 1)[0] not in apps and not is_option(a, known):
            vals.append(a)
            n += 1
            continue
        name = a[2:] if a.startswith("--") else None
        if name in apps:
            nxt = argv[n + 1] if n + 1 < len(argv) else None
            if (nxt is not None and not nxt.startswith("-") and nxt not in ACTIONS
                    and (not seen_action or os.path.exists(os.path.expanduser(nxt)))):
                out.append(f"--{name}={nxt}")
                n += 2
                continue
            out.append(f"--{name}=")
        elif a in VALUE_OPTS:
            out += argv[n:n + 2]
            n += 2
            continue
        else:
            if a in ACTIONS and not seen_action:
                seen_action = True
            out.append(a)
        n += 1
    return out + (["--"] + vals if vals else [])


class HelpFormatter(argparse.RawDescriptionHelpFormatter):
    """--help: the applications as '--docker', not '--docker [FILE]' (the
    group says --APP [FILE] once)."""

    def _format_action_invocation(self, action):
        if isinstance(action, AppOption):
            return action.option_strings[0]
        return super()._format_action_invocation(action)


USAGE = """confctl --APP [FILE] ACTION [PATH] [VALUE] [options]
       confctl apps | --bash-completion
  ACTION: get [PATH] | set PATH [VALUE] | mod [PATH [VALUE]] | rm PATH |
          list [PATH] | grep PATTERN [PATH] | show [PATH] | test EXPR |
          fmt | edit [PATH] | batch [SCRIPT] | explain PATH|EXPR |
          diff OTHER [PATH] | lint |
          history [PATH] [ID] | undo [PATH] [ID] |
          shadow apply|status|list|enable|disable   (--APP optional)
  --APP:  one of the applications below (confctl apps), FILE optional"""


def build_parser(registry):
    p = argparse.ArgumentParser(
        prog="confctl",
        usage=USAGE,
        description="Read, set and remove settings in application config files.\n"
                    "Bash completion of the paths in the config: "
                    "source <(confctl --bash-completion)",
        epilog=HELP.split("PATH syntax", 1)[1].join(["PATH syntax", ""]),
        formatter_class=HelpFormatter)
    g = p.add_argument_group(
        "application: --APP [FILE] (pick one; each is a plugin)",
        "FILE: instead of the usual file; a bare name (zz-local.cnf) is looked\n"
        "for where the application keeps its config.  The format names (--ini,\n"
        "--json, --yaml, ...) take any file of that format.")
    p.set_defaults(app=None, file=None)
    p.add_argument("action", choices=list(ACTIONS),
                   help="see usage", metavar="ACTION")
    p.add_argument("path", nargs="?", help="setting path (e.g. user.name, Host[gh].User) "
                                           "or, for test, a condition")
    p.add_argument("value", nargs="*", help="new value (set without VALUE only creates the block; "
                                            "mod without VALUE shows what PATH holds)")
    p.add_argument("--add", action="store_true", help="set: append another value instead of replacing")
    p.add_argument("--literal", action="store_true", help=argparse.SUPPRESS)
    # set VALUE --literal: VALUE is written in the file's own syntax as it is
    # (the shadow tree and undo: gitlab.rb Ruby, TOML values as read)
    p.add_argument("--new", action="store_true",
                   help="set: a new setting or block is meant (no typo warning)")
    p.add_argument("--no-reload", action="store_true",
                   help="-i: do not reload or restart the running services whose config "
                   "changed (by default: a reload, or a restart when a reload does not "
                   "apply the change: a unit's ExecStart, a port)")
    p.add_argument("--reload", action="store_true", help=argparse.SUPPRESS)
    # --reload: the default now; still taken
    p.add_argument("--text", action="store_true",
                   help="set PATH TEXT: TEXT is the whole block PATH names, as the file "
                   "writes it (comments, blank lines); added as written, or in place of "
                   "the block")
    p.add_argument("--after", metavar="PATH", help=argparse.SUPPRESS)
    p.add_argument("--before", metavar="PATH", help=argparse.SUPPRESS)
    p.add_argument("--spacing", metavar="XY", help=argparse.SUPPRESS)
    # set PATH TEXT --text --after/--before SIBLING [--spacing XY] (shadow
    # apply): a new block goes right after/before SIBLING, its setting or
    # block in the same block; --spacing: a blank line before it (X) and
    # after it (Y), each 1, 0 or - (the usual)
    p.add_argument("--template", action="store_true",
                   help="set: store VALUE as {{ VALUE }} in the shadow file (/.etc), worked "
                   "out on each apply")
    p.add_argument("--strict", action="store_true",
                   help="set: refuse a new setting or block that looks like a typo or that "
                   "the application does not know (--new allows it)")
    p.add_argument("--all", action="store_true",
                   help="set/rm: act on every match, not just a unique one; list/grep: also "
                        "show values an included file overrides")
    p.add_argument("-i", "--in-place", nargs="?", const="", metavar="SUFFIX",
                   help="set/rm/fmt: write the changes to the files (without -i only a "
                        "diff is shown); with SUFFIX keep a backup first, as in sed: "
                        "-i.bak keeps FILE.bak, a * in SUFFIX stands for the file name "
                        "(-i'old/*.orig'); SUFFIX must be attached: -i.bak, --in-place=.bak")
    p.add_argument("-n", "--dry-run", action="store_true",
                   help="only show a diff, even with -i (the default without -i)")
    fo = p.add_argument_group("formatting (fmt, or --fmt with set/rm)")
    fo.add_argument("--fmt", action="store_true",
                    help="set/rm: rewrite the whole file in confctl style after the change")
    fo.add_argument("--check", action="store_true",
                    help="fmt: write nothing, exit 1 if the file is not formatted")
    fo.add_argument("--indent", default=None, metavar="N|tab",
                    help="indentation per level (default: the format's own, else 4 spaces; "
                         "git: a tab)")
    fo.add_argument("--no-align", dest="align", action="store_false",
                    help="one space between name and value everywhere, instead of "
                         "aligning the values of settings that stick together")
    p.add_argument("--keep-comments", action="store_true",
                   help="rm: keep the comment lines directly above a removed block")
    p.add_argument("--backup", action="store_true", help="with -i: keep FILE.bak (same as -i.bak)")
    va = p.add_mutually_exclusive_group()
    va.add_argument("--validate", dest="validate", action="store_const", const="yes",
                    default="auto", help="with -i: the application must check the change "
                    "(nginx -t, sshd -t, ...); fail when it cannot")
    va.add_argument("--no-validate", dest="validate", action="store_const", const="no",
                    help="with -i: do not run the application's check")
    p.add_argument("-q", "--quiet", action="store_true", help="no messages on success")
    p.add_argument("-o", "--output", choices=("text", "json"), default="text",
                   help="-o json: results as JSON: get/list/show (path, value, file, line), "
                   "test, and what set/rm/fmt/batch changed")
    p.add_argument("--changed-exit", type=int, default=0, metavar="N",
                   help="set/rm/fmt/batch: exit with N when files changed (or, in a dry "
                   "run, would change); 0 when nothing changed")
    p.add_argument("--effective", action="store_true",
                   help="get/list/show/test/explain: read the config as the application itself "
                   "reads it, its defaults included (sshd -T, php -i, mysqld --verbose --help)")
    p.add_argument("--raw", action="store_true",
                   help="set/get: take VALUE / PATH literally, never as a calculation")
    p.add_argument("--paths", action="store_true",
                   help="list: print only the full path of each matched block or setting "
                        "(without PATH: every block in the file)")
    p.add_argument("--files", action="store_true",
                   help="get/list/grep -l: say which file each value comes from")
    p.add_argument("-l", dest="as_list", action="store_true",
                   help="grep: print the matches as list does (PATH = VALUE, ready for set) "
                        "instead of FILE:LINE: PATH: snippet")
    p.add_argument("-E", dest="regex", action="store_true",
                   help="grep: PATTERN is a regular expression (Python re), not plain text")
    gr = p.add_argument_group("grep (grep's short options too: -i -w -v -c -q -C N, "
                              "together as in grep: -iw)")
    gr.add_argument("--ignore-case", action="store_true",
                    help="grep -i: upper and lower case are the same (elsewhere -i writes "
                         "in place)")
    gr.add_argument("--word-regexp", dest="word", action="store_true",
                    help="grep -w: PATTERN only as a whole word (ssl, not ssl_certificate)")
    gr.add_argument("--invert-match", dest="invert", action="store_true",
                    help="grep -v: the settings without PATTERN; with PATH the blocks or "
                         "settings PATH names in which PATTERN is nowhere (grep -v ssl "
                         "http.server: the servers without ssl)")
    gr.add_argument("--count", action="store_true",
                    help="grep -c: print only how many match")
    gr.add_argument("--comments", action="store_true",
                    help="grep: also search comments, such as settings commented out "
                         "(# PermitRootLogin yes)")
    fv = gr.add_mutually_exclusive_group()
    fv.add_argument("--key", dest="field", action="store_const", const="key",
                    help="grep: match names only (setting names, block names)")
    fv.add_argument("--value", dest="field", action="store_const", const="value",
                    help="grep: match values only (setting values, block arguments)")
    gr.add_argument("--context", type=int, metavar="N",
                    help="grep -C N: also N lines before and after each match")
    gr.add_argument("--before-context", type=int, metavar="N", help="grep -B N: N lines before")
    gr.add_argument("--after-context", type=int, metavar="N", help="grep -A N: N lines after")
    gr.add_argument("--headers", action="store_true",
                    help="grep: show the header lines of the blocks each match is in "
                         "(server {, location /api {, [mysqld])")
    gr.add_argument("--color", "--colour", choices=COLOR_WHEN, metavar="WHEN",
                    help="grep: highlight matches: always, never or auto (the default: in "
                         "a terminal, unless NO_COLOR is set)")
    p.add_argument("--include", action="append", default=[], metavar="DIR|GLOB",
                   help="also load these files after FILE, like a conf.d directory "
                        "(repeatable; a directory loads its files in name order)")
    p.add_argument("--no-include", action="store_true",
                   help="work on FILE alone: do not follow include directives or drop-ins")
    p.add_argument("--if", dest="if_", metavar="EXPR",
                   help="set/rm: only change the targets for which condition EXPR is true")
    p.add_argument("--unless", metavar="EXPR",
                   help="set/rm: only change the targets for which condition EXPR is false")
    for name, app in sorted(registry.apps.items()):   # last: they may not take
        where = app.files[0] if app.files else f"{app.argument} required"   # a core option
        try:
            g.add_argument(f"--{name}", action=AppOption, const=name, metavar="FILE", nargs="?",
                           help=f"{app.description}  [{registry.format_name(app)}; {where}]")
        except argparse.ArgumentError:
            registry.warn(f"plugin {app.plugin}: --{name} is a confctl option, left out")
            del registry.apps[name]
    return p


def action_of(argv):
    """The ACTION word of a command line, or None."""
    n = 0
    while n < len(argv):
        a = argv[n]
        if a == "--":
            return None
        if a in VALUE_OPTS:
            n += 2
            continue
        if a in ACTIONS:
            return a
        n += 1
    return None


def grep_args(argv):
    """grep: its short options as grep reads them (-i ignores case, -iw,
    -vc, -C2, -C 2) as the long ones; a bare --color is --color=auto."""
    if action_of(argv) != "grep":
        return argv
    out, n = [], 0
    while n < len(argv):
        a = argv[n]
        n += 1
        if a == "--":
            return out + argv[n - 1:]
        if a in ("--color", "--colour") and (n >= len(argv) or argv[n] not in COLOR_WHEN):
            out.append("--color=auto")
            continue
        if not a.startswith("-") or a.startswith("--") or len(a) < 2:
            out.append(a)
            continue
        words, k, ok = [], 1, True
        while k < len(a):
            ch = a[k]
            if ch in GREP_FLAGS:
                if GREP_FLAGS[ch]:
                    words.append(GREP_FLAGS[ch])
                k += 1
            elif ch in GREP_NUMS:
                num = a[k + 1:]
                if num and not num.isdigit():
                    ok = False
                    break
                words.append(f"{GREP_NUMS[ch]}={num}" if num else GREP_NUMS[ch])
                k = len(a)
            else:
                ok = False
                break
        out += words if ok else [a]
    return out


def in_place_args(argv):
    """Make -i work like in sed: a bare -i or --in-place never takes the next
    word as its SUFFIX, -iSUFFIX and --in-place=SUFFIX do."""
    out = []
    for n, a in enumerate(argv):
        if a == "--":
            return out + argv[n:]
        if a in ("-i", "--in-place"):
            a = "--in-place="
        elif a.startswith("-i") and not a.startswith("--"):
            a = "--in-place=" + a[2:]
        out.append(a)
    return out
