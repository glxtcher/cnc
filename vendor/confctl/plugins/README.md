# Plugins

Every application confctl knows (`--nginx`, `--ssh`, `--mysql`, ...) is a
plugin: a directory named after the application, holding an `__init__.py`
with a `register(confctl)` function. The engine in `confctl/` knows no
application. Adding an application never needs a change there.

```
plugins/
  nginx/__init__.py      registers the app and the "nginx" format
  nginx/format.py        the Nginx format: parser, renderer, formatter
  sshd/__init__.py       an app only: default file, format "ssh", file mode
  gitlab/format.py       the Ruby format of gitlab.rb (a Format of its own)
```

## Where plugins are loaded from

In this order:

1. `plugins/` next to the `confctl/` package (the built-in ones)
2. `/etc/confctl/plugins/`
3. `~/.config/confctl/plugins/` (`$XDG_CONFIG_HOME/confctl/plugins/`)
4. every directory in `$CONFCTL_PLUGIN_PATH`, separated by `:`

What happens when plugins collide or fail:
- A plugin that registers an application or format name that is already
  taken replaces the earlier one. That way a local `nginx/` can override the
  built-in plugin.
- `confctl apps` shows the directory of every plugin that is not built in.
- A plugin is left out, with a warning on stderr, when:
  - its import or `register()` raises
  - it asks for a newer plugin API
  - anyone may write to one of its files
  - its application name is a confctl option (`--file`, `--all`, ...)

  The other plugins still load.

## A new application on an existing format

```python
# plugins/grafana/__init__.py
from confctl.api import App

def register(confctl):
    confctl.add_app(App(
        name="grafana",                     # --grafana (default: the directory name)
        description="Grafana server",       # --help and `confctl apps`
        files=["/etc/grafana/grafana.ini"], # default files, first that exists
        format="ini",                       # a registered format name, or a Format
        private=False,                      # True: create new files with mode 600
    ))
```

### `App` settings

| Setting | Meaning |
|---------|---------|
| `name` | The option: `--name`. Lower case, digits and `-`. Default: the directory name |
| `description` | One line for `--help` and `confctl apps` |
| `files` | Default files. `~` is expanded. The first that exists is used; when none exists, `set` creates the first. A glob (`/etc/php/*/fpm/php.ini`) gives its matches with the highest version first |
| `format` | The name of a registered format (`ini`, `json`, or one a plugin adds) or a `Format` instance |
| `private` | Create a new file with mode 600 instead of 644 |
| `argument` | What `--name` takes, for `--help` and `confctl apps` (default `FILE`; systemd: `UNIT[/DROPIN] or FILE`) |
| `validate` | The application's own check of its config, run before and after `-i` writes: argv with `{file}` for the main file, e.g. `["nginx", "-t", "-q", "-c", "{file}"]`. It fails when it exits non-zero. No check when the program is not installed |
| `validate_error` | A regex: the check also fails when its output matches it (php exits 0 on a syntax error) |
| `lint_rules` | For `lint`: `(kind, name, regex, message)` tuples, kind `insecure`, `deprecated` or `advice`; a setting of that name (any depth, `-` and `_` alike, case ignored; a name with dots is the end of the path: `xpack.security.enabled`; `*` first: the end of the name, `*:_authtoken`) whose value the regex finds, or any value with `None`. A `Format` may have `lint_rules` too, for every app in it (the ssh format: weak ciphers) |
| `repeatable` | For `lint`: the names that may be given more than once in one block; any other repeated name is reported. `None` (the default): not checked |
| `units` | systemd units that serve the config: a write with `-i` (unless `--no-reload`) runs `systemctl reload` on the active ones after it changed the config, or `systemctl restart` (see `restart`), e.g. `("ssh", "sshd")` |
| `restart` | fnmatch patterns of setting paths whose change needs a restart, not a reload: `("*",)` for docker. `()`: a reload applies every change (nginx, sshd). `None` (the default): a setting named like a port (`port`, `listen`, `bind`, `address`) or a value with `:PORT` |
| `reloadable` | patterns `restart` leaves out: what docker takes on a reload (`debug`, `labels`, ...) |
| `reload` | argv a write with `-i` (unless `--no-reload`) runs instead of reloading units, after it changed the config: `["gitlab-ctl", "reconfigure"]`. Nothing when the program is not installed |
| `effective` | For `--effective`: argv with `{file}` of a command that prints how the application reads the config, its defaults included, e.g. `["sshd", "-T", "-f", "{file}"]` |

