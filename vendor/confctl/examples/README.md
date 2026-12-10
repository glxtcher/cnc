# confctl by example

One page per application. Each page starts from a realistic config (shown at
the top, and in [configs/](configs/)), then goes in levels from reading to
changing, checking and automating. Each command really ran: the output under
it is what confctl printed, and every command sees what the ones before it
changed.

The pages are built by `python3 examples/build.py`, and the tests run
`python3 examples/build.py --check`, so a page cannot drift from what
confctl does. The configs use example names and addresses only
(`example.com`, `192.0.2.0/24`).

## The pages

| Page | What it shows |
|---|---|
| [nginx](nginx.md) | every option once: paths, parts, conditions, calculations, `lint`, `diff`, `batch`, JSON, history and undo. Start here. |
| [sshd: the OpenSSH server](sshd.md) | `Match` blocks, the value that counts, `--effective`, hardening in one batch |
| [ssh: the OpenSSH client](ssh.md) | `Host` blocks, keys per host, settings for every host of a kind, layout |
| [mysql: MySQL and MariaDB](mysql.md) | option groups across files, sizes from the machine, `explain`, `--changed-exit` |
| [php: php.ini and its conf.d](php.md) | php.ini with its conf.d, commented defaults, `--effective`, CLI against FPM |
| [systemd: units and drop-ins](systemd.md) | units and drop-ins, `ExecStart` argument by argument, resets |
| [git: ~/.gitconfig](git.md) | subsections (`remote[origin]`), quoting in aliases, `--unless` |
| [redis: redis.conf](redis.md) | repeated keywords (`save`), renamed commands, undo order |
| [haproxy: haproxy.cfg](haproxy.md) | sections with names, `server` lines, conditions on words |
| [varnish: VCL](varnish.md) | VCL backends, probes and ACLs |
| [docker: daemon.json](docker.md) | daemon.json: types, arrays of objects, one-line layout |
| [elasticsearch: elasticsearch.yml (and opensearch.yml)](elasticsearch.md) | flat and nested YAML keys, lists, OpenSearch |
| [gitlab: gitlab.rb](gitlab.md) | gitlab.rb: Ruby settings, arrays, heredocs kept, `ruby -c`, lint |
| [npm: ~/.npmrc](npm.md) | keys with `@` `:` `/`, tokens masked in `lint`, file modes |
| [pip: pip.conf](pip.md) | values over several lines, items by index, a project file |
| [shadow: /.etc over /etc](shadow.md) | `/.etc` over `/etc`: `{{ }}` commands, `shadow apply`, one config, `edit` with a stop before saving, `shadow enable` |
| [Any file: --yaml, --json, --toml, --ini, --directives](formats.md) | any file: `--yaml` (compose), `--json`, `--ini` (supervisord), `--directives` (chrony) |

## Where each option is shown

Each link goes to the step that shows it.

### Reading

