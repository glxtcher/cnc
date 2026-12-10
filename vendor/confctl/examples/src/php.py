TITLE = "php: php.ini and its conf.d"

INTRO = """
`confctl --php` reads a `php.ini` and then the `*.ini` files PHP scans after
it: `conf.d/` next to it on Debian (`/etc/php/8.3/fpm/conf.d`), `/etc/php.d`
on Red Hat. The last value counts, as in PHP. Paths are `section.key`:
`PHP.memory_limit`, `Date.date.timezone`. Dots inside a key need no escaping.
Settings in a conf.d file without a section header count as `[PHP]`.
"""

DEFAULTS = {"php": "/etc/php/8.3/fpm/php.ini"}

FILES = {
    "/etc/php/8.3/fpm/php.ini": """\
[PHP]
; Resource limits
memory_limit = 128M
max_execution_time = 30
upload_max_filesize = 2M
post_max_size = 8M

; Errors
display_errors = On
log_errors = On
error_reporting = E_ALL
track_errors = Off

expose_php = On
allow_url_include = Off

[Date]
;date.timezone =

[Session]
session.cookie_secure =
session.cookie_httponly = 1
session.gc_maxlifetime = 1440

[mail function]
mail.add_x_header = Off
""",
    "/etc/php/8.3/fpm/conf.d/10-opcache.ini": """\
; configuration for php opcache module
zend_extension=opcache.so
opcache.enable=1
opcache.memory_consumption=128
opcache.max_accelerated_files=10000
""",
    "/etc/php/8.3/fpm/conf.d/20-extensions.ini": """\
extension=intl.so
extension=mbstring.so
extension=redis.so
""",
    "/etc/php/8.3/fpm/conf.d/99-shop.ini": """\
; the shop needs more memory and bigger uploads
memory_limit = 512M
upload_max_filesize = 16M
""",
    "/etc/php/8.3/cli/php.ini": """\
[PHP]
memory_limit = -1
max_execution_time = 0
display_errors = Off
log_errors = On
error_reporting = E_ALL
expose_php = On
""",
}

