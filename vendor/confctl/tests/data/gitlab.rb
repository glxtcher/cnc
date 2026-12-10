## GitLab configuration settings
##! Docs: https://docs.gitlab.com/omnibus/settings/configuration.html

external_url 'http://gitlab.example.com'

### Default Timezone
# gitlab_rails['time_zone'] = 'UTC'

gitlab_rails['gitlab_shell_ssh_port'] = 2222  # sshd of the host on 22
gitlab_rails['initial_root_password'] = "s3cret"

### Email
gitlab_rails['smtp_enable'] = false
gitlab_rails['smtp_port'] = 587  # submission
gitlab_rails['smtp_enable'] = true
gitlab_rails['env'] = {
  'TZ' => 'Europe/Berlin',
}

### LDAP
gitlab_rails['ldap_servers'] = YAML.load <<-'EOS'
  main:
    label: 'LDAP'
    host: 'ldap.example.com'
EOS

git_data_dirs({ "default" => { "path" => "/var/opt/gitlab/git-data" } })
prometheus['flags'] = { 'storage.tsdb.path' => '/var/opt/gitlab/prometheus/data' }

### Web server
nginx['listen_addresses'] = ['*', '[::]']
# nginx['listen_port'] = nil
nginx['ssl_protocols'] = "TLSv1.1 TLSv1.2 TLSv1.3"
roles ['application_role']
