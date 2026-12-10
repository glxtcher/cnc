"""The text of confctl --help: what every action, option and PATH form does."""

HELP = """\
confctl - one command to read, set and remove settings in the config files
of many applications.  Pick the application with --<name>; the file format
is implied by it.  set, rm and fmt only show a diff of what would change;
add -i to write the files (-i.bak keeps a backup, as in sed).  Every
application is a plugin (`confctl apps` lists them; see plugins/README.md).
Bash completion of the paths in the config: source <(confctl --bash-completion)

    confctl --git   set user.email ada@example.com          (shows the diff)
    confctl --git   set user.email ada@example.com -i       (writes it)
    confctl --git   get remote.origin.url
    confctl --ssh   set 'Host[github.com].IdentityFile' ~/.ssh/id_ed25519
    confctl --ssh   rm  'Host[old-box]'
    confctl --nginx site.conf set 'server[example.com].location[/api].proxy_pass' http://127.0.0.1:8080
    confctl --docker set log-opts.max-size '"10m"'
    confctl --systemd varnish set Service.LimitNOFILE 65536  (-> varnish.service.d/override.conf)
    confctl --mysql zz-local.cnf get mysqld.bind-address  (found below /etc/mysql)
    confctl --nginx edit 'http.server[example.com]'      (nano at that line)
    confctl --ini any.ini list                     (any INI file: --ini, --yaml, --json)

PATH syntax (the same for every format)
    a.b.c           walk nested blocks/sections, last part is a key
    name[sel]       pick the block or value whose argument/value is <sel>
                    (ssh: Host pattern, nginx: block args or server_name,
                     git: subsection, json: an object holding that value)
    name[N]         pick the N-th block/value of that name (0-based, -1 = last)
                    when the name occurs more than once (or is a block)
    name["80"]      quoted selector: always a literal match, never an index
    a\\.b            escaped dot inside a key name.  Plain INI (not git)
                    needs none: sections do not nest, so PHP.ldap.max_links
                    is the key 'ldap.max_links' in [PHP]; the file decides
                    where a dotted section name ([server.1]) ends.
                    Section names may contain spaces: 'mail function.x'
    name[?EXPR]     pick the blocks/values for which condition EXPR is true;
                    paths inside EXPR are relative to the candidate block
    name[N]         on a setting that occurs once in its block: the N-th
                    part of its value (keepalive_timeout 75 20: [0] = 75,
                    [1] = 20, [-1] = 20); set [count] appends, rm drops one
    name[sel][?EXPR]  back-link: only matches whose enclosing block passes
                    EXPR (paths and @ relative to that block); each further
                    [?EXPR] tests the block one level further out
                    location[?@ =~ mobileconfig][?server_name =~ example.com]
    name[sel][N]    blocks: the N-th block sel matches (server[example.com][1]:
                    the second server named example.com); settings: part N
                    of the value of the setting name[sel] picks
                    (listen[1][0]: first word of the second listen); with
                    an index as sel only for a setting repeated in its
                    block (server_name[0][1] is refused: use server_name[1])

VALUE PARTS
    A value splits into parts at blanks, or at commas when every
    comma-separated piece is one word (Ciphers a,b,c / sql_mode = A, B).
    Quoted text is one part and is read without its quotes.  Colons,
    semicolons and slashes never split (URLs, paths, host:port, IPv6,
    cipher strings).  JSON arrays are repeated names instead.

    confctl --nginx get 'http.keepalive_timeout[1]'            -> 20
    confctl --nginx set 'http.ssl_protocols[2]' TLSv1.3        (append)
    confctl --ssh   rm  'Host[gh].Ciphers[0]'
    confctl --nginx set 'http.keepalive_timeout[0] += 5'       -> 80 20

QUOTING
    Quote a PATH with blanks ('http.server[?@ =~ example.com]'); a [..]
    the shell split anyway is joined again.  When PATH finds nothing, a
    second line says which step came up empty and what is there.

COMMAND LINES  (systemd Exec*)
    NAME[LINE][ARG][VALUE]: LINE counts the lines after the last empty
    'ExecStart=' (that one is no line), so [0] is the first command however
    many lines there are.  ARG [0] is the command, then each option with
    its value (-a :80, --port 80, --port=80), a flag (-F) or a word.  A
    word starting with '-' takes the next word as its value unless that
    starts with '-' too; after '--' every word stands alone.  VALUE is one
    comma-separated piece of the argument's value (-s malloc,256m: [1] =
    256m).  Each [..] is an index, [?EXPR] (@ = the line, argument or
    value) or a value.  set replaces, [count] appends, --add inserts after
    the picked one, rm removes; a unit's lines are copied into the drop-in
    first.  list on a setting lists the arguments of every line, on an
    argument its values.  A value of an argument or line set may be a
    calculation without blanks: '-s malloc,1g*10' stores -s malloc,10g.

    confctl --systemd varnish list Service.ExecStart
    confctl --systemd varnish mod 'Service.ExecStart[0][?@ =~ ^-a.*:80$]' '-a :8080'
    confctl --systemd varnish mod 'Service.ExecStart[0][?@ =~ ^-s][1]' 512m
    confctl --systemd varnish mod 'Service.ExecStart[0][?@ =~ malloc]' '-s malloc,1g*10'
    confctl --systemd varnish mod 'Service.ExecStart[0][-1]' -F --add
    confctl --systemd varnish rm 'Service.ExecStart[0][?@ =~ feature=]'
    confctl --systemd varnish mod 'Service.ExecStartPre[?@ =~ echo][1]' hello

VALUE OF ANOTHER SETTING
    set PATH @OTHER stores the value OTHER has (the one that counts; a
    part works too); @main:OTHER the value in the main file alone (systemd:
    the unit, not its drop-ins).  '@word' that names nothing in the config
    stays a value (nginx @fallback, ExecStart=@/bin/x); --raw always keeps it.

    confctl --systemd varnish mod Service.ExecStart @Service.ExecStart
    confctl --systemd varnish mod 'Service.ExecStart[0][1]' @main:Service.ExecStart[0][1]

ONE FILE ALONE
    main:PATH reads PATH from the main file by itself, without includes or
    drop-ins (systemd: the official unit); FILE:PATH from one loaded file,
    by path or name (zz-local.cnf:mysqld.port).  For get, mod without
    VALUE, list, show and test; set and rm refuse it as PATH.  As a VALUE,
    main:PATH (or @main:PATH) is the value there:
    confctl --systemd varnish mod Service.ExecStart main:Service.ExecStart

INCLUDES
    Files the config pulls in are loaded with it and seen as one config:
      nginx    include FILE|GLOB;        (relative to the nginx.conf dir)
      ssh/sshd Include FILE|GLOB ...     (relative to the main file's dir)
      mysql    !include FILE, !includedir DIR (its *.cnf files)
      git      [include] path = FILE     ([includeIf] is not followed)
      systemd  UNIT.d/*.conf drop-ins next to the unit
      any      --include DIR|GLOB (repeatable), loaded after FILE
      mysql, php  a main config (my.cnf, .my.cnf, php.ini) without any
               include directive: every *.cnf / *.ini in its directory and
               below (not in /etc, $HOME and other shared directories).
               Another file (mariadb.conf.d/50-server.cnf) is worked on
               alone, with its own includes
    Files from a glob or directory load in file-name order; backup and
    package leftovers (*~, *.bak, *.dpkg-*, *.rpmnew, ...) are skipped.
    nginx sees an included file where its include line is.  INI and ssh
    files add their sections to the top level, and same-named sections
    are one: where a setting is defined several times, the one in the file
    loaded last counts (FILE first, then the included files in load order;
    within a file the later line), ssh and sshd: the first one read, as
    OpenSSH does.
      get / test / calculations   use the value that counts
      list                        shows the values that count (--all: every
                                  definition); --files names each file
      set                         changes the value that counts, in its
                                  file; a new setting goes into the section
                                  that counts (last [mysqld], ...) or the
                                  block's own file; a new section: FILE.
                                  key[?EXPR] / key[value]: the matching
                                  definition, wherever it is (several: the
                                  last loaded; --all: each)
      rm                          removes every definition, in every file
      fmt [PATH]                  formats every loaded file (PATH: re-indents
                                  only those blocks)
    Only changed files are written, each reported.  --no-include works on
    FILE alone.

    confctl --mysql /etc/mysql/my.cnf get mysqld.port --files
    confctl --sshd list --files
    confctl --systemd app.service set Service.Restart always
    confctl --pip --include ~/.config/pip/pip.d get global.timeout

OUTPUT
    get, mod and show print '# File: PATH' and a '#' line in front of the
    results from each file, on stderr: stdout holds only the values and
    blocks, ready for a pipe or a file.  -q leaves the headers out, --files
    names the file on every line instead, a calculation prints just its
    result.
    When get matches several blocks or values, each is preceded by its full
    path as a comment on stderr (# http.server[mail.example.com].location[/]),
    so the server_name, Host or section it belongs to shows.  A block is
    printed with the comment lines directly above it (no blank line in
    between), and without those at its end that sit directly above the next
    block ([mysqldump], Host, server).  -q leaves the comments out too.
    Blocks are named by their argument (server_name, Host pattern,
    location); servers that share a name get their position among those:
    server[example.com][1].  Every printed path (also list --paths) can be
    passed back.
    get without PATH prints the whole config: every loaded file, each after
    its '# File: PATH' header.
    When the result overrides definitions in other loaded files (a systemd
    drop-in over the unit, a mysql include over my.cnf), get and mod
    without VALUE list them after it on stderr, '# overridden:', each as
    main:PATH / FILE:PATH = value.

SYSTEMD UNITS
    --systemd UNIT reads the unit with every drop-in and writes changes
    only into /etc/systemd/system/UNIT.d/override.conf; UNIT/NAME into
    NAME-override.conf; a drop-in's NAME alone finds its unit; an existing
    file path is that file.  systemctl daemon-reload runs after each write.
    List settings (ExecStart, ...) get 'ExecStart=' first.  Changing a part
    of a command (COMMAND LINES) copies the unit's command into the
    drop-in first.  edit runs systemctl edit.

FILES
    --APP FILE works on FILE instead of the application's usual file; the
    word after --APP is its FILE unless it is an action (get, set, ...) or
    an option.  After the action, a word after --APP is a FILE only when
    that file exists, so 'confctl get PATH --php' still reads PATH.  Every
    format is an option too, for files no application covers: --ini,
    --json, --yaml, --directives, --vcl (they need a FILE).
    A bare name that is no path from here is looked for where the
    application keeps its config: next to its default files, among the
    files its config loads, then below their directories (--mysql
    zz-local.cnf, --mysql zz-local).

EDIT
    edit [PATH] opens the file in nano ($CONFCTL_EDITOR for another), at
    the line where PATH is; systemd units: systemctl edit.  A changed file
    is checked to read back; systemd reloads.

    confctl --php /var/www/vhosts/example.com/etc/php.ini get PHP.memory_limit
    confctl --yaml /etc/kibana/kibana.yml set server.port 5602

MOD (get and set in one)
    mod PATH shows what PATH holds, like get; mod PATH VALUE sets it, like
    set.  So a command can be checked first and finished by adding the
    VALUE.  mod without PATH is get (the whole config), a calculation
    without += is get, one with += is set, and mod PATH with nothing to
    show creates the block, like set PATH (never for an existing setting:
    that needs a VALUE).  --add and --fmt make it set.  --if and --unless
    pick the targets either way: without VALUE only those are shown (none:
    'condition not met', exit 1), with VALUE only those are changed.

    confctl --nginx get                                  the whole config
    confctl --nginx mod 'http.server[?@ =~ ^example].server_name[0]'
    confctl --nginx mod 'http.server[?@ =~ ^example].server_name[0]' example.org --all

FILE STRUCTURE
    Edits are lossless: everything not touched is written back byte for byte
    (comments, blank lines, indentation, quoting, CRLF line ends, BOM, a
    missing final newline).  A changed value keeps its line's indentation,
    separator style and inline comment.  New settings copy the style of the
    lines around them and go next to settings of the same name, or right
    below a commented-out default such as '#Port 22'.  rm on a block also
    removes the comment lines directly above it (--keep-comments to keep).
    JSON has no comments; key order, indentation and one-line arrays and
    objects are kept, spacing inside a line is normalized.

FORMATTING  (fmt, or --fmt after set/rm)
    Rewrites the file in one consistent style; settings and comments keep
    their order.  One statement per line, --indent per level (default 4
    spaces, git a tab; or N, or tab).  Settings that stick together (no blank line or block between
    them) get their values aligned one space after the longest name of the
    group, commented-out settings ('# autoindex on;') included; a setting
    standing alone gets one space (--no-align: always one space).  Comments
    as '# text', inline comments as 'value # text', at most one blank line
    in a row, one blank line around every block (prose comments directly
    above a block stay attached to it), one blank line above every run of
    comment lines (also right after a [section] or Host line, but not
    right after '{'), one final newline.
    Before writing, the result is parsed again and must hold exactly the
    same settings and comments, otherwise nothing is written.
    --check writes nothing and exits 1 if the file is not formatted (CI).
    fmt PATH (nginx): only the blocks PATH names, indented by their nesting;
    nothing else changes (a block indented with tabs and spaces mixed).

    confctl --nginx fmt                       show what would change
    confctl --nginx fmt -i                    rewrite the file
    confctl --nginx fmt 'http.server[example.com]' -i
    confctl --ssh fmt -i --no-align --indent tab
    confctl --git set user.name Ada --fmt -i

WRITING
    set, rm and fmt write nothing by default: they print a unified diff of
    every file that would change and a note on stderr.
    -i, --in-place        write the changed files
    -iSUFFIX, --in-place=SUFFIX
                          keep a backup first, as in sed: -i.bak keeps
                          FILE.bak; a * stands for the file name, relative
                          to the file's directory: -i'old/*.orig' keeps
                          old/FILE.orig.  The SUFFIX must be attached, a
                          bare -i never takes the next word.
    -n, --dry-run         only show the diff, even with -i
    --backup              with -i: the same as -i.bak
    A file is written through a new file renamed over it, flushed to disk,
    with its mode, owner, group and extended attributes (SELinux label);
    a file with hard links, or one whose owner this user cannot keep, is
    overwritten in place.  Two confctl runs writing in one directory wait
    for each other; a file that changed since it was read is not written.
    -i runs the application's own check (nginx -t, sshd -t, haproxy -c,
    php, git, ...) before and after writing: when it passed before and
    fails with the change, the files are put back and nothing changes.
    --validate            the check must exist and pass
    --no-validate         do not run it
    set warns when it creates a name the config has nowhere and that looks
    like a typo (did you mean 'PermitRootLogin'?) or is no keyword of the
    application (OpenSSH).
    --strict              refuse a new name that is no keyword of the
                          application (scripts that only change what is there)
    --new                 the new name is meant: no warning, --strict allows it

SCRIPTING
    batch [SCRIPT|-]      confctl commands, one per line, without the
                          application (set, mod, rm, fmt, test, get, show,
                          list), from SCRIPT or stdin, as one change: each
                          line sees the ones before it; nothing is written
                          until the last ran, then every file together (one
                          diff, one check, one daemon-reload); a failing line
                          or a false test stops it and nothing is written.
                          -i, -n, --validate, --changed-exit, -o go on the
                          batch command, the others on the lines.
    --changed-exit N      exit N when files changed (dry run: would change);
                          0 when nothing changed
    --no-reload           with -i: do not reload the running services whose
                          config changed (by default: a reload, or a restart
                          when a reload does not apply it: a unit's
                          ExecStart, a port, most of docker's daemon.json)
    -o json               results as JSON: get/show/list give path, value,
                          file and line; test {"result": ...}; set/rm/fmt/
                          batch {"changed", "written", "files": [diffs]}

    confctl --nginx batch -i < changes.txt
    confctl --sshd set PasswordAuthentication no -i --changed-exit 100
    confctl --systemd varnish mod 'Service.ExecStart[0][?@ =~ -a.*]' '-a :8081' -i
    confctl --nginx get 'http.server.listen' -o json | jq -r '.[].value'

EXPLAIN
    explain PATH|EXPR|CONDITION  how confctl reads it, step by step, with
                          what each step finds in the loaded files (file
                          and line): for a PATH each segment, the blocks a
                          [sel] or [?EXPR] kept or left out and why (the
                          values the condition saw); for a calculation each
                          operand, each operation, the unit rules and the
                          result; for a condition each test with its values.
                          Changes nothing.  Exit 1 when the PATH finds
                          nothing or the condition is false.

    confctl --nginx explain 'http.server[?listen =~ ^443].location'
    confctl --mysql explain 'mysqld.innodb_buffer_pool_size / 4 + 0fG'
    confctl explain 'sys:mem.installed / 1fG'

THE APPLICATION'S OWN VIEW  (--effective)
    get, show, list, test and explain read the config as the application
    itself reads it, with every default it has: the output of sshd -T,
    php -i or mysqld --verbose --help, read in the app's format.  php gives
    one [PHP] section, mysql one [mysqld] section (names with _).

    confctl --sshd --effective get PermitRootLogin
    confctl --php --effective test 'PHP.display_errors is false'
    confctl --mysql --effective get 'mysqld.innodb_buffer_pool_size / 1M'

HISTORY AND UNDO
    Every write (set, mod, rm, fmt, batch, edit, undo with -i) keeps the
    files as they were before and after, as a numbered change.
    history [PATH] [ID]   the changes (with --APP: of that application);
                          with PATH the changes of that setting: old -> new
    undo [ID]             take back the newest change (or #ID) that is no
                          undo and not undone yet, every file of it; again:
                          the one before.  undo of an undo redoes it
    undo PATH [ID]        only that setting: back to its value before its
                          newest change (or #ID), as a set or rm on the
                          config as it is now, so other settings changed
                          since stay; a setting the change made is removed
    Like set, undo shows the diff and writes with -i; the application's
    check runs, systemd reloads.  A file that changed since (by hand, or a
    later change of confctl) is not overwritten: undo the later ones first.
    The store: $CONFCTL_HISTORY (off: none), else /var/lib/confctl/history
    for root, ~/.local/state/confctl/history for others; the newest
    $CONFCTL_HISTORY_KEEP (100) changes are kept, readable by their owner.

    confctl history
    confctl --nginx history http.keepalive_timeout
    confctl undo -i
    confctl --nginx undo http.keepalive_timeout -i
    confctl undo 12 -i

LINT
    lint                  what in the config does not do what it seems to,
                          as FILE:LINE: KIND: PATH = VALUE: why; exit 1 when
                          there is anything:
        insecure          a value that opens the system up (PermitRootLogin
                          yes, ssl_protocols TLSv1, local-infile)
        deprecated        a name or value the application dropped or renamed
        unknown           a name the application does not know (OpenSSH),
                          with the keyword it probably means
        overridden        a definition another file or section overrides
        repeated          a name given twice in one block where only one
                          counts (MySQL, PHP, OpenSSH)
        advice            worth a look (autoindex on, display_errors On)
    -o json gives the findings as a list; --effective lints the
    application's own view.

    confctl --sshd lint
    confctl --nginx lint -o json | jq -r '.[] | select(.kind == "insecure") | .path'

DIFF
    diff OTHER [PATH]     compare the config with OTHER (a file, - for stdin)
                          setting by setting: order, comments, blank lines,
                          quotes and spacing do not count; included files
                          count where they are included, on both sides.
                          PATH compares only below it.  '- PATH = v': only
                          this config has it; '+ PATH = v': only OTHER;
                          '~ PATH = a -> b': changed.  Exit 1 when they
                          differ, as diff does.

    confctl --nginx diff /etc/nginx/nginx.conf.rpmnew
    ssh web2 cat /etc/ssh/sshd_config | confctl --sshd diff -
    confctl --nginx diff old/nginx.conf 'http.server[example.com]'

CONDITIONS  (test EXPR, set/rm --if EXPR / --unless EXPR, [?EXPR] selectors)
    PATH == v  != v  < v  <= v  > v  >= v    numbers and versions (1.2.10)
                                             compare numerically
    PATH =~ re   PATH !~ re                  regular-expression search
    PATH is [not] true|false|empty|number    yes/on/true/1 count as true
    exists PATH   missing PATH   count PATH >= n
    any PATH ...  all PATH ...               repeated keys (default: any)
    not / !    and / &&    or / ||    ( ... )
    @                                        the value/argument of the node
                                             being tested (inside [?...])
    Values may be bare words or "quoted strings".  A comparison on an unset
    PATH is false, except != and !~ which mean "no value matches".

    --if / --unless are checked for each block set or rm would change.  A
    condition path that walks the same blocks as the target (same names,
    no selector of its own) stays inside the target's blocks, so only the
    matching ones change; other paths are checked on the whole file.

    confctl --nginx set 'http.server.server_name[1]' www.example.com --all \\
                    --if 'http.server.server_name[1] =~ "\\.in$"'

    confctl --ssh test 'Host[gh].User == git and exists Host[gh].IdentityFile'
    confctl --sshd set PasswordAuthentication no --if 'PasswordAuthentication is true'
    confctl --ssh rm 'Host[?User == root]' --all
    confctl --nginx list 'http.server[?listen =~ ssl]'
    confctl --docker test 'count dns >= 2'

CALCULATIONS  (set PATH EXPR, get EXPR)
    Numbers, quantities and other settings combined with + - * / and ( ).
    Put spaces around operators; one glued to a number works too
    (port +4, port+4, 1G/4), but a '-' inside a name never means minus.
    Quote '*' so the shell does not expand it.
    A quantity is a number with a unit glued to it:
      sizes   K M G T P E in any spelling (M, MB, MiB, m, mb, mib), powers
              of 1024
      times   ns us ms s m h d w M y (M = 30 days, y = 365 days, as nginx);
              a plain number next to a time counts as seconds
      custom  any other word: 50req, 80%, 1231313custom-unit; it combines
              only with the same unit or plain numbers
    m and M follow the other units of the expression, then the names of
    its settings: like a time (*timeout, *_time, *Sec, *interval, *delay,
    *ttl, ...) -> minutes / months, like a size (*size, *buffer*, *cache*,
    *mem*, *pool*, ...) -> mega.  With no hint, m is minutes and M is mega.
    A setting takes part when its value begins with a number: the first
    word is used (keepalive_timeout 75 20 -> 75), the rest is ignored, and
    kept when += -= *= /= update the setting (-> 80 20).
    The result uses the largest unit of the expression in the same spelling.
    Sizes: the decimals are cut off (1.5G -> 1G).  Times: a result with
    decimals is written one unit lower, then cut off (3m / 2 -> 90s,
    1h / 7 -> 8m).  A result of 0.xxx in a unit is written one unit lower,
    and so on down to bytes / ns (0.25G -> 256M, 1h / 4 -> 15m).  A result that is a whole number in a
    bigger unit uses it (2048M -> 2G, 90s * 80 -> 2h, only when exact:
    1536M stays 1536M; months only when the expression uses M).  Plain
    numbers and custom units are cut off too, except below 1 (0.5 stays
    0.5).  Conditions compare quantities the same way (512M < 1G, 90s > 1m).
    A 0 with a unit picks the unit of the result, exactly: 4G + 0M -> 4096M,
    4G + 0K -> 4194304K, 4G + 0T -> 0T (the last such 0 counts).
    Decimals: an f between a number and its size or time unit (1fG, 0fM,
    30fs) keeps decimals instead of cutting them off, in the largest unit
    (or the unit of a 0): two when one of them is not 0 (3.82, 0.05), else
    up to the first that is not 0 (0.003, 1.004); cut, not rounded.
    1fG / 3 -> 0.33G, 4G + 0fT -> 0.003T, 3fm / 2 -> 1.5m, x / 1fG -> 3.82.
    Only in what you type; values in the file are not read so.
    --raw stores or reads the text as it is.

    confctl --mysql get mysqld.innodb_buffer_pool_size / 4          -> 256M
    confctl --mysql set mysqld.innodb_log_file_size mysqld.innodb_buffer_pool_size / 4
    confctl --mysql get 'mysqld.innodb_buffer_pool_size / 3'        -> 341M
    confctl --mysql get '(mysqld.innodb_buffer_pool_size - 256M) / 2' -> 384M
    confctl --nginx get 'http.proxy_read_timeout * 6'               -> 1h
    confctl --nginx get 'http.limit / 4'          (50req)            -> 12req

    In set, 'PATH += EXPR' (also -=, *=, /=) inside the expression updates
    that setting too; its new value is used from there on and is the value
    of the assignment.  An assignment takes everything to its right
    (pool *= 2 / 4 halves the pool); use (pool *= 2) / 4 to calculate on.
    Several assignments can be combined; they chain right to left
    (a += b += 1M changes b first).  get refuses them.  Without a KEY,
    set just applies the assignments of the expression.

    confctl --mysql set mysqld.innodb_log_file_size 'mysqld.innodb_buffer_pool_size *= 2'
    confctl --mysql set 'mysqld.innodb_log_file_size += 3M'       (no KEY needed)
    confctl --mysql set mysqld.port += 4
    confctl --mysql set mysqld.max_heap_table_size 'mysqld.tmp_table_size *= 2'

FACTS OF THIS MACHINE  (sys:NAME in a VALUE, calculation or condition)
    sys:nproc          CPUs this process may use     sys:cpus   CPUs online
    sys:mem.total      memory the kernel can use (MemTotal), in bytes
    sys:mem.installed  installed memory (memory blocks), else mem.total
    sys:mem.available  sys:mem.free  sys:mem.used (total - available)
    sys:mem.limit      the cgroup (container) memory limit, or mem.total
    sys:swap.total     sys:swap.free     sys:swap.used
    Memory is a plain number of bytes; next to a size it counts as bytes.
    Add '+ 0M' or '+ 0G' to get the result in exactly that unit.  CONFCTL_SYS
    gives the facts of another machine (CONFCTL_SYS=nproc=8,mem.total=16G);
    naming any mem. or swap. fact there replaces all of this machine's.
    In a condition a fact may stand on either side (PATH < sys:mem.limit).
    get / test with nothing but facts and numbers need no --APP.
    mem.total is less than the installed memory: firmware and the kernel
    keep a part (sys:mem.installed - sys:mem.total + 0fM shows it).

    confctl --mysql set mysqld.innodb_buffer_pool_size 'sys:mem.limit * 0.7 + 0M'
    confctl --nginx set worker_processes 'sys:nproc * 2'
    confctl --nginx set worker_processes sys:nproc
    confctl --php set PHP.memory_limit 512M --if 'sys:mem.total >= 8G'
    confctl get 'sys:mem.total / 2 + 0G'

GREP
    grep PATTERN [PATH]   the settings and blocks whose name or value holds
                          PATTERN (blocks: their name or argument, such as
                          location /api or Host x), in the config with its
                          includes; below PATH only.  Each match as
                          FILE:LINE: PATH: the line as written.  Like list,
                          only the values that count; --all also those an
                          included file overrides, marked (overridden).
                          Exit 1 when nothing matches.
    -E                    PATTERN is a regular expression (Python re); ^ and
                          $ anchor at the start and end of the name or value.
                          Without -E it is plain text
    -l                    the matches as list prints them (PATH = VALUE, ready
                          for set); a block with every setting in it
    -i, --ignore-case     upper and lower case are the same (only grep: for
                          set, rm, mod, fmt -i still writes in place)
    -w, --word-regexp     PATTERN only as a whole word: ssl, not ssl_ciphers
    -v, --invert-match    the settings without PATTERN; with PATH the blocks
                          or settings PATH names in which PATTERN is nowhere,
                          a block counting all it holds (grep -v ssl
                          http.server: the servers without ssl)
    --key, --value        look only in names (settings, blocks) or only in
                          values (settings, block arguments): grep --key ssl
                          leaves out listen 443 ssl
    --comments            also comments: a setting's comment on its line,
                          and comment lines, the block they are in as PATH;
                          with --key / --value the settings commented out
                          (grep --comments --key PermitRootLogin)
    -c, --count           print only how many match
    -q                    print nothing: the exit code is the answer
    -C N, -A N, -B N      also N lines around (after, before) each match,
                          as in the file: FILE-LINE- text; groups apart are
                          separated by --
    --headers             the header lines of the blocks a match is in
                          (server {, location /api {), each block once
    --color=WHEN          always, never or auto: highlight only in a
                          terminal and without NO_COLOR (the default)
    The short options go together as in grep: -iw, -vc, -C2.
    The config tree or one file: --no-include, main: or FILE: as PATH
    (grep port 60-local.cnf:).  A directory as FILE: each file below it by
    itself, in the application's format; files that do not read as one are
    left out, with a note.  Without --APP: the config of every application
    on this machine (a default file in /etc or ~, or its shadow in /.etc),
    each read as --APP reads it, the shadow tree applied; -c then names
    only the configs with a match.  -o json gives path, file, line, value,
    text (and context, headers; app without --APP).

    confctl --nginx grep 127.0.0.1
    confctl --nginx grep -E '^/api' 'http.server[example.com]'
    confctl --mysql grep -l buffer_pool
    confctl --mysql grep port --all
    confctl --nginx /etc/nginx/sites-available grep ssl_certificate
    confctl --nginx grep -v ssl http.server
    confctl --sshd grep --comments -i permitrootlogin
    confctl --nginx grep -w -C2 proxy_pass
    confctl grep -ic 10.0.0.5

LISTING BLOCK PATHS  (list --paths)
    Prints only the full path of each block or setting PATH matches, one per
    line; without PATH, every block in the file.  A block is named by its
    argument when that is unique (Host pattern, location, a server_name,
    git subsection), otherwise by its position [N], so each printed path
    can be passed straight back to get / set / rm.

    confctl --nginx list --paths 'http.server[?listen !~ ssl]'
    confctl --nginx list --paths                      # outline of the file
    confctl --nginx list --paths 'http.server[?missing location]' | tac |
        while read -r p; do confctl --nginx rm "$p"; done
"""
