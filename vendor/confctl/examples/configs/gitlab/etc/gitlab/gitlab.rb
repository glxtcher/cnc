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
