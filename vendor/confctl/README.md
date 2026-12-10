# confctl

One command to read, set and remove settings in the config files of many
applications. Pick the application with `--<name>`; the file format and the
default file follow from it. The same path syntax, actions and conditions work
for every format, and edits keep the file's comments and layout.

`set`, `rm` and `fmt` are a dry run by default: they show a diff of what
would change and write nothing. Add `-i` to write the files, as with `sed -i`.

```sh
confctl --git   set user.email ada@example.com          # shows the diff
confctl --git   set user.email ada@example.com -i       # writes it
confctl --ssh   set 'Host[github.com].IdentityFile' ~/.ssh/id_ed25519 -i
confctl --nginx site.conf set 'http.server[example.com].location[/api].proxy_pass' http://127.0.0.1:8080 -i
confctl --sshd  set PasswordAuthentication no --if 'PasswordAuthentication is true' -i.bak
confctl --ssh   rm 'Host[?User == root]' --all -i
```

The other examples in this README leave `-i` out, so they only show the diff.

Beyond reading and writing, confctl explains and checks a config:
`lint` finds settings that are insecure, outdated or have no effect,
`diff` compares two configs setting by setting, `explain` shows how a path
or calculation is read, `--effective` asks the application itself
(`sshd -T`, `php -i`), and `history` / `undo` take back any change, also of
a single setting.