LEVELS = [
    ("Reading", """
Which value does PHP use, and which file sets it?
""", [
        {"title": "The value that counts, and what it overrides",
         "cmd": "confctl --php get PHP.memory_limit",
         "why": ["`99-shop.ini` is scanned last, so its `512M` counts.",
                 "`overridden:` lists the values it replaces: the `128M` of php.ini."]},
        {"title": "Every extension, from every file",
         "cmd": "confctl --php list --files PHP.extension",
         "why": ["`extension` is repeated by design, one line per module. `list` numbers "
                 "the lines."]},
        {"title": "A key with dots, in a section with a space",
         "cmd": "confctl --php get -q 'mail function.mail.add_x_header'",
         "why": ["The section is `mail function`, the key `mail.add_x_header`. confctl "
                 "finds where the section name ends by looking at the file."]},
        {"title": "All OPcache settings, with their file",
         "cmd": "confctl --php list PHP --files | grep opcache",
         "why": ["`list` prints one line per setting, made for `grep`.",
                 "The settings come from `10-opcache.ini`, which has no section header: "
                 "they count as `[PHP]`, as PHP reads them."]},
    ]),
    ("Changing", """
Upload limits that fit together, a timezone that was commented out, and a
memory limit from the machine.
""", [
        {"title": "Set a commented-out default",
         "cmd": "confctl --php set Date.date.timezone Europe/Berlin -i",
         "why": ["php.ini has `;date.timezone =`. The new line goes right below it, where "
                 "a reader looks for it."]},
        {"title": "Bigger uploads, and a POST size that fits",
         "cmd": "confctl --php set PHP.post_max_size '(PHP.upload_max_filesize *= 4) + 8M' -i",
         "why": ["`*=` raises `upload_max_filesize` from 16M to 64M, in `99-shop.ini` where "
                 "that value counts.",
                 "`post_max_size` must hold a whole upload plus the other form fields: "
                 "the new upload size plus 8M."]},
        {"title": "A memory limit from the installed memory",
         "cmd": "confctl --php set PHP.memory_limit 'sys:mem.installed / 32 + 0M' --if 'sys:mem.installed >= 8G' -i",
         "why": ["A fact is a number of bytes; `+ 0M` writes the result in megabytes.",
                 "16 GiB / 32 = `512M`, the value it already has: nothing changes, and "
                 "nothing is written. On a machine with 32 GiB the same command writes "
                 "`1024M`."]},
        {"title": "A switch from a test",
         "cmd": "confctl --php set PHP.display_errors Off --if 'PHP.display_errors is true' -i",
         "why": ["`is true` accepts `On`, `1`, `yes` and `true`, as PHP does."]},
        {"title": "One more extension",
         "cmd": "confctl --php set PHP.extension apcu.so --add -i",
         "why": ["`--add` adds a line instead of replacing the last one. It goes next to "
                 "the other `extension` lines, in `20-extensions.ini`."]},
    ]),
    ("Analysing", """
What PHP will do differently from what the file seems to say.
""", [
        {"title": "Findings, by kind",
         "cmd": "confctl --php lint",
         "rc": 1,
         "why": ["`deprecated`: `track_errors` is gone since PHP 8.0.",
                 "`overridden`: `memory_limit` and `upload_max_filesize` in php.ini have no "
                 "effect; `99-shop.ini` sets them later.",
                 "`advice`: `expose_php = On` puts the PHP version into every response.",
                 "The many `extension` lines are fine: they are meant to repeat."]},
        {"title": "How do the web and the command-line PHP differ?",
         "cmd": "confctl --php diff /etc/php/8.3/cli/php.ini PHP",
         "rc": 1,
         "why": ["The cli php.ini is loaded with its own `conf.d`; here it has none, so "
                 "every module setting is missing there.",
                 "`~` changed, `-` only the fpm config has it, `+` only the cli one."]},
        {"title": "...only the values both set differently",
         "cmd": "confctl --php diff /etc/php/8.3/cli/php.ini PHP -o json | jq -r '.differences[] | select(.change == \"changed\") | \"\\(.path): \\(.old) (fpm) vs \\(.new) (cli)\"'",
         "why": ["`-o json` gives each difference with `change`, `path`, `old` and `new`; "
                 "`jq` keeps the changed ones.",
                 "`diff` still exits 1 for differences; a script sees that with "
                 "`set -o pipefail`."]},
        {"title": "Why does this path find that? `explain`",
         "cmd": "confctl --php explain 'PHP.opcache.memory_consumption'",
         "why": ["`explain` shows how the path is read: the section, the key with its "
                 "dots, and which file the value comes from."]},
        {"title": "What PHP itself reads: `--effective`",
         "cmd": "confctl --php --effective get PHP.opcache.jit_buffer_size",
         "out": "# File: php -c /etc/php/8.3/fpm/php.ini -i\n#\n\n0",
         "why": ["`--effective` runs `php -i` and reads its answer, built-in defaults "
                 "included.",
                 "This output is from a host with PHP; PHP is not installed where these "
                 "pages are built."]},
    ]),
    ("Automating", """
A production profile as one batch, and a change taken back.
""", [
        {"title": "Production settings, all or nothing",
         "cmd": """confctl --php batch -i --changed-exit 10 <<'EOF'
set PHP.expose_php Off
set PHP.display_errors Off --if 'PHP.display_errors is true'
set Session.session.cookie_secure 1
set 'PHP.max_execution_time *= 2'
rm PHP.track_errors
EOF
echo "exit $?"
""",
         "why": ["Each line is a confctl command without `confctl --php`; options such as "
                 "`--if` work per line.",
                 "`set 'PHP.max_execution_time *= 2'` updates in place: 30 → 60.",
                 "Exit 10: something changed, so php-fpm needs a reload."]},
        {"title": "Is the file in confctl's own style?",
         "cmd": "confctl --php fmt --check --no-include",
         "rc": 1,
         "why": ["`fmt --check` writes nothing and exits 1 when `fmt` would change the "
                 "file: a check for CI.",
                 "`--no-include` looks at php.ini alone, not at the conf.d files."]},
        {"title": "The history of one setting",
         "cmd": "confctl --php history PHP.max_execution_time",
         "why": ["Each change of the setting, with old and new value."]},
        {"title": "Undo the whole batch",
         "cmd": "confctl --php undo -i",
         "why": ["`undo` without PATH takes back the newest change as a whole: the batch, "
                 "in every file it changed.",
                 "It refuses when a file was changed since by anything else."]},
    ]),
]
