# gitlab: gitlab.rb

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

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Changing](#level-2-changing)
3. [Analysing](#level-3-analysing)

## The config these examples start from

The files are in [configs/gitlab/](configs/gitlab/); here they are where the application keeps them.

<details><summary><code>/etc/gitlab/gitlab.rb</code></summary>

```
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
```

</details>

## Level 1: Reading

Settings by their path, in confctl's spelling or Ruby's.

### 1.1 Every setting

```console
$ confctl --gitlab list
external_url = http://gitlab.example.com
gitlab_rails.gitlab_shell_ssh_port = 2222
gitlab_rails.initial_root_password = Ch4nge-me
gitlab_rails.gitlab_email_from = gitlab@example.com
gitlab_rails.ldap_enabled = true
gitlab_rails.ldap_servers = YAML.load <<-'EOS' main: label: 'LDAP' host: 'ldap.example.com' port: 636 EOS
git_data_dirs = { "default" => { "path" => "/var/opt/gitlab/git-data" } }
nginx.listen_addresses = *, [::]
nginx.ssl_protocols = TLSv1.1 TLSv1.2 TLSv1.3
puma.worker_processes = 4
```

- `gitlab_rails['ldap_servers']` holds a heredoc: one value, shown on one line here; `get` shows it as written.

### 1.2 The URL

```console
$ confctl --gitlab get -q external_url
http://gitlab.example.com
```

- `external_url 'x'` is a method call in Ruby; for confctl it is the setting `external_url`.

### 1.3 A setting in Ruby's spelling

```console
$ confctl --gitlab get -q "gitlab_rails['gitlab_shell_ssh_port']"
2222
```

- The same as `gitlab_rails.gitlab_shell_ssh_port`. Paste a line of the GitLab documentation and it is a PATH.

### 1.4 One address of a list

```console
$ confctl --gitlab get -q 'nginx.listen_addresses[1]'
[::]
```

- `[N]` is an item of a Ruby array; `get` of the whole list shows `*, [::]`.

### 1.5 A value over several lines, as written

```console
$ confctl --gitlab get -q gitlab_rails.ldap_servers
YAML.load <<-'EOS'
  main:
    label: 'LDAP'
    host: 'ldap.example.com'
    port: 636
EOS
```

## Level 2: Changing

New settings go below their commented-out default, which the gitlab.rb
template has for nearly every setting.

### 2.1 The time zone

```console
$ confctl --gitlab set gitlab_rails.time_zone Europe/Berlin -i
/etc/gitlab/gitlab.rb: updated
```

- The new line goes right below `# gitlab_rails['time_zone'] = 'UTC'`, and is written as Ruby: `'Europe/Berlin'`.

### 2.2 HTTPS

```console
$ confctl --gitlab set external_url https://gitlab.example.com -i
/etc/gitlab/gitlab.rb: updated
```

- With `https://`, Omnibus gets a Let's Encrypt certificate on its own.

### 2.3 One more address to listen on

```console
$ confctl --gitlab set nginx.listen_addresses --add 192.0.2.10 -i
/etc/gitlab/gitlab.rb: updated
```

- `--add` appends an item to the array, quoted like the items there.

### 2.4 Mail, in one batch

```console
$ confctl --gitlab batch -i <<'EOF'
  set gitlab_rails.smtp_enable true
  set gitlab_rails.smtp_address smtp.example.com
  set gitlab_rails.smtp_port 587
  set gitlab_rails.smtp_tls false
  set gitlab_rails.smtp_enable_starttls_auto true
  EOF
/etc/gitlab/gitlab.rb: updated
```

- `true`, `false` and numbers are written bare, as Ruby values; `smtp.example.com` is a string: `'smtp.example.com'`.
- Each setting goes below its commented-out default where there is one, else next to the `gitlab_rails` setting whose name is closest: `smtp_tls` after `smtp_port`.

### 2.5 Where they went

```console
$ sed -n '/Email/,/git_data_dirs/p' /etc/gitlab/gitlab.rb
### Email Settings
# gitlab_rails['smtp_enable'] = true
gitlab_rails['smtp_enable'] = true
gitlab_rails['smtp_enable_starttls_auto'] = true
# gitlab_rails['smtp_address'] = "smtp.server"
gitlab_rails['smtp_address'] = 'smtp.example.com'
# gitlab_rails['smtp_port'] = 465
gitlab_rails['smtp_port'] = 587
gitlab_rails['smtp_tls'] = false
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
```

### 2.6 A string that looks like a number

```console
$ confctl --gitlab set gitlab_rails.gitlab_shell_ssh_port "'2222'" -n
--- a/etc/gitlab/gitlab.rb
+++ b/etc/gitlab/gitlab.rb
@@ -8,7 +8,7 @@
 # gitlab_rails['time_zone'] = 'UTC'
 gitlab_rails['time_zone'] = 'Europe/Berlin'
 
-gitlab_rails['gitlab_shell_ssh_port'] = 2222  # sshd of the host keeps 22
+gitlab_rails['gitlab_shell_ssh_port'] = '2222'  # sshd of the host keeps 22
 gitlab_rails['initial_root_password'] = "Ch4nge-me"
 
 ### Email Settings
```

- A value in quotes is a Ruby literal already and is written as it is. The comment of the line stays.

## Level 3: Analysing

What in this gitlab.rb is insecure or outdated.

### 3.1 lint

```console
$ confctl --gitlab lint
/etc/gitlab/gitlab.rb:12: insecure: gitlab_rails.initial_root_password = ***: the root password stays readable here: remove it once GitLab is set up
/etc/gitlab/gitlab.rb:39: insecure: nginx.ssl_protocols = TLSv1.1 TLSv1.2 TLSv1.3: TLS 1.0 / 1.1 are broken: TLSv1.2 TLSv1.3
/etc/gitlab/gitlab.rb:34: deprecated: git_data_dirs = { "default" => { "path" => "/var/opt/gitlab/git-data" } }: removed in GitLab 18.0: gitaly['configuration'] = { storage: [...] }
(exit 1)
```

- `initial_root_password` is only needed for the first `gitlab-ctl reconfigure`; the password is shown as `***`.
- `git_data_dirs` was removed in GitLab 18.0: the storages are part of `gitaly['configuration']` now.
- TLS 1.1 in `nginx['ssl_protocols']`.

### 3.2 Fix the password and the protocols

```console
$ confctl --gitlab batch -i <<'EOF'
  rm gitlab_rails.initial_root_password
  set nginx.ssl_protocols 'TLSv1.2 TLSv1.3'
  EOF
/etc/gitlab/gitlab.rb: updated
```

### 3.3 A rule for CI

```console
$ confctl --gitlab test "external_url =~ '^https://' and not exists gitlab_rails.initial_root_password"
true
```

- Exit 0: both hold now. `git_data_dirs` waits for the move to `gitaly['configuration']`.