Subclass `App` to compute things:
- `default_file()`: the file to use when `--<app>` is given no FILE
- `is_private(path)`: mysql makes only files below `$HOME` private
- `present()`: is the application's config on this machine? TAB offers
  only those `--NAME`. Default: a default file exists, or the directory one
  goes in, unless that directory is shared (`/etc`, `~`, `~/.config`).
  systemd: a unit directory exists
- `layout(spec)`: read and write the config another way than "a file and
  its includes": return a `Layout(read, write, edit)`, where `read` lists the
  files in the order they apply, `write` is the one file changes go to and
  `edit` the command for the edit action (or a function returning it).
  systemd uses it for its units and override drop-ins
- `override_steps(path, value, add, here, elsewhere)`: how a value is
  written into a Layout's write file (systemd: `ExecStart=` first). `here`
  holds every definition the write file has for `path`, an empty
  `ExecStart=` too. When the path picks a part of a command line that the
  write file does not have yet, confctl first copies the lines that count,
  with steps from this hook
- `owns(path)`: is a real file this application's though no default file
  names it? `shadow apply` asks for a shadow file without a
  `# confctl: --NAME` line (systemd: a unit or drop-in in a unit directory)
- `after_write(paths)`: after files were written, edited or removed; return
  an error message or None (systemd: `systemctl daemon-reload`)
- `remove_when_empty(path, text)`: True to delete `path` instead of writing
  `text`, which a change left without settings (systemd: a drop-in with only
  section headers left)
- `file_names(fmt)`: FILE names to complete after `--NAME`
- `validator(main)`: the check for a change to the config whose main file is
  `main`, as a `confctl.api.Check(argv, error)` or
  `Check(func=lambda: (ok, output), label="...")`, or None. The default
  builds it from `validate`
- `effective_text(output)`: turn the output of `effective` into a config in
  the app's format (php: `php -i` lines into a `[PHP]` section; mysql: the
  variable table of `mysqld --verbose --help` into `[mysqld]`). Default: the
  output as it is (`sshd -T` prints valid sshd_config lines)
- `effective_view(main)`: `(label, text)` for `--effective`; override it for
  a view that is not one command
- `is_main(path)`: is FILE the main config, whose directory is loaded when
  it has no include directive (`scan_exts`)? Default: its name is the name
  of one of `files` (`my.cnf`, `php.ini`)

## Formats

`confctl.api` offers five generic formats to configure or subclass:
- **`Ini`**: git config, systemd, my.cnf, php.ini, pip and npm all build on it.
- **`Json`**
- **`Yaml`**: the config subset of YAML (mappings, scalars, lists of
  scalars, block scalars, comments), edited in place. elasticsearch and
  opensearch use it as is (`format="yaml"`).
- **`Toml`**: TOML tables, keys and arrays, edited in place (`--toml FILE`).
- **`Directives`**: `keyword arguments` lines, optionally grouped into
  sections that start with a keyword and run to the next one. redis and
  haproxy configure it.

`Directives(...)` options:

| Option | Meaning |
|--------|---------|
| `sections` | Keywords that start a section (haproxy: `global`, `backend`, ...). None: every line is a top-level setting (redis) |
| `include` | The keyword that includes files (redis: `"include"`) |
| `ci` | Keywords are case-insensitive (default `True`) |
| `scan_exts` | As the `scan_exts` hook below |

A format can also build on another plugin's format at register time:
varnish takes `type(confctl.formats["nginx"])` and adds VCL's comments,
strings and `.attr = value;` lines (`plugins/varnish/__init__.py`).

Register a format to make it available to applications. A format whose
name no application has also becomes an option of its own, `--NAME FILE`
(as `--ini`, `--yaml`):

```python
from confctl.api import App, Ini

class MySQL(Ini):
    def include_targets(self, parent, node):           # !include FILE / !includedir DIR
        ...

def register(confctl):
    confctl.add_format("mysql", MySQL(indent_cont=True))
    confctl.add_app(App(name="mysql", format="mysql", files=["/etc/mysql/my.cnf"]))
```

`Ini(...)` options:

| Option | Meaning |
|--------|---------|
| `indent`, `sep` | Indentation and `key = value` separator of new lines |
| `subsections` | git: `[remote "origin"]`, `remote.origin.url` |
| `root_entries` | Settings may stand before the first `[section]` |
| `comments` | Characters that start an inline comment after a value |
| `quotes` | Values may be `"quoted"`; `get` shows them unquoted |
| `indent_cont` | A deeper-indented line continues the value |
| `fmt_indent` | `fmt` indents the settings inside a section |
| `fmt_unit` | `fmt`: one level of indentation when `--indent` is not given (default 4 spaces; git: a tab) |

### A format of your own

Subclass:
- `LineFormat` for one setting per line (as ssh does)
- `Format` for anything else (as nginx does)