| What | Examples |
|---|---|
| `get`: one value, the one that counts | [nginx 1.1](nginx.md#11-one-value-from-wherever-it-is-defined "One value, from wherever it is defined"), [sshd 1.1](sshd.md#11-the-value-that-counts-and-its-file "The value that counts, and its file"), [mysql 1.1](mysql.md#11-the-value-that-counts-and-its-file "The value that counts, and its file") |
| `get -q`: the bare value for a script | [pip 1.3](pip.md#13-one-item "One item"), [formats 1.2](formats.md#12-one-item-of-a-list "One item of a list") |
| `list`: every setting as `path = value` | [docker 1.1](docker.md#11-every-value-as-a-path "Every value as a path"), [formats 2.1](formats.md#21-everything "Everything") |
| `list --files`: with the file of each setting | [nginx 1.3](nginx.md#13-settings-of-one-server-and-the-file-each-comes-from "Settings of one server, and the file each comes from"), [mysql 1.2](mysql.md#12-a-whole-group-with-the-file-of-each-setting "A whole group, with the file of each setting") |
| `list --paths`: an outline of the blocks | [nginx 1.2](nginx.md#12-an-outline-of-the-whole-config-every-block-with-a-path-you-can-pass-back "An outline of the whole config: every block, with a path you can pass back"), [ssh 1.1](ssh.md#11-the-hosts-as-paths "The hosts, as paths") |
| `grep`: search names and values in every file | [nginx 1.6](nginx.md#16-search-names-and-values-in-every-file-grep "Search names and values in every file: `grep`"), [nginx 1.7](nginx.md#17-a-regular-expression-the-matches-ready-to-paste-into-set "A regular expression, the matches ready to paste into `set`") |
| a block as it is written: `get` of a block | [nginx 1.4](nginx.md#14-a-whole-block-as-nginx-writes-it "A whole block, as nginx writes it"), [sshd 1.3](sshd.md#13-a-match-block-as-sshd_config-writes-it "A `Match` block, as sshd_config writes it"), [varnish 1.4](varnish.md#14-a-subroutine-as-written "A subroutine, as written") |
| `show`: the lines of a block or setting | [pip 1.4](pip.md#14-a-section-with-its-comments "A section with its comments"), [formats 1.4](formats.md#14-append-to-a-one-line-list "Append to a one-line list"), [git 2.3](git.md#23-an-alias-that-holds-quotes-and-a- "An alias that holds quotes and a `;`") |
| `--effective`: what the program itself reads | [sshd 4.4](sshd.md#44-what-sshd-itself-makes-of-it---effective "What sshd itself makes of it: `--effective`"), [php 3.5](php.md#35-what-php-itself-reads---effective "What PHP itself reads: `--effective`") |
| `explain`: how a path or a calculation is read | [nginx 4.2](nginx.md#42-why-does-a-path-find-nothing-explain "Why does a path find nothing? `explain`"), [mysql 2.5](mysql.md#25-how-was-that-calculated-explain "How was that calculated? `explain`"), [haproxy 3.3](haproxy.md#33-how-is-that-path-read "How is that path read?") |

### Paths

| What | Examples |
|---|---|
| `block[name]`: a block by its name | [nginx 1.3](nginx.md#13-settings-of-one-server-and-the-file-each-comes-from "Settings of one server, and the file each comes from"), [git 1.2](git.md#12-a-subsection-two-ways "A subsection, two ways"), [haproxy 1.2](haproxy.md#12-the-servers-of-a-backend "The servers of a backend") |
| `name[N]`: one word or item of a value | [nginx 1.5](nginx.md#15-one-word-of-a-value "One word of a value"), [sshd 1.4](sshd.md#14-one-cipher-of-the-list "One cipher of the list"), [pip 1.3](pip.md#13-one-item "One item") |
| `[?EXPR]`: blocks or values by a condition | [nginx 3.1](nginx.md#31-which-servers-speak-tls "Which servers speak TLS?"), [haproxy 1.4](haproxy.md#14-servers-picked-by-a-condition "Servers picked by a condition"), [sshd 3.1](sshd.md#31-which-match-blocks-still-allow-passwords "Which `Match` blocks still allow passwords?") |
| `[sel][?EXPR]`: by the block around it | [nginx 3.2](nginx.md#32-locations-by-their-argument-but-only-in-the-tls-servers "Locations by their argument, but only in the TLS servers") |
| command lines: argument by argument | [systemd 1.3](systemd.md#13-a-command-line-argument-by-argument "A command line, argument by argument"), [systemd 1.4](systemd.md#14-one-piece-of-one-argument "One piece of one argument") |
| keys with dots, `@`, `:` or blanks | [php 1.3](php.md#13-a-key-with-dots-in-a-section-with-a-space "A key with dots, in a section with a space"), [npm 1.2](npm.md#12-which-registry-serves-the-acme-scope "Which registry serves the @acme scope?"), [git 1.4](git.md#14-a-subsection-with-dots-and-slashes "A subsection with dots and slashes") |

### Changing

| What | Examples |
|---|---|
| `set` without `-i`: the diff only | [nginx 2.1](nginx.md#21-look-first-the-diff-of-a-change "Look first: the diff of a change"), [pip 2.4](pip.md#24-append-an-index "Append an index") |
| `-i` with a backup | [nginx 2.2](nginx.md#22-write-it-with-a-backup "Write it, with a backup") |
| a new block with every block it needs | [nginx 2.4](nginx.md#24-a-new-server-with-every-block-it-needs "A new server, with every block it needs"), [git 2.2](git.md#22-a-new-remote-created-with-its-subsection "A new remote, created with its subsection"), [formats 3.4](formats.md#34-a-new-program "A new program") |
| `--add`: one more line or list item | [nginx 2.3](nginx.md#23-a-second-listen-in-one-server-only "A second `listen` in one server only"), [elasticsearch 3.2](elasticsearch.md#32-one-more-role-in-the-lists-own-style "One more role, in the list's own style"), [formats 4.4](formats.md#44-step-the-clock-sooner-allow-a-second-network "Step the clock sooner, allow a second network") |
| `name[count]`: append a word or item | [pip 2.4](pip.md#24-append-an-index "Append an index"), [formats 1.3](formats.md#13-append-a-port-quoted-like-the-others "Append a port, quoted like the others"), [nginx 2.8](nginx.md#28-then-add-one-part-to-a-value "...then add one part to a value") |
| `--all`: every match at once | [nginx 2.5](nginx.md#25-change-the-same-setting-in-every-match---all "Change the same setting in every match: `--all`"), [sshd 3.2](sshd.md#32-turn-passwords-off-in-every-match-block-that-has-them "Turn passwords off in every `Match` block that has them"), [haproxy 2.5](haproxy.md#25-remove-the-backup-servers-from-every-backend "Remove the backup servers from every backend") |
| `rm`: a value, a word, a block | [nginx 2.6](nginx.md#26-remove-a-whole-block "Remove a whole block"), [sshd 2.2](sshd.md#22-drop-the-weak-cipher "Drop the weak cipher"), [pip 2.3](pip.md#23-remove-one-trusted-host "Remove one trusted host") |
| `mod`: show, or set when given a value | [nginx 2.7](nginx.md#27-mod-show-what-is-there-or-set-it-with-one-command "`mod`: show what is there, or set it, with one command") |
| a commented-out default set in place | [php 2.1](php.md#21-set-a-commented-out-default "Set a commented-out default") |
| a drop-in of its own | [systemd 2.5](systemd.md#25-a-drop-in-of-its-own-unitname "A drop-in of its own: `UNIT/NAME`") |

### Values

| What | Examples |
|---|---|
| calculations: `*= 2`, `+ 0M`, units | [nginx 3.7](nginx.md#37-arithmetic-in-place- "Arithmetic in place: `+=`"), [mysql 2.3](mysql.md#23-several-settings-in-one-expression- "Several settings in one expression: `*=`"), [formats 1.6](formats.md#16-more-memory-calculated "More memory, calculated") |
| from another setting | [nginx 3.5](nginx.md#35-calculate-a-value-from-another-one "Calculate a value from another one"), [varnish 2.2](varnish.md#22-a-timeout-calculated-from-another-backends "A timeout calculated from another backend's") |
| from the machine: `sys:mem`, `sys:nproc` | [nginx 3.6](nginx.md#36-or-from-the-machine-sys-facts "...or from the machine: `sys:` facts"), [mysql 2.2](mysql.md#22-the-buffer-pool-from-the-machines-memory "The buffer pool from the machine's memory"), [formats 3.2](formats.md#32-as-many-workers-as-cpus-on-big-machines-only "As many workers as CPUs, on big machines only") |
| types in JSON: number, string, boolean | [docker 2.2](docker.md#22-numbers-or-strings "Numbers or strings?"), [formats 2.4](formats.md#24-a-number-as-a-string-and-a-new-object "A number as a string, and a new object") |

### Conditions

| What | Examples |
|---|---|
| `--if` / `--unless`: only in a known state | [nginx 3.4](nginx.md#34-change-the-file-only-when-the-config-is-in-a-known-state---if----unless "Change the file only when the config is in a known state: `--if` / `--unless`"), [mysql 3.2](mysql.md#32-raise-it-but-never-lower-it---unless "Raise it, but never lower it: `--unless`"), [pip 2.2](pip.md#22-https-for-the-internal-index-only-while-it-is-plain-http "HTTPS for the internal index, only while it is plain HTTP") |
| `--if` with facts of the machine | [mysql 3.1](mysql.md#31-only-on-big-machines---if-with-facts "Only on big machines: `--if` with facts"), [formats 3.2](formats.md#32-as-many-workers-as-cpus-on-big-machines-only "As many workers as CPUs, on big machines only") |
| `test`: a yes/no answer for CI | [nginx 4.1](nginx.md#41-a-yesno-question-for-scripts "A yes/no question for scripts"), [sshd 4.2](sshd.md#42-a-policy-as-one-condition "A policy as one condition"), [redis 3.2](redis.md#32-a-policy-as-one-test "A policy as one test"), [formats 1.7](formats.md#17-a-check-for-ci "A check for CI") |

### Checking

| What | Examples |
|---|---|
| `lint`: insecure, outdated, no effect | [nginx 4.3](nginx.md#43-what-is-outdated-or-insecure-lint "What is outdated or insecure? `lint`"), [sshd 4.1](sshd.md#41-what-does-not-do-what-it-seems-to "What does not do what it seems to?"), [pip 2.1](pip.md#21-findings "Findings"), [npm 2.1](npm.md#21-findings "Findings") |
| `diff OTHER`: two configs, setting by setting | [nginx 4.4](nginx.md#44-the-packages-new-default-config-against-yours-diff "The package's new default config against yours: `diff`"), [mysql 4.3](mysql.md#43-how-does-this-server-differ-from-a-replica "How does this server differ from a replica?"), [pip 3.2](pip.md#32-how-does-it-differ-from-mine "How does it differ from mine?") |
| `diff -`: against a config on stdin | [docker 3.2](docker.md#32-compare-with-what-a-template-says "Compare with what a template says"), [formats 2.6](formats.md#26-compare-with-what-the-deploy-tool-expects "Compare with what the deploy tool expects") |
| `fmt --check`: in a consistent style? | [haproxy 3.4](haproxy.md#34-in-a-consistent-style "In a consistent style?"), [php 4.2](php.md#42-is-the-file-in-confctls-own-style "Is the file in confctl's own style?") |
| `nginx -t` and friends guard every write | [nginx 4.5](nginx.md#45-when-nginx-is-installed-nginx--t-guards-every-write "When nginx is installed: `nginx -t` guards every write") |
| `--strict`: a name the config does not know | [sshd 2.6](sshd.md#26-a-typo-is-caught "A typo is caught") |

### Automating

| What | Examples |
|---|---|
| `batch`: several changes, one write | [nginx 5.1](nginx.md#51-several-changes-as-one-batch "Several changes as one: `batch`"), [php 4.1](php.md#41-production-settings-all-or-nothing "Production settings, all or nothing"), [formats 1.5](formats.md#15-a-new-service-in-one-batch "A new service in one batch") |
| `batch` without `-i`: one diff for all | [formats 2.2](formats.md#22-several-changes-looked-at-first "Several changes, looked at first") |
| `--changed-exit`: did anything change? | [nginx 5.2](nginx.md#52-did-anything-change---changed-exit "Did anything change? `--changed-exit`"), [mysql 5.1](mysql.md#51-changed-anything-for-ansible-and-friends "Changed anything? For Ansible and friends"), [npm 2.4](npm.md#24-settings-for-ci-in-one-batch "Settings for CI in one batch") |
| `-o json`: output for scripts | [nginx 5.3](nginx.md#53-json-for-scripts "JSON for scripts"), [sshd 5.2](sshd.md#52-the-findings-as-json "The findings as JSON"), [varnish 3.2](varnish.md#32-the-backends-as-json "The backends, as JSON") |

### History

| What | Examples |
|---|---|
| `history`: what confctl changed | [nginx 5.4](nginx.md#54-what-did-confctl-change-history "What did confctl change? `history`"), [docker 4.1](docker.md#41-the-changes "The changes"), [formats 4.5](formats.md#45-what-changed-in-this-file "What changed in this file") |
| `history PATH`: one setting | [nginx 5.5](nginx.md#55-the-changes-of-one-setting "The changes of one setting"), [haproxy 4.1](haproxy.md#41-the-address-of-web4-as-it-changed "The address of web4, as it changed") |
| `history ID`: one change with its diff | [docker 4.2](docker.md#42-one-change-with-its-diff "One change, with its diff"), [redis 4.2](redis.md#42-one-change-in-detail "One change in detail") |
| `undo PATH`: one setting back | [sshd 5.4](sshd.md#54-root-logins-back-as-they-were-undo-path "Root logins back as they were: `undo PATH`"), [mysql 5.4](mysql.md#54-back-to-the-old-buffer-pool-size "Back to the old buffer pool size"), [formats 4.6](formats.md#46-take-one-change-back "Take one change back") |
| `undo`: the newest change, a batch, in order | [redis 4.4](redis.md#44-the-newest-change-first "The newest change first"), [php 4.4](php.md#44-undo-the-whole-batch "Undo the whole batch") |

### The shadow tree `/.etc`

| What | Examples |
|---|---|
| `shadow list`, `shadow status`: the files and their drift | [shadow 1.1](shadow.md#11-which-shadow-files-there-are "Which shadow files there are"), [shadow 1.2](shadow.md#12-is-etc-as-the-shadow-says "Is /etc as the shadow says?") |
| `shadow apply`: `{{ rm }}`, `{{ set [1] 30 }}`, `{{ sys:nproc }}` | [shadow 1.3](shadow.md#13-what-applying-it-would-change "What applying it would change"), [shadow 1.4](shadow.md#14-apply-it "Apply it"), [shadow 1.5](shadow.md#15-again-nothing-to-do "Again: nothing to do") |
| `get` and `set` on both trees as one config | [shadow 2.1](shadow.md#21-a-value-as-the-shadow-makes-it "A value as the shadow makes it"), [shadow 2.2](shadow.md#22-a-change-goes-into-both-files "A change goes into both files") |
| `rm` writes `{{ rm }}` into the shadow | [shadow 2.3](shadow.md#23-a-removed-block "A removed block"), [shadow 2.4](shadow.md#24-the-shadow-file-now "The shadow file now") |
| `set --template`: a value worked out on each apply | [shadow 2.5](shadow.md#25-a-value-worked-out-on-each-apply "A value worked out on each apply") |
| `/etc/...` alone: a warning, `lint` reports drift | [shadow 3.1](shadow.md#31-a-setting-the-shadow-decides "A setting the shadow decides"), [shadow 3.2](shadow.md#32-lint-reports-the-drift "lint reports the drift") |
| `/.etc/...` alone: a setting no longer pinned | [shadow 3.4](shadow.md#34-no-longer-pinned "No longer pinned") |
| `edit`: the shadow, as a copy, both diffs before saving | [shadow 4.1](shadow.md#41-edit-opens-the-shadow "edit opens the shadow") |
| `shadow enable`: applied when it changes and at boot | [shadow 4.2](shadow.md#42-applied-by-itself "Applied by itself"), [shadow 4.3](shadow.md#43-the-path-unit "The path unit") |