With a shadow tree, `/.etc` holds what must be true of `/etc`: confctl
reads both as one config, writes changes into `/.etc` and applies it (see
[The shadow tree](#the-shadow-tree-etc-over-etc)).

**[examples/](examples/README.md)** has one page per application, from the
first `get` to batch runs and undo, with real output.

## Install

Python 3.8+, no dependencies. Clone the repository and link the launcher:

```sh
git clone https://github.com/glxtcher/confctl.git /opt/confctl
ln -s /opt/confctl/bin/confctl /usr/local/bin/confctl
```

`python3 -m confctl` works from the checkout as well.

Bash completion (see [Bash completion](#bash-completion)):

```sh
confctl --bash-completion > ~/.local/share/bash-completion/completions/confctl
# or, without the bash-completion package, in ~/.bashrc:
source <(confctl --bash-completion)
```

## Project layout

```
bin/confctl              launcher (works through a symlink)
confctl/                 the engine, which knows no application
  tree.py                tree model, value parts, PATH syntax
  core.py                base Format, formatting, includes, get/set/rm/list
  conditions.py          test EXPR, --if/--unless, [?EXPR]
  calc.py                calculations: numbers, sizes, times, units
  sysfacts.py            sys: facts of this machine
  formats/               generic formats: ini, json, yaml, toml, directives
  plugin.py              plugin interface: App, Registry, plugin loading
  api.py                 the names plugins may use
  cli.py                 the command line: one run of an action
  args.py, usage.py      its options; the --help text
  fileio.py              reading and writing files
  commit.py              writing safely: locks, the application's check, rollback
  edit.py                the edit action ($EDITOR, then the check)
  batch.py, report.py    batch scripts; -o json results with file and line
  explain.py             the explain action
  compare.py             the diff action: settings compared, not lines
  grep.py                the grep action: search names and values, snippets
  lint.py                the lint action
  history.py, undo.py    the change history; history and undo
  shadow.py              the shadow tree /.etc: {{ }}, apply, one config with /etc
  complete.py            shell completion from the config's own contents
  completion.bash        the bash side (confctl --bash-completion)
plugins/<app>/           one directory per application (--<app>)
  nginx/                 nginx format and formatter, server_name handling
  ssh/                   ssh format (also used by sshd)
  git/, systemd/, mysql/, php/
                         INI variants: [include] path, unit.d drop-ins,
                         !include(dir), conf.d scanning
  varnish/               VCL, built on the nginx format
  redis/, haproxy/       the directives format
  gitlab/                gitlab.rb: the Ruby format, ruby -c, gitlab-ctl reconfigure
  sshd/, docker/, npm/, pip/, elasticsearch/, opensearch/
                         application only: default files, format, file mode
examples/                one page per application, with real output
  src/<app>.py           the commands and texts of a page
  build.py               runs them in a sandbox and writes <app>.md
tests/                   unit tests and the golden output check
```

## Supported applications

Every application is a plugin in `plugins/<name>/`:

| Option            | Format     | Default file                                |
|-------------------|------------|---------------------------------------------|
| `--docker`        | json       | `/etc/docker/daemon.json`                   |
| `--elasticsearch` | yaml       | `/etc/elasticsearch/elasticsearch.yml`      |
| `--git`           | git        | `~/.gitconfig`, `~/.config/git/config`      |
| `--gitlab`        | ruby       | `/etc/gitlab/gitlab.rb`                     |
| `--haproxy`       | haproxy    | `/etc/haproxy/haproxy.cfg`                  |
| `--mysql`         | mysql      | `/etc/mysql/my.cnf`, `/etc/my.cnf`, `~/.my.cnf` |
| `--nginx`         | nginx      | `/etc/nginx/nginx.conf`                     |
| `--npm`           | ini        | `~/.npmrc`                                  |
| `--opensearch`    | yaml       | `/etc/opensearch/opensearch.yml`            |
| `--php`           | php        | `/etc/php.ini`, `/etc/php/*/fpm/php.ini`, `/etc/php/*/cli/php.ini` |
| `--pip`           | ini        | `~/.config/pip/pip.conf`, `~/.pip/pip.conf` |
| `--redis`         | redis      | `/etc/redis/redis.conf`, `/etc/redis.conf`  |
| `--ssh`           | ssh        | `~/.ssh/config`                             |
| `--sshd`          | ssh        | `/etc/ssh/sshd_config`                      |
| `--systemd`       | systemd    | a unit (`varnish`, `varnish/zz-local`) or FILE, see [systemd units](#systemd-units) |
| `--varnish`       | vcl        | `/etc/varnish/default.vcl`                  |

- Where several default files are listed, the first that exists is used.
  When none exists, `set` creates the first. A glob takes its highest
  version first. `--<app> FILE` picks another file.
- Every format is an option too, for files that no application covers:
  `--ini FILE`, `--json FILE`, `--yaml FILE`, `--toml FILE`,
  `--directives FILE`, `--vcl FILE` and `--ruby FILE` (these always need
  the FILE). `ini`, `json`, `yaml`, `toml` and `directives` are generic;
  the other formats come from plugins.
- `confctl apps` prints the list, with the directory of every plugin that is
  not built in.

### Bash completion

TAB completes what the config actually holds, for every application and
plugin: confctl reads the file (the FILE after `--<app>`, or the usual one,
with its includes) and offers the paths that exist in it, one segment at a
time.

| After | TAB offers |
|-------|------------|
| `confctl --` | the applications whose config is on this machine, `--ini`, `--json`, `--toml`, `--yaml`, and the options |
| `confctl --nginx ` | a FILE, or the actions |
| `confctl --nginx get ` | the top-level blocks and settings of nginx.conf |
| `... get http.se` | `http.sendfile`, `http.server.` (every server), `http.server[example.com].`, ... |
| `... get http.server[example.com].lo` | that server's `location` blocks |
| `... set http.keepalive_timeout ` | the current value |
| `... --systemd varnish mod Service.ExecStart` | the setting and `Service.ExecStart[0]`, its first line |
| `... Service.ExecStart[0][` | the arguments `[0][0]`, `[0][1]`, ...; `[0][2][` their comma-separated pieces |
| `... mod main:Service.Ex` | the paths in the main file alone (the unit) |
| `... set PATH @` | `@main:` and the paths, for a value taken from another setting |
| `... set PATH sys:` | the facts of this machine (`sys:nproc`, `sys:mem.total`, ...) |
| `--if ` / `--unless ` | paths, for the condition |
| `... batch ` | the script file, or `-` for stdin |
| `... explain ` | paths, as for `get` |
| `... diff ` | the other file |
| `... undo ` / `... history ` | only the settings the history changed (removed ones too): an overview of what can be taken back |
| `... undo PATH ` / `... history PATH ` | the IDs of the changes of that setting |
| `-o ` | `text`, `json` |
| `--include ` | files and directories |

```sh
$ confctl --php /var/www/vhosts/example.com/etc/php.ini get PHP.me<TAB>
$ confctl --php /var/www/vhosts/example.com/etc/php.ini get PHP.memory_limit
```

- An application is offered when one of its default files exists, or the
  directory one goes in (`/etc/redis`, `~/.ssh`; not a shared one such as
  `/etc`, `~` or `~/.config`); systemd when a unit directory exists. The
  generic `--ini`, `--json`, `--toml` and `--yaml` are always offered; `--directives`,
  `--vcl` and `--ruby` are not. Every `--NAME` still works when typed.
- A block is offered both as itself (`http.server[example.com]`, for `get`
  or `rm`) and with a dot to go on into it.
- A name without a selector (`http.server.`) stands for every block of that
  name, as in a PATH, and completes on from there.
- Quoting is kept: after `'mail f` the path completes inside the quotes,
  without them spaces are escaped (`mail\ function.`).
- Completion is registered for the command name `confctl`. For another name
  or path add `complete -F _confctl NAME` after loading it.

### Paths in the newer applications

- **redis** (`keyword arguments` lines): `port`, `save[1]` (a part of
  `save 3600 1 ...`), `rename-command[1]`. `include FILE` is followed, and
  the last definition wins. `set --add` adds another line of a repeatable
  keyword. New files are created with mode 600 (passwords).
- **haproxy**: a section is its keyword and name, a setting the first word
  of its line: `backend[app].server[web1][1]` is the address of server
  `web1`, `defaults.timeout[connect][1]` the connect timeout. `conf.d/*.cfg`
  next to `haproxy.cfg` is loaded too. A new setting by name puts the name
  in front when the value lacks it: `set 'backend[app].server[web4]'
  '10.0.0.4:80 check'` writes `server web4 10.0.0.4:80 check` (the same in
  redis and `--directives` files: `set 'server[ntp.example.com]' iburst`).
- **elasticsearch, opensearch** (YAML): `cluster.name` finds both
  `cluster.name: x` and a nested `cluster:` / `name: x`; a new key goes
  below the deepest block that exists, written flat (`path.data: x`) when
  the file has dotted keys, else nested (`services:` / `cache:` /
  `image: x`). `discovery.seed_hosts[1]` is a list item, and `set --add`
  or `set 'list[N]'` (N = the count) appends to a list; a new item is
  quoted like the items there. Comments, blank lines and quoting are kept;
  a value like `22:22` is quoted, as YAML 1.1 reads it as a number. Lists of mappings, anchors and multi-document files are
  refused rather than rewritten.
- **gitlab** (`gitlab.rb`, Ruby): `gitlab_rails['time_zone'] = 'UTC'` is
  `gitlab_rails.time_zone`, and the Ruby spelling works as a PATH too
  (`"gitlab_rails['time_zone']"`); `external_url 'https://...'` is
  `external_url`; a deeper key is `gitlab_rails.env.TZ`
  (`gitlab_rails['env']['TZ'] = ...`). A flat array is a list:
  `nginx.listen_addresses[1]`, `set --add` appends. Values read without
  quotes and are written as Ruby: strings in single quotes, numbers,
  `true`, `false` and `nil` bare, a value in quotes or a Ruby array or
  hash as given (`set gitlab_rails.smtp_port "'587'"` keeps a string;
  text that only starts with `[`, like `[::]:9090`, is a string). Hashes,
  heredocs and values over several lines are one value, kept as written.
  A new setting goes below its commented-out default (`# gitlab_rails[...]`
  of the template), else next to the closest name. Other Ruby (`if`,
  variables) is refused with its line number. `--ruby FILE` reads any file
  in this style (Chef's `client.rb`).
- **TOML** (`--toml FILE`: pyproject.toml, containerd, gitlab-runner, ...):
  a table is a block, `[servers.alpha]` is `servers.alpha`, and a PATH
  finds the longest table it starts with (`servers.alpha.ip`); the rest is
  one key, dotted keys included (`servers.alpha.tls.enabled` for
  `tls.enabled = true`). A key with a dot: `servers["beta.example"].ip`.
  `[[products]]` tables are `products[0]`, `products[1]`. An array of
  values is a list (`deps[1]`, `set --add`), on one line or one item per
  line, as the file has it. A new value is written as TOML: numbers,
  `true`, `false`, dates, arrays and inline tables as given, anything else
  a string (`[::]:9090` too); a value that replaces a string stays a string
  (`version = "2.4"`).
  Inline tables, nested arrays and multi-line strings are one value, set
  as a whole. A new table goes at the end of the file. New `[[name]]`
  tables are not added; edit the file for those.
- **varnish** (VCL): the attributes of `backend` and `probe` blocks
  (`backend[default].host`, `backend[default].probe.interval`) and the
  entries of `acl` blocks (`acl[purge].ip[0]`; `set --add acl[purge].ip
  10.0.0.0/8` writes `"10.0.0.0"/8;`). String attributes are quoted for you.
  `sub` blocks are code: `get sub[vcl_recv]` shows one, `rm` removes it, and
  nothing is set inside one. `fmt` keeps VCL as written.

### Adding an application

A new `--<app>` is a directory with an `__init__.py`; nothing in the engine
changes. Most applications only name their files and an existing format:

```python
# plugins/grafana/__init__.py  (or ~/.config/confctl/plugins/grafana/__init__.py)
from confctl.api import App

def register(confctl):
    confctl.add_app(App(name="grafana", description="Grafana server",
                        files=["/etc/grafana/grafana.ini"], format="ini"))
```

Plugins load from the built-in `plugins/`, then `/etc/confctl/plugins`,
`~/.config/confctl/plugins` and `$CONFCTL_PLUGIN_PATH`. A later plugin with
the same name replaces a built-in one. A plugin that fails to load, or whose
files anyone may write to, is left out with a warning.
[plugins/README.md](plugins/README.md) describes the interface: the `App`
settings, `Registry`, writing a new format, and the format hooks.

## Usage

```
confctl --APP [FILE] ACTION [PATH] [VALUE] [options]
confctl apps | --bash-completion
```

FILE is optional: without it the application's usual file is used. A bare
file name that is no path from the current directory is looked for where
the application keeps its config, so `confctl --mysql zz-local.cnf` finds
`/etc/mysql/mariadb.conf.d/zz-local.cnf`: next to the default files first,
then among the files the config loads, then below the default files'
directories (not in shared ones such as `/etc`). `zz-local` finds
`zz-local.cnf` too; several files of that name are an error that lists
them. The word
after `--<app>` is its FILE unless it is an action (`get`, `set`, ...) or an
option. After the action, it counts as a FILE only when that file exists, so
`confctl get PATH --php` still reads PATH as the path:

```sh
confctl --php get PHP.memory_limit                               # the default php.ini
confctl --php /var/www/vhosts/example.com/etc/php.ini get PHP.memory_limit
confctl get PHP.memory_limit --php /var/www/vhosts/example.com/etc/php.ini
confctl --php=/var/www/vhosts/example.com/etc/php.ini get PHP.memory_limit
confctl --yaml /etc/kibana/kibana.yml set server.port 5602       # any YAML file
```

| Action            | What it does                                                    |
|-------------------|-----------------------------------------------------------------|
| `get PATH`        | Print a value, or a whole block in the file's own format        |
| `get`             | Print the whole config: the default file or FILE, and every file it includes |
| `set PATH VALUE`  | Replace the value, creating it and any missing parent blocks    |
| `set PATH`        | Only make sure the block exists, e.g. `Host[new]`               |
| `mod [PATH [VALUE]]` | `get` and `set` in one: without VALUE it shows what PATH holds, with VALUE it sets it (see [mod](#mod-get-and-set-in-one)) |
| `rm PATH`         | Remove a key or a whole block                                   |
| `list [PATH]`     | Print every setting as `path = value`, ready to paste into `set` |
| `grep PATTERN [PATH]` | Find the settings and blocks whose name or value holds PATTERN, in the whole config tree; each as `FILE:LINE: PATH: line` (see [grep](#searching-grep)) |
| `show [PATH]`     | Like `get`, but a setting as its whole line (`listen 80;`)      |
| `test EXPR`       | Evaluate a condition; exit 0 if true, 1 if false                |
| `fmt`             | Rewrite the file in consistent confctl formatting (see below)   |
| `edit [PATH]`     | Open the file in the editor, at the line where PATH is (in the file that holds it); systemd units: `systemctl edit`; with a shadow tree: the shadow file (see [edit](#editing-the-shadow-edit)) |
| `batch [SCRIPT]`  | Run several commands from SCRIPT or stdin; all files are written at the end, or none (see [batch](#several-changes-as-one-batch)) |
| `explain PATH\|EXPR` | Show how a path, calculation or condition is read, step by step (see [explain](#why-does-a-path-find-this-explain)) |
| `diff OTHER [PATH]` | Compare with another config setting by setting; `-` reads it from stdin; exit 1 on differences (see [diff](#comparing-two-configs-diff)) |
| `lint`            | Report insecure, deprecated, unknown, overridden and repeated settings; exit 1 when there are findings (see [lint](#what-does-not-do-what-it-seems-to-lint)) |
| `history [PATH] [ID]` | The changes confctl made, or those of one setting; with ID: that change in full (see [history and undo](#taking-a-change-back-history-and-undo)) |
| `undo [PATH] [ID]` | Take back the newest change (or change ID); with PATH only that setting's change |
| `shadow apply\|status\|list\|enable\|disable` | The shadow tree `/.etc` (`--APP` optional; see [The shadow tree](#the-shadow-tree-etc-over-etc)) |
| `apps`            | List the supported applications                                 |

`edit` uses `$CONFCTL_EDITOR`, else `$VISUAL`, else `$EDITOR`, else nano
with `--tabstospaces --tabsize=4` (the Tab key puts in 4 spaces, as confctl
indents). With a PATH the editor starts at its line (`nano +26 nginx.conf`).
After saving, confctl checks that the file still reads, and the service
reloads or restarts (see [Reload or restart](#reload-or-restart)).

A shadow file indented partly with tabs and partly with spaces gets a note
before `save?` (`line 6: indented with a tab, the others with spaces`): the
two look alike in the editor, not in the diff. On a terminal a diff draws a
tab as the file shows it; piped, it stays a patch.

An edit that cannot be saved is kept, so the work is not lost: when the
text does not read, the application's check fails, writing fails or the
editor exits with an error (and with `undo` after a failed check). It goes
to `/var/lib/confctl/edits/` for root, `~/.local/state/confctl/edits/`
(`$XDG_STATE_HOME`) for other users, or `$CONFCTL_EDITS`, readable by its
owner only, named after the time and the file
(`20261210-101500-.etc__nginx__nginx.conf`). The next `edit` of that file
asks whether to go on with it (`[y]es [n]o [d]elete it`); once saved, the
kept copy is removed.

| Option               | Effect                                                         |
|----------------------|----------------------------------------------------------------|
| `--add`              | `set`: append another value instead of replacing (`listen`, `IdentityFile`) |
| `--all`              | `set`/`rm`: act on every match instead of requiring a unique one; `list`/`grep`: also show the values an included file overrides |
| `--new`              | `set`: a new setting or block is meant: no typo warning (see [New names and typos](#new-names-and-typos---new---strict)) |
| `--strict`           | `set`: refuse a new name that looks like a typo or that the application does not know |
| `--if EXPR`          | `set`/`rm`: only change the targets for which EXPR is true; `get`/`show`/`mod` without VALUE: only show those (see [Conditions](#conditions)) |
| `--unless EXPR`      | The same for the targets for which EXPR is false               |
| `-i`, `--in-place`   | `set`/`rm`/`fmt`: write the changed files (without it only a diff is shown) |
| `-iSUFFIX`, `--in-place=SUFFIX` | Write and keep a backup first, as in sed (see [Writing changes](#writing-changes)) |
| `-n`, `--dry-run`    | Only show the diff, even with `-i`                             |
| `--backup`           | With `-i`: the same as `-i.bak`                                |
| `--validate`         | With `-i`: the application must check the change (`nginx -t`, `sshd -t`, ...); fail when it cannot run (see [the application's own check](#the-applications-own-check-nginx--t-sshd--t-)) |
| `--no-validate`      | With `-i`: skip the application's check                        |
| `--keep-comments`    | `rm`: keep the comment lines directly above a removed block    |
| `-q`, `--quiet`      | No messages on success                                         |
| `-o json`, `--output json` | Results as JSON: `get`/`list`/`show`/`grep` (path, value, file, line), `test`, `diff`, `lint`, `history`, and what `set`/`rm`/`fmt`/`batch` changed (see [JSON output](#json-output--o-json)) |
| `--changed-exit N`   | `set`/`rm`/`fmt`/`batch`: exit with N when files changed (or would change, in a dry run); 0 when nothing changed |
| `--effective`        | `get`/`list`/`show`/`grep`/`test`/`explain`/`lint` (and `mod` without VALUE): read the config as the application reports it, defaults included (`sshd -T`, `php -i`, `mysqld --verbose --help`; see [--effective](#the-applications-own-view---effective)) |
| `--files`            | `get`/`list`/`grep -l`: say which file each value comes from   |
| `-E`                 | `grep`: PATTERN is a regular expression, not plain text        |
| `-l`                 | `grep`: print the matches as `list` does (`path = value`)      |
| `-i -w -v -c -C N --key --value --comments --headers --color` | `grep` only: see [grep options](#grep-options) (there `-i` ignores case) |
| `--include DIR\|GLOB`| Also load these files after FILE, like a `conf.d` directory (repeatable) |
| `--no-include`       | Work on FILE alone: do not follow includes or drop-ins         |
| `--raw`              | `set`/`get`: take the value or path literally, never as a calculation |
| `--paths`            | `list`: print only the full path of each match (without PATH: every block) |
| `--fmt`              | `set`/`rm`: format the whole file after the change             |
| `--check`            | `fmt`: write nothing, exit 1 if the file is not formatted      |
| `--indent N\|tab`    | `fmt`: indentation per level (default 4 spaces; git: a tab, as `git config` writes) |
| `--no-align`         | `fmt`: one space after every name instead of aligning groups   |
| `--text`             | `set PATH TEXT`: TEXT is the whole block PATH names, as the file writes it (comment lines above it, blank lines, nested blocks). It goes in as written, indented for its place, or in place of the block PATH finds. nginx and varnish (see [Blocks as text](#blocks-as-text---text)) |
| `--template`         | `set` with a shadow tree: store VALUE as `{{ VALUE }}` in the shadow file, worked out on each apply |
| `--no-reload`        | with `-i` (`set`, `mod`, `rm`, `batch`, `edit`, `undo`, `shadow apply`): do not reload or restart the services whose config changed; see [Reload or restart](#reload-or-restart) |

Exit codes: `0` success, `1` not found (or `test` is false, `fmt --check` found
unformatted text, `diff` found differences, `lint` found something), `2` usage
or parse error, N with `--changed-exit N` when files changed.

### Writing changes

`set`, `rm` and `fmt` (and `--fmt`) write nothing by default. They print a
unified diff of every file that would change, plus a note on stderr:

```sh
$ confctl --git g.cfg set user.name Bob
--- a/g.cfg
+++ b/g.cfg
@@ -1,2 +1,2 @@
 [user]
-	name = Ada
+	name = Bob
confctl: dry run, nothing written (add -i to write)
```

`-i` writes, like `sed -i`:

| Option | Writes | Backup |
|--------|--------|--------|
| `-i`, `--in-place` | yes | none |
| `-i.bak`, `--in-place=.bak` | yes | `FILE.bak` |
| `-i'old/*.orig'` | yes | `old/FILE.orig`; `*` is the file name, relative to the file's directory (created if needed) |
| `--backup -i` | yes | `FILE.bak` (same as `-i.bak`) |
| `-n` (with or without `-i`) | no | – |

- The suffix must be attached (`-i.bak`). A bare `-i` never takes the next
  word, so `confctl --git -i set user.name Bob` works.
- `-i` can go anywhere before `--`. A value that starts with `-i` goes after
  `--`: `confctl --git set user.name -i -- -ignored`.
- With includes, every changed file is written and gets its own backup.
- A value is written as given, in the file's syntax (nginx `log_format main
  '$remote_addr - $x'` stays as it is). One the file would not read back as
  written is quoted: nginx `set http.motd "it's"` writes `motd "it's";`
  (also `a;b`, `a {b}`, `a #b`).

How a file is written:
- **Safely**: the new text goes to a new file in the same directory, is
  flushed to disk and then renamed over the old one, so a reader or a crash
  sees the old file or the new one, never half of it.
- **With its attributes**: mode, owner and group, and extended attributes
  (the SELinux label, ACLs) stay as they were. A config owned by `mysql` or
  `www-data` stays theirs when root changes it.
- **In place** when the file has hard links, or when this user cannot give
  a new file the owner of the old one: then the file itself is overwritten
  (as vim does), so the links and the owner stay; the message says
  `updated (in place, ...)`.
- **Locked**: two confctl runs writing in the same directory wait for each
  other (up to 10 seconds, `CONFCTL_LOCK_TIMEOUT`).
- **Not over someone else's change**: a file that changed since confctl read
  it (an editor, a package upgrade) is not overwritten; nothing is written
  and confctl asks to run it again.

### The application's own check: `nginx -t`, `sshd -t`, ...

With `-i`, confctl runs the application's own check of its config before
and after it writes. When the check passed before and fails with the change,
every file is put back as it was, nothing is changed, and the check's output
is shown:

```sh
$ confctl --nginx set http.bogus on -i
confctl: nginx -t -q -c /etc/nginx/nginx.conf fails with this change, so nothing was changed (--no-validate writes it anyway):
nginx: [emerg] unknown directive "bogus" in /etc/nginx/nginx.conf:30
```

| Application | Check |
|---|---|
| `--nginx` | `nginx -t -q -c FILE` |
| `--sshd` | `sshd -t -f FILE` |
| `--ssh` | `ssh -G -F FILE confctl.invalid` |
| `--haproxy` | `haproxy -c -q -f FILE` |
| `--varnish` | `varnishd -C -f FILE` |
| `--php` | `php -c FILE -r ''` (a syntax error in its output fails it) |
| `--git` | `git config --file FILE --list` |
| `--docker` | `dockerd --validate --config-file FILE` |
| `--gitlab` | `ruby -c FILE` (GitLab's `/opt/gitlab/embedded/bin/ruby` when it is there) |

- FILE is the main file. For a change to another file of the config (an
  include, a file named on its own) the default file is checked, which
  includes it.
- A check that failed before the change as well (an already broken config,
  or one that needs root to read its certificates) cannot tell anything: the
  change is written with a note.
- When the program is not installed, there is no check.
- `--validate` insists: the check must exist and pass. `--no-validate` skips
  it.
- A dry run checks nothing. `edit` runs the check after the editor closes and
  asks whether to edit again, keep the change or undo it.
- Other applications have no check (MySQL, Redis, systemd, and the generic
  formats); confctl still makes sure every file it writes reads back.
  A plugin adds one with `validate=` (see [plugins/README.md](plugins/README.md)).

### New names and typos: `--new`, `--strict`

`set` creates a setting or block that does not exist yet. When the config
has no setting (or block) of that name anywhere, confctl warns, on stderr,
if the name

- looks like a typo of a name the config has, or the application knows:
  one letter added, missing, changed or two swapped (two in names of 9
  letters or more), or a different case; or
- is no keyword of the application, where confctl knows them (OpenSSH).

```sh
$ confctl --sshd set PermitRootLogn no
confctl: warning: 'PermitRootLogn' is a new setting: the config has none of that name and it is no keyword the application knows; did you mean 'PermitRootLogin'? (--new: it is meant)
```

- The change is still made (or shown): a warning only.
- `--strict` refuses every new name that is not an application keyword,
  typo or not, and changes nothing: for scripts that should only change
  what is there.
- `--new` says the new name is meant: no warning, and `--strict` lets it
  through.
- Names that differ only in their numbers (`web01`, `web02`) and names of
  three letters or less are not taken for typos.
- A plugin's format lists the application's keywords in `keywords`.

### Blocks as text: `--text`

`set PATH TEXT --text` puts a whole block into the config as written:

```sh
confctl --nginx set 'http.server[shop.example.com]' "$(cat shop.conf)" --text -i
```

```nginx
    include /etc/nginx/conf.d/*.conf;

    # the shop
    server {
        server_name shop.example.com;

        # TLS on the loopback
        listen 127.0.0.1:443;
        http2 on;
    }
```

- Comments, blank lines and the grouping of settings stay as written. The
  indentation follows the nesting and the file's own indent (tabs and
  spaces mixed in TEXT do not count).
- TEXT holds one block, with comment lines above it if you like; it must be
  the block PATH names (`server_name shop.example.com` for
  `server[shop.example.com]`). It is indented for where it goes.
- A new block goes after the last statement of its parent, with one blank
  line in front (none when it is the first statement after `{`); when PATH
  finds a block, TEXT takes its place and its spacing, and the comment lines
  above the old block stay unless TEXT brings its own.
- In a `batch`, TEXT may run over several lines inside its quotes. A quote inside a word left open (`it's`) is an error on its line; write
  `it\'s` or `"it's"`.
- Every new nginx block has a blank line in front, also one that `set`
  makes setting by setting (`set 'http.server[new.example.com].listen' 80`).

## The shadow tree: `/.etc` over `/etc`

`/etc` is shared: packages update it, people edit it by hand. The shadow
tree `/.etc` mirrors its layout and holds only what must be true, in each
application's own format:

```
/etc/nginx/nginx.conf       the real file: package default, hand edits, ...
/.etc/nginx/nginx.conf      what must be true of it
```

```nginx
# /.etc/nginx/nginx.conf
worker_processes {{ sys:nproc }};
http {
    server_tokens off;
    keepalive_timeout {{ set [1] 30 }};
    server {
        server_name example.com;
        listen 8080;
    }
}
```

Each setting of a shadow file is set in the real file where it counts;
the real file keeps its comments, its other settings and its layout. A
setting that occurs several times (`listen`) is replaced as a whole. A
block is found by the same selectors as in a path: `server_name
example.com` names the `server[example.com]` block. A shadow file whose
real file does not exist creates it.

A block the real file does not have yet goes in as the shadow file writes
it: with its comments, the comment lines right above it, its blank lines
and the grouping of its settings (nginx and varnish; see [Blocks as
text](#blocks-as-text---text)). A block that holds a `{{ command }}`, and
the blocks of other formats, are set setting by setting.

The shadow is on once `/.etc` exists (`confctl --APP edit` starts it).
`CONFCTL_SHADOW` moves it (a system with a read-only `/`:
`CONFCTL_SHADOW=/var/lib/confctl/etc`), `CONFCTL_ETC` moves `/etc` (tests,
chroots).

### Commands in a shadow file: `{{ }}`

`{{ }}` stands where a value would, and acts on that setting:

| In the shadow file                     | In the real file                                    |
|----------------------------------------|-----------------------------------------------------|
| `autoindex {{ rm }};`                  | removes the setting                                 |
| `ssl_protocols {{ rm [0] }};`          | removes its first argument                          |
| `listen {{ rm [?@ =~ ssl] }};`         | removes the `listen` lines the selector picks       |
| `keepalive_timeout {{ set [1] 30 }};`  | sets its second argument                            |
| `gzip_types {{ add text/css }};`       | appends an argument, once                           |
| `worker_connections {{ sys:nproc * 1024 }};` | the value, worked out on each apply (a calculation, a `sys:` fact or another setting) |
| `{{ rm }}` on a line of its own in a block | removes the block                              |

A command by position (`{{ rm [0] }}`) runs once: confctl remembers the
setting as the apply left it (in `shadow-state.json`, next to the history)
and runs the command again only when the setting is no longer as it was
left, for example after a package update brought a new value.

The commands take the selectors and the `--if` / `--unless` of the command
line: `{{ set [0] 2 --if 'sys:mem.installed < 4G' }}`. In JSON a command is
a value: `"log-opts": "{{ rm }}"`; in YAML a block is removed with
`key: {{ rm }}`. A file that no application's default files name says
which one reads it in its first line: `# confctl: --ini`.

### Applying it: `shadow apply`, `shadow enable`

```sh
confctl shadow list                  # each shadow file, its real file and application
confctl shadow status                # drift: which real files are not as the shadow says (exit 1)
confctl shadow apply                 # the diff
confctl shadow apply -i              # write it, then reload what changed
confctl --nginx shadow apply -i      # one application's files only
```

Each shadow file is applied as one batch: one diff, one check by the
application (`nginx -t`), one entry in the history. After writing,
`shadow apply -i` reloads the running systemd units of the applications
whose config changed (`systemctl reload nginx`), restarts them when a
reload does not apply the change (see [Reload or restart](#reload-or-restart)),
or runs the application's own command for it: `gitlab-ctl reconfigure` for
GitLab (`--no-reload` skips all of them).
Applying again changes nothing.

#### Reload or restart

Every write with `-i` (`set`, `mod`, `rm`, `batch`, `edit`, `undo`,
`shadow apply`) ends with a reload of the running services whose config
changed (`systemctl reload`). Only files a service reads count: the
application's default config and the files it includes, a unit or drop-in
in a unit directory; `confctl --nginx ./test.conf set ... -i` reloads
nothing. `--no-reload` skips it. Some changes take effect only when the
program starts again, and get `systemctl restart` instead:

- a unit file or a drop-in of a unit (`ExecStart`, `Environment`, `User`,
  `LimitNOFILE`, ...): systemd uses them when the service starts. A
  changed `ExecStart=... -a :8081` of varnish restarts varnish, since
  `systemctl reload varnish` only loads a new VCL. `ExecReload`, `ExecStop`,
  `ExecStopPost`, `Description` and `Documentation` need no restart;
- docker: every `daemon.json` setting except those dockerd takes on a
  reload (`debug`, `labels`, `live-restore`, `insecure-registries`,
  `registry-mirrors`, `max-concurrent-*`, `runtimes`, ...);
- an application without its own list: a setting named like a port
  (`port`, `listen`, `bind`, `address`) or a value with a port in it
  (`:8081`, `192.0.2.1:8081`, `host.example.com:8081`).

nginx, haproxy, sshd and a VCL change for varnish are always reloaded: they
take new ports that way. Only running units are touched. Each one is
reported (`-q`: only a failure):

```sh
$ confctl --systemd varnish mod 'Service.ExecStart[0][?@ =~ -a.*:80]' '-a :8081' -i
/etc/systemd/system/varnish.service.d/override.conf: updated
confctl: restarted varnish: ExecStart changed; systemd applies a unit's settings when the service starts
$ confctl --nginx set http.gzip on -i
/etc/nginx/nginx.conf: updated
confctl: reloaded nginx
$ confctl --haproxy set global.maxconn 4000 -i
/etc/haproxy/haproxy.cfg: updated
confctl: haproxy is not running: not reloaded (it reads the change when it starts)
```

`confctl shadow enable` installs `confctl-shadow.path`, which watches the
directories of the shadow tree, and `confctl-shadow.service`, which runs
`confctl shadow apply -i` when they change and at boot. An apply keeps the
watched directories in step with the tree. `confctl shadow disable` removes
both units; the tree stays.

### `/etc` and `/.etc` as one config

With a shadow tree, the commands read and change both trees together:

- `get`, `show`, `list`, `test`, `explain`, `diff` and `lint` read the
  real files with the shadow applied: what the application will read.
  `lint` also reports a real file that is not as its shadow says
  (`drift`).
- `set`, `rm` and `mod` run on that view. What they change goes into the
  shadow file of the file they changed: a setting the shadow names is
  changed there, any other one is added to it, and a removed setting or
  block becomes `{{ rm }}`. Then the shadow is applied. Both files are one
  change: one diff, one check, one history entry, and `undo` takes back
  both.
- `set KEY 'sys:nproc * 1024'` stores the result (`4096`); with
  `--template` it stores `{{ sys:nproc * 1024 }}`, worked out on each
  apply.
- `fmt` works on the real file.

A FILE that starts with `/etc/` is the real file alone: confctl reads and
changes it as it is. A change to a setting its shadow decides gets a
warning (the next apply sets it back), and `--strict` refuses it. A FILE
that starts with `/.etc/` is the shadow file alone, with its `{{ }}`
shown as they are: `rm` there stops pinning a setting.

```sh
confctl --nginx get worker_processes                 # 4: as the shadow makes it
confctl --nginx /etc/nginx/nginx.conf get worker_processes     # auto: the real file
confctl --nginx set http.sendfile off -i             # /.etc and /etc, one change
confctl --nginx rm 'http.server[example.com].location[/old]' -i  # {{ rm }} in /.etc
confctl --nginx /.etc/nginx/nginx.conf rm worker_processes -i  # no longer pinned
```

### Editing the shadow: `edit`

`confctl --nginx edit` opens the shadow of nginx's default file
(`/.etc/nginx/nginx.conf`), one file at a time. A FILE is an absolute path:
`/.etc/...` for a shadow file, `/etc/...` for the real file itself; a
relative path works from a directory inside `/.etc`.

The editor works on a copy. When it quits, confctl reads the file and its
`{{ }}`, shows the diff of the shadow file and of the real file, and asks:

```
save? [y]es [e]dit again [n]o [y]
```

A file that does not read (a syntax error, an unknown command) offers the
editor again. Saving writes both files as one change. An edit that is not
saved because something failed is kept, and the next `edit` offers to go on
with it (see [edit](#usage)).

## Path syntax

| Syntax        | Meaning                                                                    |
|---------------|----------------------------------------------------------------------------|
| `a.b.c`       | Walk into nested sections or blocks; the last part is the key              |
| `name[sel]`   | Pick a block by its argument: an ssh `Host` pattern, an nginx `location` path or `server_name`, a git subsection, a JSON object holding that value |
| `name[N]`     | The N-th block or value of that name (0-based, `-1` = last); on a setting that occurs once in its block, the N-th part of its value (see below) |
| `name[sel][N]`| Part N of the value of the setting `name[sel]` picks                       |
| `name[sel][N]` on blocks | The N-th block `sel` matches: `server[example.com][1]` is the second server with that name |
| `name[sel][?EXPR]` | Back-link: only matches whose enclosing block passes EXPR; each further `[?EXPR]` tests the block one level further out (see below) |
| `name["80"]`  | Quoted selector: always a literal match, never a position                  |
| `name[?EXPR]` | The blocks or values for which the condition is true (see below)           |
| `a\.b`        | Escaped dot inside a key name                                              |

Git's own notation works too: `remote.origin.url` is the same as `remote[origin].url`.

INI sections (other than git's) do not nest, so further dots belong to a name
and need no `\.`. Section names may contain spaces:

```sh
confctl --ini php.ini get PHP.ldap.max_links           # key ldap.max_links in [PHP]
confctl --ini php.ini get 'mail function.mail.add_x_header'
confctl --ini php.ini get 'PHP[?ldap.max_links == -1].SMTP'
```

- The file decides where the section name ends: an existing setting wins,
  then an existing section, the longest first (`server.1.port` goes into
  `[server.1]` when it exists). With neither, the first part is the section
  (`PHP.new.key` → `new.key` in `[PHP]`).
- `list` still prints `PHP.ldap\.max_links`, which is never ambiguous.

```sh
confctl --ssh   list                                     # every setting with its path
confctl --git   get remote.origin.url
confctl --nginx site.conf rm 'http.server[example.com].location[/old]'
confctl --docker set log-opts.max-size '"10m"'           # JSON values are parsed as JSON
confctl --docker set dns 1.1.1.1 --add                   # append to an array
confctl --systemd app.service set Service.Restart on-failure
```

If a path matches several things, `set` and `rm` stop with an error unless
`--all` is given; narrow it with a selector or `[N]` instead.

- Quote a path that has blanks, best in single quotes:
  `'http.server[?@ =~ example.com]'`. If the shell splits an unquoted
  `[?@ =~ x]` anyway, confctl joins the words again until the `[..]` is
  closed. The same holds for `set`, `mod`, `rm`, `list`, `show` and `test`.
- When a path finds nothing, a second line says which step came up empty
  and what is there instead:

  ```sh
  $ confctl --systemd varnish mod 'Service.ExecStart[0][?@ =~ malloc]' '-s malloc,2g'
  confctl: 'Service.ExecStart[0][?@ =~ malloc]' not found
  confctl: Service.ExecStart[0] has no argument [?@ =~ malloc]; it is: varnishd
  ```

### Back-links: filtering on the enclosing block

A `[?EXPR]` after a selector is tested on the block the match sits in, not on
the match itself. Paths and `@` in it are relative to that block:

```sh
# mobileconfig locations, but only in servers whose server_name matches
confctl --nginx get 'http.server.location[?@ =~ mobileconfig][?server_name =~ example.com]'

# the same, one level further out as well: locations in ssl servers of http
confctl --nginx list --paths 'http.server.location[?@ =~ mobileconfig][?listen =~ ssl][?exists server]'

# works for set and rm too, and before a part index
confctl --nginx set 'http.server.location[?@ =~ mobileconfig][?listen =~ ssl].try_files' '$uri =404' --all
confctl --nginx get 'http.server.listen[?@ =~ 443][?server_name =~ mail][1]'     # -> ssl
```

`server_name == example.com` compares the whole value
(`example.com www.example.com`). To test for one of the names, use
`exists server_name[example.com]` (a value selector matches any word of the
value) or `server_name[0] == example.com` for the first one.

### mod: get and set in one

`mod` gets or sets, depending on what follows it. Write the command, check
what it hits, then add the VALUE to the same command line:

```sh
$ confctl --nginx mod 'http.server[?@ =~ ^example.com].server_name[0]'
# File: nginx.conf
#

# http.server[example.com][0].server_name[0]
example.com
# http.server[example.com][1].server_name[0]
example.com
$ confctl --nginx mod 'http.server[?@ =~ ^example.com].server_name[0]' example.org --all
```

| Command | Acts as |
|---------|---------|
| `mod` | `get`: the whole config |
| `mod PATH` | `get PATH` when PATH matches something; otherwise `set PATH`, which creates the block |
| `mod 'a.size / 4'` | `get`: prints the result |
| `mod PATH VALUE`, `mod 'a.size += 1G'` | `set` |
| `mod PATH --add`, `--fmt` | `set` |
| `mod PATH --if EXPR` / `--unless EXPR` | `get PATH`, showing only the targets the condition holds for; none: `condition not met`, exit 1. With a VALUE: `set`, changing only those |

`set PATH` without a VALUE never turns an existing setting into a block: it
refuses with `'PATH' is a setting, not a block: give it a VALUE`.

```sh
$ confctl --varnish mod 'backend[default].host' --if 'backend[default].host[?@ =~ ^10.]'
# File: /etc/varnish/default.vcl
#

10.0.3.1
$ confctl --varnish mod 'backend[default].host' 127.0.0.1 --if 'backend[default].host[?@ =~ ^10.]'
...
-    .host = "10.0.3.1";
+    .host = "127.0.0.1";
```

`mod` takes the options of both (`--files`, `--raw`, `-i`, `--all`, ...).
`get` and `set` themselves are unchanged.

`get` without PATH prints the whole config: the default file or FILE, then
every file it includes. Each file starts with a header naming it (on stderr;
`-q` leaves the headers out):

```sh
$ confctl --mysql mod
# File: /etc/mysql/my.cnf
#

[client-server]
!includedir /etc/mysql/conf.d/
!includedir /etc/mysql/mariadb.conf.d/

# File: /etc/mysql/mariadb.conf.d/50-server.cnf
#

[mysqld]
bind-address = 127.0.0.1
...
```

### Which file a result comes from

`get`, `mod` and `show` print a header in front of their results, naming the
file they come from. When the results come from several files (includes,
drop-ins), each file's results get their own header.

The headers go to **stderr** for every action: stdout holds only the values
and blocks, so `v=$(confctl --mysql get mysqld.port)` works in scripts and
`confctl --nginx get > copy.conf` writes a clean copy. In a terminal both
show, in order.

```sh
$ confctl --mysql mod mysqld.bind-address
# File: /etc/mysql/mariadb.conf.d/zz-local.cnf
#

127.0.0.1
```

- `-q` leaves the headers out.
- `--files` names the file on every line instead (`conf.d/60-local.cnf: 3307`).
- A calculation (`get 'a.size / 4'`) prints just its result.

When the value that counts overrides definitions in other loaded files
(a systemd drop-in over the unit, a mysql include over `my.cnf`), `get` and
`mod` without VALUE list those after the result, also on stderr. Each is
given with a path that reads it back:

```sh
$ confctl --systemd varnish mod 'Service.ExecStart[0][1]'
# File: /etc/systemd/system/varnish.service.d/override.conf
#

-a :8080
#
# overridden:
#   main:Service.ExecStart[0][1] = -a :80
```

### One file alone: `main:PATH`, `FILE:PATH`

`main:PATH` reads PATH from the main file by itself, without its includes
and drop-ins. For systemd, the main file is the unit, so `main:` gives the
official value. `FILE:PATH` does the same for any loaded file, named by its
path or its file name (`zz-local.cnf:mysqld.port`).

| Use | Example |
|-----|---------|
| `get`, `mod` without VALUE, `list`, `show`, `test` | `confctl --systemd varnish mod main:Service.ExecStart` |
| as the source of a value: `main:PATH` (or `@main:PATH`) | `confctl --systemd varnish mod Service.ExecStart main:Service.ExecStart` |

These paths only read. `set`, `rm` and `mod` with a VALUE refuse them as
PATH and name the file where the change goes (systemd: the drop-in). As a
VALUE, `main:PATH` and `FILE:PATH` mean the value there, with or without
`@`, so `mod Service.ExecStart main:Service.ExecStart` puts the unit's
command back into the drop-in. If PATH does not exist in that file, confctl
stops with an error, and `--raw` stores the text as it is.

### Which block a match is in

When `get` matches several blocks or values, each one is preceded by its full
path as a comment on **stderr**. The path names the parents (a server by its
`server_name`, an ssh `Host` by its pattern, a git subsection), so the matches
can be told apart:

```sh
$ confctl --nginx get 'http.server.location[?@ =~ mobileconfig]'
# File: nginx.conf
#

# http.server[mail.example.com].location[~* ^/email\.mobileconfig$]
location ~* ^/email\.mobileconfig$ {
    try_files $uri @mad;
}
# http.server[autoconfig.example.org].location[~* ^/email\.mobileconfig$]
location ~* ^/email\.mobileconfig$ {
    try_files $uri @mad;
}
```

Blocks are named by their argument: a server by its `server_name` (any of
its names can be used to select it), a `location` by its pattern, a `Host` by
its pattern. Servers that share a name, such as the port 80 and port 443
servers of one site, get their position among the servers with that name:

```sh
$ confctl --nginx list --paths
http.server[example.com][0]
http.server[example.com][1]
http.server[mail.example.org]

$ confctl --nginx get 'http.server[www.example.com][1].listen'
# File: nginx.conf
#

443 ssl
```

Every printed path, in these comments and from `list --paths`, can be passed
back to `get`, `set` or `rm`; plain positions (`server[1]`) still work. With
`--files` the comment starts with the file. `-q` leaves the comments and the
`# File:` headers out; `2>/dev/null` hides them too.

### Comments above a block

A block printed by `get` comes with the comment lines directly above it (no
blank line in between), and without the comment lines at its end that sit
directly above the next block, since those describe that one:

```ini
[mysqld]
group_concat_max_len = 320000

# mysqldump
[mysqldump]
skip-lock-tables
```

`get mysqld` ends at `group_concat_max_len`, and `get mysqldump` starts with
`# mysqldump`. The same goes for ssh `Host` blocks and nginx blocks (a comment
above `server {` is printed with that server). A blank line between a comment
and the block keeps them apart; comments at the end of a file stay with the
last section. `rm` on a block removes the same comment lines.

### Value parts

A value made of several words is indexed, so each word can be read, changed
or removed on its own:

```nginx
http {
    keepalive_timeout 75 20;
}
```

```sh
$ confctl --nginx get 'http.keepalive_timeout[0]'
75
$ confctl --nginx get 'http.keepalive_timeout[1]'
20
$ confctl --nginx set 'http.keepalive_timeout[1]' 30      # keepalive_timeout 75 30;
$ confctl --nginx set 'http.keepalive_timeout[2]' 5       # [count] appends
$ confctl --nginx rm  'http.keepalive_timeout[-1]'        # drops the last part
$ confctl --nginx set 'http.keepalive_timeout[0] += 5'    # calculations work on parts
$ confctl --nginx test 'http.keepalive_timeout[1] > 10'   # and so do conditions
```

How a value is split:

| Separator | When | Example |
|---|---|---|
| Blanks | always | `keepalive_timeout 75 20`, `ssl_protocols TLSv1.2 TLSv1.3`, `After=network.target remote-fs.target` |
| Commas | when every comma-separated piece is a single word | `Ciphers aes128-ctr,aes256-ctr`, `sql_mode = STRICT_TRANS_TABLES, NO_ZERO_DATE`, `core.whitespace = trailing-space,space-before-tab` |
| Never | colons, semicolons, slashes, pipes | URLs, paths, `host:port`, IPv6 addresses, times like `12:30`, cipher strings like `HIGH:!aNULL:!MD5` stay whole |

- Quoted text is one part and is read without its quotes:
  `add_header X-Frame-Options "SAME ORIGIN" always;` has the parts
  `X-Frame-Options`, `SAME ORIGIN` and `always`.
- When a value has blanks and commas mixed (`Match User a,b Address 10.0.0.1`),
  it is split at the blanks.
- A changed part keeps its quotes; a new part with a blank (or a comma in a
  comma list, or a quote it does not close: `o'neil`) gets quoted. Separators, spacing and the inline comment of the
  line are kept, and appended parts use the separator already in the value.
- Removing the only part removes the setting.
- JSON has no value parts; JSON arrays are repeated names already
  (`dns[1]`).

`[N]` means a part only when the name occurs once in its block. When it occurs
more than once, `[N]` picks the setting, as before, and a second index picks
the part. Two indexes on a setting that occurs once per block are refused,
since there is nothing to choose: `server_name[0][1]` is an error, write
`server_name[1]`.

```sh
$ confctl --nginx get 'http.server.listen[1]'         # the second listen
[::]:80 default_server
$ confctl --nginx get 'http.server.listen[1][1]'      # its second part
default_server
```

When a script removes repeated settings one by one (`listen[1]`, then
`listen[0]`), the last one left is a single setting again, and `listen[0]`
then means its first part. Use `rm --all 'http.server.listen'` or a selector
such as `listen[?@ =~ ssl]` for that instead.

### Listing block paths

`list --paths` prints only the full path of each block or setting the PATH
matches, one per line. Without a PATH it prints every block in the file, an
outline of its structure.

```sh
$ confctl --nginx list --paths 'http.server[?listen !~ ssl]'
http.server[www.b.com]
http.server[2]

$ confctl --nginx list --paths
http
http.server[a.com]
http.server[a.com].location[/api]
http.server[a.com].location[~ \.php$]
http.server[www.b.com]
...
```

A block is named by its argument when that picks it out uniquely: a `Host`
pattern, a `location`, any of a server's `server_name` values, a git
subsection. When several blocks share it, their position among them follows
(`server[example.com][1]`); a block without any argument gets its plain
position (`server[2]`). Every printed path can be passed straight back to
`get`, `set` or `rm`.

Positions shift when blocks before them are removed, so to remove matches one
by one, go through the list bottom-up, or let `rm --all` do it in one step:

```sh
confctl --nginx list --paths 'http.server[?missing location]' | tac |
    while read -r p; do confctl --nginx rm "$p"; done

confctl --nginx rm 'http.server[?missing location]' --all
```

### Searching: `grep`

`grep PATTERN` finds the settings and blocks whose name or value holds
PATTERN, in the config with every file it includes. A block matches by its
name or its argument (`location /api`, `Host github.com`, `[mysqld]`).
Each match prints as the file and line it is on, its path, and the line as
it is written:

```sh
$ confctl --nginx grep 10.0.0
/etc/nginx/nginx.conf:26: http.upstream[shop_backend].server[0]: server 10.0.0.11:8080;
/etc/nginx/nginx.conf:27: http.upstream[shop_backend].server[1]: server 10.0.0.12:8080;
/etc/nginx/conf.d/blog.example.org.conf:8: http.server[blog.example.org].location[/wp-admin].allow: allow 10.0.0.0/8;
```

`-l` prints the matches as `list` does, ready to paste into `set`; a
matched block comes with every setting in it, as `list BLOCK` prints it.
`-E` makes PATTERN a regular expression:

```sh
$ confctl --nginx grep -E '^/srv' -l
http.server[blog.example.org].root = /srv/blog
http.server[shop.example.com][0].location[/].root = /srv/shop/public
http.server[shop.example.com][0].location[~* \.(css|js|png|jpg)$].root = /srv/shop/public
```

The [nginx examples](examples/nginx.md#16-search-names-and-values-in-every-file-grep)
show it on a whole config.

| Form | Searches |
|------|----------|
| `grep PATTERN` | the whole config: FILE (or the default file) and every file it includes |
| `grep PATTERN PATH` | only at and below PATH: `grep -E '^/api' 'http.server[example.com]'` |
| `grep PATTERN --no-include`, `grep PATTERN main:` | the main file alone |
| `grep PATTERN FILE:` | one loaded file alone: `grep port zz-local.cnf:` |
| `confctl --APP DIR grep PATTERN` | every file below DIR, each by itself, in the application's format (`--nginx /etc/nginx/sites-available`) |

- PATTERN is plain text. With `-E` it is a regular expression (Python's
  `re`); `^` and `$` anchor at the start and end of a name or value, not of
  the line: `grep -E '^/'` finds the values that start with a slash.
- Like `list`, `grep` shows the values that count. A match in a definition
  that another file overrides is counted in a note on stderr; `--all` shows
  it too, marked `(overridden)`.
- In a directory, backups (`*.bak`, `*~`, ...) and hidden files are left
  out, and so is a file that does not read in the format, with a note.
- In a terminal the match is highlighted, as grep does (not with
  `NO_COLOR`). A long line is cut around the match.
- JSON files keep no line numbers; their matches show `"name": value`.
- `-o json` gives `path`, `file`, `line`, `value` (or `block`) and `text`,
  the line as written; with `-l` the records of `list -o json`.
- Exit 0 when something matches, 1 when nothing does, 2 for an invalid
  `-E` expression.

#### grep options

`grep` takes grep's own short options, also together (`-iw`, `-vc`, `-C2`).
`-i` there means ignore case; with `set`, `mod`, `rm` and `fmt` it still
writes in place.

| Option | Effect |
|--------|--------|
| `-E` | PATTERN is a regular expression |
| `-i`, `--ignore-case` | upper and lower case are the same |
| `-w`, `--word-regexp` | PATTERN only as a whole word: `ssl`, not `ssl_ciphers` |
| `-v`, `--invert-match` | the settings without PATTERN; with PATH the blocks or settings PATH names in which PATTERN is nowhere |
| `--key` | look only in names (settings and blocks) |
| `--value` | look only in values (settings, block arguments) |
| `--comments` | also search comments (see below) |
| `-l` | print the matches as `list` does |
| `-c`, `--count` | print only how many match |
| `-q` | print nothing; the exit code is the answer |
| `-C N`, `-A N`, `-B N` | also N lines around, after or before each match |
| `--headers` | the header lines of the blocks each match is in |
| `--color=WHEN` | `always`, `never` or `auto` (the default: in a terminal, without `NO_COLOR`) |

`-v` with a PATH that names several blocks answers "which of them has no
...": a block counts everything inside it.

```sh
$ confctl --nginx grep -v ssl http.server
/etc/nginx/nginx.conf:9: http.server[example.com]: server {
$ confctl --nginx grep --key ssl          # not listen 443 ssl
$ confctl --nginx grep -c -w proxy_pass
2
$ confctl --nginx grep -q gzip && echo "gzip is set"
```

`--comments` also looks in comments: a setting's comment on its own line
and comment lines, which show the path of the block they are in. With
`--key` or `--value` it finds settings that are commented out by their
name or value:

```sh
$ confctl --sshd grep --comments --key -i permitrootlogin
/etc/ssh/sshd_config:33: #PermitRootLogin prohibit-password
```

`-C`, `-A` and `-B` print the lines around each match as they stand in the
file, as `FILE-LINE- text`; groups that are apart are separated by `--`.
`--headers` prints, above each match, the header lines of the blocks it is
in that the match before it was not in:

```sh
$ confctl --nginx grep --headers proxy_pass
/etc/nginx/nginx.conf-4- http: http {
/etc/nginx/nginx.conf-9- http.server[example.com]: server {
/etc/nginx/nginx.conf-17- http.server[example.com].location[/api]: location /api {
/etc/nginx/nginx.conf:18: http.server[example.com].location[/api].proxy_pass: proxy_pass http://127.0.0.1:8080;
```

With `-o json` a record also carries `context` (`line`, `text`) and
`headers` (`path`, `file`, `line`, `text`); `-c` gives `{"count": N}`.

#### Every application: `confctl grep PATTERN`

Without `--APP`, `grep` searches the config of every application on this
machine: those with a default file in `/etc` or the home directory, or
its shadow file in `/.etc`. Each is read as `confctl --APP grep` reads it,
with its includes and the shadow tree applied. The options work as with
one application; `-c` prints `FILE:N` for each config with a match, `-l`
puts the file in front of each line, and `-o json` adds `app` to each
record. PATH needs the application.

```sh
$ confctl grep -w 10.0.0.5
$ confctl grep -c -i tls
```

## Calculations

`set` and `get` accept arithmetic on numbers, sizes, times, custom units
and other settings:

```sh
$ confctl --mysql my.cnf get mysqld.innodb_buffer_pool_size / 4
256M
$ confctl --mysql my.cnf set mysqld.innodb_log_file_size mysqld.innodb_buffer_pool_size / 4
$ confctl --mysql my.cnf get '(mysqld.innodb_buffer_pool_size - 256M) / 2'
384M
```

- Operators are `+ - * /` with parentheses. Spaces around them are best;
  an operator glued to a number also works (`mysqld.port +4`,
  `mysqld.port+4`, `1G/4`). A `-` inside a name such as
  `key-buffer-size` is never taken as minus. Quote `'*'`, or the whole
  expression, so the shell does not expand it.
- Operands are numbers (`4`, `0.25`), quantities (a number with a unit
  glued to it: `128M`, `1GiB`, `30s`, `50req`) or setting paths.
- A setting takes part when its value begins with a number. Only the first
  word is used (`keepalive_timeout 75 20;` counts as `75`); the rest is
  ignored, and kept when `+=`, `-=`, `*=`, `/=` update the setting
  (`set 'http.keepalive_timeout += 5'` writes `80 20`). A value that does not
  begin with a number is an error.
- `K M G T P E` in any spelling (`M`, `MB`, `MiB`, `m`, `mb`, `mib`, ...) are
  powers of 1024, as MySQL, nginx, Java and PostgreSQL read them.
- The result is written in the largest unit of the expression, in the same
  spelling, and the decimals are cut off. Only when nothing is left before
  the decimal point (`0.xxx`) is one unit lower used, and so on down to bytes:

  | Expression (`innodb_buffer_pool_size = 1G`) | Exact | Result |
  |---|---|---|
  | `... / 4` | 0.25G | `256M` (one unit lower) |
  | `... / 3` | 0.333G = 341.33M | `341M` |
  | `... * 1.5` | 1.5G | `1G` (decimals cut off) |
  | `... + 48M` | 1.046875G | `1G` (decimals cut off) |
  | `... * 0.1` | 0.1G = 102.4M | `102M` |
  | `64MiB / 3` | 21.33MiB | `21MiB` |
  | `16mb / 32` | 0.5mb | `512kb` |
  | `2M * 1.7` | 3.4M | `3M` |

  Write the expression in a smaller unit when the cut-off part matters:
  `1024M * 1.5` gives `1536M`, or ask for decimals with an `f` (below).

- A result that is a whole number in a bigger unit is written in that unit,
  as far up as it stays exact. Nothing is cut off by this:

  | Expression (`innodb_buffer_pool_size = 512M`) | Result |
  |---|---|
  | `... * 4` | `2G` (2048M) |
  | `... * 2048` | `1T` |
  | `... * 3` | `1536M` (1.5G is not whole, so M stays) |
  | `768MiB * 4` | `3GiB` |
  | `131072B * 8` | `1MB` |

- **A `0` with a unit picks the unit of the result**: `+ 0M` writes it in
  `M`, neither bigger nor smaller, and none of the rules above move it:

  | Expression | Result |
  |---|---|
  | `4G + 0M` | `4096M` (not `4G`) |
  | `4G + 0K` | `4194304K` |
  | `4G + 0T` | `0T` (cut off; not `4G`) |
  | `4G + 0fT` | `0.003T` (decimals, below) |
  | `sys:mem.installed + 0M` (4 GiB) | `4096M` |
  | `90s + 0m` | `1m` |

  The `0` may stand anywhere in the expression (`0M + 1G` → `1024M`); with
  several, the last one counts.
- A quantity divided by one of the same kind is a plain ratio; a plain
  number added to a size counts as bytes, added to a time as seconds.
  Multiplying two quantities, dividing a number by a quantity, or mixing
  kinds (`1h + 1G`, `5req + 3conn`) is an error.
- Without units the result is a plain number, cut off the same way
  (`151 * 1.5` → `226`); results below 1 keep their decimals (`2 / 4` → `0.5`).
- A value is only treated as a calculation when it contains a standalone
  operator and is well-formed, so `log --oneline` or `/var/lib/mysql` stay
  text. Naming a setting that does not exist is an error, and so is a value
  that starts with a setting but is not a valid calculation
  (`mysqld.port % 4`); `--raw` stores or reads the text as it is.

Conditions compare quantities the same way: `test 'mysqld.key_buffer_size < 1G'`,
`test 'http.send_timeout > 1m'`.

### Facts of this machine: `sys:`

`sys:NAME` is a number read from the machine confctl runs on. It can be used
in a calculation, in a condition, or as a whole VALUE:

| Name | Value |
|---|---|
| `sys:nproc` | CPUs this process may use (affinity, as `nproc`) |
| `sys:cpus` | CPUs online |
| `sys:mem.total` | memory the kernel can use, in bytes (`MemTotal`, as `free` and htop show it) |
| `sys:mem.installed` | installed memory, in bytes: the kernel's memory blocks; `mem.total` where the kernel does not list them |
| `sys:mem.available` | memory available for new work, in bytes |
| `sys:mem.free` | free memory, in bytes |
| `sys:mem.used` | `mem.total - mem.available` |
| `sys:mem.limit` | the cgroup (container) memory limit, or `mem.total` when lower or unset |
| `sys:swap.total`, `sys:swap.free`, `sys:swap.used` | swap, in bytes |

```sh
# 70% of the memory this container may use, in megabytes
$ confctl --mysql set mysqld.innodb_buffer_pool_size 'sys:mem.limit * 0.7 + 0M'
+innodb_buffer_pool_size = 11468M

$ confctl --nginx set worker_processes 'sys:nproc * 2'
$ confctl --nginx set worker_processes sys:nproc
$ confctl --php set PHP.memory_limit 512M --if 'sys:mem.total >= 8G'
$ confctl --mysql test 'mysqld.innodb_buffer_pool_size < sys:mem.limit'

# facts and numbers alone need no application
$ confctl get sys:mem.total
4110249984
$ confctl get 'sys:mem.total + 0fG'
3.82G
$ confctl get sys:mem.installed
4294967296
$ confctl test 'sys:nproc >= 4 and sys:mem.total >= 8G'
true
```

- Memory is a plain number of bytes. Next to a size it counts as bytes
  (`sys:mem.total - 1G`), so the result takes the unit of that size. Without
  one the result stays in bytes; add `+ 0M` or `+ 0G` to get it in that unit
  (exactly that unit: `sys:mem.installed + 0M` → `4096M`).
- `get sys:NAME` (or `mod sys:NAME`) prints a fact. A `get` or `test` that
  uses only facts and numbers needs no `--APP`. Facts cannot be set or
  assigned (`sys:nproc += 1` is an error), and an unknown name lists the
  known ones.
- In a condition a fact may stand on either side of the comparison
  (`PATH < sys:mem.limit`); there it is a number, compared with sizes as
  bytes. Quoted (`"sys:nproc"`) it is the text itself. Conditions do not
  calculate: `PATH < sys:mem.total / 2` is an error.
- `CONFCTL_SYS` gives the facts of another machine, e.g. to prepare a config
  for a bigger server or in tests:
  `CONFCTL_SYS=nproc=16,mem.total=64G confctl --mysql set ...`.
  Units are allowed. Once it names any `mem.` or `swap.` fact, this machine's
  memory is not used at all; derived facts (`mem.used`, `mem.limit`,
  `swap.used`) are calculated from the given ones, and a fact that cannot be
  derived is an error.
- `mem.total` is less than the installed memory: firmware, the kernel and a
  crash kernel (`crashkernel=`) keep their part before it is counted
  (`sudo dmesg | grep Memory:` shows how much). `mem.installed` is the memory
  in the machine, counted from `/sys/devices/system/memory` in the kernel's
  memory block size (128M on most PCs): `get 'sys:mem.installed - sys:mem.total + 0fM'`
  shows what is kept.
- Facts are read from `/proc/meminfo`, `/sys/devices/system/memory` and
  `/sys/fs/cgroup` (Linux). Where they cannot be read, give them with
  `CONFCTL_SYS`.

### Decimals: an `f` before the unit

An `f` between a number and its size or time unit (`1fG`, `0fM`, `1fgb`,
`30fs`, `1fh`) is that same quantity, and asks for a result **with decimals**
instead of cutting them off. One `f` anywhere in the expression is enough.

- When one of the first two decimals is not 0, two are written:
  `3.8279` → `3.82`, `0.05` → `0.05`, `0.5` → `0.5`.
- Otherwise every decimal up to the first that is not 0:
  `0.0039` → `0.003`, `1.004` → `1.004`.
- A whole number has none: `2.0` → `2`.
- The decimals are cut, not rounded.

| Expression | Without `f` | With `f` |
|---|---|---|
| `sys:mem.total / 1gb` (4110249984 bytes) | `3` | `/ 1fgb` → `3.82` |
| `sys:mem.total + 0G` | `3G` | `+ 0fG` → `3.82G` |
| `1G / 3` | `341M` | `1fG / 3` → `0.33G` |
| `1G * 0.7` | `716M` | `1fG * 0.7` → `0.7G` |
| `1h / 4` | `15m` | `1fh / 4` → `0.25h` |
| `3m / 2` | `90s` | `3fm / 2` → `1.5m` |
| `4G + 0T` | `0T` | `4G + 0fT` → `0.003T` |
| `1G / 1000` | `1M` | `1fG / 1000` → `0.001G` |
| `mysqld.innodb_buffer_pool_size * 1.3` (`128M`) | `166M` | `... * 1.3 + 0fM` → `166.4M` |

- The result stays in the largest unit of the expression, or the unit of a
  `0` (`+ 0fM`); it never goes a unit lower. A result that is whole in a
  bigger unit still uses it (`512fM * 4` → `2G`), unless a `0` picks the unit.
- Assignments in the same expression keep decimals too:
  `set 'mysqld.innodb_buffer_pool_size += 0.5fM'` on `128M` writes `128.5M`.
- Many programs do not read sizes with decimals (nginx, for one); use `f` for
  values the program accepts, or to look at a number with `get`.
- The `f` is only read in what you type. A value in the file such as `10fs`
  stays a custom unit, and an `f` before a word that is no size or time unit
  is a custom unit as well (`5fps`).
- In a condition `1fG` is `1G` (`test 'mysqld.innodb_buffer_pool_size < 0.5fG'`).

### Times and custom units

Times use the nginx and systemd units. Unlike sizes, a time with decimals is
written one unit lower before the rest is cut off, so `3m / 2` gives `90s`
rather than `1m`. Results that are exact in a bigger unit step up, and
`0.xxx` steps down, as with sizes:

| Unit | `ns` | `us` | `ms` | `s` | `m` | `h` | `d` | `w` | `M` | `y` |
|---|---|---|---|---|---|---|---|---|---|---|
| Means | nanosecond | microsecond | millisecond | second | minute | hour | day | week | month (30 days) | year (365 days) |

| Expression | Result |
|---|---|
| `proxy_read_timeout * 6` (`10m`) | `1h` (60m is exact in hours) |
| `send_timeout + 30s` (`90s`) | `2m` |
| `1d / 4` | `6h` |
| `1s / 3` | `333ms` (0.33s, one unit lower) |
| `3m / 2` | `90s` (1.5m has decimals: one unit lower) |
| `1h + 30m` | `90m` |
| `10m / 3` | `200s` (3.33m → 200.0s) |
| `1h / 7` | `8m` (0.14h → 8.57m, one unit lower, then cut off) |
| `1y / 2` | `26w` (months are only used when the expression has `M`) |
| `TimeoutStartSec + 30s` (`90`) | `2m` (a plain number counts as seconds) |

`m` and `M` mean either minutes/months or mega. confctl decides in this order:

1. Another unit in the expression or in a setting it uses: `3m + 30s` is
   time, `3m + 1G` is size.
2. The names of the settings in it: like a time (`*timeout`, `*_time`,
   `*Sec`, `*interval`, `*delay`, `*ttl`, `*expire*`, `*keepalive*`, ...) →
   minutes and months; like a size (`*size`, `*buffer*`, `*cache*`, `*mem*`,
   `*pool*`, `*packet*`, ...) → mega.
3. Otherwise lowercase `m` is minutes and uppercase `M` is mega:
   `3m / 2` → `90s`, `3M / 2` → `1M`.

So `client_max_body_size / 4` with `10m` gives `2m` (megabytes, cut off) and
`proxy_read_timeout / 4` with `10m` gives `150s`. Write `600s` or `10mb` if
you need to be explicit.

Any other word glued to a number is a custom unit (`50req`, `80%`,
`1231313custom-unit`). It is kept as written and combines only with the same
unit or plain numbers; no conversion happens:

| Expression | Result |
|---|---|
| `1231313custom-unit * 2` | `2462626custom-unit` |
| `1231313custom-unit / 3` | `410437custom-unit` |
| `50req / 100` | `0.5req` (below 1, decimals kept) |
| `1231313custom-unit / 1231313custom-unit` | `1` |
| `50req + 2conn` | error |

Put spaces around operators next to a custom unit (`5req * 2`); glued
forms such as `1/2page` stay text.

### Updating several settings at once: `+=`, `-=`, `*=`, `/=`

In `set`, an assignment inside the expression updates that setting as well.
Its new value is used from there on in the expression and is the value of the
assignment, so one command can change several settings:

```sh
# double the buffer pool and give the log file the new pool size
$ confctl --mysql set mysqld.innodb_log_file_size 'mysqld.innodb_buffer_pool_size *= 2'
mysqld.innodb_buffer_pool_size = 1G
mysqld.innodb_log_file_size = 1G

# double the pool, log file gets a quarter of the new size
$ confctl --mysql set mysqld.innodb_log_file_size '(mysqld.innodb_buffer_pool_size *= 2) / 4'

# change a setting in place: no KEY needed
$ confctl --mysql set 'mysqld.innodb_log_file_size += 3M'
$ confctl --mysql set mysqld.port += 4
$ confctl --mysql set 'mysqld.tmp_table_size *= 2'

# two updates in one expression; the key gets the sum
$ confctl --mysql set mysqld.innodb_log_file_size \
    '(mysqld.tmp_table_size *= 2) + (mysqld.max_heap_table_size += 64M)'
```

- Without a KEY, `set` just applies the assignments in the expression. An
  expression without an assignment needs a KEY to store its result
  (`set 'mysqld.port + 4'` is an error; use `set mysqld.port += 4`).
- The left side of an assignment must be a setting path; it has to exist.
- An assignment takes everything to its right: `pool *= 2 / 4` multiplies the
  pool by 0.5. Put the assignment in parentheses to go on calculating with
  its result: `(pool *= 2) / 4`.
- Assignments chain right to left: `a += b += 64M` adds 64M to `b`, then
  the new `b` to `a`.
- Each changed setting is reported on stderr (`-q` silences it). Without
  `-i` the changes are shown as a diff and nothing is written.
- The results follow the unit rules above, e.g. `*= 1.5` on `1G` gives `1G`.
- `get` refuses assignments, since it never changes the file.
- Quote the expression: an unquoted `*=` may be expanded by the shell.

## Conditions

Conditions are used by `test`, by `--if` / `--unless`, and inside `[?EXPR]`
selectors, where paths are relative to the block being tested and `@` is that
block's own value or argument.

| Expression                                   | Meaning                                       |
|----------------------------------------------|-----------------------------------------------|
| `PATH == v`, `!=`, `<`, `<=`, `>`, `>=`      | Numbers and versions (`1.10.2 > 1.9.0`) compare numerically, anything else as text |
| `PATH =~ re`, `PATH !~ re`                   | Regular-expression search                     |
| `PATH is [not] true\|false\|empty\|number`   | `yes`, `on`, `true`, `1`, `enabled` count as true |
| `exists PATH`, `missing PATH`                | Presence                                      |
| `count PATH >= n`                            | Number of matching values or blocks           |
| `any PATH ...`, `all PATH ...`               | Repeated keys; `any` is the default           |
| `not` / `!`, `and` / `&&`, `or` / `\|\|`, `( )` | Combine conditions                        |

A comparison on an unset path is false, except `!=` and `!~`, which mean "no
value matches" and are therefore true when the setting is missing. Values may
be bare words or `"quoted strings"`; quote the whole condition in single quotes
so the shell leaves `>`, `<`, `!`, `&&` and `||` alone.

### `--if` and `--unless` per target

`set` and `rm` check `--if` / `--unless` for each block they would change;
`get`, `show` and `mod` without a VALUE for each one they would show. A
path in the condition that walks the same blocks as the target (same names,
no selector of its own) stays inside the target's blocks, so only the blocks
where the condition holds are changed:

```nginx
server { listen 127.0.0.1 443; server_name two.example.com   www.two.example.in; }
server { listen 127.0.0.1 443; server_name three.example.com www.three.example.in; }
server { listen 10.0.0.1 443;  server_name one.example.com   www.one.example.com; }
```

```sh
# only the two servers whose second name ends in .in
confctl --nginx set 'http.server.server_name[1]' www.example.com --all \
    --if 'http.server.server_name[1] =~ "\.in$"'

# a single match needs no --all
confctl --nginx set 'http.server.server_name[1]' www.example.com \
    --if 'http.server.server_name[0] =~ three'

# remove the servers listening on 127.0.0.1
confctl --nginx rm 'http.server' --all --if 'http.server.listen[0] == 127.0.0.1'
```

- `--all` is still needed when more than one block passes.
- A path with a selector of its own (`http.server[0].listen`) or in other
  blocks (`events.worker_connections`) is checked on the whole file, so it
  allows or stops the whole change.
- When no target passes, nothing is changed and the exit code is 0.
- This is the same as writing the condition into a selector:
  `set 'http.server[?server_name[1] =~ "\.in$"].server_name[1]' ... --all`.

```sh
if confctl --ssh test 'Host[gh].User == git and exists Host[gh].IdentityFile'; then ...
confctl --docker test 'version >= 1.9.0 and count dns >= 2'
confctl --ssh   set Compression yes --unless 'exists Compression'
confctl --nginx list 'http.server[?listen =~ ssl]'
confctl --git   list 'remote[?url =~ github]'
confctl --ssh   get 'Host[gh].IdentityFile[?@ =~ ed25519]'
```

## The application's own view: `--effective`

A config file holds only what was changed. The application fills in every
default itself. `--effective` asks the application how it reads the config,
and reads that answer in the app's format. It works with `get`, `show`,
`list`, `test`, `explain` and `lint`.

| App | Asks | Paths |
|-----|------|-------|
| `--sshd` | `sshd -T -f FILE` | as in sshd_config (`PermitRootLogin`) |
| `--php` | `php -c FILE -i` | one section: `PHP.memory_limit`, `PHP.date.timezone` |
| `--mysql` | `mysqld --defaults-file=FILE --verbose --help` | one section: `mysqld.innodb_buffer_pool_size` (names with `_`) |

```sh
$ confctl --sshd --effective get X11Forwarding          # set nowhere: the default
no
$ confctl --php --effective test 'PHP.display_errors is false' || echo "errors are shown"
$ confctl --mysql --effective get 'mysqld.innodb_buffer_pool_size / 1M'
128
```

There is no such view for nginx: `nginx -T` prints the files themselves,
which confctl already reads with their includes.

## Taking a change back: `history` and `undo`

Every write keeps the files as they were before and after, as a numbered
change. That covers `set`, `mod`, `rm`, `fmt`, `batch`, `edit`, and `undo`
itself, with `-i`. `undo` takes a change back either as a whole or for one
setting.

| Command | What it does |
|---------|--------------|
| `confctl history` | Lists the changes: number, time, user (also under sudo), command, files; for a `batch`, its lines (`\| set ...`), `(no change)` after a line that left the files as they were. With `--APP`: that application's only |
| `confctl history ID` | Shows change #ID in full: its command and the diff of every file it changed |
| `confctl --APP history PATH` | Lists the changes of one setting: `old -> new`, with the command; for a `batch`, the line that names PATH. For a block, a change inside it too: `in the block: listen: 80 -> 8080`, `+ gzip on`; a block that came or went as `{ listen 80; server_name example.com }` |
| `confctl undo` | Takes back the newest change that is no undo and not undone yet, every file of it. Run it again to take back the one before. With `--APP`: that application's newest change |
| `confctl undo ID` | Takes back change #ID. Undoing an undo redoes it |
| `confctl --APP undo PATH [ID]` | Sets only that setting back to its value before its newest change (or #ID). Other settings changed since stay as they are. A setting the change created is removed |

```sh
$ confctl --nginx set http.keepalive_timeout 75 -i
$ confctl --nginx set http.gzip on -i
$ confctl --nginx set http.keepalive_timeout 90 -i
$ confctl --nginx history http.keepalive_timeout
#1    2026-12-09 14:03:11  root (sudo: ada)  http.keepalive_timeout: 65 -> 75   (confctl --nginx set http.keepalive_timeout 75 -i)
#3    2026-12-09 14:05:40  root (sudo: ada)  http.keepalive_timeout: 75 -> 90   (confctl --nginx set http.keepalive_timeout 90 -i)
$ confctl --nginx undo http.keepalive_timeout -i      # 90 -> 75, gzip stays on
$ confctl --nginx undo http.keepalive_timeout -i      # 75 -> 65
$ confctl undo -i                                     # the newest change as a whole
```

Like `set`, `undo` shows the diff first and writes only with `-i`. The
application's check runs (`nginx -t`), and systemd reloads.

`undo` never overwrites a file that changed since the change it takes back.
If you edited the file by hand, or a later confctl change touched it,
`undo ID` says which changes to undo first and where the old files are.
`undo PATH` still works when only other settings changed.

Where the history is kept:

- `$CONFCTL_HISTORY`, if set. `CONFCTL_HISTORY=off` turns the history off.
- Otherwise `/var/lib/confctl/history` for root and
  `~/.local/state/confctl/history` for other users.

Only the newest `$CONFCTL_HISTORY_KEEP` changes are kept (default 100). Only
the owner can read the history, because config files hold secrets.

## What does not do what it seems to: `lint`

`lint` lists what in a config has no effect, is outdated, or opens the
system up. It shows one line per finding, `FILE:LINE: KIND: PATH = VALUE:
why`, and exits 1 when it finds anything.

| Kind | What it finds |
|------|---------------|
| `insecure` | a value that opens the system up: `PermitRootLogin yes`, `ssl_protocols TLSv1`, `local-infile`, weak SSH ciphers, `http.sslVerify false`, the Docker API on `tcp://...:2375`, `xpack.security.enabled: false`, npm `strict-ssl=false` and tokens in clear text, pip `trusted-host` |
| `deprecated` | a name or value the application dropped or renamed: `Protocol 2`, `ssl on`, `listen ... http2`, `query_cache_size`, Elasticsearch `node.master` |
| `unknown` | a name OpenSSH does not know, with the keyword it probably means |
| `overridden` | a definition that another file or section overrides (MySQL, PHP, git, systemd, ssh), with the one that counts |
| `repeated` | a name given twice in one block where only one counts (MySQL, PHP, OpenSSH; names that may repeat, such as `Port` or `extension`, are fine) |
| `advice` | worth a look: `autoindex on`, `server_tokens on`, `display_errors On`, `PasswordAuthentication yes` |

```sh
$ confctl --sshd lint
/etc/ssh/sshd_config:14: insecure: PermitRootLogin[0] = yes: root may log in with a password: prohibit-password or no
/etc/ssh/sshd_config:31: deprecated: Protocol = 2: OpenSSH speaks protocol 2 only (since 7.4)
/etc/ssh/sshd_config:40: unknown: PasswordAuthentcation = no: no keyword the application knows; did you mean 'passwordauthentication'?
/etc/ssh/sshd_config:52: repeated: PermitRootLogin[1] = no: given again in the same block; only the first counts (line 14: yes)

$ confctl --mysql lint
/etc/mysql/my.cnf:12: overridden: mysqld.port = 3306: has no effect: mysqld.port = 3307 at /etc/mysql/conf.d/z.cnf:2 counts
```

Values of secrets (a token or password that is no `${VARIABLE}`) are shown
as `***`, so the output can go into a CI log.

`-o json` gives the findings as a list for scripts and CI. `--effective`
lints the application's own view. A plugin adds its rules with
`lint_rules` (see [plugins/README.md](plugins/README.md)). A rule name with
dots (`xpack.security.enabled`) matches the end of a setting's path, so YAML
finds it as one key or as nested blocks.

## Comparing two configs: `diff`

`diff OTHER` compares the config with another one setting by setting. OTHER
is a file, or `-` for stdin. Order, comments, blank lines, quoting and
spacing don't count. On both sides, included files count where they are
included. Use it for:

- the live file against the package's new version (`.rpmnew`, `.dpkg-dist`);
- one server against another;
- a backup against the current file.

```sh
$ confctl --nginx diff /etc/nginx/nginx.conf.rpmnew
--- /etc/nginx/nginx.conf
+++ /etc/nginx/nginx.conf.rpmnew
~ worker_processes = 4 -> auto
- http.client_max_body_size = 64m
+ http.gzip = on
+ http.server[shop.example.org].listen = [::]:443 ssl
~ http.server[shop.example.org].location[/].root = /srv/b -> /srv/c

$ ssh web2 cat /etc/ssh/sshd_config | confctl --sshd diff -
$ confctl --nginx diff old/nginx.conf 'http.server[example.com]'   # one server block
```

The lines mean:

- `- PATH = v`: only this config has it.
- `+ PATH = v`: only OTHER has it.
- `~ PATH = a -> b`: the value changed.

Repeated settings (several `listen`) are compared as a group of values.
`diff` exits 1 when the configs differ, as `diff` does. `-o json` gives the
differences as a list.

## Why does a PATH find this? `explain`

`explain` shows how confctl reads a PATH, a calculation or a condition,
step by step, with what each step finds in the loaded files. It changes
nothing. It exits 1 when the PATH finds nothing or the condition is false.

```sh
$ confctl --nginx explain 'http.server[?listen == 443].location'
path: http.server[?listen == 443].location
1. http
   the 'http' blocks at the top: every one
   -> 1 match:
      http  (nginx.conf:2)
2. server[?listen == 443]
   the 'server' blocks in each of them: those for which 'listen == 443' holds (in it a name is a setting inside the block, @ the block's argument or the setting's value)
     no  http.server[example.org]  (nginx.conf:5)
           false  listen == 443   [listen = '80']
     no  http.server[shop.example.org]  (nginx.conf:10)
           false  listen == 443   [listen = '443 ssl']
                  == compares the whole value; to test its first word: listen =~ '^443\b'
   -> 0 matches
= not found
```

For a calculation, `explain` shows:

- each operand, with the setting, file and line it comes from;
- each operation;
- the unit rules that apply: what `m`/`M` mean, an `f` for decimals, a `0` with a unit;
- the result.

```sh
$ confctl --nginx explain 'http.client_max_body_size / 4 + 0fK'
calculation: http.client_max_body_size / 4 + 0fK
  m / M mean mega (MiB) (from the other units, then the setting names)
  http.client_max_body_size = 64m    (the setting, nginx.conf:3)
  4 = 4    (a number)
  0fK = 0K    (a size (K))
  64m / 4 = 16m
  16m + 0K = 16m
  a 0 with a unit (0K): the result is written in K
  an f before a unit (1fG): the result keeps decimals (two, or up to the first that is not 0)
= 16384K

$ confctl --nginx explain 'http.keepalive_timeout > 1m and worker_processes >= sys:nproc'
condition: http.keepalive_timeout > 1m and worker_processes >= sys:nproc
  true   http.keepalive_timeout > 1m   [http.keepalive_timeout = '65s']
  true   worker_processes >= sys:nproc   [worker_processes = '4']
= true
```

`confctl explain sys:NAME` says where a fact of this machine comes from.
`-o json` gives the same explanation as JSON.

## Scripting

### Several changes as one: `batch`

`batch` reads confctl commands, one per line, without the application
(`set`, `mod`, `rm`, `fmt`, `test`, `get`, `show`, `list`), from a file or,
with `-` or nothing, from stdin. They act as one change:

- Each line sees what the lines before it changed (`set a.z 'a.x * 2'` after
  `set a.x 10` gives `20`).
- Nothing is written until the last line ran. Then every changed file is
  written together: one diff (dry run), or with `-i` one write, one check by
  the application (`nginx -t`, ...) and one `daemon-reload` for systemd.
- A line that fails, or a `test` that is false, stops the batch and nothing
  is written. Use `test` lines as guards.
- A line that sets what is there already says so: `batch: line 2 (set
  appendfsync everysec): no change` (not with `-q`), and `history` marks it
  `(no change)`.
- Lines use shell quoting, `#` comments and `\` at the end to go on.
- `-i`, `-n`, `--validate`, `--changed-exit` and `-o json` go on the batch
  command; `--include`, `--no-include`, `--strict`, `--keep-comments`,
  `--indent` and `--no-align` given there apply to every line. Other options
  (`--add`, `--all`, `--if`, `--raw`, `--new`, ...) go on the lines.

```sh
$ cat changes.txt
test 'exists http.server[example.com]'
set http.server[example.com].client_max_body_size 64m
set http.server[example.com].listen '443 ssl' --add
rm http.server[example.com].location[/old]
$ confctl --nginx batch changes.txt -i
```

A line runs against what the lines before it left, so a script is only
idempotent when its lines are: `rm PATH` fails when PATH is gone;
`rm PATH --if 'exists PATH'` does not.

### Did anything change? `--changed-exit N`

`set`, `rm`, `fmt` and `batch` exit with N when they changed files, or in a
dry run when they would change some; 0 when nothing changed, 1 when a path
is not found, 2 on errors. For configuration management:

```sh
confctl --sshd set PasswordAuthentication no -i -q --no-reload --changed-exit 100
case $? in 0) ;; 100) systemctl reload sshd ;; *) exit 1 ;; esac

# check mode: would it change anything?
confctl --sshd set PasswordAuthentication no --changed-exit 1 >/dev/null || echo "needs a change"
```

### JSON output: `-o json`

`-o json` (`--output json`) prints results as JSON, for `jq` and scripts.
Every result names its full path, the file it is in and its line:

```sh
$ confctl --nginx get 'http.server.listen' -o json
[
  {"path": "http.server[example.com].listen[0]", "file": "/etc/nginx/nginx.conf", "line": 16, "value": "80"},
  {"path": "http.server[example.com].listen[1]", "file": "/etc/nginx/nginx.conf", "line": 17, "value": "[::]:80"}
]
```

| Action | JSON |
|---|---|
| `get`, `show` | a list: `path`, `file`, `line`, and `value` (a setting) or `block: true` and `text` (a block) |
| `get EXPR` (a calculation, a `sys:` fact) | `{"expression": ..., "value": ...}` |
| `list` | a list: `path`, `value`, `file`, `line` per setting (`block: true` for an empty block) |
| `list --paths` | a list of paths |
| `test` | `{"result": true}` |
| `set`, `rm`, `fmt`, `batch` | `{"changed": ..., "written": ..., "files": [{"file": ..., "diff": ...}]}` |

Messages and errors still go to stderr as text; the exit codes are the same.
(`--json` is the application for JSON files: `--json FILE`.)

## systemd units

`--systemd` takes a unit name and edits it the way systemd intends: the
unit file is never changed, every change goes into a drop-in below
`/etc/systemd/system`, and `systemctl daemon-reload` runs after each write.

| `--systemd ...` | Reads | Changes go to |
|-----------------|-------|---------------|
| `varnish` (`varnish.service`) | the unit and every drop-in that applies, as `systemctl cat` shows them | `/etc/systemd/system/varnish.service.d/override.conf` |
| `varnish/zz-local` (`zz-local.conf`) | the same | `.../varnish.service.d/zz-local-override.conf` (an existing `zz-local.conf` there is used as it is) |
| `zz-local` | the unit that has a drop-in of that name | that drop-in |
| `./app.service` (an existing path) | that file and `app.service.d/*.conf` next to it | where the setting is (reload when it is in a systemd directory) |

```sh
$ confctl --systemd varnish mod Service.LimitNOFILE
# File: /usr/lib/systemd/system/varnish.service
#

131072
$ confctl --systemd varnish mod Service.LimitNOFILE 65536 -i
/etc/systemd/system/varnish.service.d/override.conf: updated
$ confctl --systemd varnish/zz-local set Service.ExecStart '/usr/sbin/varnishd -a :80 ...' -i
$ cat /etc/systemd/system/varnish.service.d/zz-local-override.conf
[Service]
ExecStart=
ExecStart=/usr/sbin/varnishd -a :80 ...
$ confctl --systemd zz-local mod Service.ExecStart     # the drop-in's name finds varnish
```

- Drop-ins are read from `/etc`, `/run` and `/usr/lib` (`UNIT.d/`, the
  type's `service.d/` and a template's `NAME@.service.d/`), in file-name
  order; a later one wins.
- A list setting (`ExecStart`, `ExecStartPre`, ..., `Listen*`) adds to the
  unit's values in a drop-in, so confctl writes the empty `ExecStart=` that
  clears them first. `--add` appends instead.
- `rm` removes from the drop-in only. A setting of the unit file itself is
  overridden by setting it, not removed. A drop-in left with no settings
  (only `[Section]` lines) is deleted; `undo` brings it back.
- `--if`, `--unless` and calculations (`'Service.TimeoutStartSec * 2'`) read
  the unit as it is used; `+=` is refused, since it would change the value
  where it is.
- `edit` runs `systemctl edit varnish` (`--drop-in=zz-local-override` for a
  named drop-in, with systemd 253 and later; before that confctl opens the
  file in the editor and reloads).
- A change restarts the unit when it is running (`--no-reload`: not):
  systemd applies a changed `ExecStart` (and most settings) only when the
  service starts. In a shadow tree, a unit or drop-in below `systemd/system/` is the
  systemd application's without a `# confctl: --systemd` line, and
  `shadow apply -i` restarts its unit.
- `SYSTEMD_UNIT_PATH` sets the unit directories (the first is written to),
  `CONFCTL_SYSTEMCTL` the systemctl command.

### Command lines: `ExecStart` and the other `Exec*` settings

The value of an `Exec*` setting is a command line. A path to a part of it
has up to three `[..]`: `NAME[LINE][ARG][VALUE]`.

```ini
[Service]
ExecStart=/usr/sbin/varnishd \
          -a :80 \
          -a localhost:8443,PROXY \
          -p feature=+http2 \
          -s malloc,256m
```

```sh
$ confctl --systemd varnish list Service.ExecStart
Service.ExecStart[0][0] = /usr/sbin/varnishd
Service.ExecStart[0][1] = -a :80
Service.ExecStart[0][2] = -a localhost:8443,PROXY
Service.ExecStart[0][3] = -p feature=+http2
Service.ExecStart[0][4] = -s malloc,256m
$ confctl --systemd varnish list 'Service.ExecStart[0][2]'
Service.ExecStart[0][2][0] = localhost:8443
Service.ExecStart[0][2][1] = PROXY
```

- **`[LINE]`** picks one line of the setting (`ExecStartPre` often has
  several).
  - Only the lines after the last empty `ExecStart=` count, as for systemd.
  - The empty line itself is not a line, so `[0]` is always the first
    command, with or without a drop-in that resets it.
  - A path keeps its meaning when a drop-in adds or clears lines.
- **`[ARG]`** picks one argument of that line:
  - `[0]` is the command, with its `-`, `@`, `:`, `+`, `!` prefixes.
  - Every further argument is an option with its value (`-a :80`,
    `--port 80`, `--port=80`), a flag (`-F`) or a plain word.
  - A word that starts with `-` takes the next word as its value, unless
    that word starts with `-` too. After `--`, every word stands alone.
  - confctl cannot know which options take a value, so a flag followed by a
    plain word (`echo -n text`) is read as one argument.
- **`[VALUE]`** picks one comma-separated piece of the argument's value:
  `Service.ExecStart[0][4][1]` is `256m`.
- Each `[..]` is one of:
  - an index (`-1` counts from the end)
  - a condition `[?EXPR]` (`@` is the line, argument or piece)
  - a value (`[-p feature=+http2]`)
- A value that starts with `-` and is no confctl option is taken as the
  VALUE (`mod 'Service.ExecStart[0][-1]' -F --add`). Use `--` in front of a
  value that is one of confctl's options (`-- -n`).

| Command | Effect |
|---------|--------|
| `mod 'Service.ExecStart[0][?@ =~ ^-a.*:80$]' '-a :8080'` | replace the argument the condition picks |
| `mod 'Service.ExecStart[0][?@ =~ ^-s][1]' 512m` | replace one comma-separated piece: `-s malloc,512m` |
| `mod 'Service.ExecStart[0][2][2]' HTTP` | `[count]` appends a piece: `-a localhost:8443,PROXY,HTTP` |
| `mod 'Service.ExecStart[0][5]' '-T localhost:6082'` | `[count]` appends an argument |
| `mod 'Service.ExecStart[0][1]' '-a :9090' --add` | insert right after argument 1 |
| `rm 'Service.ExecStart[0][?@ =~ feature=]'` | remove an argument with the separator in front of it |
| `mod 'Service.ExecStartPre[?@ =~ echo][1]' hello` | the line running `echo`, its argument 1 |
| `mod 'Service.ExecStartPre[2]' '/bin/true'` | `[count]` appends a line |
| `mod 'Service.ExecStart[0]' '/usr/bin/other -x'` | replace the whole first line |

- A condition that picks several lines or parts changes each of them only
  with `--all`.
- `rm` refuses `[0]`, the command, and the only piece of a value: remove
  the line or the argument instead.
- Line breaks (`\` at the end of a line) and indentation stay as they are.
  A new argument gets the same separator as the ones before it.
- With `--systemd UNIT`, the first change to a line, argument or piece
  copies the lines that count into the drop-in first, after the empty
  `ExecStart=`. The change is then made there, so the vendor unit stays
  untouched.

### The value of another setting: `@PATH`

`set PATH @OTHER` stores the value that OTHER has. In a unit, that is the
value that counts, and a part works too. `@main:OTHER` takes the value
from the main file alone (systemd: the unit, not the drop-ins):

```sh
$ confctl --systemd varnish mod Service.ExecStart @Service.ExecStart -i
$ confctl --systemd varnish mod Service.ExecReload @Service.ExecStart[0][0]
$ confctl --systemd varnish mod 'Service.ExecStart[0][1]' @main:Service.ExecStart[0][1]
```

A word after `@` that names nothing in the config stays a value of its own
(nginx `@fallback`, systemd `ExecStart=@/bin/x`). `--raw` always keeps the
text as given. A plain VALUE that is the path of a setting
(`Service.ExecStart`) is stored as text. confctl then adds a note that
`@Service.ExecStart` gives that setting's value.

## Includes and drop-in directories

Files a config pulls in are loaded with it, and confctl works on them as
one config. It knows which file each setting is in, reads the value that
counts, and writes changes to the file that holds the setting.

| Application | Include mechanism | Relative paths from |
|---|---|---|
| nginx | `include FILE\|GLOB;` anywhere | the `nginx.conf` directory |
| ssh, sshd | `Include FILE\|GLOB ...` | the main file's directory |
| MySQL / MariaDB | `!include FILE`, `!includedir DIR` (its `*.cnf` files) | the including file |
| git | `[include] path = FILE` (`[includeIf]` is not followed) | the including file |
| systemd | a unit name: its drop-ins in every unit directory ([systemd units](#systemd-units)); a unit file: `UNIT.d/*.conf` next to it | |
| PHP | `conf.d/*.ini` next to `php.ini` (`/etc/php.d/*.ini` for `/etc/php.ini`), as PHP scans them; their settings before any `[section]` count as `[PHP]` (`PHP.extension`) | |
| any format | `--include DIR\|GLOB` (repeatable), loaded after FILE | the main file's directory |
| MySQL, PHP without any include directive | every `*.cnf` (MySQL) / `*.ini` (PHP) in FILE's directory and below it | |

**Include directives come first.** Only when a main config has none at all
does confctl look for its other files in the directory of FILE (given after
`--<app>`, or the default file), recursively. Take `/etc/mysql/my.cnf`
without `!includedir`:
every `*.cnf` below `/etc/mysql` loads after it, in file-name order. There is
no option for it; it follows from FILE's path.

- Only a main config is searched from: a FILE named like one of the
  application's default files (`my.cnf`, `.my.cnf`, `php.ini`). Any other
  file is worked on alone, with its own includes:
  `confctl --mysql /etc/mysql/mariadb.conf.d/50-server.cnf get mysqldump`
  shows that file's `[mysqldump]` only, not one in `zz-local.cnf` next to
  it. To see what the server uses, give the main config
  (`confctl --mysql get mysqldump`), or add the neighbours with
  `--include '*.cnf'`.

- Only the application's own config files count: `*.cnf` for MySQL, `*.ini`
  for PHP. Hidden directories and backups are skipped, and the search goes at
  most 4 levels down.
- Nothing is searched in a shared directory: `/`, `/etc`, `/usr/local/etc`,
  `/opt`, `/srv`, `/var`, `/tmp`, `/home` or your home directory. So
  `~/.my.cnf` and `/etc/my.cnf` load no neighbours.
- No other format searches. An extension like `.conf` does not tell a pip
  file from an nginx file, and nginx, ssh, git and systemd files only count
  where a directive or drop-in directory puts them. A plugin turns the search
  on with its format's `scan_exts`.
- `--no-include` works on FILE alone.

- Files from a glob or a directory load in **file-name order**. Backup and
  package leftovers (`*~`, `*.bak`, `*.orig`, `*.swp`, `*.dpkg-*`, `*.rpmnew`,
  ...) are skipped, a file is loaded only once (include loops stop there),
  and missing files are ignored.
- **nginx** sees an included file where its `include` line is, so a server in
  `sites-enabled/` is `http.server[example.com]`, and a snippet included in a
  server belongs to that server.
- **INI formats and ssh** add an included file's sections to the top level, and
  sections of the same name are one section. Where a setting is defined more
  than once, the one in the **file loaded last** counts: FILE loads first,
  then the included files in the order they load (file-name order within a
  directory); within one file the later line counts. So a `[mysqld]` setting in
  `mariadb.conf.d/zz-local.cnf` counts over one in `my.cnf`, wherever the
  `!includedir` line is, and `set` changes it there. **ssh and sshd** are the exception:
  OpenSSH uses the **first** value it reads, so a drop-in included at the top of
  `sshd_config` wins over the main file.
- **Repeated values in one section** stay separate values: git multivars, ssh
  `IdentityFile`, and so on.

| Action | With includes |
|---|---|
| `get`, `test`, calculations | Use the value that counts |
| `list` | Shows the values that count; `--all` shows every definition |
| `--files` | Prefixes each value of `get` / `list` with its file |
| `set` | Changes the value that counts, in its file |
| `set` (new setting) | Goes into the section that counts (the last `[mysqld]`; ssh: the first), or into the nginx block's own file |
| `set` (new section) | Goes into FILE |
| `set 'key[?EXPR]'`, `set 'key[value]'` | Changes the definition that matches, in whichever file it is; when several files hold a match, the one loaded last, or each with `--all` |
| `rm` | Removes every definition in every file, so no older value comes back |
| `fmt` | Formats every loaded file (`--no-include`: FILE only) |

Only files that changed are shown in the diff or, with `-i`, written, and
each written one is reported.

```sh
$ confctl --mysql /etc/mysql/my.cnf get mysqld.port --files
conf.d/60-local.cnf: 3307

$ confctl --mysql /etc/mysql/my.cnf list --all --files
conf.d/50-server.cnf: mysqld.port = 3306
conf.d/50-server.cnf: mysqld.bind-address = 127.0.0.1
conf.d/60-local.cnf: mysqld.port = 3307

$ confctl --mysql /etc/mysql/my.cnf set mysqld.port 3310 -i
conf.d/60-local.cnf: updated

$ confctl --sshd get PasswordAuthentication --files     # Include sshd_config.d/*.conf at the top
sshd_config.d/50-cloud-init.conf: no

$ confctl --systemd app.service get Service.Restart --files
app.service.d/20-restart.conf: on-failure

$ confctl --nginx list --paths --files
nginx.conf: http
sites-enabled/a.example.com: http.server[a.example.com]
sites-enabled/b.example.com: http.server[b.example.com]

$ confctl --pip --include ~/.config/pip/pip.d get global.timeout
```

Files are shown relative to the current directory when they are below it.

## File structure is kept

Edits are lossless: anything not touched is written back byte for byte,
including comments, blank lines, indentation (tabs or spaces), quoting,
alignment, several statements on one line, CRLF line endings, a byte-order
mark and a missing final newline.

- A changed value keeps its line's indentation, separator style and inline
  comment: `user  nginx;   # run as` becomes `user  www-data;   # run as`.
- New settings copy the indentation and separator of the lines around them and
  go next to settings of the same name, or directly below a commented-out
  default such as `#Port 22` in `sshd_config`.
- New nginx blocks match the file's indentation and blank-line spacing.
- Removing a setting also removes its inline comment; removing a block also
  removes the comment lines directly above it (no blank line in between),
  unless `--keep-comments` is given.
- Writes are atomic, keep the file's permissions and follow symlinks to the
  real file. New ssh, npm and `~/.my.cnf` files are created with mode 600.

## Formatting

`confctl --<app> fmt` rewrites a config file in one consistent, readable style.
Every setting and comment stays, in the same order; only the layout changes.

| Rule | Example |
|------|---------|
| One statement per line | `listen 80;  listen [::]:80;` becomes two lines |
| Settings that stick together (no blank line or block between them) have their values aligned one space after the longest name of the group; commented-out settings belong to the group | see the example below |
| A setting standing alone gets exactly one space between name and value | `root      /spool/www;` → `root /spool/www;` |
| Spacing inside a value is kept as written | `access_log /var/log/x.log  main;` |
| Indentation per nesting level (`--indent N` or `--indent tab`, default 4 spaces, git a tab) | git keys and ssh `Host` settings are indented; plain INI and systemd keys are not, since indentation means something there |
| Comments have exactly one space after the marker, commented-out settings too | `#main site` → `# main site`, `#autoindex on;` → `# autoindex on;`, `#Port 22` → `# Port 22`; rulers like `########` stay |
| Commented-out settings are still recognized as settings, with or without the space | they stay in their group and their values line up with it; the `# ` counts as part of the name |
| Inline comments sit one space after the value | `user nginx;   #run as` → `user nginx; # run as` |
| At most one blank line in a row, none at the start or end of a block | |
| One blank line around every block or section | prose comment lines directly above a block stay attached to it |
| One blank line above every run of comment lines | also right after a `[section]` or `Host` line, but not right after `{`; commented-out settings stay in their group |
| One-line blocks are opened up | `location /old { return 301 /; }` becomes three lines |
| Separators follow the format's convention | `key = value` (INI, git), `Key=Value` (systemd), `Key value` (ssh) |
| Exactly one newline at the end of the file | CRLF line endings and a byte-order mark are kept |

Before anything is written, the formatted text is parsed again and must hold
exactly the same settings (paths and values, in order) and the same comments;
otherwise confctl refuses to write.

`fmt PATH` (nginx) touches only the blocks PATH names: each is indented by
its nesting, as `set --text` puts a block in, and nothing else changes:
not the spacing of values, not comments, not the rest of the file. It
repairs a block indented with a mix of tabs and spaces:
`confctl --nginx fmt 'http.server[example.com]' -i`.

```sh
confctl --nginx fmt                           # show the changes as a diff
confctl --nginx fmt -i                        # rewrite the file
confctl --ssh   fmt -i --no-align --indent tab   # one space everywhere, tab indentation
confctl --nginx fmt --check                   # CI: exit 1 if not formatted
confctl --git   set user.name Ada --fmt -i    # change a value, then format the file
```

Alignment example: the first three lines stick together and line up after
the longest name (`# autoindex`, the `# ` counts); `root` and `access_log` below
stand alone and get one space each.

```nginx
root        /spool/www;
# autoindex on;
access_log  /var/log/nginx-download.access_log  download;

root /spool/www;

access_log /var/log/nginx-download.access_log  download;
```

For `key = value` formats the `=` signs line up the same way; systemd's
`Key=Value` style is never padded. `--no-align` puts exactly one space after
every name. Multi-line values keep
their line breaks: nginx directives spread over several lines and INI
continuation lines are re-indented one level, and backslash continuations in
git and systemd files are kept exactly as written.

## Tests

```sh
python3 -m unittest discover tests
```

- The unit tests run `bin/confctl` on the sample files in `tests/data/`
  (every built-in application) and load example plugins from a temporary
  directory. Tests that need root (keeping another user's ownership) are
  skipped otherwise.
- The golden run (`tests/test_golden.py`) runs some 4,000 read-only commands
  (`list`, `fmt`, `get`, `rm`, `show`, `set`, `test`, never `-i`) over the
  files in `tests/golden/fixtures/` and compares everything they print, and
  their exit codes, with `tests/golden/expected.txt`. After a change that is
  meant to change output, look at the diff and accept it:

  ```sh
  python3 tests/golden/run.py            # the diff, if any
  python3 tests/golden/run.py --update   # accept it
  ```

- GitHub Actions (`.github/workflows/test.yml`) runs pyflakes, the unit tests
  and the golden run on Python 3.8 to 3.13 for every push and pull request.

## Limitations

- **JSON** has no comments to keep. Key order, indent width and the layout of
  each object and array are kept: `"dns": ["192.0.2.53"]` stays on one line
  when a value is added to it, and new objects and arrays get the file's
  indentation. The spacing inside a line is normalized (`[1,2]` becomes
  `[1, 2]`). JSON with comments (JSONC, as in VS Code settings) cannot be
  read.
- **Inline comments**: git treats ` #` and ` ;` as the start of a comment and
  ssh treats ` #`. Generic INI and systemd files have no inline comments, so
  their values are never cut short.
- A commented-out setting directly above a block counts as that block's
  comment and is removed with it; use `--keep-comments` when that matters.
- nginx blocks containing Lua code (`*_by_lua_block`) are not supported.
- **YAML** is read as config files use it (`elasticsearch.yml`): mappings,
  lists of plain values, comments. Lists of mappings (`- name: x`), anchors
  and aliases (`&a`, `*a`, `<<`), several documents in one file and keys
  continued over several lines are refused with the line number.
- TOML, XML and Apache httpd files are not supported yet.
- `-i` checks a change with the application's own program only for
  nginx, sshd, ssh, haproxy, varnish, php, git and docker (see
  [The application's own check](#the-applications-own-check-nginx--t-sshd--t-)).
