TITLE = "gitlab: gitlab.rb"

INTRO = """
`confctl --gitlab` reads `/etc/gitlab/gitlab.rb`, the file GitLab's Omnibus
package turns into the configuration of all its services on
`gitlab-ctl reconfigure`. The file is Ruby, and a config holds two kinds of
line, which are what confctl reads: `external_url 'https://...'` is the
setting `external_url`, and `gitlab_rails['time_zone'] = 'UTC'` is
`gitlab_rails.time_zone` (the Ruby spelling `gitlab_rails['time_zone']` works
as a PATH too). Values read without their quotes and are written as Ruby: a
string in single quotes, numbers and `true` / `false` / `nil` bare. A hash, a
heredoc or a value over several lines is kept as written. Any other Ruby
(`if`, variables) is refused with its line number rather than misread.

Before and after `-i`, `ruby -c` checks the file (GitLab's own Ruby in
`/opt/gitlab/embedded` when it is there), so a syntax error is never
written. A change takes effect with `gitlab-ctl reconfigure`, which
`confctl shadow apply -i` runs for you (see [shadow](shadow.md)). The file
holds passwords, so confctl writes it readable by its owner only.
"""

DEFAULTS = {"gitlab": "/etc/gitlab/gitlab.rb"}

FILES = {
    "/etc/gitlab/gitlab.rb": """\
## GitLab configuration settings
##! Docs: https://docs.gitlab.com/omnibus/settings/configuration.html

## GitLab URL
external_url 'http://gitlab.example.com'

### Default Timezone
# gitlab_rails['time_zone'] = 'UTC'

gitlab_rails['gitlab_shell_ssh_port'] = 2222  # sshd of the host keeps 22
gitlab_rails['initial_root_password'] = "Ch4nge-me"

### Email Settings
# gitlab_rails['smtp_enable'] = true
# gitlab_rails['smtp_address'] = "smtp.server"
# gitlab_rails['smtp_port'] = 465
gitlab_rails['gitlab_email_from'] = 'gitlab@example.com'

### LDAP Settings
gitlab_rails['ldap_enabled'] = true
gitlab_rails['ldap_servers'] = YAML.load <<-'EOS'
  main:
    label: 'LDAP'
    host: 'ldap.example.com'
    port: 636
EOS

git_data_dirs({ "default" => { "path" => "/var/opt/gitlab/git-data" } })

### GitLab NGINX
nginx['listen_addresses'] = ['*', '[::]']
# nginx['listen_port'] = nil
nginx['ssl_protocols'] = "TLSv1.1 TLSv1.2 TLSv1.3"

puma['worker_processes'] = 4
""",
}

LEVELS = [
    ("Reading", """
Settings by their path, in confctl's spelling or Ruby's.
""", [
        {"title": "Every setting",
         "cmd": "confctl --gitlab list",
         "why": ["`gitlab_rails['ldap_servers']` holds a heredoc: one value, shown on one "
                 "line here; `get` shows it as written."]},
        {"title": "The URL",
         "cmd": "confctl --gitlab get -q external_url",
         "why": ["`external_url 'x'` is a method call in Ruby; for confctl it is the "
                 "setting `external_url`."]},
        {"title": "A setting in Ruby's spelling",
         "cmd": "confctl --gitlab get -q \"gitlab_rails['gitlab_shell_ssh_port']\"",
         "why": ["The same as `gitlab_rails.gitlab_shell_ssh_port`. Paste a line of "
                 "the GitLab documentation and it is a PATH."]},
        {"title": "One address of a list",
         "cmd": "confctl --gitlab get -q 'nginx.listen_addresses[1]'",
         "why": ["`[N]` is an item of a Ruby array; `get` of the whole list shows "
                 "`*, [::]`."]},
        {"title": "A value over several lines, as written",
         "cmd": "confctl --gitlab get -q gitlab_rails.ldap_servers"},
    ]),
    ("Changing", """
New settings go below their commented-out default, which the gitlab.rb
template has for nearly every setting.
""", [
        {"title": "The time zone",
         "cmd": "confctl --gitlab set gitlab_rails.time_zone Europe/Berlin -i",
         "why": ["The new line goes right below `# gitlab_rails['time_zone'] = 'UTC'`, "
                 "and is written as Ruby: `'Europe/Berlin'`."]},
        {"title": "HTTPS",
         "cmd": "confctl --gitlab set external_url https://gitlab.example.com -i",
         "why": ["With `https://`, Omnibus gets a Let's Encrypt certificate on its own."]},
        {"title": "One more address to listen on",
         "cmd": "confctl --gitlab set nginx.listen_addresses --add 192.0.2.10 -i",
         "why": ["`--add` appends an item to the array, quoted like the items there."]},
        {"title": "Mail, in one batch",
         "cmd": """confctl --gitlab batch -i <<'EOF'
set gitlab_rails.smtp_enable true
set gitlab_rails.smtp_address smtp.example.com
set gitlab_rails.smtp_port 587
set gitlab_rails.smtp_tls false
set gitlab_rails.smtp_enable_starttls_auto true
EOF""",
         "why": ["`true`, `false` and numbers are written bare, as Ruby values; "
                 "`smtp.example.com` is a string: `'smtp.example.com'`.",
                 "Each setting goes below its commented-out default where there is one, "
                 "else next to the `gitlab_rails` setting whose name is closest: "
                 "`smtp_tls` after `smtp_port`."]},
        {"title": "Where they went",
         "cmd": "sed -n '/Email/,/git_data_dirs/p' /etc/gitlab/gitlab.rb"},
        {"title": "A string that looks like a number",
         "cmd": "confctl --gitlab set gitlab_rails.gitlab_shell_ssh_port \"'2222'\" -n",
         "why": ["A value in quotes is a Ruby literal already and is written as it is. "
                 "The comment of the line stays."]},
    ]),
    ("Analysing", """
What in this gitlab.rb is insecure or outdated.
""", [
        {"title": "lint",
         "cmd": "confctl --gitlab lint",
         "rc": 1,
         "why": ["`initial_root_password` is only needed for the first "
                 "`gitlab-ctl reconfigure`; the password is shown as `***`.",
                 "`git_data_dirs` was removed in GitLab 18.0: the storages are part of "
                 "`gitaly['configuration']` now.",
                 "TLS 1.1 in `nginx['ssl_protocols']`."]},
        {"title": "Fix the password and the protocols",
         "cmd": """confctl --gitlab batch -i <<'EOF'
rm gitlab_rails.initial_root_password
set nginx.ssl_protocols 'TLSv1.2 TLSv1.3'
EOF"""},
        {"title": "A rule for CI",
         "cmd": "confctl --gitlab test \"external_url =~ '^https://' and not exists "
                "gitlab_rails.initial_root_password\"",
         "why": ["Exit 0: both hold now. `git_data_dirs` waits for the move to "
                 "`gitaly['configuration']`."]},
    ]),
]