`parse(text)` must return a tree of `Node`s, and `render(root)` must turn it
back into text. Keep each line's original text in `node.raw`: then an
untouched file renders byte for byte, and only changed nodes (`raw = None`)
are written anew. `LineFormat.entry_line(line, regex)` splits a line into
name, separator, value and inline comment for you. See
`plugins/ssh/format.py` and `plugins/nginx/format.py`.

These hooks have defaults; override what your format does differently:

| Hook | Default | Used for |
|------|---------|----------|
| `ci` | `True` | Names are case-insensitive |
| `keywords` | `None` | The names the application knows, lower case (a set). `set` warns on a new name that is none of them, and `--strict` refuses it; ssh lists the OpenSSH keywords |
| `parts` | `True` | `name[N]` addresses a part of a value |
| `merges`, `lift`, `first_wins` | `False` | Same-named sections are one; included files sit at the top level; the first value counts (ssh) |
| `flat` | `False` (`LineFormat`: `True`) | Sections do not nest, and comments above a section sit at the end of the previous one |
| `root_entries`, `blank_before_section` | `True` | Settings outside any section; empty line before new sections |
| `include_targets(parent, node)` | `None` | `[(pattern, extensions or None)]` when `node` includes files |
| `inc_base` | `"file"` | Relative include paths start at the including file, or `"main"`: the main file's directory |
| `dropins(path)` | `[]` | Files loaded after the main file (systemd `unit.d/*.conf`, php `conf.d/*.ini`) |
| `scan_exts` | `()` | When the config has no include directive, load the files with these extensions from the main file's directory tree (mysql: `(".cnf",)`). Only for extensions that are unambiguous for the application |
| `resets(name)` | `False` | A list setting: its definitions add up in load order and an empty one clears what came before (systemd `Exec*`, `Listen*`). `get`, `list` and `set` see only the lines after the last empty one |
| `command(name)` | `False` | The value is a command line, indexed by line, argument and value: `name[LINE][ARG][VALUE]` (systemd `Exec*`) |
| `normalize(segs, base)` | unchanged | Rewrite a parsed PATH (git: `remote.origin.url`) |
| `matches(node, sel)`, `sel_key(node)`, `sel_keys(node)` | block argument / value | What `name[sel]` matches and how blocks are named in printed paths (nginx: `server_name`) |
| `display(node)`, `encode(value)` | as written | Value shown by `get`; value as written into the file |
| `encode_setting(name, value)` | `encode(value)` | When the quoting depends on the setting (VCL: `.host = "x"` but `.timeout = 5s`) |
| `path_name(name)` | dots escaped | A key name in printed paths; YAML prints `cluster.name` because `normalize` reads it back |
| `block_nodes(text)`, `place_block(root, parent, pos, nodes, old)` | `None` / error | `set PATH TEXT --text` and shadow apply: TEXT parsed into nodes that keep their layout, and put at `pos` indented for that place (`old`: the block they replace). nginx implements them |
| `encode_for(node, value)` | `encode_setting(name, value)` | The value as written in place of `node`'s (TOML: a string stays a string) |
| `literal(node)`, `literal_key(text)` | `None` | The value in the file's own syntax (`'8080'` stays a string), which the shadow tree copies with `set --literal`; and a form two equal literals share (`'UTC'`, `"UTC"`), which it compares. gitlab.rb and TOML implement them (`literal_key()` from `confctl.api` does it for code with quoted strings) |
| `whole_value(node)` | `False` | The value has no parts: `name[N]` is refused (TOML inline tables, gitlab.rb hashes) |
| `literal(node)` | `None` | The value as `set --raw` writes it back unchanged, for the shadow tree, which copies settings this way (gitlab.rb: `'8080'` stays a string) |
| `unique_keys`, `append_item(node, value)` | `False` / error | A key occurs once per block (YAML); `set --add` calls `append_item` to extend its list |
| `new_entry(...)`, `new_section(...)`, `style_new(...)` | plain nodes | Create settings and blocks that look like their neighbours |
| `commented_setting(raw, known)` | `None` | Recognise `# key value` as a commented-out setting (for placing new settings and for `fmt`) |
| `reformat(root, unit, align)` | line formatter | The `fmt` action. `LineFormat` gets `fmt_header(node)` and `fmt_empty_sep` |

Everything a plugin may use is in `confctl.api`. Those names stay stable
within a plugin API version. A plugin can declare the version it needs with
`CONFCTL_API = 1`; a confctl that is too old then leaves it out with a
warning, rather than failing later. Everything outside `confctl.api` is
internal and may change.

Within its directory, a plugin imports its own modules relatively
(`from .format import Nginx`). It uses another plugin's format by name
(`format="ssh"`), not by importing it.
