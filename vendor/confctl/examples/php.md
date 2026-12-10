# php: php.ini and its conf.d

`confctl --php` reads a `php.ini` and then the `*.ini` files PHP scans after
it: `conf.d/` next to it on Debian (`/etc/php/8.3/fpm/conf.d`), `/etc/php.d`
on Red Hat. The last value counts, as in PHP. Paths are `section.key`:
`PHP.memory_limit`, `Date.date.timezone`. Dots inside a key need no escaping.
Settings in a conf.d file without a section header count as `[PHP]`.

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Changing](#level-2-changing)
3. [Analysing](#level-3-analysing)
4. [Automating](#level-4-automating)

## The config these examples start from

The files are in [configs/php/](configs/php/); here they are where the application keeps them.

<details><summary><code>/etc/php/8.3/fpm/php.ini</code></summary>

```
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
```

</details>

<details><summary><code>/etc/php/8.3/fpm/conf.d/10-opcache.ini</code></summary>

```
; configuration for php opcache module
zend_extension=opcache.so
opcache.enable=1
opcache.memory_consumption=128
opcache.max_accelerated_files=10000
```

</details>

<details><summary><code>/etc/php/8.3/fpm/conf.d/20-extensions.ini</code></summary>

```
extension=intl.so
extension=mbstring.so
extension=redis.so
```

</details>

<details><summary><code>/etc/php/8.3/fpm/conf.d/99-shop.ini</code></summary>

```
; the shop needs more memory and bigger uploads
memory_limit = 512M
upload_max_filesize = 16M
```

</details>

<details><summary><code>/etc/php/8.3/cli/php.ini</code></summary>

```
[PHP]
memory_limit = -1
max_execution_time = 0
display_errors = Off
log_errors = On
error_reporting = E_ALL
expose_php = On
```

</details>

## Level 1: Reading

Which value does PHP use, and which file sets it?

### 1.1 The value that counts, and what it overrides

```console
$ confctl --php get PHP.memory_limit
# File: /etc/php/8.3/fpm/conf.d/99-shop.ini
#

512M
#
# overridden:
#   main:PHP.memory_limit = 128M
```

- `99-shop.ini` is scanned last, so its `512M` counts.
- `overridden:` lists the values it replaces: the `128M` of php.ini.

### 1.2 Every extension, from every file

```console
$ confctl --php list --files PHP.extension
/etc/php/8.3/fpm/conf.d/20-extensions.ini: PHP.extension[0] = intl.so
/etc/php/8.3/fpm/conf.d/20-extensions.ini: PHP.extension[1] = mbstring.so
/etc/php/8.3/fpm/conf.d/20-extensions.ini: PHP.extension[2] = redis.so
```

- `extension` is repeated by design, one line per module. `list` numbers the lines.

### 1.3 A key with dots, in a section with a space

```console
$ confctl --php get -q 'mail function.mail.add_x_header'
Off
```

- The section is `mail function`, the key `mail.add_x_header`. confctl finds where the section name ends by looking at the file.

### 1.4 All OPcache settings, with their file

```console
$ confctl --php list PHP --files | grep opcache
/etc/php/8.3/fpm/conf.d/10-opcache.ini: PHP.zend_extension = opcache.so
/etc/php/8.3/fpm/conf.d/10-opcache.ini: PHP.opcache\.enable = 1
/etc/php/8.3/fpm/conf.d/10-opcache.ini: PHP.opcache\.memory_consumption = 128
/etc/php/8.3/fpm/conf.d/10-opcache.ini: PHP.opcache\.max_accelerated_files = 10000
```

- `list` prints one line per setting, made for `grep`.
- The settings come from `10-opcache.ini`, which has no section header: they count as `[PHP]`, as PHP reads them.

## Level 2: Changing

Upload limits that fit together, a timezone that was commented out, and a
memory limit from the machine.

### 2.1 Set a commented-out default

```console
$ confctl --php set Date.date.timezone Europe/Berlin -i
/etc/php/8.3/fpm/php.ini: updated
```

- php.ini has `;date.timezone =`. The new line goes right below it, where a reader looks for it.

### 2.2 Bigger uploads, and a POST size that fits

```console
$ confctl --php set PHP.post_max_size '(PHP.upload_max_filesize *= 4) + 8M' -i
PHP.upload_max_filesize = 64M
PHP.post_max_size = 72M
/etc/php/8.3/fpm/php.ini: updated
/etc/php/8.3/fpm/conf.d/99-shop.ini: updated
```

- `*=` raises `upload_max_filesize` from 16M to 64M, in `99-shop.ini` where that value counts.
- `post_max_size` must hold a whole upload plus the other form fields: the new upload size plus 8M.

### 2.3 A memory limit from the installed memory

```console
$ confctl --php set PHP.memory_limit 'sys:mem.installed / 32 + 0M' --if 'sys:mem.installed >= 8G' -i
/etc/php/8.3/fpm/php.ini: no change
```

- A fact is a number of bytes; `+ 0M` writes the result in megabytes.
- 16 GiB / 32 = `512M`, the value it already has: nothing changes, and nothing is written. On a machine with 32 GiB the same command writes `1024M`.

### 2.4 A switch from a test

```console
$ confctl --php set PHP.display_errors Off --if 'PHP.display_errors is true' -i
/etc/php/8.3/fpm/php.ini: updated
```

- `is true` accepts `On`, `1`, `yes` and `true`, as PHP does.

### 2.5 One more extension

```console
$ confctl --php set PHP.extension apcu.so --add -i
/etc/php/8.3/fpm/conf.d/20-extensions.ini: updated
```

- `--add` adds a line instead of replacing the last one. It goes next to the other `extension` lines, in `20-extensions.ini`.

## Level 3: Analysing

What PHP will do differently from what the file seems to say.

### 3.1 Findings, by kind

```console
$ confctl --php lint
/etc/php/8.3/fpm/php.ini:12: deprecated: PHP.track_errors = Off: removed in PHP 8.0: error_get_last()
/etc/php/8.3/fpm/php.ini:3: overridden: PHP.memory_limit = 128M: has no effect: PHP.memory_limit = 512M at /etc/php/8.3/fpm/conf.d/99-shop.ini:2 counts
/etc/php/8.3/fpm/php.ini:5: overridden: PHP.upload_max_filesize = 2M: has no effect: PHP.upload_max_filesize = 64M at /etc/php/8.3/fpm/conf.d/99-shop.ini:3 counts
/etc/php/8.3/fpm/php.ini:14: advice: PHP.expose_php = On: the PHP version is in every response (X-Powered-By): Off
(exit 1)
```

- `deprecated`: `track_errors` is gone since PHP 8.0.
- `overridden`: `memory_limit` and `upload_max_filesize` in php.ini have no effect; `99-shop.ini` sets them later.
- `advice`: `expose_php = On` puts the PHP version into every response.
- The many `extension` lines are fine: they are meant to repeat.

### 3.2 How do the web and the command-line PHP differ?

```console
$ confctl --php diff /etc/php/8.3/cli/php.ini PHP
--- /etc/php/8.3/fpm/php.ini
+++ /etc/php/8.3/cli/php.ini
~ PHP.max_execution_time = 30 -> 0
- PHP.post_max_size = 72M
- PHP.track_errors = Off
- PHP.allow_url_include = Off
- PHP.zend_extension = opcache.so
- PHP.opcache\.enable = 1
- PHP.opcache\.memory_consumption = 128
- PHP.opcache\.max_accelerated_files = 10000
- PHP.extension = intl.so
- PHP.extension = mbstring.so
- PHP.extension = redis.so
- PHP.extension = apcu.so
~ PHP.memory_limit = 512M -> -1
- PHP.upload_max_filesize = 64M
(exit 1)
```

- The cli php.ini is loaded with its own `conf.d`; here it has none, so every module setting is missing there.
- `~` changed, `-` only the fpm config has it, `+` only the cli one.

### 3.3 ...only the values both set differently

```console
$ confctl --php diff /etc/php/8.3/cli/php.ini PHP -o json | jq -r '.differences[] | select(.change == "changed") | "\(.path): \(.old) (fpm) vs \(.new) (cli)"'
PHP.max_execution_time: 30 (fpm) vs 0 (cli)
PHP.memory_limit: 512M (fpm) vs -1 (cli)
```

- `-o json` gives each difference with `change`, `path`, `old` and `new`; `jq` keeps the changed ones.
- `diff` still exits 1 for differences; a script sees that with `set -o pipefail`.

### 3.4 Why does this path find that? `explain`

```console
$ confctl --php explain 'PHP.opcache.memory_consumption'
files read: /etc/php/8.3/fpm/php.ini, /etc/php/8.3/fpm/conf.d/10-opcache.ini, /etc/php/8.3/fpm/conf.d/20-extensions.ini, /etc/php/8.3/fpm/conf.d/99-shop.ini
path: PHP.opcache.memory_consumption
1. PHP
   the 'PHP' blocks at the top: every one
   -> 4 matches:
      PHP  (/etc/php/8.3/fpm/php.ini:1)
      PHP  (/etc/php/8.3/fpm/conf.d/10-opcache.ini)
      PHP  (/etc/php/8.3/fpm/conf.d/20-extensions.ini)
      PHP  (/etc/php/8.3/fpm/conf.d/99-shop.ini)
2. opcache.memory_consumption
   the 'opcache.memory_consumption' settings or blocks in each of them: every one
   -> 1 match:
      PHP.opcache\.memory_consumption  (/etc/php/8.3/fpm/conf.d/10-opcache.ini:4)
```

- `explain` shows how the path is read: the section, the key with its dots, and which file the value comes from.

### 3.5 What PHP itself reads: `--effective`

```console
$ confctl --php --effective get PHP.opcache.jit_buffer_size
# File: php -c /etc/php/8.3/fpm/php.ini -i
#

0
```

- `--effective` runs `php -i` and reads its answer, built-in defaults included.
- This output is from a host with PHP; PHP is not installed where these pages are built.

## Level 4: Automating

A production profile as one batch, and a change taken back.

### 4.1 Production settings, all or nothing

```console
$ confctl --php batch -i --changed-exit 10 <<'EOF'
  set PHP.expose_php Off
  set PHP.display_errors Off --if 'PHP.display_errors is true'
  set Session.session.cookie_secure 1
  set 'PHP.max_execution_time *= 2'
  rm PHP.track_errors
  EOF
  echo "exit $?"
batch: line 2 (set PHP.display_errors Off --if 'PHP.display_errors is true'): no change
/etc/php/8.3/fpm/php.ini: updated
exit 10
```

- Each line is a confctl command without `confctl --php`; options such as `--if` work per line.
- `set 'PHP.max_execution_time *= 2'` updates in place: 30 → 60.
- Exit 10: something changed, so php-fpm needs a reload.

### 4.2 Is the file in confctl's own style?

```console
$ confctl --php fmt --check --no-include
/etc/php/8.3/fpm/php.ini: not formatted (run: confctl fmt)
(exit 1)
```

- `fmt --check` writes nothing and exits 1 when `fmt` would change the file: a check for CI.
- `--no-include` looks at php.ini alone, not at the conf.d files.

### 4.3 The history of one setting

```console
$ confctl --php history PHP.max_execution_time
#5    2026-12-09 10:15:35  root  PHP.max_execution_time: 30 -> 60   (confctl --php batch -i --changed-exit 10: set 'PHP.max_execution_time *= 2')
```

- Each change of the setting, with old and new value.

### 4.4 Undo the whole batch

```console
$ confctl --php undo -i
undo #5: confctl --php batch -i --changed-exit 10  (2026-12-09 10:15:35)
/etc/php/8.3/fpm/php.ini: restored
```

- `undo` without PATH takes back the newest change as a whole: the batch, in every file it changed.
- It refuses when a file was changed since by anything else.
