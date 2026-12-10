"""Tests for confctl and its plugins.  Run: python3 -m unittest discover tests"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA = os.path.join(ROOT, "tests", "data")


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="confctl-test-")
        self.dir = os.path.join(self.tmp, "data")
        shutil.copytree(DATA, self.dir)
        self.env = dict(os.environ, HOME=self.tmp, XDG_CONFIG_HOME=os.path.join(self.tmp, "cfg"),
                        CONFCTL_PLUGIN_PATH="", CONFCTL_HISTORY=os.path.join(self.tmp, "history"),
                        CONFCTL_EDITS=os.path.join(self.tmp, "edits"),
                        CONFCTL_SHADOW=os.path.join(self.tmp, "no-shadow"))  # never /.etc
        stub = os.path.join(self.tmp, "no-systemctl")       # never this machine's services
        with open(stub, "w") as f:
            f.write('#!/bin/sh\n[ "$1" = is-active ] && exit 3\nexit 0\n')
        os.chmod(stub, 0o755)
        self.env["CONFCTL_SYSTEMCTL"] = stub

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def run_cc(self, *args, rc=0):
        p = subprocess.run([sys.executable, os.path.join(ROOT, "bin", "confctl")] + list(args),
                           cwd=self.dir, env=self.env, capture_output=True, text=True,
                           start_new_session=True)      # no terminal: nothing asks
        self.assertEqual(p.returncode, rc, f"confctl {args}: {p.stdout}{p.stderr}")
        return p.stdout, p.stderr

    def out(self, *args, **kw):
        return self.run_cc(*args, **kw)[0].rstrip("\n")

    def val(self, *args, **kw):
        """A plain value: get / mod with -q (no '# File:' header)."""
        return self.out(*args, "-q", **kw)

    def read(self, name):
        with open(os.path.join(self.dir, name)) as f:
            return f.read()


class Apps(Base):
    def test_builtin_apps(self):
        names = [line.split()[0] for line in self.out("apps").splitlines()]
        self.assertEqual(names, ["--directives", "--docker", "--elasticsearch", "--git",
                                 "--gitlab", "--haproxy", "--ini", "--json", "--mysql", "--nginx",
                                 "--npm", "--opensearch", "--php", "--pip", "--redis", "--ruby",
                                 "--ssh", "--sshd", "--systemd", "--toml", "--varnish", "--vcl",
                                 "--yaml"])

    def test_file_after_the_app(self):
        want = "http://127.0.0.1:9090"
        path = "http.server[shop.example.org].location[/api].proxy_pass"
        for args in (("--nginx", "nginx.conf", "get", path),
                     ("--nginx=nginx.conf", "get", path),
                     ("get", path, "--nginx", "nginx.conf"),       # after the action: exists
                     ("-q", "--nginx", "nginx.conf", "get", path)):
            self.assertEqual(self.val(*args), want)
        # the word after --APP is no FILE when it is the action
        _, err = self.run_cc("--nginx", "get", path, rc=1)
        self.assertIn("/etc/nginx/nginx.conf", err)
        _, err = self.run_cc("--ini", "get", "x", rc=2)
        self.assertIn("--ini needs a FILE", err)
        _, err = self.run_cc("--nginx", "nginx.conf", "--ssh", "ssh_config", "get", rc=2)
        self.assertIn("one application at a time", err)
        _, err = self.run_cc("--nginx", "-f", "nginx.conf", "get", rc=2)   # -f is gone
        self.assertIn("-f is gone", err)

    def test_nginx(self):
        self.assertEqual(self.val("--nginx", "nginx.conf", "get",
                                  "http.server[shop.example.org].location[/api].proxy_pass"),
                         "http://127.0.0.1:9090")
        self.assertEqual(self.val("--nginx", "nginx.conf", "get",
                                  "http.server.server_name[1]"), "www.example.com")
        self.assertEqual(self.val("--nginx", "nginx.conf", "get",
                                  "http.keepalive_timeout[0] + 5"), "80")

    def test_ssh(self):
        self.assertEqual(self.val("--ssh", "ssh_config", "get", "Host[github.com].User"), "git")
        self.assertEqual(self.out("--ssh", "ssh_config", "test", "Host[old-box].Port > 22"), "true")

    def test_git(self):
        self.assertEqual(self.val("--git", "gitconfig", "get", "remote.origin.url"),
                         "git@example.com:ada/project.git")

    def test_systemd_dropin(self):
        self.assertEqual(self.val("--systemd", "systemd/app.service", "get",
                                  "Service.Restart", "--files"),
                         "systemd/app.service.d/20-restart.conf: on-failure")

    def test_mysql_includedir(self):
        self.assertEqual(self.val("--mysql", "mysql/my.cnf", "get", "mysqld.port", "--files"),
                         "mysql/conf.d/60-local.cnf: 3307")

    def test_php(self):
        f = ("--php", "php/php.ini")
        self.assertEqual(self.val(*f, "get", "PHP.memory_limit", "--files"),
                         "php/conf.d/99-local.ini: 512M")
        self.assertEqual(self.val(*f, "get", "PHP.ldap.max_links"), "-1")
        self.assertEqual(self.val(*f, "get", "PHP.error_log"), '"/var/log/php;x.log"')
        self.assertEqual(self.val(*f, "--no-include", "get", "PHP.memory_limit"), "128M")
        self.assertEqual(self.val(*f, "get", "mail function.mail.add_x_header"), "Off")

    def test_docker(self):
        self.assertEqual(self.val("--docker", "daemon.json", "get", "log-opts.max-size"), "10m")

    def test_include_option(self):
        os.makedirs(os.path.join(self.dir, "mysql", "extra"))
        with open(os.path.join(self.dir, "mysql", "extra", "x.cnf"), "w") as f:
            f.write("[mysqld]\nport = 3399\n")
        self.assertEqual(self.val("--mysql", "mysql/my.cnf", "--include", "extra",
                                  "get", "mysqld.port", "--files"),   # from the file's dir
                         "mysql/extra/x.cnf: 3399")

    def test_format_option(self):
        self.assertEqual(self.val("--ini", "php/php.ini", "get",
                                  "PHP.ldap.max_links"), "-1")


class Writing(Base):
    def test_dry_run_is_default(self):
        before = self.read("gitconfig")
        out, err = self.run_cc("--git", "gitconfig", "set", "user.name", "Bob")
        self.assertIn("+\tname = Bob", out)
        self.assertIn("dry run", err)
        self.assertEqual(self.read("gitconfig"), before)

    def test_in_place_with_backup(self):
        before = self.read("ssh_config")
        self.run_cc("--ssh", "ssh_config", "set", "Host[old-box].Port", "22", "-i.bak")
        self.assertIn("    Port 22\n", self.read("ssh_config"))
        self.assertEqual(self.read("ssh_config.bak"), before)

    def test_set_in_last_loaded_file(self):
        self.run_cc("--mysql", "mysql/my.cnf", "set", "mysqld.port", "3310", "-i")
        self.assertIn("port = 3310", self.read("mysql/conf.d/60-local.cnf"))
        self.assertIn("port = 3306", self.read("mysql/my.cnf"))

    def test_calculation(self):
        self.run_cc("--mysql", "mysql/my.cnf", "set", "mysqld.innodb_buffer_pool_size *= 2", "-i")
        self.assertIn("innodb_buffer_pool_size = 2G", self.read("mysql/my.cnf"))

    def test_fmt_is_idempotent(self):
        for args in (("--nginx", "nginx.conf"), ("--ssh", "ssh_config"),
                     ("--git", "gitconfig"), ("--systemd", "systemd/app.service"),
                     ("--mysql", "mysql/my.cnf"), ("--php", "php/php.ini"),
                     ("--docker", "daemon.json")):
            listing = self.out(*args, "list")
            self.run_cc(*args, "fmt", "-i", "-q")
            self.run_cc(*args, "fmt", "--check")
            self.assertEqual(self.out(*args, "list"), listing, args)


class BlockPlacement(Base):
    def write(self, name, text):
        with open(os.path.join(self.dir, name), "w") as f:
            f.write(text)

    def test_new_ssh_host_goes_before_host_star(self):
        self.write("c", "Host a\n    User x\n\n# defaults\nHost *\n    User y\n")
        self.run_cc("--ssh", "c", "set", "Host[b].User", "z", "-i")
        self.assertEqual(self.read("c"), "Host a\n    User x\n\nHost b\n    User z\n\n"
                                         "# defaults\nHost *\n    User y\n")
        self.assertEqual(self.val("--ssh", "c", "get", "Host[b].User"), "z")

    def test_php_conf_d_settings_count_as_php(self):
        os.makedirs(os.path.join(self.dir, "php8", "conf.d"))
        self.write("php8/php.ini", "[PHP]\nmemory_limit = 128M\n")
        self.write("php8/conf.d/20-x.ini", "; local\nextension=intl.so\nmemory_limit=512M\n")
        self.assertEqual(self.val("--php", "php8/php.ini", "get", "PHP.memory_limit"), "512M")
        self.run_cc("--php", "php8/php.ini", "set", "PHP.opcache.enable", "1", "-i")
        self.assertEqual(self.read("php8/conf.d/20-x.ini"),
                         "; local\nextension=intl.so\nmemory_limit=512M\nopcache.enable=1\n")
        self.run_cc("--php", "php8/php.ini", "fmt", "-i")
        self.assertNotIn("[PHP]", self.read("php8/conf.d/20-x.ini"))

    def test_fmt_uses_the_formats_own_indentation(self):
        self.write("g.cfg", "[user]\n    name = Ada\n")
        self.run_cc("--git", "g.cfg", "fmt", "-i")
        self.assertEqual(self.read("g.cfg"), "[user]\n\tname = Ada\n")
        self.run_cc("--git", "g.cfg", "fmt", "--indent", "2", "-i")
        self.assertEqual(self.read("g.cfg"), "[user]\n  name = Ada\n")
        self.write("s.cfg", "Host a\n\tUser x\n")
        self.run_cc("--ssh", "s.cfg", "fmt", "-i")
        self.assertEqual(self.read("s.cfg"), "Host a\n    User x\n")

    def test_json_keeps_one_line_arrays_and_objects(self):
        text = ('{\n  "label": "a\\"[b{",\n  "dns": ["192.0.2.53"],\n  "pairs": [[1, 2], [3]],\n'
                '  "none": [],\n  "empty": {},\n  "pools": [\n    {"base": "x", "size": 24}\n  ],\n'
                '  "log": {\n    "max": "10m"\n  }\n}\n')
        self.write("d.json", text)
        self.run_cc("--docker", "d.json", "set", "dns", "198.51.100.53", "--add", "-i")
        self.run_cc("--docker", "d.json", "set", "pools[0].size", "20", "-i")
        self.run_cc("--docker", "d.json", "set", "log.file", "3", "-i")
        self.assertEqual(self.read("d.json"), text
                         .replace('["192.0.2.53"]', '["192.0.2.53", "198.51.100.53"]')
                         .replace('"size": 24', '"size": 20')
                         .replace('"max": "10m"\n', '"max": "10m",\n    "file": 3\n'))
        self.write("c.json", '{"a": [1, 2], "b": {"c": true}}\n')
        self.run_cc("--json", "c.json", "set", "b.d", "x", "-i")
        self.assertEqual(self.read("c.json"), '{"a": [1, 2], "b": {"c": true, "d": "x"}}\n')
        self.write("p.json", '{\n  "tls": { "on": false },\n  "hosts": [ "a" ]\n}\n')
        self.run_cc("--json", "p.json", "set", "tls.on", "true", "-i")
        self.run_cc("--json", "p.json", "set", "hosts", "b", "--add", "-i")
        self.assertEqual(self.read("p.json"), '{\n  "tls": { "on": true },\n  "hosts": [ "a", "b" ]\n}\n')

    def test_list_puts_a_continued_value_on_one_line(self):
        self.write("p.conf", "[global]\nextra-index-url =\n    https://a.example\n"
                             "    https://b.example\n")
        self.assertEqual(self.out("--pip", "p.conf", "list"),
                         "global.extra-index-url = https://a.example https://b.example")
        self.assertEqual(self.val("--pip", "p.conf", "get", "global.extra-index-url"),
                         "https://a.example\nhttps://b.example")

    def test_nginx_a_value_it_would_not_read_back_is_quoted(self):
        n = ("--nginx", "nginx.conf")
        for path, value in (("http.motd", "it's"), ("http.note", "a;b"), ("http.x", "a #b"),
                            ("http.y", "a {b}")):
            self.run_cc(*n, "set", path, value, "-i", "-q", "--new")
        text = self.read("nginx.conf")
        for line in ('motd "it\'s";', 'note "a;b";', 'x "a #b";', 'y "a {b}";'):
            self.assertIn(line, text)
        self.run_cc(*n, "set", "http.server[example.com].server_name[1]", "o'neil.example.com",
                    "-i", "-q")
        self.assertIn('"o\'neil.example.com"', self.read("nginx.conf"))
        self.assertEqual(self.val(*n, "get", "http.server[example.com].server_name[1]"),
                         "o'neil.example.com")
        self.run_cc(*n, "set", "http.log_format", "main '$remote_addr - $x'", "-i", "-q", "--new")
        self.assertIn("log_format main '$remote_addr - $x';", self.read("nginx.conf"))  # as given
        self.assertIn('http.motd = "it\'s"', self.out(*n, "list"))          # it reads back

    def test_nginx_fmt_path_reindents_only_that_block(self):
        text = ("http {\n    log_format  main  '$a '\n                      '$b';\n\n"
                "    keepalive_timeout  65;  # seconds\n\n    # the main site\n"
                "    server {\n        server_name example.com;\n\n"
                "    \tlisten 127.0.0.1:443;\n        location / {\n"
                "              root /srv/www;   # docs\n    \t}\n    \t}\n}\n")
        self.write("m.conf", text)
        self.run_cc("--nginx", "m.conf", "fmt", "http.server[example.com]", "-i", "-q")
        self.assertEqual(self.read("m.conf"), text.split("    server {")[0] +
                         "    server {\n        server_name example.com;\n\n"
                         "        listen 127.0.0.1:443;\n        location / {\n"
                         "            root /srv/www;   # docs\n        }\n    }\n}\n")
        self.assertIn("no change", self.run_cc("--nginx", "m.conf", "fmt", "http.server")[1])
        self.assertIn("names no block", self.run_cc("--nginx", "m.conf", "fmt", "http.nope",
                                                    rc=1)[1])
        self.write("a.ini", "[a]\nx=1\n")
        self.assertIn("a whole file only", self.run_cc("--ini", "a.ini", "fmt", "a", rc=2)[1])

    def test_parts_of_a_continued_value_keep_their_lines(self):
        head = "[install]\ntrusted-host =\n"
        self.write("p.conf", head + "    a.example\n    b.example\nx = 1\n")
        self.run_cc("--pip", "p.conf", "set", "install.trusted-host[2]", "c.example", "-i")
        self.assertEqual(self.read("p.conf"),
                         head + "    a.example\n    b.example\n    c.example\nx = 1\n")
        self.run_cc("--pip", "p.conf", "rm", "install.trusted-host[0]", "-i")
        self.run_cc("--pip", "p.conf", "set", "install.trusted-host[0]", "d.example", "-i")
        self.assertEqual(self.read("p.conf"), head + "    d.example\n    c.example\nx = 1\n")
        self.assertEqual(self.val("--pip", "p.conf", "get", "install.trusted-host[1]"),
                         "c.example")

    def test_new_setting_by_selector_starts_with_its_word(self):
        self.write("c.conf", "server a.example iburst\n")
        self.run_cc("--directives", "c.conf", "set", "server[b.example]", "iburst", "-i")
        self.run_cc("--directives", "c.conf", "set", "server[c.example]", "c.example prefer", "-i")
        self.assertEqual(self.read("c.conf"), "server a.example iburst\nserver b.example iburst\n"
                                              "server c.example prefer\n")
        self.assertEqual(self.val("--directives", "c.conf", "get", "server[b.example][1]"),
                         "iburst")

    def test_rm_keeps_the_comment_of_the_next_block(self):
        self.write("c.ini", "# about a\n[a]\nx = 1\n\n# about b\n[b]\ny = 2\n\n"
                            "# about c\n[c]\nz = 3\n")
        self.run_cc("--ini", "c.ini", "rm", "b", "-i")
        self.assertEqual(self.read("c.ini"), "# about a\n[a]\nx = 1\n\n# about c\n[c]\nz = 3\n")
        self.run_cc("--ini", "c.ini", "rm", "a", "-i")
        self.assertEqual(self.read("c.ini"), "# about c\n[c]\nz = 3\n")


class DirectoryScan(Base):
    def make(self, files):
        for name, text in files.items():
            path = os.path.join(self.dir, "scan", name)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w") as f:
                f.write(text)

    def test_no_directive_loads_the_directory_tree(self):
        self.make({"my.cnf": "[mysqld]\nport = 3306\n",
                   "conf.d/50-a.cnf": "[mysqld]\nport = 3307\n",
                   "conf.d/deep/60-b.cnf": "[mysqld]\nmax_connections = 99\n",
                   ".hidden/z.cnf": "[mysqld]\nport = 1\n",
                   "conf.d/70-old.cnf.bak": "[mysqld]\nport = 2\n",
                   "notes.txt": "port = 3\n"})
        self.assertEqual(self.out("--mysql", "scan/my.cnf", "list", "--all", "--files"),
                         "scan/my.cnf: mysqld.port = 3306\n"
                         "scan/conf.d/50-a.cnf: mysqld.port = 3307\n"
                         "scan/conf.d/deep/60-b.cnf: mysqld.max_connections = 99")
        self.assertEqual(self.out("--mysql", "scan/my.cnf", "--no-include", "get",
                                  "mysqld.port"), "3306")

    def test_a_file_named_on_its_own_is_not_a_main_config(self):
        self.make({"my.cnf": "[client-server]\n",
                   "mariadb.conf.d/50-server.cnf": "[mysqld]\nbind-address = 127.0.0.1\n",
                   "mariadb.conf.d/50-mysql-clients.cnf": "[mysqldump]\nquick\n",
                   "mariadb.conf.d/zz-local.cnf": "[mysqld]\nbind-address = 0.0.0.0\n"
                                                  "[mysqldump]\nskip-lock-tables\n"})
        f = ("--mysql", "scan/mariadb.conf.d/50-server.cnf")
        self.assertEqual(self.val(*f, "get", "mysqld.bind-address"), "127.0.0.1")
        self.assertEqual(self.out(*f, "list", "--files"),
                         "scan/mariadb.conf.d/50-server.cnf: mysqld.bind-address = 127.0.0.1")
        self.run_cc(*f, "get", "mysqldump", rc=1)
        # its siblings come in through the main config, or --include
        self.assertEqual(self.val(*f, "--include", "*.cnf", "get",          # from its dir
                                  "mysqld.bind-address"), "0.0.0.0")
        self.assertEqual(self.val("--mysql", "scan/my.cnf", "get", "mysqld.bind-address"),
                         "0.0.0.0")

    def test_a_directive_turns_the_scan_off(self):
        self.make({"my.cnf": "[mysqld]\nport = 3306\n!includedir conf.d/deep\n",
                   "conf.d/50-a.cnf": "[mysqld]\nport = 3307\n",
                   "conf.d/deep/60-b.cnf": "[mysqld]\nmax_connections = 99\n"})
        self.assertEqual(self.out("--mysql", "scan/my.cnf", "get", "mysqld.port"), "3306")
        self.assertEqual(self.out("--mysql", "scan/my.cnf", "get",
                                  "mysqld.max_connections"), "99")

    def test_formats_that_do_not_scan(self):
        self.make({"a.service": "[Service]\nRestart=no\n",
                   "b.service": "[Service]\nRestart=always\n",
                   "pip.conf": "[global]\ntimeout = 60\n",
                   "nginx.conf": "events {\n}\n"})
        self.assertEqual(self.out("--systemd", "scan/a.service", "get", "Service.Restart"),
                         "no")
        self.assertEqual(self.out("--pip", "scan/pip.conf", "list", "--files"),
                         "scan/pip.conf: global.timeout = 60")

    def test_shared_directories_are_not_scanned(self):
        sys.path.insert(0, ROOT)
        try:
            from confctl.core import config_tree
            self.assertEqual(config_tree("/etc/my.cnf", (".cnf",)), [])
            self.assertEqual(config_tree(os.path.expanduser("~/.my.cnf"), (".cnf",)), [])
        finally:
            sys.path.remove(ROOT)


class Mod(Base):
    def test_mod_without_value_shows_like_get(self):
        args = ("--nginx", "nginx.conf")
        path = "http.server[?listen =~ 80].location.proxy_pass"
        out, err = self.run_cc(*args, "get", path)          # headers on stderr
        self.assertEqual(self.run_cc(*args, "mod", path), (out, err))
        out, err = self.run_cc(*args, "mod", "http.server.location[/api].proxy_pass")
        self.assertEqual(out, "http://127.0.0.1:8080\nhttp://127.0.0.1:9090\n")
        self.assertTrue(err.startswith("# File: nginx.conf\n#\n\n"))
        self.assertIn("# http.server[example.com].location[/api].proxy_pass", err)
        self.assertEqual(self.run_cc(*args, "mod"),
                         (self.read("nginx.conf"), "# File: nginx.conf\n#\n\n"))

    def test_mod_with_value_sets_like_set(self):
        for words in (("PHP.ldap.max_links", "5"), ("PHP.memory_limit *= 2",)):
            self.assertEqual(self.run_cc("--php", "php/php.ini", "mod", *words),
                             self.run_cc("--php", "php/php.ini", "set", *words))
        before = self.read("php/php.ini")
        self.assertEqual(self.val("--php", "php/php.ini", "mod", "PHP.ldap.max_links", "-i"),
                         "-1")
        self.assertEqual(self.read("php/php.ini"), before)
        self.run_cc("--php", "php/php.ini", "mod", "PHP.ldap.max_links", "5", "-i")
        self.assertIn("ldap.max_links = 5", self.read("php/php.ini"))

    def test_mod_calculation_and_new_block(self):
        self.assertEqual(self.val("--mysql", "mysql/my.cnf", "mod",
                                  "mysqld.innodb_buffer_pool_size / 4"), "256M")
        out, _ = self.run_cc("--ssh", "ssh_config", "mod", "Host[new]")
        self.assertIn("+Host new", out)

    def test_mod_if_without_value_shows(self):
        v = ("--varnish", "default.vcl")
        before = self.read("default.vcl")
        out, err = self.run_cc(*v, "mod", "backend[default].host",
                               "--if", "backend[default].host[?@ =~ ^127.]")
        self.assertEqual((out, err), ("127.0.0.1\n", "# File: default.vcl\n#\n\n"))
        out, err = self.run_cc(*v, "mod", "backend[default].host",
                               "--if", "backend[default].host[?@ =~ ^10.]", rc=1)
        self.assertEqual(out, "")
        self.assertIn("condition not met", err)
        self.assertEqual(self.val("--nginx", "nginx.conf", "get", "http.server.listen",
                                  "--unless", "http.server.listen =~ 443"), "80")
        self.run_cc(*v, "mod", "backend[default].host", "10.1.1.1", "-i",
                    "--if", "backend[default].host[?@ =~ ^127.]")
        self.assertIn('.host = "10.1.1.1";', self.read("default.vcl"))
        self.assertNotEqual(before, self.read("default.vcl"))

    def test_setting_never_becomes_a_block(self):
        before = self.read("default.vcl")
        for args in (("set", "backend[default].host"), ("mod", "backend[default].nope")):
            _, err = self.run_cc("--varnish", "default.vcl", *args, "-i", rc=2)
            self.assertIn("give it a VALUE", err)
        _, err = self.run_cc("--nginx", "nginx.conf", "set", "http.keepalive_timeout", rc=2)
        self.assertIn("is a setting, not a block", err)
        self.assertEqual(before, self.read("default.vcl"))
        self.run_cc("--varnish", "default.vcl", "set", "backend[api].probe.interval", "5s", "-i")
        self.assertIn('.port = "9000";\n\n    .probe = {\n        .interval = 5s;\n    }\n}',
                      self.read("default.vcl"))

    def test_set_without_value_is_unchanged(self):
        _, err = self.run_cc("--php", "php/php.ini", "set", "PHP.ldap.max_links", rc=2)
        self.assertIn("give it a VALUE", err)
        _, err = self.run_cc("--ssh", "ssh_config", "set", "Host[github.com]")
        self.assertIn("no change", err)

    def test_file_header_per_result(self):
        out, err = self.run_cc("--mysql", "mysql/my.cnf", "get", "mysqld.port")
        self.assertEqual((out, err), ("3307\n", "# File: mysql/conf.d/60-local.cnf\n#\n\n"
                                      "#\n# overridden:\n#   main:mysqld.port = 3306\n"))
        for action in ("mod", "show"):              # every action: headers on stderr
            out, err = self.run_cc("--mysql", "mysql/my.cnf", action, "mysqld.port")
            self.assertTrue(err.startswith("# File: mysql/conf.d/60-local.cnf\n#\n\n"))
            self.assertNotIn("# File", out)
        _, err = self.run_cc("--mysql", "mysql/my.cnf", "mod", "mysqld")
        self.assertEqual([l for l in err.splitlines() if l.startswith("# File:")],
                         ["# File: mysql/my.cnf", "# File: mysql/conf.d/60-local.cnf"])
        self.assertEqual(self.out("--mysql", "mysql/my.cnf", "get", "mysqld.port", "--files"),
                         "mysql/conf.d/60-local.cnf: 3307")
        self.assertEqual(self.out("--mysql", "mysql/my.cnf", "get", "mysqld.port + 1"), "3308")

    def test_get_without_path(self):
        out, err = self.run_cc("--mysql", "mysql/my.cnf", "mod")
        self.assertEqual(out, self.read("mysql/my.cnf") + self.read("mysql/conf.d/60-local.cnf"))
        self.assertEqual(err, "# File: mysql/my.cnf\n#\n\n\n# File: mysql/conf.d/60-local.cnf\n#\n\n")
        out, err = self.run_cc("--git", "gitconfig", "get")     # get: headers on stderr
        self.assertEqual((out, err), (self.read("gitconfig"), "# File: gitconfig\n#\n\n"))
        self.assertEqual(self.val("--git", "gitconfig", "get", "-q") + "\n",
                         self.read("gitconfig"))


class Plugins(Base):
    def plugin(self, name, code, where="ext"):
        d = os.path.join(self.tmp, where, name)
        os.makedirs(d)
        with open(os.path.join(d, "__init__.py"), "w") as f:
            f.write(textwrap.dedent(code))
        self.env["CONFCTL_PLUGIN_PATH"] = os.path.join(self.tmp, where)
        return d

    def test_new_app_and_format(self):
        self.plugin("redis", '''
            from confctl.api import App, LineFormat, Node

            class Redis(LineFormat):
                sep, comments = " ", "#"

                def parse(self, text):
                    root = Node("section")
                    for line in text.splitlines():
                        s = line.strip()
                        kind = "blank" if not s else "comment" if s[0] == "#" else None
                        root.children.append(Node(kind, raw=line) if kind
                                             else self.entry_line(line, r"(\\S+)(\\s+)"))
                    return root

                def render(self, root):
                    return "".join((n.raw if n.raw is not None else f"{n.name} {n.value}") + "\\n"
                                   for n in root.children)

            def register(confctl):
                confctl.add_format("redis", Redis())
                confctl.add_app(App(description="Redis", format="redis",
                                    files=["/etc/redis/redis.conf"]))
            ''')
        with open(os.path.join(self.dir, "redis.conf"), "w") as f:
            f.write("# Redis\nport 6379\nmaxmemory 1gb\n")
        self.assertIn("--redis", self.out("apps"))
        self.assertEqual(self.val("--redis", "redis.conf", "get", "maxmemory"), "1gb")
        self.run_cc("--redis", "redis.conf", "set", "maxmemory *= 2", "-i")
        self.assertEqual(self.read("redis.conf"), "# Redis\nport 6379\nmaxmemory 2gb\n")
        self.assertIn("redis", self.out("--help"))

    def test_app_on_existing_format(self):
        self.plugin("myapp", '''
            from confctl.api import App
            def register(confctl):
                confctl.add_app(App(format="ssh", files=["~/myapp.conf"]))
            ''')
        self.assertEqual(self.val("--myapp", "ssh_config", "get", "Host[github.com].User"), "git")

    def test_override_builtin(self):
        d = self.plugin("nginx", '''
            from confctl.api import App
            def register(confctl):
                confctl.add_app(App(name="nginx", description="local nginx", format="nginx",
                                    files=["/opt/nginx/nginx.conf"]))
            ''')
        line = next(x for x in self.out("apps").splitlines() if x.startswith("--nginx"))
        self.assertIn("local nginx", line)
        self.assertIn(d, line)

    def test_broken_plugins_are_left_out(self):
        self.plugin("broken", "import no_such_module\n")
        self.plugin("newer", "CONFCTL_API = 99\ndef register(confctl): pass\n")
        self.plugin("noreg", "X = 1\n")
        self.plugin("files", '''
            from confctl.api import App
            def register(confctl):
                confctl.add_app(App(name="files"))
            ''')
        self.plugin("badfmt", '''
            from confctl.api import App
            def register(confctl):
                confctl.add_app(App(format="nope"))
            ''')
        ww = self.plugin("ww", '''
            from confctl.api import App
            def register(confctl):
                confctl.add_app(App())
            ''')
        os.chmod(os.path.join(ww, "__init__.py"), 0o666)
        out, err = self.run_cc("apps")
        for name in ("broken", "newer", "noreg", "files", "badfmt", "ww"):
            self.assertIn(f"/{name}", err)
        self.assertIn("writable by everyone", err)
        self.assertIn("--git", out)
        self.assertNotIn("--ww", out)
        self.assertEqual(self.val("--git", "gitconfig", "get", "user.name"), "Ada")

    def test_half_registered_plugin_is_rolled_back(self):
        self.plugin("half", '''
            from confctl.api import App
            def register(confctl):
                confctl.add_app(App(name="half"))
                raise RuntimeError("oops")
            ''')
        out, err = self.run_cc("apps")
        self.assertNotIn("--half", out)
        self.assertIn("oops", err)

    def test_registry_api(self):
        sys.path.insert(0, ROOT)
        try:
            from confctl.api import App, Ini
            from confctl.plugin import Registry
            reg = Registry()
            with self.assertRaises(ValueError):
                reg.add_app(App(name="Bad Name"))
            with self.assertRaises(TypeError):
                App(nmae="typo")
            with self.assertRaises(TypeError):
                reg.add_format("x", object())
            reg.add_format("x", Ini())
            reg.add_app(App(name="x", format="x"))
            self.assertIs(reg.format_of(reg.apps["x"]), reg.formats["x"])
        finally:
            sys.path.remove(ROOT)

    def test_glob_default_files(self):
        sys.path.insert(0, ROOT)
        try:
            from confctl.api import App
            for v in ("8.2", "8.10", "7.4"):
                os.makedirs(os.path.join(self.tmp, "php", v))
                open(os.path.join(self.tmp, "php", v, "php.ini"), "w").close()
            app = App(files=[os.path.join(self.tmp, "php", "*", "php.ini")])
            self.assertEqual(app.default_file(), os.path.join(self.tmp, "php", "8.10", "php.ini"))
        finally:
            sys.path.remove(ROOT)


class NewApps(Base):
    """redis, haproxy, varnish, elasticsearch and opensearch."""

    def wrote(self, name, *args):
        """Write with -i; -> the file's new text."""
        self.run_cc(*args, "-i")
        return self.read(name)

    def test_redis(self):
        r = ("--redis", "redis/redis.conf")
        self.assertEqual(self.val(*r, "get", "port"), "6380")           # include local.conf
        self.assertEqual(self.val(*r, "get", "save[2]"), "300")
        self.assertIn("redis/local.conf: maxmemory = 256mb", self.out(*r, "list", "--files"))
        self.assertIn("\nport 7000\n", self.wrote("redis/local.conf", *r, "set", "port", "7000"))
        text = self.wrote("redis/redis.conf", *r, "set", "requirepass", "s3cret")
        self.assertIn("# requirepass foobared\nrequirepass s3cret\n", text)
        text = self.wrote("redis/redis.conf", *r, "set", "--add", "rename-command", 'FLUSHALL ""')
        self.assertIn('rename-command CONFIG ""\nrename-command FLUSHALL ""\n', text)

    def test_haproxy(self):
        h = ("--haproxy", "haproxy/haproxy.cfg")
        self.assertEqual(self.val(*h, "get", "backend[app].server[web1][1]"), "10.0.0.11:8080")
        self.assertEqual(self.val(*h, "get", "defaults.timeout[connect][1]"), "5000")
        self.assertEqual(self.val(*h, "get", "listen[stats].stats[uri][1]"), "/stats")  # conf.d
        text = self.wrote("haproxy/haproxy.cfg", *h, "set", "backend[app].server[web2][1]",
                          "10.0.0.13:8080")
        self.assertIn("    server web2 10.0.0.13:8080 check\n", text)
        text = self.wrote("haproxy/haproxy.cfg", *h, "set", "backend[api].server",
                          "api1 10.0.1.1:9000")
        self.assertTrue(text.endswith("\nbackend api\n    server api1 10.0.1.1:9000\n"))
        self.run_cc(*h, "set", "nosuch.key", "1", rc=2)

    def test_varnish(self):
        v = ("--varnish", "default.vcl")
        orig = self.read("default.vcl")
        self.assertIn("default.vcl: no change", self.run_cc(*v, "fmt")[1] + self.out(*v, "fmt"))
        self.assertEqual(self.val(*v, "get", "backend[default].host"), "127.0.0.1")
        self.assertEqual(self.val(*v, "get", "backend[default].probe.interval"), "5s")
        self.assertEqual(self.val(*v, "get", "acl[purge].ip[1]"), "127.0.0.1")
        self.assertIn("return (purge);", self.val(*v, "get", "sub[vcl_recv]"))
        text = self.wrote("default.vcl", *v, "set", "backend[api].host", "10.0.0.21")
        self.assertIn('.host = "10.0.0.21";', text)
        text = self.wrote("default.vcl", *v, "set", "backend[api].first_byte_timeout", "30s")
        self.assertIn('.port = "9000";\n    .first_byte_timeout = 30s;\n}', text)
        text = self.wrote("default.vcl", *v, "set", "--add", "acl[purge].ip", "10.0.0.0/8")
        self.assertIn('"127.0.0.1";\n    "10.0.0.0"/8;\n}', text)
        text = self.wrote("default.vcl", *v, "set", "backend[img].host", "img.local")
        self.assertLess(text.index("backend img {"), text.index("sub vcl_recv {"))
        self.run_cc(*v, "set", "sub[vcl_recv].x", "1", rc=2)
        self.assertNotIn("sub vcl_backend_response",
                         self.wrote("default.vcl", *v, "rm", "sub[vcl_backend_response]"))
        self.assertNotEqual(orig, self.read("default.vcl"))

    def test_elasticsearch(self):
        e = ("--elasticsearch", "elasticsearch.yml")
        listing = self.out(*e, "list")
        self.assertIn("cluster.name = my-application", listing)
        self.assertIn("xpack.security.http.ssl.keystore.path = certs/http.p12", listing)
        self.assertEqual(self.val(*e, "get", "path.data"), "/var/lib/elasticsearch")
        self.assertEqual(self.val(*e, "get", "discovery.seed_hosts[1]"), "host2")
        self.assertEqual(self.val(*e, "get", "path"),
                         "path:\n  data: /var/lib/elasticsearch\n  logs: /var/log/elasticsearch")
        text = self.wrote("elasticsearch.yml", *e, "set", "path.repo", "/backup")
        self.assertIn("  logs: /var/log/elasticsearch\n  repo: /backup\n#", text)
        text = self.wrote("elasticsearch.yml", *e, "set", "--add", "discovery.seed_hosts", "host3")
        self.assertIn("  - host2\n  - host3\n", text)
        text = self.wrote("elasticsearch.yml", *e, "set", "--add", "node.roles", "ingest")
        self.assertIn("node.roles: [master, data, ingest]\n", text)
        text = self.wrote("elasticsearch.yml", *e, "set", "node.name", "node: one")
        self.assertIn('node.name: "node: one"\n', text)
        self.run_cc(*e, "set", "--add", "http.port", "1", rc=2)
        text = self.wrote("elasticsearch.yml", *e, "rm", "discovery.seed_hosts[0]")
        self.assertIn("discovery.seed_hosts:\n  - host2\n", text)

    def test_opensearch(self):
        o = ("--opensearch", "opensearch.yml")
        self.assertEqual(self.val(*o, "get", "node.name"), "os-node-1")
        text = self.wrote("opensearch.yml", *o, "set", "plugins.security.disabled", "true")
        self.assertIn("\nplugins.security.disabled: true\n", text)

    def test_yaml_refuses_what_it_cannot_keep(self):
        with open(os.path.join(self.dir, "x.yml"), "w") as f:
            f.write("users:\n  - name: a\n    role: b\n")
        self.assertIn("lists of mappings", self.run_cc("--yaml", "x.yml",
                                                     "list", rc=2)[1])
        for text, why in (("a: &x 1\nb: *x\n", "anchors"), ("a: 1\n---\nb: 2\n", "documents")):
            with open(os.path.join(self.dir, "x.yml"), "w") as f:
                f.write(text)
            self.assertIn(why, self.run_cc("--yaml", "x.yml", "list", rc=2)[1])

    def test_yaml_lists_keep_their_quotes_and_new_keys_nest(self):
        with open(os.path.join(self.dir, "c.yml"), "w") as f:
            f.write('services:\n  web:\n    ports:\n      - "80:80"\n    needs: [app]\n')
        y = ("--yaml", "c.yml")
        self.run_cc(*y, "set", "services.web.ports[1]", "443:443", "-i")
        self.run_cc(*y, "set", "services.web.needs[1]", "db", "-i")
        self.run_cc(*y, "set", "services.cache.image", "redis:7", "-i")
        self.run_cc(*y, "set", "services.web.ping", "22:22", "-i")
        self.assertEqual(self.read("c.yml"),
                         'services:\n  web:\n    ports:\n      - "80:80"\n      - "443:443"\n'
                         '    needs: [app, db]\n    ping: "22:22"\n  cache:\n    image: redis:7\n')
        with open(os.path.join(self.dir, "d.yml"), "w") as f:
            f.write("cluster.name: x\n")
        self.run_cc("--yaml", "d.yml", "set", "path.data", "/srv", "-i")
        self.assertEqual(self.read("d.yml"), "cluster.name: x\npath.data: /srv\n")


class Gitlab(Base):
    """--gitlab: gitlab.rb, the Ruby format."""
    G = ("--gitlab", "gitlab.rb")

    def wrote(self, *args):
        self.run_cc(*self.G, *args, "-i", "--no-validate")
        return self.read("gitlab.rb")

    def test_read(self):
        g = self.G
        self.assertEqual(self.val(*g, "get", "external_url"), "http://gitlab.example.com")
        self.assertEqual(self.val(*g, "get", "gitlab_rails.gitlab_shell_ssh_port"), "2222")
        self.assertEqual(self.val(*g, "get", "gitlab_rails['gitlab_shell_ssh_port']"), "2222")
        self.assertEqual(self.val(*g, "get", "gitlab_rails[:smtp_port]"), "587")
        self.assertEqual(self.val(*g, "get", "nginx.listen_addresses"), "*, [::]")
        self.assertEqual(self.val(*g, "get", "nginx.listen_addresses[1]"), "[::]")
        self.assertEqual(self.val(*g, "get", "roles[0]"), "application_role")
        self.assertIn("'storage.tsdb.path' =>", self.val(*g, "get", "prometheus.flags"))
        self.assertIn("label: 'LDAP'", self.val(*g, "get", "gitlab_rails.ldap_servers"))
        self.assertEqual(self.val(*g, "get", "git_data_dirs"),
                         '{ "default" => { "path" => "/var/opt/gitlab/git-data" } }')
        listing = self.out(*g, "list")
        self.assertIn("gitlab_rails.smtp_port = 587", listing)
        self.assertIn("prometheus.flags = { 'storage.tsdb.path' =>", listing)
        self.run_cc(*g, "test", "gitlab_rails.gitlab_shell_ssh_port > 1024")
        self.assertIn("no change", self.run_cc(*g, "fmt")[1])       # Ruby is kept as written

    def test_set_keeps_ruby(self):
        text = self.wrote("set", "gitlab_rails.time_zone", "Europe/Berlin")
        self.assertIn("# gitlab_rails['time_zone'] = 'UTC'\n"
                      "gitlab_rails['time_zone'] = 'Europe/Berlin'\n", text)
        text = self.wrote("set", "external_url", "https://gitlab.example.com")
        self.assertIn("\nexternal_url 'https://gitlab.example.com'\n", text)
        text = self.wrote("set", "nginx['listen_port']", "8080")
        self.assertIn("# nginx['listen_port'] = nil\nnginx['listen_port'] = 8080\n", text)
        text = self.wrote("set", "gitlab_rails.smtp_port", "'587'")     # a string stays one
        self.assertIn("gitlab_rails['smtp_port'] = '587'  # submission\n", text)
        text = self.wrote("set", "gitlab_rails.gitlab_shell_ssh_port", "22")
        self.assertIn("gitlab_rails['gitlab_shell_ssh_port'] = 22  # sshd of the host on 22", text)
        text = self.wrote("set", "gitlab_rails.env.LANG", "C.UTF-8")
        self.assertIn("gitlab_rails['env']['LANG'] = 'C.UTF-8'\n", text)
        text = self.wrote("set", "registry_external_url", "https://registry.example.com")
        self.assertIn("\nregistry_external_url 'https://registry.example.com'\n", text)
        text = self.wrote("set", "gitlab_rails.motd", "it's")
        self.assertIn("gitlab_rails['motd'] = 'it\\'s'\n", text)

    def test_text_that_starts_like_an_array_is_a_string(self):
        text = self.wrote("set", "prometheus.listen_address", "[::]:9090")
        self.assertIn("prometheus['listen_address'] = '[::]:9090'\n", text)
        self.assertEqual(self.val(*self.G, "get", "prometheus.listen_address"), "[::]:9090")
        text = self.wrote("set", "gitlab_rails.x", "[::1]")
        self.assertIn("gitlab_rails['x'] = '[::1]'\n", text)
        text = self.wrote("set", "gitlab_rails.x", "{weird}")
        self.assertIn("gitlab_rails['x'] = '{weird}'\n", text)
        text = self.wrote("set", "gitlab_rails.x", "08")             # no number in Ruby
        self.assertIn("gitlab_rails['x'] = '08'\n", text)
        text = self.wrote("set", "gitlab_rails.x", "{ 'a' => [1, :b], c: nil }")   # Ruby stays
        self.assertIn("gitlab_rails['x'] = { 'a' => [1, :b], c: nil }\n", text)
        text = self.wrote("set", "gitlab_rails.x", "[ENV['X'], 1 * 1024]")
        self.assertIn("gitlab_rails['x'] = [ENV['X'], 1 * 1024]\n", text)

    def test_lists(self):
        text = self.wrote("set", "--add", "nginx.listen_addresses", "10.0.0.1")
        self.assertIn("nginx['listen_addresses'] = ['*', '[::]', '10.0.0.1']\n", text)
        text = self.wrote("set", "nginx.listen_addresses[3]", "10.0.0.2")
        self.assertIn("['*', '[::]', '10.0.0.1', '10.0.0.2']\n", text)
        text = self.wrote("rm", "nginx.listen_addresses[0]")
        self.assertIn("nginx['listen_addresses'] = ['[::]', '10.0.0.1', '10.0.0.2']\n", text)
        text = self.wrote("set", "roles", "['redis_master_role', 'application_role']")
        self.assertIn("\nroles ['redis_master_role', 'application_role']\n", text)
        self.assertEqual(self.val(*self.G, "get", "roles[0]"), "redis_master_role")
        self.run_cc(*self.G, "set", "--add", "external_url", "x", rc=2)

    def test_rm_takes_the_whole_statement(self):
        text = self.wrote("rm", "gitlab_rails.ldap_servers")
        self.assertNotIn("EOS", text)
        self.assertNotIn("label: 'LDAP'", text)
        text = self.wrote("rm", "gitlab_rails.env")
        self.assertNotIn("Europe/Berlin", text)

    def test_a_comment_after_a_value_over_several_lines(self):
        with open(os.path.join(self.dir, "c.rb"), "w") as f:
            f.write("nginx['listen_addresses'] = [\n  '*', # all\n  '[::]'\n] # every address\n"
                    "gitlab_rails['x'] = <<~EOS # doc\n  a\nEOS\n")
        c = ("--gitlab", "c.rb")
        self.assertEqual(self.val(*c, "get", "nginx.listen_addresses"),
                         "[\n  '*', # all\n  '[::]'\n]")
        self.assertEqual(self.val(*c, "get", "gitlab_rails.x"), "<<~EOS # doc\n  a\nEOS")
        self.assertIn("no change", self.run_cc(*c, "fmt")[1])
        self.run_cc(*c, "set", "nginx.listen_addresses", "['*']", "-i", "--no-validate")
        self.assertEqual(self.read("c.rb").splitlines()[0],
                         "nginx['listen_addresses'] = ['*'] # every address")

    def test_undo_of_a_setting_keeps_its_ruby_type(self):
        with open(os.path.join(self.dir, "u.rb"), "w") as f:
            f.write("nginx['listen_port'] = '8080'\ngitlab_rails['time_zone'] = \"UTC\"\n")
        u = ("--gitlab", "u.rb")
        self.run_cc(*u, "set", "nginx.listen_port", "9090", "-i", "-q", "--no-validate")
        self.run_cc(*u, "set", "gitlab_rails.time_zone", "Europe/Berlin", "-i", "-q", "--no-validate")
        self.run_cc(*u, "undo", "nginx.listen_port", "-i", "-q", "--no-validate")
        self.run_cc(*u, "undo", "gitlab_rails.time_zone", "-i", "-q", "--no-validate")
        self.assertEqual(self.read("u.rb"),
                         "nginx['listen_port'] = '8080'\ngitlab_rails['time_zone'] = \"UTC\"\n")

    def test_other_ruby_is_refused(self):
        with open(os.path.join(self.dir, "x.rb"), "w") as f:
            f.write("external_url 'https://a'\nif true\n  nginx['enable'] = false\nend\n")
        self.assertIn("line 2: this Ruby is not read", self.run_cc("--ruby", "x.rb", "list",
                                                                   rc=2)[1])

    def test_lint(self):
        out = self.out(*self.G, "lint", rc=1)
        self.assertIn("insecure: external_url = http://gitlab.example.com", out)
        self.assertIn("insecure: gitlab_rails.initial_root_password = ***", out)
        self.assertIn("insecure: nginx.ssl_protocols", out)
        self.assertIn("deprecated: git_data_dirs", out)
        self.assertIn("repeated: gitlab_rails.smtp_enable", out)
        self.assertNotIn("s3cret", out)

    @unittest.skipUnless(shutil.which("ruby"), "needs ruby")
    def test_ruby_check(self):
        err = self.run_cc(*self.G, "set", "gitlab_rails.x", "[1,", "--literal", "-i", rc=2)[1]
        self.assertIn("ruby -c gitlab.rb fails with this change", err)
        self.run_cc(*self.G, "set", "gitlab_rails.x", "1", "-i")


class TomlFormat(Base):
    """--toml: tables, dotted keys, arrays, arrays of tables."""
    T = ("--toml", "c.toml")
    TEXT = textwrap.dedent("""\
        # demo
        title = "Demo"
        version = "1.0"

        [owner]
        name = "Tom"   # the owner
        dob = 1979-05-27T07:32:00-08:00

        [database]
        ports = [ 8000, 8001 ]
        data = [ ["delta", "phi"], [3.14] ]
        limits = { cpu = 79.5 }

        [servers.alpha]
        ip = "10.0.0.1"
        tls.enabled = true

        [servers."beta.example"]
        ip = '10.0.0.2'

        [[products]]
        name = "Hammer"

        [[products]]
        name = "Nail"

        [project]
        dependencies = [
            "requests>=2",
            "click",
        ]
        description = \"\"\"
        Two
        lines\"\"\"
        """)

    def setUp(self):
        super().setUp()
        with open(os.path.join(self.dir, "c.toml"), "w") as f:
            f.write(self.TEXT)

    def wrote(self, *args):
        self.run_cc(*self.T, *args, "-i")
        return self.read("c.toml")

    def test_read(self):
        t = self.T
        self.assertIn("no change", self.run_cc(*t, "fmt")[1])        # kept as written
        self.assertEqual(self.val(*t, "get", "owner.name"), "Tom")
        self.assertEqual(self.val(*t, "get", "servers.alpha.tls.enabled"), "true")
        self.assertEqual(self.val(*t, "get", 'servers["beta.example"].ip'), "10.0.0.2")
        self.assertEqual(self.val(*t, "get", "servers.beta\\.example.ip"), "10.0.0.2")
        self.assertEqual(self.val(*t, "get", "database.ports[1]"), "8001")
        self.assertEqual(self.val(*t, "get", "products[1].name"), "Nail")
        self.assertEqual(self.val(*t, "get", "project.dependencies[1]"), "click")
        self.assertEqual(self.val(*t, "get", "project.description"), "Two\nlines")
        self.assertIn("one value", self.run_cc(*t, "get", "database.data[0]", rc=2)[1])
        listing = self.out(*t, "list")
        self.assertIn("products[0].name = Hammer", listing)
        self.assertIn("database.limits = { cpu = 79.5 }", listing)
        self.run_cc(*t, "test", "database.ports[0] < 9000")

    def test_write(self):
        text = self.wrote("set", "owner.name", "Ada")
        self.assertIn('name = "Ada"   # the owner\n', text)
        text = self.wrote("set", "version", "2.0")                  # a string stays one
        self.assertIn('version = "2.0"\n', text)
        text = self.wrote("set", "owner.age", "42")
        self.assertIn('dob = 1979-05-27T07:32:00-08:00\nage = 42\n', text)
        text = self.wrote("set", "servers.alpha.tls.cert", "/etc/x.pem")
        self.assertIn('tls.enabled = true\ntls.cert = "/etc/x.pem"\n', text)
        text = self.wrote("set", "products[1].price", "0.5")
        self.assertIn('name = "Nail"\nprice = 0.5\n', text)
        text = self.wrote("set", "--add", "database.ports", "8002")
        self.assertIn("ports = [8000, 8001, 8002]\n", text)
        text = self.wrote("set", "--add", "project.dependencies", "rich")
        self.assertIn('    "click",\n    "rich",\n]\n', text)
        text = self.wrote("rm", "project.dependencies[0]")
        self.assertIn('dependencies = [\n    "click",\n', text)
        text = self.wrote("set", "server.port", "8080")             # a new table at the end
        self.assertTrue(text.endswith('\n\n[server]\nport = 8080\n'), text)
        text = self.wrote("set", 'servers["gamma.example"].ip', "10.0.0.3")
        self.assertIn('[servers."gamma.example"]\nip = "10.0.0.3"\n', text)
        text = self.wrote("rm", "servers.alpha")
        self.assertNotIn("[servers.alpha]", text)
        text = self.wrote("set", "title", 'say "hi"')
        self.assertIn('title = "say \\"hi\\""\n', text)
        try:
            import tomllib
        except ImportError:
            return
        data = tomllib.loads(text)
        self.assertEqual(data["version"], "2.0")
        self.assertEqual(data["project"]["dependencies"], ["click", "rich"])
        self.assertEqual(data["servers"]["gamma.example"]["ip"], "10.0.0.3")

    def test_text_that_starts_like_an_array_is_a_string(self):
        text = self.wrote("set", "servers.alpha.ip", "[::]:9090")        # was a string
        self.assertIn('ip = "[::]:9090"\n', text)
        text = self.wrote("set", "servers.alpha.addr", "[::1]")          # a new key
        self.assertIn('addr = "[::1]"\n', text)
        text = self.wrote("set", "servers.alpha.extra", "{weird}")
        self.assertIn('extra = "{weird}"\n', text)
        text = self.wrote("set", "servers.alpha.hex", "-0x1")             # no TOML number
        self.assertIn('hex = "-0x1"\n', text)
        text = self.wrote("set", "servers.alpha.ports", "[8000, 8001]")   # TOML stays TOML
        self.assertIn("ports = [8000, 8001]\n", text)
        text = self.wrote("set", "servers.alpha.limits", "{ cpu = 1, mem = \"1G\" }")
        self.assertIn('limits = { cpu = 1, mem = "1G" }\n', text)
        self.assertEqual(self.val(*self.T, "get", "servers.alpha.ip"), "[::]:9090")
        try:
            import tomllib
        except ImportError:
            return
        alpha = tomllib.loads(text)["servers"]["alpha"]
        self.assertEqual((alpha["ip"], alpha["addr"], alpha["ports"]), ("[::]:9090", "[::1]",
                                                                         [8000, 8001]))

    def test_refused(self):
        with open(os.path.join(self.dir, "bad.toml"), "w") as f:
            f.write('a = "open\n')
        self.assertIn("line 1", self.run_cc("--toml", "bad.toml", "list", rc=2)[1])


class Completion(Base):
    """confctl __complete LINE WORD: what bash offers on TAB."""

    def comp(self, line, word=None):
        out = self.out("__complete", "confctl " + line,
                       line.split(" ")[-1] if word is None else word)
        mode, *cands = out.split("\n")
        return mode, cands

    def test_only_the_applications_that_are_here(self):
        etc = os.path.join(self.tmp, "etc")
        os.makedirs(os.path.join(etc, "elasticsearch"))         # its directory: offered
        os.makedirs(os.path.join(etc, "php", "8.2", "fpm"))     # a glob's directory too
        with open(os.path.join(etc, "nginx.conf"), "w") as f:   # in /etc itself: no
            f.write("")
        os.makedirs(os.path.join(self.tmp, ".ssh"))             # ~/.ssh: offered
        with open(os.path.join(self.tmp, ".gitconfig"), "w") as f:
            f.write("[user]\n")                                 # a file in ~: offered
        self.env.update(CONFCTL_ETC=etc, SYSTEMD_UNIT_PATH=os.path.join(self.tmp, "units"))
        here = ["--elasticsearch", "--git", "--ini", "--json", "--php", "--ssh", "--toml",
                "--yaml"]
        self.assertEqual([c for c in self.comp("")[1] if c.startswith("--")], here)
        apps = {line.split()[0] for line in self.out("apps").splitlines()}
        self.assertEqual([c for c in self.comp("--")[1] if c in apps], here)
        self.assertEqual(self.comp("--sy")[1], [])              # no systemd unit directory
        os.makedirs(os.path.join(self.tmp, "units"))
        self.assertEqual(self.comp("--sy")[1], ["--systemd"])
        self.assertEqual(self.comp("--nginx nginx.conf --y")[1], [])   # one app per line
        self.run_cc("--redis", "redis/redis.conf", "list")       # typed, it still works

    def test_applications_actions_and_options(self):
        self.env["CONFCTL_ETC"] = os.path.join(self.tmp, "etc")
        os.makedirs(os.path.join(self.tmp, "etc", "elasticsearch"))
        self.assertIn("--elasticsearch", self.comp("--el")[1])
        self.assertEqual(self.comp("--nginx nginx.conf ")[1],
                         ["batch", "diff", "edit", "explain", "fmt", "get", "grep", "history", "lint", "list", "mod", "rm", "set", "shadow", "show", "test", "undo"])
        mode, cands = self.comp("--nginx ")                 # a FILE or the action
        self.assertIn("files", mode)
        self.assertIn("get", cands)
        self.assertIn("--include", self.comp("--nginx nginx.conf get --inc")[1])
        self.assertEqual(self.comp("--nginx=ngi", "ngi")[0], "files")

    def test_undo_and_history_offer_the_settings_with_a_history(self):
        self.assertEqual(self.comp("--nginx nginx.conf undo ")[1], [])
        self.run_cc("--nginx", "nginx.conf", "set", "http.sendfile", "off", "-i", "-q")
        self.run_cc("--nginx", "nginx.conf", "rm", "http.server[example.com].listen", "-i", "-q")
        self.run_cc("--nginx", "nginx.conf", "set", "http.sendfile", "on", "-i", "-q")
        self.assertEqual(self.comp("--nginx nginx.conf undo ")[1], ["http."])
        self.assertEqual(self.comp("--nginx nginx.conf history http.")[1],
                         ["http.sendfile", "http.server.", "http.server[example.com]."])
        self.assertEqual(self.comp("--nginx nginx.conf undo http.server[example.com].")[1],
                         ["http.server[example.com].listen"])     # removed: still offered
        self.assertEqual(self.comp("--nginx nginx.conf undo http.sendfile ")[1], ["1", "3"])

    def test_paths_from_the_config(self):
        mode, cands = self.comp("--nginx nginx.conf get http.se")
        self.assertIn("nospace", mode)
        self.assertEqual(cands, ["http.sendfile", "http.server", "http.server.",
                                 "http.server[example.com]", "http.server[example.com].",
                                 "http.server[shop.example.org]",
                                 "http.server[shop.example.org]."])
        self.assertEqual(self.comp("--nginx nginx.conf rm http.server.location[/api].")[1],
                         ["http.server.location[/api].proxy_pass"])
        self.assertEqual(self.comp("--elasticsearch elasticsearch.yml get xpack.security.h")[1],
                         ["xpack.security.http."])
        self.assertEqual(self.comp("--php php/php.ini get PHP.l")[1], ["PHP.ldap.max_links"])
        self.assertEqual(self.comp("--mysql mysql/my.cnf get mysqld.")[1],
                         ["mysqld.bind-address", "mysqld.innodb_buffer_pool_size",
                          "mysqld.port"])                   # no !includedir
        self.assertEqual(self.comp("--varnish default.vcl get backend[default].probe.i")[1],
                         ["backend[default].probe.interval"])
        self.assertIn("listen[stats]", self.comp("--haproxy haproxy/haproxy.cfg get l")[1])
        self.assertIn("http.server.listen",       # --if: the condition's path
                      self.comp("--nginx nginx.conf get x --if http.server.lis")[1])

    def test_quoting_and_values(self):
        self.assertEqual(self.comp("--php php/php.ini get mail\\ f", "mail f")[1],
                         ["mail\\ function", "mail\\ function."])
        self.assertEqual(self.comp("--php php/php.ini get 'mail f", "mail f")[1],
                         ["mail function", "mail function."])
        self.assertEqual(self.comp("--nginx nginx.conf set http.keepalive_timeout ")[1],
                         ["75\\ 20"])                    # the current value
        self.assertEqual(self.comp("--varnish default.vcl mod backend[default].host ")[1],
                         ["127.0.0.1"])
        with open(os.path.join(self.dir, "npmrc"), "w") as f:
            f.write("//registry.npmjs.org/:_authToken=abc\n")
        # readline completes only the part after ':' (COMP_WORDBREAKS)
        self.assertEqual(self.comp("--npm npmrc get //registry.npmjs.org/:_a", "_a")[1],
                         ["_authToken"])

    def test_bash_script(self):
        script = self.out("--bash-completion")
        self.assertIn("complete -F _confctl confctl", script)
        self.assertIn("__complete", script)


class Usage(Base):
    def test_usage_groups_the_applications(self):
        _, err = self.run_cc("--nginx", rc=2)
        usage = err.split("confctl: error")[0]
        self.assertIn("confctl --APP [FILE] ACTION [PATH] [VALUE] [options]", usage)
        self.assertNotIn("--docker", usage)
        helptext = self.out("--help")
        self.assertIn("  --docker              Docker daemon.json", helptext)
        self.assertNotIn("--docker [FILE]", helptext)


class Locate(Base):
    """--mysql zz-local.cnf: a bare FILE name is looked for where the
    application keeps its config."""

    def setUp(self):
        super().setUp()
        etc = os.path.join(self.tmp, "etc", "mysql")
        for name, text in {"my.cnf": "[client-server]\n!includedir mariadb.conf.d/\n",
                           "mariadb.conf.d/50-server.cnf": "[mysqld]\nport = 3306\n",
                           "mariadb.conf.d/zz-local.cnf": "[mysqld]\nport = 3307\n",
                           "extra/deep/notes.cnf": "[mysqld]\nport = 1\n"}.items():
            os.makedirs(os.path.dirname(os.path.join(etc, name)), exist_ok=True)
            with open(os.path.join(etc, name), "w") as f:
                f.write(text)
        d = os.path.join(self.tmp, "ext", "mym")
        os.makedirs(d)
        with open(os.path.join(d, "__init__.py"), "w") as f:
            f.write("from confctl.api import App\n"
                    "def register(confctl):\n"
                    f"    confctl.add_app(App(name='mym', format='mysql', "
                    f"files=[{os.path.join(etc, 'my.cnf')!r}]))\n")
        self.env["CONFCTL_PLUGIN_PATH"] = os.path.join(self.tmp, "ext")
        self.etc = etc

    def test_bare_names(self):
        for name in ("zz-local.cnf", "zz-local", "mariadb.conf.d/zz-local.cnf"):
            out, err = self.run_cc("--mym", name, "get", "mysqld.port")
            self.assertEqual(out, "3307\n")
            self.assertIn("mariadb.conf.d/zz-local.cnf", err)
        self.assertEqual(self.val("--mym", "notes.cnf", "get", "mysqld.port"), "1")  # not loaded
        _, err = self.run_cc("--mym", "nope.cnf", "get", "mysqld.port", rc=1)
        self.assertIn("nope.cnf: file does not exist", err)
        with open(os.path.join(self.etc, "extra", "zz-local.cnf"), "w") as f:
            f.write("[mysqld]\n")              # not loaded: the config's own one counts
        self.assertEqual(self.val("--mym", "zz-local.cnf", "get", "mysqld.port"), "3307")
        os.makedirs(os.path.join(self.etc, "conf.d"))
        with open(os.path.join(self.etc, "conf.d", "zz-local.cnf"), "w") as f:
            f.write("[mysqld]\n")
        with open(os.path.join(self.etc, "my.cnf"), "a") as f:
            f.write("!includedir conf.d/\n")
        _, err = self.run_cc("--mym", "zz-local.cnf", "get", "mysqld.port", rc=2)
        self.assertIn("is more than one file", err)
        with open(os.path.join(self.dir, "zz-local.cnf"), "w") as f:     # here: this one
            f.write("[mysqld]\nport = 9\n")
        self.assertEqual(self.val("--mym", "zz-local.cnf", "get", "mysqld.port"), "9")

    def test_completion_offers_the_names(self):
        out = self.out("__complete", "confctl --mym zz", "zz")
        self.assertEqual(out.split("\n")[1:], ["zz-local.cnf"])


class Systemd(Base):
    """--systemd UNIT[/DROPIN]: the unit with its drop-ins; changes go into
    a drop-in below the first unit directory, then daemon-reload."""

    def setUp(self):
        super().setUp()
        self.etc, lib = os.path.join(self.tmp, "etc"), os.path.join(self.tmp, "lib")
        os.makedirs(os.path.join(lib, "varnish.service.d"))
        os.makedirs(self.etc)
        with open(os.path.join(lib, "varnish.service"), "w") as f:
            f.write("[Unit]\nDescription=Varnish\n\n[Service]\nType=simple\n"
                    "LimitNOFILE=131072\nExecStart=/usr/sbin/varnishd -a :6081\n"
                    "ProtectSystem=full\n")
        with open(os.path.join(lib, "varnish.service.d", "10-vendor.conf"), "w") as f:
            f.write("[Service]\nTimeoutStartSec=60\n")
        self.log = os.path.join(self.tmp, "calls.log")
        stub = os.path.join(self.tmp, "systemctl")
        with open(stub, "w") as f:
            f.write(f"#!/bin/sh\n[ \"$1\" = is-active ] && {{ [ -e {self.tmp}/active ]; exit; }}\n"
                    f"echo \"systemctl $*\" >> {self.log}\n"
                    "[ \"$1\" = --version ] && echo 'systemd 252 (252.30)'\nexit 0\n")
        os.chmod(stub, 0o755)
        self.env.update(SYSTEMD_UNIT_PATH=f"{self.etc}:{lib}", CONFCTL_SYSTEMCTL=stub)
        self.dropins = os.path.join(self.etc, "varnish.service.d")

    def calls(self):
        if not os.path.exists(self.log):
            return []
        with open(self.log) as f:
            return f.read().splitlines()

    def dropin(self, name):
        with open(os.path.join(self.dropins, name)) as f:
            return f.read()

    def test_a_running_unit_restarts_when_exec_start_changed(self):
        _, err = self.run_cc("--systemd", "varnish", "mod", "Service.ExecStart[0][?@ =~ -a.*]",
                             "-a :8081", "-i")                  # not running: no restart
        self.assertEqual(self.calls(), ["systemctl daemon-reload"])
        self.assertIn("varnish is not running: not restarted", err)
        open(os.path.join(self.tmp, "active"), "w").close()
        _, err = self.run_cc("--systemd", "varnish", "mod", "Service.ExecStart[0][?@ =~ -a.*]",
                             "-a :8082", "-i", "--changed-exit", "100", rc=100)
        self.assertEqual(self.calls()[1:], ["systemctl daemon-reload",
                                            "systemctl restart varnish"])
        self.assertIn("confctl: restarted varnish: ExecStart changed", err)
        self.run_cc("--systemd", "varnish", "mod", "Service.ExecStart[0][?@ =~ -a.*]",
                    "-a :8082", "-i")                           # no change: no restart
        self.assertEqual(len(self.calls()), 3)
        _, err = self.run_cc("--systemd", "varnish", "mod", "Service.ExecStart[0][?@ =~ -a.*]",
                             "-a :8083", "-i", "--no-reload")
        self.assertEqual(self.calls()[3:], ["systemctl daemon-reload"])
        self.assertNotIn("restarted", err)
        _, err = self.run_cc("--systemd", "varnish", "set", "Service.ExecReload",
                             "/usr/sbin/varnishreload", "-i", "-q")
        self.assertEqual(self.calls()[4:], ["systemctl daemon-reload"])   # no restart for it
        self.assertEqual(err, "")
        self.run_cc("--systemd", "varnish", "mod", "Service.ExecStart[0][?@ =~ -a.*]",
                    "-a :8084", "-i", "--reload")               # --reload: still taken
        self.assertEqual(self.calls()[5:], ["systemctl daemon-reload",
                                            "systemctl restart varnish"])

    def test_empty_dropin_is_removed_and_reset_is_no_finding(self):
        self.run_cc("--systemd", "varnish/zz", "set", "Service.MemoryMax", "1G", "-i")
        self.run_cc("--systemd", "varnish", "set", "Service.ExecStart[0][1]", "-a :80", "-i")
        out = self.out("--systemd", "varnish", "lint", rc=1)
        self.assertEqual(len(out.split("\n")), 1, out)      # the unit's ExecStart only
        self.assertIn("overridden: Service.ExecStart = /usr/sbin/varnishd -a :6081: has no effect", out)
        _, err = self.run_cc("--systemd", "varnish/zz", "rm", "Service.MemoryMax", "-i")
        self.assertIn("zz-override.conf: removed", err)
        self.assertFalse(os.path.exists(os.path.join(self.dropins, "zz-override.conf")))
        self.assertIn("systemctl daemon-reload", self.calls()[-1])
        self.run_cc("--systemd", "varnish", "undo", "-i")
        self.assertEqual(self.dropin("zz-override.conf"), "[Service]\nMemoryMax=1G\n")

    def test_reads_the_unit_with_its_dropins(self):
        self.assertEqual(self.val("--systemd", "varnish", "get", "Service.LimitNOFILE"), "131072")
        self.assertEqual(self.val("--systemd", "varnish.service", "get",
                                  "Service.TimeoutStartSec"), "60")
        _, err = self.run_cc("--systemd", "varnish", "get")
        self.assertIn("# File: ", err)
        self.assertIn("varnish.service.d/10-vendor.conf", err)

    def test_changes_go_into_the_override(self):
        out, _ = self.run_cc("--systemd", "varnish", "mod", "Service.LimitNOFILE", "65536")
        self.assertIn("+LimitNOFILE=65536", out)
        self.assertEqual(self.calls(), [])                  # dry run: no reload
        self.run_cc("--systemd", "varnish", "mod", "Service.LimitNOFILE", "65536", "-i")
        self.assertEqual(self.dropin("override.conf"), "[Service]\nLimitNOFILE=65536\n")
        self.assertEqual(self.calls(), ["systemctl daemon-reload"])
        self.assertEqual(self.val("--systemd", "varnish", "get", "Service.LimitNOFILE"), "65536")
        with open(os.path.join(self.tmp, "lib", "varnish.service")) as f:
            self.assertIn("LimitNOFILE=131072", f.read())   # the vendor unit is untouched
        _, err = self.run_cc("--systemd", "varnish", "rm", "Service.ProtectSystem", rc=2)
        self.assertIn("not in", err)
        self.run_cc("--systemd", "varnish", "set", "Service.TimeoutStartSec",
                    "Service.TimeoutStartSec * 2", "-i")
        self.assertIn("TimeoutStartSec=120", self.dropin("override.conf"))

    def test_named_dropins(self):
        for spec in ("varnish/zz-local", "varnish/zz-local.conf"):
            self.run_cc("--systemd", spec, "mod", "Service.MemoryMax", "2G", "-i")
        self.assertEqual(sorted(os.listdir(self.dropins)), ["zz-local-override.conf"])
        self.assertEqual(self.dropin("zz-local-override.conf"), "[Service]\nMemoryMax=2G\n")
        # the drop-in's name alone finds its unit
        self.assertEqual(self.val("--systemd", "zz-local", "mod", "Service.MemoryMax"), "2G")
        self.run_cc("--systemd", "zz-local", "mod", "Service.MemoryMax", "4G", "-i")
        self.assertIn("MemoryMax=4G", self.dropin("zz-local-override.conf"))
        _, err = self.run_cc("--systemd", "nosuch", "get", rc=1)
        self.assertIn("no unit nosuch.service", err)

    def test_list_settings_are_cleared_first(self):
        args = ("--systemd", "varnish/zz-local", "set", "Service.ExecStart")
        self.run_cc(*args, "/usr/sbin/varnishd -a :80", "-i")
        self.assertEqual(self.dropin("zz-local-override.conf"),
                         "[Service]\nExecStart=\nExecStart=/usr/sbin/varnishd -a :80\n")
        self.run_cc(*args, "/usr/sbin/varnishd -a :8080", "-i")
        self.assertEqual(self.dropin("zz-local-override.conf"),
                         "[Service]\nExecStart=\nExecStart=/usr/sbin/varnishd -a :8080\n")

    VARNISHD = ("/usr/sbin/varnishd \\\n          -a :80 \\\n          -a localhost:8443,PROXY \\\n"
                "          -p feature=+http2 \\\n          -s malloc,256m")

    def command_unit(self):
        with open(os.path.join(self.tmp, "lib", "varnish.service"), "w") as f:
            f.write("[Service]\nType=simple\nExecStart=" + self.VARNISHD + "\n"
                    "ExecStartPre=/bin/true one\nExecStartPre=/bin/echo two,three\n")

    def test_command_line_arguments_are_indexed(self):
        self.command_unit()
        self.assertEqual(self.out("--systemd", "varnish", "list", "Service.ExecStart").splitlines(), [
            "Service.ExecStart[0][0] = /usr/sbin/varnishd",
            "Service.ExecStart[0][1] = -a :80",
            "Service.ExecStart[0][2] = -a localhost:8443,PROXY",
            "Service.ExecStart[0][3] = -p feature=+http2",
            "Service.ExecStart[0][4] = -s malloc,256m"])
        self.assertEqual(self.out("--systemd", "varnish", "list", "Service.ExecStart[0][2]").splitlines(),
                         ["Service.ExecStart[0][2][0] = localhost:8443",
                          "Service.ExecStart[0][2][1] = PROXY"])
        get = lambda path: self.val("--systemd", "varnish", "get", path)
        self.assertEqual(get("Service.ExecStart[0][?@ =~ ^-.*80]"), "-a :80")
        self.assertEqual(get("Service.ExecStart[0][-s malloc,256m][1]"), "256m")
        self.assertEqual(get("Service.ExecStart[0][?@ =~ ^-a][?@ == PROXY]"), "PROXY")
        self.assertEqual(get("Service.ExecStartPre[1][1][0]"), "two")     # [LINE][ARG][VALUE]
        self.assertTrue(self.run_cc("--systemd", "varnish", "test",
                                    "Service.ExecStart[0][1] == '-a :80'"))
        _, err = self.run_cc("--systemd", "varnish", "get", "Service.ExecStart[0][1][0][0]", rc=2)
        self.assertIn("[LINE][ARG][VALUE]", err)
        self.assertEqual(self.out("--systemd", "varnish", "list", "Service.ExecStartPre").splitlines(),
                         ["Service.ExecStartPre[0][0] = /bin/true",
                          "Service.ExecStartPre[0][1] = one",
                          "Service.ExecStartPre[1][0] = /bin/echo",
                          "Service.ExecStartPre[1][1] = two,three"])

    def test_calculations_in_the_values_of_an_argument(self):
        self.command_unit()
        mod = lambda *a: self.run_cc("--systemd", "varnish", "mod", *a, "-i")
        mod("Service.ExecStart[0][?@ =~ malloc]", "-s malloc,1g*10")
        get = lambda path: self.val("--systemd", "varnish", "get", path)
        self.assertEqual(get("Service.ExecStart[0][4]"), "-s malloc,10g")
        mod("Service.ExecStart[0][?@ =~ malloc]", "-s file,/tmp/a*b,2G/4")   # text stays text
        self.assertEqual(get("Service.ExecStart[0][4]"), "-s file,/tmp/a*b,512M")
        mod("Service.ExecStart[0][1]", "-a :80*2")
        self.assertEqual(get("Service.ExecStart[0][1]"), "-a :80*2")
        mod("Service.ExecStart[0][4]", "-s 1280*720")   # plain numbers: text
        self.assertEqual(get("Service.ExecStart[0][4]"), "-s 1280*720")
        mod("Service.ExecStart[0]", "/usr/bin/ffmpeg -s 1280*720 -r 1920/2 -m 1g*2")
        self.assertEqual(get("Service.ExecStart[0]"),
                         "/usr/bin/ffmpeg -s 1280*720 -r 1920/2 -m 2g")

    def test_changing_an_argument_copies_the_command_into_the_override(self):
        self.command_unit()
        self.run_cc("--systemd", "varnish", "mod", "Service.ExecStart[0][?@ =~ ^-.*80]", "-a :8080", "-i")
        self.assertEqual(self.dropin("override.conf"), "[Service]\nExecStart=\nExecStart="
                         + self.VARNISHD.replace("-a :80 ", "-a :8080 ") + "\n")
        self.assertEqual(self.calls(), ["systemctl daemon-reload"])
        mod = lambda *a: self.run_cc("--systemd", "varnish", "mod", *a, "-i")
        mod("Service.ExecStart[0][4][1]", "512m")                      # a value of an argument
        mod("Service.ExecStart[0][2][2]", "HTTP")                      # [count] appends
        mod("Service.ExecStart[0][5]", "-T localhost:6082")
        mod("Service.ExecStart[0][1]", "-a :9090", "--add")            # right after [1]
        mod("Service.ExecStart[0][-1]", "-F", "--add")                 # a bare '-F' is a VALUE
        self.run_cc("--systemd", "varnish", "rm", "Service.ExecStart[0][?@ =~ feature]", "-i")
        self.assertEqual(self.dropin("override.conf").split("ExecStart=", 2)[2], (
            "/usr/sbin/varnishd \\\n          -a :8080 \\\n          -a :9090 \\\n"
            "          -a localhost:8443,PROXY,HTTP \\\n          -s malloc,512m \\\n"
            "          -T localhost:6082 \\\n          -F\n"))
        self.assertEqual(len(self.calls()), 7)
        _, err = self.run_cc("--systemd", "varnish", "mod", "Service.ExecStart[0][?@ =~ ^-a]", "x",
                             rc=2)
        self.assertIn("matches 3 parts", err)
        _, err = self.run_cc("--systemd", "varnish", "rm", "Service.ExecStart[0][0]", rc=2)
        self.assertIn("the command", err)
        # only the lines after the last empty 'ExecStart=' count
        self.assertIn("Service.ExecStart[0] = /usr/sbin/varnishd",
                      self.out("--systemd", "varnish", "list"))
        self.assertEqual(self.out("--systemd", "varnish", "list").count("ExecStart["), 1)
        self.assertEqual(self.val("--systemd", "varnish", "get", "Service.ExecStart[0][1]"),
                         "-a :8080")                  # [0]: the reset line is no line
        self.run_cc("--systemd", "varnish", "mod", "Service.ExecStart[0]", "/bin/other", "-i")
        self.assertEqual(self.dropin("override.conf"), "[Service]\nExecStart=\nExecStart=/bin/other\n")

    def test_several_lines_are_copied_together(self):
        self.command_unit()
        self.run_cc("--systemd", "varnish", "rm", "Service.ExecStartPre[1][1][1]", "-i")
        self.assertEqual(self.dropin("override.conf"), "[Service]\nExecStartPre=\n"
                         "ExecStartPre=/bin/true one\nExecStartPre=/bin/echo two\n")
        self.run_cc("--systemd", "varnish", "mod", "Service.ExecStartPre[2]", "/bin/x", "-i")
        self.assertTrue(self.dropin("override.conf").endswith("echo two\nExecStartPre=/bin/x\n"))

    def test_completion_walks_the_arguments(self):
        self.command_unit()
        comp = lambda w: self.out("__complete", "confctl --systemd varnish mod " + w,
                                  w).split("\n")[1:]
        self.assertEqual(comp("Service.ExecS"), ["Service.ExecStart", "Service.ExecStartPre"])
        self.assertEqual(comp("Service.ExecStart["), ["Service.ExecStart[0]"])
        self.assertEqual(comp("Service.ExecStart[0][")[-1], "Service.ExecStart[0][4]")
        self.assertEqual(comp("Service.ExecStart[0][2]["),
                         ["Service.ExecStart[0][2][0]", "Service.ExecStart[0][2][1]"])

    def test_the_unit_itself_is_shown_and_read_but_never_written(self):
        self.command_unit()
        self.run_cc("--systemd", "varnish", "mod", "Service.ExecStart[0][1]", "-a :8080", "-i")
        out, err = self.run_cc("--systemd", "varnish", "get", "Service.ExecStart[0][1]")
        self.assertEqual(out, "-a :8080\n")                  # stdout: the value that counts
        self.assertIn("# overridden:\n#   main:Service.ExecStart[0][1] = -a :80\n", err)
        self.assertEqual(self.val("--systemd", "varnish", "mod", "main:Service.ExecStart[0][1]"),
                         "-a :80")
        self.assertIn("Service.ExecStart[0][1] = -a :80",
                      self.out("--systemd", "varnish", "list", "main:Service.ExecStart"))
        self.run_cc("--systemd", "varnish", "mod", "Service.ExecStart[0][1]",
                    "@main:Service.ExecStart[0][1]", "-i")
        self.assertIn("-a :80 \\", self.dropin("override.conf"))
        self.run_cc("--systemd", "varnish", "mod", "Service.ExecStart[0][1]", "-a :9", "-i")
        self.run_cc("--systemd", "varnish", "mod", "Service.ExecStart",       # no '@' needed
                    "main:Service.ExecStart", "-i")
        self.assertIn("ExecStart=\nExecStart=" + self.VARNISHD + "\n", self.dropin("override.conf"))
        out, err = self.run_cc("--systemd", "varnish", "mod", "Service.ExecReload",
                               "Service.ExecStart")
        self.assertIn("+ExecReload=Service.ExecStart", out)        # text, with a note
        self.assertIn("use @Service.ExecStart", err)
        _, err = self.run_cc("--systemd", "varnish", "mod", "Service.ExecReload", "main:nope",
                             rc=1)
        self.assertIn("'main:nope': no setting", err)
        _, err = self.run_cc("--systemd", "varnish", "mod", "main:Service.ExecStart[0][1]", "x",
                             rc=2)
        self.assertIn("only reads", err)
        self.assertIn("@main:Service.ExecStart[0][1]", err)
        comp = lambda line, w: self.out("__complete", "confctl --systemd varnish " + line,
                                        w).split("\n")[1:]
        self.assertIn("main:Service.ExecStart[0][1]",
                      comp("get main:Service.ExecStart[0][", "main:Service.ExecStart[0]["))
        self.assertIn("Service.ExecStart[0][1]",           # bash splits at ':'
                      comp("get main:Service.ExecStart[0][", "Service.ExecStart[0]["))
        self.assertIn("@main:", comp("mod Service.ExecStart[0][1] @", "@"))
        self.assertIn("Service.ExecStart[0]", comp("mod Service.ExecStart", "Service.ExecStart"))

    def test_bare_regex_may_hold_operator_signs(self):
        with open(os.path.join(self.dir, "r.service"), "w") as f:
            f.write("[Service]\nType=simple\nExecStart=/bin/x -p feature=+http2 -a :80\n")
        for cond in ("Service.ExecStart =~ feature=", "Service.ExecStart !~ x<=y",
                     "(Service.Type =~ (si|fo)mple) and Service.Type == simple",
                     "Service.Type =~ ^s&&Service.Type == simple"):
            self.assertEqual(self.out("--systemd", "r.service", "test", cond), "true", cond)
        out = self.out("--systemd", "r.service", "rm", "Service.ExecStart[0][?@ =~ feature=]")
        self.assertIn("+ExecStart=/bin/x -a :80", out)

    def test_unquoted_paths_and_why_nothing_matches(self):
        self.command_unit()
        out, _ = self.run_cc("--systemd", "varnish", "mod",       # the shell split [..]
                             "Service.ExecStart[0][?@", "=~", "malloc]", "-s malloc,2g")
        self.assertIn("+          -s malloc,2g", out)
        with open(os.path.join(self.etc, "varnish.service.d", "override.conf"), "w") \
                if os.path.isdir(self.dropins) else open(self._mkdrop(), "w") as f:
            f.write("[Service]\nExecStart=\nExecStart=varnishd\n")
        _, err = self.run_cc("--systemd", "varnish", "mod", "Service.ExecStart[0][?@ =~ malloc]",
                             "x", rc=1)
        self.assertIn("Service.ExecStart[0] has no argument [?@ =~ malloc]; it is: varnishd", err)
        _, err = self.run_cc("--systemd", "varnish", "get", "Nope.X", rc=1)
        self.assertIn("there is no 'Nope' in the top level", err)
        _, err = self.run_cc("--systemd", "varnish", "test", "Service.Type =~= simple", rc=2)
        self.assertIn("'=~' must be followed by a value", err)

    def _mkdrop(self):
        os.makedirs(self.dropins)
        return os.path.join(self.dropins, "override.conf")

    def test_value_of_another_setting(self):
        self.command_unit()
        self.run_cc("--systemd", "varnish", "mod", "Service.ExecStart", "@Service.ExecStart", "-i")
        self.assertEqual(self.dropin("override.conf"),
                         "[Service]\nExecStart=\nExecStart=" + self.VARNISHD + "\n")
        self.run_cc("--systemd", "varnish", "mod", "Service.ExecReload", "@Service.ExecStart[0][0]",
                    "-i")
        self.assertIn("ExecReload=/usr/sbin/varnishd\n", self.dropin("override.conf"))
        _, err = self.run_cc("--systemd", "varnish", "mod", "Service.ExecReload", "@Service.Nope",
                             rc=1)
        self.assertIn("--raw", err)
        out, _ = self.run_cc("--systemd", "varnish", "mod", "Service.ExecReload", "@/bin/x")
        self.assertIn("+ExecReload=@/bin/x", out)          # names nothing: a value

    def test_file_paths_still_work(self):
        self.assertEqual(self.val("--systemd", "systemd/app.service", "get", "Service.Restart"),
                         "on-failure")
        self.run_cc("--systemd", "systemd/app.service", "set", "Service.Nice", "5", "-i")
        self.assertEqual(self.calls(), [])                  # not a systemd directory


class Facts(Base):
    """sys:NAME: processors and memory of the machine, for calculations,
    conditions, get and values; CONFCTL_SYS sets them."""

    def setUp(self):
        super().setUp()
        self.env["CONFCTL_SYS"] = "nproc=8,mem.total=16G,mem.available=12G"
        with open(os.path.join(self.dir, "f.ini"), "w") as f:
            f.write("[mysqld]\ninnodb_buffer_pool_size = 128M\nthreads = 1\n")

    def cc(self, *args, **kw):
        return self.run_cc("--ini", "f.ini", *args, **kw)

    def test_facts(self):
        self.assertEqual(self.cc("get", "sys:nproc")[0], "8\n")
        self.assertEqual(self.cc("mod", "sys:mem.total")[0], str(16 << 30) + "\n")
        self.assertEqual(self.cc("get", "sys:mem.used")[0], str(4 << 30) + "\n")
        self.assertEqual(self.cc("get", "sys:mem.total / 2 + 0M")[0], "8192M\n")
        self.assertEqual(self.cc("get", "sys:mem.available * 0.7 + 0M")[0], "8601M\n")
        out, _ = self.cc("set", "mysqld.innodb_buffer_pool_size", "sys:mem.total * 0.5 + 0M")
        self.assertIn("+innodb_buffer_pool_size = 8192M", out)     # + 0M: in M
        out, _ = self.cc("set", "mysqld.threads", "sys:nproc * 2")
        self.assertIn("+threads = 16", out)
        out, _ = self.cc("set", "mysqld.threads", "sys:nproc")         # a fact as the value
        self.assertIn("+threads = 8", out)
        self.assertEqual(self.cc("test", "sys:mem.total >= 16G")[0], "true\n")
        self.assertEqual(self.cc("test", "sys:nproc > 8", rc=1)[0], "false\n")
        out, _ = self.cc("set", "mysqld.threads", "4", "--if", "sys:nproc >= 8")
        self.assertIn("+threads = 4", out)
        self.assertIn("is a fact", self.cc("set", "sys:nproc", "3", rc=2)[1])
        self.assertIn("cannot be assigned", self.cc("set", "sys:nproc += 1", rc=2)[1])
        self.assertIn("there are: sys:nproc", self.cc("get", "sys:nope", rc=2)[1])
        # a fact on the right of a comparison is its number, not text
        self.assertEqual(self.cc("test", "mysqld.innodb_buffer_pool_size < sys:mem.total")[0],
                         "true\n")
        self.assertEqual(self.cc("test", "mysqld.innodb_buffer_pool_size > sys:mem.total",
                                 rc=1)[0], "false\n")
        self.assertEqual(self.cc("test", 'mysqld.threads == "sys:nproc"', rc=1)[0], "false\n")
        # facts alone need no application
        self.assertEqual(self.run_cc("get", "sys:nproc")[0], "8\n")
        self.assertEqual(self.run_cc("get", "sys:mem.total / 4 + 0G")[0], "4G\n")
        self.assertEqual(self.run_cc("get", "sys:nproc", "*", "2")[0], "16\n")
        self.assertEqual(self.run_cc("test", "sys:nproc >= 8 and sys:mem.total > 8G")[0],
                         "true\n")
        self.assertIn("choose an application", self.run_cc("get", "x + sys:nproc", rc=2)[1])
        # installed memory: given, or mem.total when the blocks are not known
        self.assertEqual(self.run_cc("get", "sys:mem.installed")[0], str(16 << 30) + "\n")
        self.env["CONFCTL_SYS"] = "mem.installed=4G,mem.total=4110249984"
        self.assertEqual(self.run_cc("get", "sys:mem.installed - sys:mem.total + 0fM")[0],
                         "176.16M\n")
        self.env.pop("CONFCTL_SYS")
        self.assertGreater(int(self.cc("get", "sys:nproc")[0]), 0)    # this machine
        self.assertGreaterEqual(int(self.cc("get", "sys:mem.installed")[0]),
                                int(self.cc("get", "sys:mem.total")[0]))

    def test_installed_from_memory_blocks(self):
        sys.path.insert(0, ROOT)
        from confctl import sysfacts as core
        blocks = os.path.join(self.dir, "memory")
        os.makedirs(os.path.join(blocks, "memory0"))
        os.makedirs(os.path.join(blocks, "memory33"))
        os.makedirs(os.path.join(blocks, "power"))
        with open(os.path.join(blocks, "block_size_bytes"), "w") as f:
            f.write("8000000\n")                               # 128 MiB, hex
        old, core.MEMORY_BLOCKS = core.MEMORY_BLOCKS, blocks
        try:
            self.assertEqual(core._installed(), 256 << 20)
            core.MEMORY_BLOCKS = os.path.join(self.dir, "none")
            self.assertIsNone(core._installed())
        finally:
            core.MEMORY_BLOCKS = old


class Decimals(Base):
    """An f between a number and its unit (1fG) keeps 2 decimals in the
    result instead of cutting them off."""

    def test_decimals(self):
        for expr, want in [("4110249984 / 1gb", "3"), ("4110249984 / 1fgb", "3.82"),
                           ("4110249984 + 0fG", "3.82G"), ("4110249984 + 0G", "3G"),
                           ("1G / 3", "341M"), ("1fG / 3", "0.33G"), ("1fG * 0.7", "0.7G"),
                           ("1fG / 1000", "0.001G"), ("1h / 4", "15m"), ("1fh / 4", "0.25h"),
                           ("3fm / 2", "1.5m"), ("512fM * 4", "2G"), ("1fG/4", "0.25G"),
                           ("10fGiB / 3", "3.33GiB"), ("-1fG / 3", "-0.33G"),
                           ("5fps * 2", "10fps"),                   # fps: a custom unit
                           # decimals: two when one of them is not 0, else up to
                           # the first that is not 0; cut, not rounded
                           ("1G * 1.004 + 0fG", "1.004G"), ("0.05fG * 1", "0.05G"),
                           ("2fs / 400", "0.005s"), ("1fG - 1G", "0G"),
                           # + 0X: the result in exactly that unit
                           ("4G + 0M", "4096M"), ("4G + 0K", "4194304K"),
                           ("4G + 0T", "0T"), ("4G + 0fT", "0.003T"),
                           ("4110249984 + 0M", "3919M"), ("0M + 1G", "1024M"),
                           ("90s + 0m", "1m"), ("90s + 0fm", "1.5m"),
                           # without a 0: the unit rules as before
                           ("1G / 4", "256M"), ("512M * 4", "2G"), ("3m / 2", "90s")]:
            self.assertEqual(self.out("get", expr), want, expr)
        with open(os.path.join(self.dir, "f.ini"), "w") as f:
            f.write("[mysqld]\npool = 128M\nwait = 10fs\n")
        out = self.out("--ini", "f.ini", "set", "mysqld.pool += 0.5fM")
        self.assertIn("+pool = 128.5M", out)
        out = self.out("--ini", "f.ini", "set", "mysqld.pool", "mysqld.pool * 1.3 + 0fM")
        self.assertIn("+pool = 166.4M", out)
        self.assertIn("+pool = 166M", self.out("--ini", "f.ini", "set", "mysqld.pool",
                                               "mysqld.pool * 1.3"))
        self.assertIn("+pool = 0.12G", self.out("--ini", "f.ini", "set", "mysqld.pool",
                                                "mysqld.pool + 0fG"))
        self.assertIn("+pool = 131072K", self.out("--ini", "f.ini", "set",
                                                  "mysqld.pool += 0K"))
        self.assertEqual(self.out("--ini", "f.ini", "test", "mysqld.pool < 0.2fG"), "true")
        # a value read from the file is never marked: 10fs is a custom unit there
        self.assertIn("+wait = 20fs", self.out("--ini", "f.ini", "set", "mysqld.wait",
                                               "mysqld.wait * 2"))


class Edit(Base):
    def setUp(self):
        super().setUp()
        self.log = os.path.join(self.tmp, "edit.log")
        ed = os.path.join(self.tmp, "ed")
        with open(ed, "w") as f:
            f.write(f'#!/bin/sh\necho "$*" >> {self.log}\nfor a; do f=$a; done\n'
                    'echo "# edited" >> "$f"\n')
        os.chmod(ed, 0o755)
        self.env["CONFCTL_EDITOR"] = ed

    def calls(self):
        with open(self.log) as f:
            return f.read().splitlines()

    def test_reload_after_an_edit(self):
        sc = os.path.join(self.tmp, "systemctl")
        with open(sc, "w") as f:
            f.write(f'#!/bin/sh\necho "systemctl $*" >> {self.log}\n')
        os.chmod(sc, 0o755)
        self.env["CONFCTL_SYSTEMCTL"] = sc
        self.run_cc("--nginx", "nginx.conf", "edit")            # a file no service reads
        self.assertEqual(len(self.calls()), 1)                  # the editor only
        etc = os.path.join(self.tmp, "etc")
        os.makedirs(os.path.join(etc, "nginx"))
        shutil.copy(os.path.join(DATA, "nginx.conf"), os.path.join(etc, "nginx"))
        self.env["CONFCTL_ETC"] = etc
        err = self.run_cc("--nginx", os.path.join(etc, "nginx", "nginx.conf"), "edit")[1]
        self.assertEqual(self.calls()[2:], ["systemctl is-active --quiet nginx",
                                            "systemctl reload nginx"])
        self.assertIn("confctl: reloaded nginx", err)

    def test_opens_the_editor_at_the_line(self):
        self.run_cc("--nginx", "nginx.conf", "edit",
                    "http.server[shop.example.org].location[/api]")
        self.run_cc("--mysql", "mysql/my.cnf", "edit", "mysqld.port")     # in conf.d
        self.run_cc("--varnish", "default.vcl", "edit")
        lines = self.read("nginx.conf").split("\n")
        n = int(self.calls()[0].split()[0][1:])
        self.assertEqual(lines[n - 1].strip(), "location /api {")
        self.assertGreater(n, lines.index("        location /api {") + 1)    # the 2nd one
        self.assertTrue(self.calls()[1].startswith("+2 "))
        self.assertTrue(self.calls()[1].endswith("mysql/conf.d/60-local.cnf"))
        self.assertEqual(self.calls()[2], "default.vcl")
        self.assertTrue(self.read("default.vcl").endswith("# edited\n"))

    def test_systemd_edit(self):
        stub = os.path.join(self.tmp, "systemctl")
        log = os.path.join(self.tmp, "sc.log")
        with open(stub, "w") as f:
            f.write(f'#!/bin/sh\necho "$*" >> {log}\n'
                    '[ "$1" = --version ] && echo "systemd 255 (255)"\nexit 0\n')
        os.chmod(stub, 0o755)
        lib = os.path.join(self.tmp, "lib")
        os.makedirs(lib)
        with open(os.path.join(lib, "varnish.service"), "w") as f:
            f.write("[Service]\nType=simple\n")
        self.env.update(SYSTEMD_UNIT_PATH=f"{self.tmp}/etc:{lib}", CONFCTL_SYSTEMCTL=stub)
        self.run_cc("--systemd", "varnish", "edit")
        self.run_cc("--systemd", "varnish/zz-local", "edit")
        with open(log) as f:
            self.assertEqual(f.read().splitlines(),
                             ["edit varnish.service", "--version",
                              "edit --drop-in=zz-local-override varnish.service"])


class WriteSafety(Base):
    """Writes keep mode, owner, links and extended attributes."""

    def setUp(self):
        super().setUp()
        sys.path.insert(0, ROOT)
        from confctl import fileio
        self.fileio = fileio
        self.f = os.path.join(self.dir, "a.ini")
        with open(self.f, "w") as f:
            f.write("[a]\nx = 1\n")

    def test_mode_xattr_backup(self):
        os.chmod(self.f, 0o640)
        try:
            os.setxattr(self.f, "user.confctl", b"kept")
        except (OSError, AttributeError):
            pass
        self.run_cc("--ini", "a.ini", "set", "a.x", "2", "-i.bak", "-q")
        self.assertEqual(os.stat(self.f).st_mode & 0o777, 0o640)
        with open(self.f) as f:
            self.assertEqual(f.read(), "[a]\nx = 2\n")
        with open(self.f + ".bak") as f:
            self.assertEqual(f.read(), "[a]\nx = 1\n")
        if "user.confctl" in getattr(os, "listxattr", lambda p: [])(self.f + ".bak"):
            self.assertEqual(os.getxattr(self.f, "user.confctl"), b"kept")

    @unittest.skipUnless(hasattr(os, "chown") and os.geteuid() == 0, "needs root")
    def test_owner_kept(self):
        os.chown(self.f, 65534, 65534)
        self.run_cc("--ini", "a.ini", "set", "a.x", "2", "-i", "-q")
        st = os.stat(self.f)
        self.assertEqual((st.st_uid, st.st_gid), (65534, 65534))

    def test_hard_link_kept(self):
        link = os.path.join(self.dir, "link.ini")
        os.link(self.f, link)
        self.run_cc("--ini", "a.ini", "set", "a.x", "2", "-i", "-q")
        self.assertTrue(os.path.samefile(self.f, link))
        with open(link) as f:
            self.assertEqual(f.read(), "[a]\nx = 2\n")

    @unittest.skipUnless(hasattr(os, "chown") and os.geteuid() == 0, "needs root")
    def test_owner_not_allowed_writes_in_place(self):
        os.chown(self.f, 65534, 65534)      # someone else's file
        ino = os.stat(self.f).st_ino
        real = os.chown

        def refuse(*a, **kw):
            raise PermissionError("not allowed")
        os.chown = refuse
        try:
            self.fileio.write_atomic(self.f, "[a]\nx = 3\n", False, "")
        finally:
            os.chown = real
        self.assertEqual(os.stat(self.f).st_ino, ino)          # the same file
        self.assertEqual(os.stat(self.f).st_uid, 65534)
        with open(self.f) as f:
            self.assertEqual(f.read(), "[a]\nx = 3\n")
        self.assertEqual([n for n in os.listdir(self.dir) if n.startswith(".confctl-")], [])


class Validate(Base):
    """-i runs the application's check before and after writing, and puts
    the files back when the change breaks a config that passed before."""

    def setUp(self):
        super().setUp()
        bin_dir = os.path.join(self.dir, "bin")
        os.makedirs(bin_dir)
        with open(os.path.join(bin_dir, "nginx"), "w") as f:     # nginx -t -q -c FILE
            f.write('#!/bin/sh\nif grep -q bogus "$4"; then\n'
                    '  echo "nginx: [emerg] unknown directive bogus" >&2; exit 1\nfi\n')
        os.chmod(os.path.join(bin_dir, "nginx"), 0o755)
        self.env["PATH"] = bin_dir + os.pathsep + self.env.get("PATH", "")
        self.conf = os.path.join(self.dir, "nginx.conf")
        self.write("worker_processes 1;\n")

    def write(self, text):
        with open(self.conf, "w") as f:
            f.write(text)

    def read(self):
        with open(self.conf) as f:
            return f.read()

    def cc(self, *args, **kw):
        return self.run_cc("--nginx", "nginx.conf", *args, **kw)

    def test_good_change_written(self):
        self.cc("set", "worker_processes", "4", "-i", "-q")
        self.assertEqual(self.read(), "worker_processes 4;\n")

    def test_bad_change_rolled_back(self):
        _, err = self.cc("set", "bogus", "on", "-i.bak", rc=2)
        self.assertIn("nginx -t -q -c nginx.conf fails with this change", err)
        self.assertIn("unknown directive bogus", err)
        self.assertEqual(self.read(), "worker_processes 1;\n")
        self.assertFalse(os.path.exists(self.conf + ".bak"))      # no backup either
        self.cc("set", "bogus", "on", "-i", "--no-validate", "-q")
        self.assertIn("bogus on;", self.read())

    def test_already_failing_config_is_written(self):
        self.write("worker_processes 1;\nbogus on;\n")
        _, err = self.cc("set", "worker_processes", "2", "-i")
        self.assertIn("failed on the config before this change as well", err)
        self.assertIn("worker_processes 2;", self.read())
        self.cc("set", "worker_processes", "3", "-i", "--validate", rc=2)   # must pass
        self.assertIn("worker_processes 2;", self.read())

    def test_validate_needs_the_program(self):
        self.env.update(PATH="/nonexistent", CONFCTL_SBIN="")   # nor in /usr/sbin
        _, err = self.run_cc("--nginx", "nginx.conf", "set", "worker_processes", "2", "-i",
                             "--validate", rc=2)
        self.assertIn("no check of its config", err)
        self.run_cc("--nginx", "nginx.conf", "set", "worker_processes", "2", "-i", "-q")
        self.assertEqual(self.read(), "worker_processes 2;\n")

    def test_edit_reports_a_failing_check(self):
        ed = os.path.join(self.dir, "ed.sh")
        with open(ed, "w") as f:
            f.write('#!/bin/sh\nfor a; do f="$a"; done\necho "bogus on;" >> "$f"\n')
        os.chmod(ed, 0o755)
        self.env["CONFCTL_EDITOR"] = ed
        _, err = self.cc("edit")            # no terminal to ask: kept as it is
        self.assertIn("nginx -t -q -c nginx.conf fails with this change", err)
        self.assertIn("bogus on;", self.read())

    def test_dry_run_does_not_check(self):
        out, _ = self.cc("set", "bogus", "on")
        self.assertIn("+bogus on;", out)


class Locking(Base):
    """A confctl writing in a directory waits for another one there; a file
    that changed since it was read is not overwritten."""

    def test_waits_for_lock(self):
        import fcntl
        with open(os.path.join(self.dir, "a.ini"), "w") as f:
            f.write("[a]\nx = 1\n")
        fd = os.open(self.dir, os.O_RDONLY)
        fcntl.flock(fd, fcntl.LOCK_EX)
        try:
            self.env["CONFCTL_LOCK_TIMEOUT"] = "0.2"
            _, err = self.run_cc("--ini", "a.ini", "set", "a.x", "2", "-i", rc=2)
            self.assertIn("another confctl is changing files in", err)
            self.run_cc("--ini", "a.ini", "set", "a.x", "2")       # a dry run needs no lock
        finally:
            os.close(fd)
        self.run_cc("--ini", "a.ini", "set", "a.x", "2", "-i", "-q")

    def test_changed_since_read(self):
        sys.path.insert(0, ROOT)
        from confctl import commit
        from confctl.tree import ConfError
        f = os.path.join(self.dir, "a.ini")
        with open(f, "w") as fh:
            fh.write("[a]\nx = 2\n")                       # someone else wrote it

        class Rec:
            path, data = f, "[a]\nx = 1\n"                  # what confctl read

        class Opts:
            validate, in_place, backup = "no", "", False
        with self.assertRaisesRegex(ConfError, "changed since confctl read it"):
            commit.commit(None, [(Rec, "[a]\nx = 3\n", False)], Opts, f, str, print)
        with open(f) as fh:
            self.assertEqual(fh.read(), "[a]\nx = 2\n")


class NewNames(Base):
    """set warns when it creates a name the config has nowhere and that looks
    like a typo, or that the application does not know; --strict refuses it,
    --new means it."""

    def setUp(self):
        super().setUp()
        with open(os.path.join(self.dir, "sshd_config"), "w") as f:
            f.write("PermitRootLogin yes\n")
        with open(os.path.join(self.dir, "f.ini"), "w") as f:
            f.write("[mysqld]\nport = 3306\n[web01]\nx = 1\n")

    def test_ssh_keywords(self):
        out, err = self.run_cc("--sshd", "sshd_config", "set", "PermitRootLogn", "no")
        self.assertIn("did you mean 'PermitRootLogin'?", err)
        self.assertIn("+PermitRootLogn no", out)                # a warning: still done
        _, err = self.run_cc("--sshd", "sshd_config", "set", "MaxAuthTries", "3")
        self.assertNotIn("warning", err)                        # an OpenSSH keyword
        _, err = self.run_cc("--sshd", "sshd_config", "set", "Bogus", "3")
        self.assertIn("no keyword the application knows", err)
        _, err = self.run_cc("--sshd", "sshd_config", "set", "PermitRootLogn", "no",
                             "--strict", rc=2)
        self.assertIn("--strict: nothing changed", err)
        out, err = self.run_cc("--sshd", "sshd_config", "set", "PermitRootLogn", "no",
                               "--strict", "--new")
        self.assertNotIn("warning", err)
        self.assertIn("+PermitRootLogn no", out)

    def test_typos_of_names_in_the_config(self):
        _, err = self.run_cc("--ini", "f.ini", "set", "mysqld.prot", "1")
        self.assertIn("'prot' is a new setting", err)
        self.assertIn("did you mean 'port'?", err)
        _, err = self.run_cc("--ini", "f.ini", "set", "mysqd.port", "1")
        self.assertIn("'mysqd' is a new block", err)
        for path in ("mysqld.datadir", "web02.x", "mysqld.port2", "web01.port"):
            _, err = self.run_cc("--ini", "f.ini", "set", path, "1")
            self.assertNotIn("warning", err, path)
        _, err = self.run_cc("--ini", "f.ini", "set", "mysqld.datadir", "/x", "--strict", rc=2)
        self.assertIn("the config has none of that name", err)
        self.run_cc("--ini", "f.ini", "set", "web01.port", "1", "--strict")     # used in mysqld


class Scripting(Base):
    """batch, --changed-exit, -o json."""

    def setUp(self):
        super().setUp()
        self.f = os.path.join(self.dir, "f.ini")
        with open(self.f, "w") as f:
            f.write("[a]\nx = 1\ny = 2\n")

    def read(self):
        with open(self.f) as f:
            return f.read()

    def batch(self, script, *args, **kw):
        p = subprocess.run([sys.executable, os.path.join(ROOT, "bin", "confctl"), "--ini",
                            "f.ini", "batch", *args], input=script, cwd=self.dir, env=self.env,
                           capture_output=True, text=True, start_new_session=True)
        self.assertEqual(p.returncode, kw.get("rc", 0), p.stdout + p.stderr)
        return p.stdout, p.stderr

    def test_batch(self):
        script = textwrap.dedent("""\
            # comments and blank lines are fine

            set a.x 10
            set a.z 'a.x * 2'        # sees the x of the line before
            rm a.y
            test 'a.z == 20'
            set b.w \\
                hello
        """)
        out, _ = self.batch(script)                     # a dry run: one diff
        self.assertIn("+z = 20", out)
        self.assertEqual(self.read(), "[a]\nx = 1\ny = 2\n")
        self.batch(script, "-i", "-q")
        self.assertEqual(self.read(), "[a]\nx = 10\nz = 20\n\n[b]\nw = hello\n")

    def test_batch_all_or_nothing(self):
        _, err = self.batch("set a.x 5\nrm a.nope\n", "-i", rc=1)
        self.assertIn("batch line 2 (rm a.nope) failed: nothing written", err)
        _, err = self.batch("set a.x 5\ntest 'a.y == 9'\n", "-i", rc=1)
        self.assertIn("is false: nothing written", err)
        _, err = self.batch("frob a\n", rc=2)
        self.assertIn("not a batch command", err)
        _, err = self.batch("set a.x 5 -i\n", rc=2)
        self.assertIn("-i and -n go on the batch command", err)
        self.assertEqual(self.read(), "[a]\nx = 1\ny = 2\n")

    def test_batch_from_a_file_and_systemd(self):
        with open(os.path.join(self.dir, "s.txt"), "w") as f:
            f.write("set a.x 7\n")
        self.run_cc("--ini", "f.ini", "batch", "s.txt", "-i", "-q")
        self.assertIn("x = 7", self.read())

    def test_changed_exit(self):
        self.run_cc("--ini", "f.ini", "set", "a.x", "1", "--changed-exit", "3")   # no change: 0
        self.run_cc("--ini", "f.ini", "set", "a.x", "2", "--changed-exit", "3", rc=3)
        self.run_cc("--ini", "f.ini", "set", "a.x", "2", "-i", "-q", "--changed-exit", "3", rc=3)
        self.run_cc("--ini", "f.ini", "set", "a.x", "2", "-i", "-q", "--changed-exit", "3")
        self.batch("set a.x 2\n", "--changed-exit", "3")
        self.batch("set a.x 9\n", "--changed-exit", "3", rc=3)

    def test_json(self):
        import json
        out, _ = self.run_cc("--ini", "f.ini", "get", "a.y", "-o", "json")
        self.assertEqual(json.loads(out), [{"path": "a.y", "file": "f.ini", "line": 3,
                                            "value": "2"}])
        out, _ = self.run_cc("--ini", "f.ini", "list", "-o", "json")
        self.assertEqual([(r["path"], r["value"], r["line"]) for r in json.loads(out)],
                         [("a.x", "1", 2), ("a.y", "2", 3)])
        out, _ = self.run_cc("--ini", "f.ini", "get", "a", "-o", "json")
        self.assertEqual(json.loads(out)[0]["text"], "[a]\nx = 1\ny = 2")
        out, _ = self.run_cc("--ini", "f.ini", "test", "a.x == 1", "-o", "json")
        self.assertEqual(json.loads(out), {"result": True})
        out, _ = self.run_cc("--ini", "f.ini", "get", "a.x * 4", "-o", "json")
        self.assertEqual(json.loads(out), {"expression": "a.x * 4", "value": "4"})
        out, _ = self.run_cc("--ini", "f.ini", "set", "a.x", "3", "-o", "json")
        r = json.loads(out)
        self.assertEqual((r["changed"], r["written"], r["files"][0]["file"]),
                         (True, False, "f.ini"))
        self.assertIn("+x = 3", r["files"][0]["diff"])
        out, _ = self.run_cc("--ini", "f.ini", "set", "a.x", "3", "-i", "-q", "-o", "json")
        self.assertTrue(json.loads(out)["written"])
        out, _ = self.run_cc("--ini", "f.ini", "set", "a.x", "3", "-o", "json")
        self.assertEqual(json.loads(out), {"changed": False, "written": False, "files": []})
        out, _ = self.run_cc("--ini", "f.ini", "list", "--paths", "-o", "json")
        self.assertEqual(json.loads(out), ["a"])
        out, _ = self.run_cc("get", "sys:nproc", "-o", "json")
        self.assertGreater(int(json.loads(out)["value"]), 0)


class Explain(Base):
    """explain PATH | calculation | condition."""

    def setUp(self):
        super().setUp()
        with open(os.path.join(self.dir, "x.conf"), "w") as f:
            f.write("worker_processes 4;\nhttp {\n    client_max_body_size 64m;\n"
                    "    server {\n        listen 80;\n        server_name a.example;\n    }\n"
                    "    server {\n        listen 443 ssl;\n        server_name b.example;\n"
                    "        location /api { proxy_pass http://b; }\n    }\n}\n")

    def test_path(self):
        out = self.out("--nginx", "x.conf", "explain", "http.server[?listen =~ ^443].location")
        self.assertIn("no  http.server[a.example]  (x.conf:4)", out)
        self.assertIn("true   listen =~ ^443   [listen = '443 ssl']", out)
        self.assertIn("http.server[b.example].location[/api]  (x.conf:11)", out)
        out = self.out("--nginx", "x.conf", "explain", "http.server[?listen == 443]", rc=1)
        self.assertIn("== compares the whole value", out)
        self.assertIn("= not found", out)

    def test_calc_and_condition(self):
        out = self.out("--nginx", "x.conf", "explain", "http.client_max_body_size / 4 + 0fK")
        self.assertIn("http.client_max_body_size = 64m    (the setting, x.conf:3)", out)
        self.assertIn("64m / 4 = 16m", out)
        self.assertTrue(out.endswith("= 16384K"))
        out = self.out("--nginx", "x.conf", "explain", "worker_processes > 8", rc=1)
        self.assertIn("false  worker_processes > 8   [worker_processes = '4']", out)
        import json
        out, _ = self.run_cc("--nginx", "x.conf", "explain", "worker_processes += 2", "-o", "json")
        d = json.loads(out)
        self.assertEqual((d["kind"], d["result"], d["assigns"]),
                         ("calculation", "6", [{"path": "worker_processes", "value": "6"}]))
        self.assertIn("worker_processes 4;", self.read("x.conf"))     # changes nothing

    def test_facts(self):
        self.env["CONFCTL_SYS"] = "mem.total=4G"
        out = self.out("explain", "sys:mem.total / 1fG")
        self.assertIn("sys:mem.total = 4294967296    (given in CONFCTL_SYS)", out)
        self.assertTrue(out.endswith("= 4"))
        self.assertIn("CPU affinity", self.out("explain", "sys:nproc"))


class Diff(Base):
    """diff OTHER [PATH]: settings compared, not lines."""

    def setUp(self):
        super().setUp()
        self.write("a.conf", "worker_processes 4;\nhttp {\n    gzip off;\n    server {\n"
                   "        listen 80;\n        server_name a.example;\n    }\n}\n")
        self.write("b.conf", "# a comment\nworker_processes  auto;\nhttp {\n    server {\n"
                   "        server_name \"a.example\";\n        listen 80;\n"
                   "        listen [::]:80;\n    }\n    sendfile on;\n}\n")

    def write(self, name, text):
        with open(os.path.join(self.dir, name), "w") as f:
            f.write(text)

    def test_diff(self):
        out = self.out("--nginx", "a.conf", "diff", "b.conf", rc=1)
        self.assertEqual(out.split("\n"), [
            "--- a.conf", "+++ b.conf",
            "~ worker_processes = 4 -> auto",
            "- http.gzip = off",
            "+ http.server[a.example].listen = [::]:80",
            "+ http.sendfile = on"])
        self.assertEqual(self.out("--nginx", "a.conf", "diff", "a.conf"), "")
        out = self.out("--nginx", "a.conf", "diff", "b.conf", "http.server[a.example]", rc=1)
        self.assertEqual(out.split("\n")[2:], ["+ http.server[a.example].listen = [::]:80"])

    def test_continued_values_empty_blocks_and_tilde(self):
        self.write("p.conf", "[global]\nextra-index-url =\n    https://a.example\n"
                             "    https://b.example\n\n[install]\n# nothing yet\n")
        with open(os.path.join(self.tmp, "q.conf"), "w") as f:
            f.write("[install]\nrequire-hashes = true\n")
        out = self.out("--pip", "p.conf", "diff", "~/q.conf", rc=1)
        self.assertEqual(out.split("\n"), [
            "--- p.conf", "+++ ~/q.conf",
            "- global.extra-index-url = https://a.example https://b.example",
            "+ install.require-hashes = true"])

    def test_include_lines_are_no_settings(self):
        os.makedirs(os.path.join(self.dir, "inc", "d"))
        self.write("inc/a.cnf", "[mysqld]\nport = 3306\n!includedir d/\n")
        self.write("inc/d/x.cnf", "[mysqld]\nmax_connections = 300\n")
        os.makedirs(os.path.join(self.dir, "other"))
        self.write("other/b.cnf", "[mysqld]\nport = 3306\nmax_connections = 300\n")
        self.assertEqual(self.out("--mysql", "inc/a.cnf", "diff", "other/b.cnf"), "")

    def test_stdin_and_json(self):
        import json
        p = subprocess.run([sys.executable, os.path.join(ROOT, "bin", "confctl"), "--nginx",
                            "a.conf", "diff", "-", "-o", "json"], input="worker_processes 4;\n",
                           cwd=self.dir, env=self.env, capture_output=True, text=True)
        self.assertEqual(p.returncode, 1, p.stderr)
        d = json.loads(p.stdout)
        self.assertEqual((d["b"], [r["change"] for r in d["differences"]]),
                         ("(stdin)", ["removed", "removed", "removed"]))

    def test_repeated_in_another_order(self):
        os.makedirs(os.path.join(self.dir, "m1"))
        os.makedirs(os.path.join(self.dir, "m2"))
        self.write("m1/my.cnf", "[mysqld]\nport = 1\nport = 2\n")
        self.write("m2/my.cnf", "[mysqld]\nport = 2\nport = 1\n")
        out = self.out("--mysql", "m1/my.cnf", "diff", "m2/my.cnf", rc=1)
        self.assertIn("~ mysqld.port: the same values in another order: 1, 2 -> 2, 1", out)


class Effective(Base):
    """--effective: the config as the application reads it (stub programs)."""

    def setUp(self):
        super().setUp()
        bin_dir = os.path.join(self.dir, "bin")
        os.makedirs(bin_dir)
        stubs = {
            "sshd": 'if [ "$1" = -T ]; then printf "port 2222\\npermitrootlogin '
                    'without-password\\nx11forwarding no\\n"; else exit 1; fi\n',
            "mysqld": 'cat <<EOF\nmysqld  Ver 8.0\nVariables (--variable-name=value)\n'
                      'and boolean options {FALSE|TRUE}  Value (after reading options)\n'
                      '--------------------------------- -------------\n'
                      'bind-address                      127.0.0.1\n'
                      'innodb-buffer-pool-size           134217728\n'
                      'init-file                         (No default value)\n\n'
                      'To see what values a running MySQL server is using, type\nEOF\n',
        }
        for name, body in stubs.items():
            with open(os.path.join(bin_dir, name), "w") as f:
                f.write("#!/bin/sh\n" + body)
            os.chmod(os.path.join(bin_dir, name), 0o755)
        self.env["PATH"] = bin_dir + os.pathsep + self.env.get("PATH", "")
        for name, text in (("sshd_config", "Port 22\n"), ("my.cnf", "[mysqld]\n")):
            with open(os.path.join(self.dir, name), "w") as f:
                f.write(text)

    def test_sshd(self):
        self.assertEqual(self.val("--sshd", "sshd_config", "--effective", "get", "Port"), "2222")
        self.run_cc("--sshd", "sshd_config", "--effective", "test",
                    "PermitRootLogin == without-password")
        out = self.out("--sshd", "sshd_config", "--effective", "list", "-q")
        self.assertIn("x11forwarding = no", out)

    def test_mysql(self):
        self.assertEqual(self.val("--mysql", "my.cnf", "--effective", "get",
                                  "mysqld.innodb_buffer_pool_size / 1M"), "128")
        self.assertEqual(self.val("--mysql", "my.cnf", "--effective", "get",
                                  "mysqld.init_file"), "")

    def test_only_reads(self):
        _, err = self.run_cc("--sshd", "sshd_config", "--effective", "set", "Port", "1", rc=2)
        self.assertIn("--effective only reads", err)
        _, err = self.run_cc("--nginx", "sshd_config", "--effective", "get", "x", rc=2)
        self.assertIn("does not know how to ask nginx", err)


class Lint(Base):
    """lint: overridden, repeated, unknown, and the apps' rules."""

    def write(self, name, text):
        os.makedirs(os.path.dirname(os.path.join(self.dir, name)), exist_ok=True)
        with open(os.path.join(self.dir, name), "w") as f:
            f.write(text)

    def test_npm_pip_rules_and_secrets_masked(self):
        with open(os.path.join(self.dir, "npmrc"), "w") as f:
            f.write("//r.example.com/:_authToken=npm_SECRET\n//s.example.com/:_authToken=${T}\n"
                    "strict-ssl=false\n")
        out = self.out("--npm", "npmrc", "lint", rc=1)
        self.assertNotIn("npm_SECRET", out)
        self.assertEqual(out.count("insecure"), 2, out)
        self.assertIn("_authToken = ***", out)
        with open(os.path.join(self.dir, "pip.conf"), "w") as f:
            f.write("[global]\nindex-url = http://pypi.example.com/simple\n"
                    "trusted-host = pypi.example.com\n")
        out = self.out("--pip", "pip.conf", "lint", rc=1)
        self.assertEqual(out.count("insecure"), 2, out)
        from confctl.lint import shown_value
        from confctl.tree import Node
        from confctl.formats.ini import Ini
        shown = {n: shown_value(Ini(), Node("entry", n, value=v)) for n, v in (
            ("PasswordAuthentication", "yes"), ("requirepass", "s3cret"),
            ("ssl_password_file", "/etc/x"), ("masterauth", "${PW}"), ("api_key", "k"))}
        self.assertEqual(shown, {"PasswordAuthentication": "yes", "requirepass": "***",
                                 "ssl_password_file": "/etc/x", "masterauth": "${PW}",
                                 "api_key": "***"})

    def test_dotted_rule_matches_flat_and_nested_yaml(self):
        with open(os.path.join(self.dir, "es.yml"), "w") as f:
            f.write("xpack.security.enabled: false\nxpack:\n  security:\n    enabled: false\n"
                    "node.master: true\nhttp.port: 9200\n")
        out = self.out("--elasticsearch", "es.yml", "lint", rc=1).split("\n")
        self.assertEqual([ln.split(": ")[1] for ln in out], ["insecure", "insecure", "deprecated"])

    def test_sshd(self):
        self.write("s/sshd_config", "PermitRootLogin yes\nProtocol 2\nPermitRootLogin no\n"
                   "Ciphers aes128-ctr,aes256-cbc,-3des-cbc\nPasswordAuthentcation no\n"
                   "Port 22\nPort 2222\n")
        out = self.out("--sshd", "s/sshd_config", "lint", rc=1).split("\n")
        self.assertEqual([ln.split(": ")[1] for ln in out],
                         ["insecure", "insecure", "deprecated", "unknown", "repeated"])
        self.assertIn("did you mean 'passwordauthentication'?", out[3])
        self.assertIn("s/sshd_config:3: repeated: PermitRootLogin[1] = no: given again in the "
                      "same block; only the first counts (line 1: yes)", out)
        self.assertNotIn("Port", "\n".join(out))          # Port may repeat

    def test_overridden_by_an_included_file(self):
        self.write("m/my.cnf", "[mysqld]\nport = 1\nquery_cache_size = 0\nlocal-infile\n")
        self.write("m/conf.d/z.cnf", "[mysqld]\nport = 3\n")
        out = self.out("--mysql", "m/my.cnf", "lint", rc=1).split("\n")
        self.assertEqual(out, [
            "m/my.cnf:4: insecure: mysqld.local-infile: clients may make the server read its "
            "own files",
            "m/my.cnf:3: deprecated: mysqld.query_cache_size = 0: the query cache was removed "
            "in MySQL 8.0",
            "m/my.cnf:2: overridden: mysqld.port = 1: has no effect: mysqld.port = 3 at "
            "m/conf.d/z.cnf:2 counts"])

    def test_nginx_and_clean(self):
        self.write("n.conf", "http {\n    ssl_protocols TLSv1 TLSv1.2;\n"
                   "    ssl_ciphers HIGH:!aNULL:!MD5;\n    server { listen 443 ssl http2; }\n}\n")
        import json
        out, _ = self.run_cc("--nginx", "n.conf", "lint", "-o", "json", rc=1)
        self.assertEqual([(r["kind"], r["path"], r["line"]) for r in json.loads(out)],
                         [("insecure", "http.ssl_protocols", 2),
                          ("deprecated", "http.server.listen", 4)])
        self.write("ok.conf", "http {\n    ssl_protocols TLSv1.2 TLSv1.3;\n}\n")
        self.assertEqual(self.out("--nginx", "ok.conf", "lint"), "")


class Undo(Base):
    """history and undo: whole changes, and one setting."""

    def setUp(self):
        super().setUp()
        self.f = os.path.join(self.dir, "u.conf")
        with open(self.f, "w") as f:
            f.write("worker_processes 4;\nhttp {\n    keepalive_timeout 65;\n    gzip off;\n}\n")

    def read(self):
        with open(self.f) as f:
            return f.read()

    def cc(self, *args, **kw):
        return self.run_cc("--nginx", "u.conf", *args, **kw)

    def get(self, path):
        return self.val("--nginx", "u.conf", "get", path)

    def change(self):
        self.cc("set", "http.keepalive_timeout", "75", "-i", "-q")
        self.cc("set", "http.gzip", "on", "-i", "-q")
        self.cc("set", "http.keepalive_timeout", "90", "-i", "-q")

    def test_whole_change(self):
        self.change()
        out, err = self.run_cc("undo")                      # dry run: the diff
        self.assertIn("-    keepalive_timeout 90;\n+    keepalive_timeout 75;", out)
        self.assertEqual(self.get("http.keepalive_timeout"), "90")
        self.run_cc("undo", "-i", "-q")
        self.assertEqual(self.get("http.keepalive_timeout"), "75")
        self.run_cc("undo", "-i", "-q")                     # steps back: #2
        self.assertEqual(self.get("http.gzip"), "off")
        out = self.out("history")
        self.assertIn("(undone by #4)", out)
        self.assertIn("undo of #2", out)
        self.run_cc("undo", "#5", "-i", "-q")               # undo the undo: redo
        self.assertEqual(self.get("http.gzip"), "on")

    def test_history_id_shows_the_diff(self):
        self.change()
        out = self.out("history", "2")
        self.assertIn("-    gzip off;\n+    gzip on;", out)
        self.assertNotIn("keepalive_timeout 90", out)
        self.run_cc("history", "9", rc=2)

    def test_history_shows_the_lines_of_a_batch(self):
        with open(os.path.join(self.dir, "s.txt"), "w") as f:
            f.write("# tuning\nset http.gzip on\nset 'http.keepalive_timeout' 30\n"
                    "set http.gzip on\nget http.gzip\n")
        _, err = self.cc("batch", "s.txt", "-i")
        self.assertIn("batch: line 4 (set http.gzip on): no change", err)
        out = self.out("history").split("\n")
        self.assertEqual(out[1:5], ["      | set http.gzip on",
                                    "      | set http.keepalive_timeout 30",
                                    "      | set http.gzip on   (no change)",
                                    "      | get http.gzip"])
        out = self.out("--nginx", "u.conf", "history", "http.gzip")
        self.assertIn("batch s.txt -i: set http.gzip on)", out)

    def test_one_setting(self):
        self.change()
        out = self.out("--nginx", "u.conf", "history", "http.keepalive_timeout").split("\n")
        self.assertEqual([re.search(r"http\.keepalive_timeout: \S+ -> \S+", ln).group(0)
                          for ln in out],
                         ["http.keepalive_timeout: 65 -> 75", "http.keepalive_timeout: 75 -> 90"])
        self.cc("undo", "http.keepalive_timeout", "-i", "-q")
        self.assertEqual((self.get("http.keepalive_timeout"), self.get("http.gzip")), ("75", "on"))
        self.cc("undo", "http.keepalive_timeout", "-i", "-q")
        self.assertEqual((self.get("http.keepalive_timeout"), self.get("http.gzip")), ("65", "on"))
        _, err = self.cc("undo", "http.keepalive_timeout", "-i", rc=1)
        self.assertIn("nothing to undo for 'http.keepalive_timeout'", err)
        self.cc("set", "http.brandnew", "1", "-i", "-q", "--new")
        self.cc("undo", "http.brandnew", "-i", "-q")        # a new setting: removed
        self.assertNotIn("brandnew", self.read())

    def test_history_of_a_block(self):
        self.cc("set", "http.server[example.com].listen", "80", "-i", "-q", "--new")
        self.cc("set", "http.server[example.com].root", "/srv/www", "-i", "-q", "--new")
        self.cc("set", "http.server[example.com].listen", "8080", "-i", "-q")
        self.cc("set", "http.server[example.org].listen", "80", "-i", "-q", "--new")
        self.cc("rm", "http.server[example.com].root", "-i", "-q")
        from confctl.history import _user
        out = [ln.split(f"  {_user()}  ", 1)[1].split("   (")[0] for ln in
               self.out("--nginx", "u.conf", "history", "http.server[example.com]").split("\n")]
        self.assertEqual(out, ["http.server[example.com]: (not set) -> "
                               "{ server_name example.com; listen 80 }",
                               "http.server[example.com]: in the block: + root /srv/www",
                               "http.server[example.com]: in the block: listen: 80 -> 8080",
                               "http.server[example.com]: in the block: - root /srv/www"])
        out = self.out("--nginx", "u.conf", "history", "http.server").split("\n")
        self.assertIn("http.server: + { server_name example.org; listen 80 }", out[3])
        self.assertIn("http.server: in a block: - root /srv/www", out[4])
        rows = json.loads(self.out("--nginx", "u.conf", "history", "http.server[example.com]",
                                   "-o", "json"))
        self.assertEqual(rows[0]["after"], [{"block": [["server_name", "example.com"],
                                                       ["listen", "80"]]}])
        _, err = self.cc("undo", "http.server[example.com]", rc=2)
        self.assertIn("is a block: undo #5 takes back the whole change", err)

    def test_changed_since(self):
        self.change()
        with open(self.f, "a") as f:
            f.write("# by hand\n")
        _, err = self.run_cc("undo", "-i", rc=2)
        self.assertIn("changed since #3 wrote it (not by confctl)", err)
        _, err = self.run_cc("undo", "1", "-i", rc=2)
        self.assertIn("was changed again by #2, #3: undo those first", err)
        self.cc("undo", "http.gzip", "-i", "-q")            # one setting still can
        self.assertEqual(self.get("http.gzip"), "off")
        self.assertIn("# by hand", self.read())

    def test_store_private(self):
        self.change()
        d = os.path.join(self.tmp, "history")
        self.assertEqual(os.stat(d).st_mode & 0o777, 0o700)
        self.assertEqual(os.stat(os.path.join(d, "1", "1.before")).st_mode & 0o777, 0o600)
        self.env["CONFCTL_HISTORY"] = "off"
        self.cc("set", "worker_processes", "2", "-i", "-q")
        self.assertEqual(sorted(os.listdir(d)), ["1", "2", "3"])


class Grep(Base):
    def test_snippets_with_file_line_and_path(self):
        self.assertEqual(self.out("--nginx", "nginx.conf", "grep", "127.0.0.1"), "\n".join([
            "nginx.conf:18: http.server[example.com].location[/api].proxy_pass: "
            "proxy_pass http://127.0.0.1:8080;",
            "nginx.conf:27: http.server[shop.example.org].location[/api].proxy_pass: "
            "proxy_pass http://127.0.0.1:9090;"]))

    def test_names_and_block_arguments_match(self):
        out = self.out("--nginx", "nginx.conf", "grep", "api")
        self.assertEqual(out.splitlines(), [
            "nginx.conf:17: http.server[example.com].location[/api]: location /api {",
            "nginx.conf:26: http.server[shop.example.org].location[/api]: location /api {"])
        self.assertIn("nginx.conf:5: http.sendfile: sendfile on;",
                      self.out("--nginx", "nginx.conf", "grep", "sendfile"))

    def test_l_prints_as_list_does(self):
        self.assertEqual(self.out("--nginx", "nginx.conf", "grep", "example", "-l"), "\n".join([
            "http.server[example.com].server_name = example.com www.example.com",
            "http.server[shop.example.org].server_name = shop.example.org"]))
        # a matched block: its settings, as list BLOCK prints them
        self.assertEqual(self.out("--nginx", "nginx.conf", "grep", "-l", "api",
                                  "http.server[shop.example.org]"),
                         "http.server[shop.example.org].location[/api].proxy_pass = "
                         "http://127.0.0.1:9090")

    def test_plain_text_unless_E(self):
        self.run_cc("--nginx", "nginx.conf", "grep", "^/", rc=1)
        self.run_cc("--nginx", "nginx.conf", "grep", "127.0.0.1:80.0", rc=1)
        out = self.out("--nginx", "nginx.conf", "grep", "-E", "^/api$")
        self.assertEqual(len(out.splitlines()), 2)
        self.assertIn("127.0.0.1:8080", self.out("--nginx", "nginx.conf", "grep", "-E",
                                                 r"127\.0\.0\.1:80[0-9]0"))
        _, err = self.run_cc("--nginx", "nginx.conf", "grep", "-E", "(", rc=2)
        self.assertIn("not a valid regular expression", err)

    def test_below_path(self):
        out = self.out("--nginx", "nginx.conf", "grep", "listen", "http.server[shop.example.org]")
        self.assertEqual(out, "nginx.conf:23: http.server[shop.example.org].listen: listen 443 ssl;")
        self.run_cc("--nginx", "nginx.conf", "grep", "x", "http.nothing", rc=1)

    def test_config_tree_and_one_file(self):
        out, err = self.run_cc("--mysql", "mysql/my.cnf", "grep", "port")
        self.assertEqual(out, "mysql/conf.d/60-local.cnf:2: mysqld.port: port = 3307\n")
        self.assertIn("1 more in definitions that are overridden (--all shows them)", err)
        self.assertEqual(self.out("--mysql", "mysql/my.cnf", "grep", "port", "--all"), "\n".join([
            "mysql/my.cnf:2: mysqld.port: port = 3306  (overridden)",
            "mysql/conf.d/60-local.cnf:2: mysqld.port: port = 3307"]))
        self.assertEqual(self.out("--mysql", "mysql/my.cnf", "grep", "port", "-l", "--files",
                                  "--all"), "\n".join([
                                      "mysql/my.cnf: mysqld.port = 3306",
                                      "mysql/conf.d/60-local.cnf: mysqld.port = 3307"]))
        for args in (("--no-include",), ("main:",)):
            self.assertEqual(self.out("--mysql", "mysql/my.cnf", "grep", "port", *args),
                             "mysql/my.cnf:2: mysqld.port: port = 3306")
        self.assertEqual(self.out("--mysql", "mysql/my.cnf", "grep", "port", "60-local.cnf:"),
                         "mysql/conf.d/60-local.cnf:2: mysqld.port: port = 3307")

    def test_directory(self):
        with open(os.path.join(self.dir, "mysql", "conf.d", "60-local.cnf.bak"), "w") as f:
            f.write("[mysqld]\nport = 9\n")         # backups are left out
        out = self.out("--mysql", "mysql", "grep", "port")
        self.assertEqual(out.splitlines(), [
            "mysql/my.cnf:2: mysqld.port: port = 3306",
            "mysql/conf.d/60-local.cnf:2: mysqld.port: port = 3307"])
        os.mkdir(os.path.join(self.dir, "sites"))
        shutil.copy(os.path.join(self.dir, "nginx.conf"), os.path.join(self.dir, "sites", "a"))
        with open(os.path.join(self.dir, "sites", "broken"), "w") as f:
            f.write("server {\n    listen 80;\n")
        out, err = self.run_cc("--nginx", "sites", "grep", "443")
        self.assertEqual(out, "sites/a:23: http.server[shop.example.org].listen: listen 443 ssl;\n")
        self.assertIn("sites/broken: left out", err)
        self.assertEqual(self.out("--mysql", "mysql", "grep", "-l", "port"), "\n".join([
            "mysql/my.cnf: mysqld.port = 3306", "mysql/conf.d/60-local.cnf: mysqld.port = 3307"]))

    def test_json(self):
        import json
        recs = json.loads(self.out("--mysql", "mysql/my.cnf", "grep", "33", "--all", "-o", "json"))
        self.assertEqual(recs, [
            {"path": "mysqld.port", "file": "mysql/my.cnf", "line": 2, "value": "3306",
             "text": "port = 3306", "overridden": True},
            {"path": "mysqld.port", "file": "mysql/conf.d/60-local.cnf", "line": 2,
             "value": "3307", "text": "port = 3307", "overridden": False}])
        recs = json.loads(self.out("--nginx", "nginx.conf", "grep", "-l", "ssl", "-o", "json"))
        self.assertEqual(recs, [{"path": "http.server[shop.example.org].listen",
                                 "value": "443 ssl", "file": "nginx.conf", "line": 23}])

    def test_json_files_keep_no_lines(self):
        self.assertEqual(self.out("--docker", "daemon.json", "grep", "10m"),
                         'daemon.json: log-opts.max-size: "max-size": "10m"')

    def test_options_only_for_grep(self):
        for opt in ("-l", "-E"):
            _, err = self.run_cc("--nginx", "nginx.conf", "list", opt, rc=2)
            self.assertIn(f"{opt} only applies to grep", err)
        _, err = self.run_cc("--nginx", "nginx.conf", "grep", rc=2)
        self.assertIn("grep needs a PATTERN", err)

    def test_pattern_with_a_dash_and_in_batch(self):
        self.assertIn("www-data", self.out("--nginx", "nginx.conf", "grep", "--", "-data"))
        p = subprocess.run([sys.executable, os.path.join(ROOT, "bin", "confctl"), "--nginx",
                            "nginx.conf", "batch"], input="grep -l sendfile\n", cwd=self.dir,
                           env=self.env, capture_output=True, text=True)
        self.assertEqual(p.stdout, "http.sendfile = on\n")

    def test_highlight_and_long_lines(self):
        sys.path.insert(0, ROOT)
        from confctl import grep
        rx = grep.matcher("^/", True)
        rows = [({"file": "f", "line": 3, "path": "a.root", "text": "root /srv;"},
                 grep.spans("root /srv;", ["root", "/srv"], rx))]
        self.assertEqual(grep.render(rows), ["f:3: a.root: root /srv;"])
        self.assertIn("root \033[01;31m/\033[msrv;", grep.render(rows, color=True)[0])
        text = "x" * 300 + "NEEDLE" + "y" * 300
        short, marks = grep.cut(text, grep.spans(text, [text], grep.matcher("NEEDLE", False)))
        self.assertTrue(short.startswith("...") and short.endswith("..."))
        self.assertEqual(short[marks[0][0]:marks[0][1]], "NEEDLE")

    def test_completion(self):
        out = self.out("__complete", "confctl --nginx nginx.conf grep api http.se")
        self.assertIn("http.server[shop.example.org]", out.splitlines())
        out = self.out("__complete", "confctl --nginx nginx.conf grep -")
        self.assertIn("-E", out.splitlines())


class ShadowBase(Base):
    """/.etc over /etc: CONFCTL_SHADOW and CONFCTL_ETC point into the test directory."""

    def setUp(self):
        super().setUp()
        self.etc = os.path.join(self.tmp, "etc")
        self.sh = os.path.join(self.tmp, "shadow")
        os.makedirs(os.path.join(self.etc, "nginx"))
        os.makedirs(os.path.join(self.etc, "docker"))
        shutil.copy(os.path.join(DATA, "nginx.conf"), os.path.join(self.etc, "nginx"))
        shutil.copy(os.path.join(DATA, "daemon.json"), os.path.join(self.etc, "docker"))
        self.env.update(CONFCTL_SHADOW=self.sh, CONFCTL_ETC=self.etc)

    def shadow(self, rel, text):
        path = os.path.join(self.sh, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(textwrap.dedent(text))
        return path

    def real(self, rel):
        with open(os.path.join(self.etc, rel)) as f:
            return f.read()


class Shadow(ShadowBase):
    """shadow apply, status and list."""

    def test_apply_settings_and_commands(self):
        self.shadow("nginx/nginx.conf", """\
            worker_processes {{ 2 * 4 }};
            http {
                server_tokens off;
                keepalive_timeout {{ set [1] 30 }};
                sendfile {{ rm }};
                server {
                    server_name example.com;
                    listen 8080;
                }
            }
            """)
        before = self.real("nginx/nginx.conf")
        out = self.out("shadow", "apply")                   # without -i: the diff only
        self.assertIn("+worker_processes 8;", out)
        self.assertEqual(self.real("nginx/nginx.conf"), before)
        self.run_cc("shadow", "status", rc=1)
        self.run_cc("shadow", "apply", "-i")
        text = self.real("nginx/nginx.conf")
        for want in ("worker_processes 8;", "keepalive_timeout 75 30;", "server_tokens off;",
                     "listen 8080;", "server_name example.com;", "# main site"):
            self.assertIn(want, text)
        self.assertNotIn("sendfile", text)
        self.assertIn("listen 443 ssl;", text)              # the other server is left alone
        self.assertEqual(self.run_cc("shadow", "apply", "-i")[1], "shadow: no change\n")
        self.run_cc("shadow", "status")
        self.assertEqual(self.real("nginx/nginx.conf"), text)
        hist = self.out("--nginx", "history")
        self.assertIn("confctl shadow apply -i", hist)
        self.assertIn("| set worker_processes 8 --raw", hist)

    def test_remove_a_part_and_a_block(self):
        self.shadow("nginx/nginx.conf", """\
            http {
                keepalive_timeout {{ rm [0] }};
                server {
                    server_name example.com;
                    {{ rm }}
                }
            }
            """)
        self.run_cc("shadow", "apply", "-i")
        text = self.real("nginx/nginx.conf")
        self.assertIn("keepalive_timeout 20;", text)
        self.assertNotIn("www.example.com", text)
        self.assertIn("shop.example.org", text)

    def test_rm_by_position_once(self):
        with open(os.path.join(self.etc, "nginx", "nginx.conf"), "a") as f:
            f.write("events {\n    listen 80;\n    listen 81;\n    listen 82;\n}\n")
        self.shadow("nginx/nginx.conf", """\
            events { listen {{ rm [0] }}; }
            http { keepalive_timeout {{ rm [0] }}; }
            """)
        self.run_cc("shadow", "apply", "-i")
        text = self.real("nginx/nginx.conf")
        self.assertIn("keepalive_timeout 20;", text)
        self.assertIn("events {\n    listen 81;\n    listen 82;\n}", text)
        self.assertEqual(self.run_cc("shadow", "apply", "-i")[1], "shadow: no change\n")
        self.run_cc("shadow", "status")
        self.assertEqual(self.real("nginx/nginx.conf"), text)
        path = os.path.join(self.etc, "nginx", "nginx.conf")     # a new value upstream:
        with open(path, "w") as f:                               # the command runs again
            f.write(text.replace("keepalive_timeout 20;", "keepalive_timeout 50 10;"))
        self.run_cc("shadow", "apply", "-i")
        self.assertIn("keepalive_timeout 10;", self.real("nginx/nginx.conf"))
        self.assertEqual(self.run_cc("shadow", "apply", "-i")[1], "shadow: no change\n")

    def test_add_once(self):
        self.shadow("nginx/nginx.conf", "http { keepalive_timeout {{ add 99 }}; }\n")
        self.run_cc("shadow", "apply", "-i")
        self.assertIn("keepalive_timeout 75 20 99;", self.real("nginx/nginx.conf"))
        self.assertEqual(self.run_cc("shadow", "apply", "-i")[1], "shadow: no change\n")

    def test_a_selector_in_a_command(self):
        with open(os.path.join(self.etc, "nginx", "nginx.conf"), "a") as f:
            f.write("events {\n    listen 80;\n    listen 443 ssl;\n}\n")
        self.shadow("nginx/nginx.conf", "events { listen {{ rm [?@ =~ ssl] }}; }\n")
        self.run_cc("shadow", "apply", "-i")
        text = self.real("nginx/nginx.conf")
        self.assertIn("    listen 80;\n}", text)
        self.assertNotIn("listen 443 ssl;\n}", text)

    def test_set_and_removed_is_an_error(self):
        self.shadow("nginx/nginx.conf", "worker_processes 2;\nworker_processes {{ rm }};\n")
        err = self.run_cc("shadow", "apply", rc=2)[1]
        self.assertIn("'worker_processes' is both set and removed", err)

    def test_json_and_a_new_file(self):
        self.shadow("docker/daemon.json", '{"log-opts": {"max-size": "{{ rm }}"}, "debug": true}\n')
        self.shadow("docker/new/daemon.json", '# confctl: --docker\n{"debug": false}\n')
        self.run_cc("shadow", "apply", "-i")
        self.assertIn('"debug": false', self.real("docker/new/daemon.json"))   # created
        text = self.real("docker/daemon.json")
        self.assertIn('"debug": true', text)
        self.assertNotIn("max-size", text)
        self.assertIn('"log-driver": "json-file"', text)

    def test_list_names_the_app(self):
        self.shadow("nginx/nginx.conf", "worker_processes 2;\n")
        out = self.out("shadow", "list")
        self.assertIn("nginx/nginx.conf", out)
        self.assertIn("(--nginx)", out)

    def test_unknown_file_needs_a_header(self):
        self.shadow("nobody/thing.conf", "a = 1\n")
        err = self.run_cc("shadow", "list", rc=2)[1]
        self.assertIn("no application reads this file", err)


class ShadowCombined(ShadowBase):
    """With a shadow tree, get/set/rm see /etc and /.etc as one config."""

    def setUp(self):
        super().setUp()
        self.shadow("nginx/nginx.conf", """\
            worker_processes {{ 2 * 4 }};
            http {
                keepalive_timeout {{ set [1] 30 }};
            }
            """)

    def test_get_sees_the_shadow_applied(self):
        self.assertEqual(self.val("--nginx", "get", "worker_processes"), "8")
        self.assertEqual(self.val("--nginx", "get", "http.keepalive_timeout"), "75 30")
        self.assertIn("worker_processes 8;", self.out("--nginx", "show"))
        self.run_cc("--nginx", "test", "worker_processes == 8")
        real = os.path.join(self.etc, "nginx", "nginx.conf")          # /etc/... alone
        self.assertEqual(self.val("--nginx", real, "get", "worker_processes"), "auto")
        shadow = os.path.join(self.sh, "nginx", "nginx.conf")         # /.etc/... alone
        self.assertIn("{{ 2 * 4 }}", self.out("--nginx", shadow, "show"))

    def test_set_writes_the_shadow_and_applies_it(self):
        out = self.out("--nginx", "set", "http.sendfile", "off")     # no -i: both diffs
        self.assertIn("+    sendfile off;", out)
        self.assertIn("shadow/nginx/nginx.conf", out)
        self.run_cc("--nginx", "set", "http.sendfile", "off", "-i")
        self.assertIn("sendfile off;", self.real("nginx/nginx.conf"))
        with open(os.path.join(self.sh, "nginx", "nginx.conf")) as f:
            text = f.read()
        self.assertIn("    sendfile off;", text)
        self.assertIn("{{ set [1] 30 }}", text)                       # its commands stay
        self.run_cc("shadow", "status")
        hist = self.out("--nginx", "history")                         # one entry, both files
        self.assertEqual(hist.count("#1 "), 1)
        self.assertNotIn("#2 ", hist)
        self.assertIn("shadow/nginx/nginx.conf", hist)

    def test_rm_writes_rm_into_the_shadow(self):
        self.run_cc("--nginx", "rm", "user", "-i")
        with open(os.path.join(self.sh, "nginx", "nginx.conf")) as f:
            self.assertIn("user {{ rm }};", f.read())
        self.assertNotIn("user ", self.real("nginx/nginx.conf"))
        self.run_cc("--nginx", "rm", "http.server[example.com].location[/api]", "-i")
        with open(os.path.join(self.sh, "nginx", "nginx.conf")) as f:
            text = f.read()
        self.assertIn("location /api {\n            {{ rm }}\n        }", text)
        self.assertNotIn("8080", self.real("nginx/nginx.conf"))
        self.assertIn("9090", self.real("nginx/nginx.conf"))
        self.run_cc("shadow", "status")

    def test_set_in_a_removed_block_keeps_it(self):
        self.run_cc("--docker", "rm", "log-opts", "-i")
        self.assertNotIn("log-opts", self.real("docker/daemon.json"))
        self.run_cc("--docker", "set", "log-opts.max-size", "20m", "-i")
        self.assertIn('"max-size": "20m"', self.real("docker/daemon.json"))
        self.run_cc("--docker", "shadow", "status")

    def test_template(self):
        self.run_cc("--nginx", "set", "worker_connections", "3 * 4", "--template", "-i")
        with open(os.path.join(self.sh, "nginx", "nginx.conf")) as f:
            self.assertIn("worker_connections {{ 3 * 4 }};", f.read())
        self.assertIn("worker_connections 12;", self.real("nginx/nginx.conf"))
        err = self.run_cc("--nginx", os.path.join(self.etc, "nginx", "nginx.conf"), "set",
                          "x", "1", "--template", rc=2)[1]
        self.assertIn("--template writes", err)

    def test_pinned_setting_in_the_real_file(self):
        real = os.path.join(self.etc, "nginx", "nginx.conf")
        err = self.run_cc("--nginx", real, "set", "worker_processes", "2", "-i")[1]
        self.assertIn("is set by the shadow file", err)
        self.assertIn("worker_processes 2;", self.real("nginx/nginx.conf"))
        self.run_cc("shadow", "status", rc=1)
        err = self.run_cc("--nginx", real, "set", "worker_processes", "3", "--strict", rc=2)[1]
        self.assertIn("--strict: nothing changed", err)

    def test_rm_in_the_shadow_file_unpins(self):
        shadow = os.path.join(self.sh, "nginx", "nginx.conf")
        self.run_cc("--nginx", shadow, "rm", "worker_processes", "-i")
        with open(shadow) as f:
            text = f.read()
        self.assertNotIn("worker_processes", text)
        self.assertIn("{{ set [1] 30 }}", text)

    def test_undo_takes_back_both_files(self):
        before = self.real("nginx/nginx.conf")
        with open(os.path.join(self.sh, "nginx", "nginx.conf")) as f:
            sbefore = f.read()
        self.run_cc("--nginx", "set", "http.sendfile", "off", "-i")
        self.run_cc("--nginx", "undo", "-i")
        self.assertEqual(self.real("nginx/nginx.conf"), before)
        with open(os.path.join(self.sh, "nginx", "nginx.conf")) as f:
            self.assertEqual(f.read(), sbefore)

    def test_ini_section_removed_and_set_again(self):
        os.makedirs(os.path.join(self.etc, "mysql"))
        shutil.copy(os.path.join(DATA, "mysql", "my.cnf"), os.path.join(self.etc, "mysql"))
        self.run_cc("--mysql", "--no-include", "rm", "mysqld", "-i")
        with open(os.path.join(self.sh, "mysql", "my.cnf")) as f:
            self.assertEqual(f.read(), "[mysqld]\n{{ rm }}\n")
        self.run_cc("--mysql", "--no-include", "set", "mysqld.port", "3308", "-i")
        with open(os.path.join(self.sh, "mysql", "my.cnf")) as f:
            self.assertEqual(f.read(), "[mysqld]\nport = 3308\n")
        self.run_cc("--mysql", "shadow", "status")


class BlockText(ShadowBase):
    """set PATH TEXT --text, and shadow apply of a block the real file lacks."""
    BLOCK = textwrap.dedent("""\
        # the shop
        server {
            server_name shop.example.com;

            # TLS on the loopback
            listen 127.0.0.1:443;
            http2 on;

            location / {
                proxy_pass http://127.0.0.1:8080;
            }
        }
        """)
    WANT = textwrap.indent(BLOCK, "    ").replace("\n    \n", "\n\n")

    def test_set_text_adds_the_block_as_written(self):
        n = ("--nginx", "nginx.conf")
        self.run_cc(*n, "set", "http.server[shop.example.com]", self.BLOCK, "--text", "-i")
        text = self.read("nginx.conf")
        self.assertIn("    }\n\n" + self.WANT + "}", text)       # a blank line before it
        self.assertIn("one block", self.run_cc(*n, "set", "http.server[x.example.com]",
                                               "listen 80;", "--text", rc=2)[1])
        self.assertIn("is no", self.run_cc(*n, "set", "http.server[x.example.com]",
                                           self.BLOCK, "--text", rc=2)[1])
        self.run_cc(*n, "set", "http.server[shop.example.com]",       # in place of it
                    "server {\n    server_name shop.example.com;\n    listen 80;\n}",
                    "--text", "-i")
        text = self.read("nginx.conf")
        self.assertIn("    # the shop\n    server {\n        server_name shop.example.com;\n"
                      "        listen 80;\n    }\n", text)    # its comment stays above it
        self.assertNotIn("127.0.0.1:443", text)

    def test_batch_takes_a_block_over_several_lines(self):
        script = "set 'http.server[shop.example.com]' '" + self.BLOCK + "' --text\n"
        p = subprocess.run([sys.executable, os.path.join(ROOT, "bin", "confctl"), "--nginx",
                            "nginx.conf", "batch", "-i"], input=script, cwd=self.dir,
                           env=self.env, capture_output=True, text=True)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn(self.WANT, self.read("nginx.conf"))

    def test_batch_an_apostrophe_in_a_word_takes_no_next_line(self):
        script = "set http.motd it's\nset http.gzip on\nset http.note don't\n"
        p = subprocess.run([sys.executable, os.path.join(ROOT, "bin", "confctl"), "--nginx",
                            "nginx.conf", "batch", "-i", "--new"], input=script, cwd=self.dir,
                           env=self.env, capture_output=True, text=True)
        self.assertEqual(p.returncode, 2, p.stdout)
        self.assertIn("line 1: the quote in \"it's\" is not closed", p.stderr)
        self.assertNotIn("motd", self.read("nginx.conf"))

    def test_shadow_apply_copies_a_new_block_as_written(self):
        self.shadow("nginx/nginx.conf", "http {\n" + textwrap.indent(self.BLOCK, "    ")
                    + "}\n")
        self.run_cc("shadow", "apply", "-i", "--no-reload")
        self.assertIn("    }\n\n" + self.WANT, self.real("nginx/nginx.conf"))
        self.assertEqual(self.run_cc("shadow", "apply", "-i")[1], "shadow: no change\n")

    def test_shadow_apply_puts_a_new_block_where_the_shadow_has_it(self):
        self.shadow("nginx/nginx.conf", """\
            user www-data;

            events {
                worker_connections 512;
            }

            http {
                sendfile on;
                upstream app1 {
                    server 127.0.0.1:8001;
                }
                upstream app2 {
                    server 127.0.0.1:8002;
                }

                server {
                    server_name example.com;
                    listen 80;
                }

                # the blog
                server {
                    server_name blog.example.com;
                    listen 80;
                }

                server {
                    server_name shop.example.org;
                }
            }
            """)
        self.run_cc("shadow", "apply", "-i", "--no-reload")
        text = self.real("nginx/nginx.conf")
        self.assertTrue(text.startswith(
            "user www-data;\n\nevents {\n    worker_connections 512;\n}\n\n"
            "worker_processes auto;\n"), text)                    # after user, at the top
        self.assertIn("    sendfile on;\n    upstream app1 {\n        server 127.0.0.1:8001;\n"
                      "    }\n    upstream app2 {\n        server 127.0.0.1:8002;\n    }\n\n"
                      "    keepalive_timeout 75 20;\n", text)     # together, no blank line
        self.assertIn("            proxy_pass http://127.0.0.1:8080;\n        }\n    }\n\n"
                      "    # the blog\n    server {\n        server_name blog.example.com;\n"
                      "        listen 80;\n    }\n\n    server {\n        listen 443 ssl;\n",
                      text)                                 # between the two servers
        self.assertEqual(self.run_cc("shadow", "apply", "-i")[1], "shadow: no change\n")

    def test_a_new_first_block_goes_before_the_block_after_it(self):
        self.shadow("nginx/nginx.conf", """\
            http {
                map $host $site {
                    default main;
                }
                server {
                    server_name example.com;
                }
            }
            """)
        self.run_cc("shadow", "apply", "-i", "--no-reload")
        self.assertIn("    keepalive_timeout 75 20;\n\n    map $host $site {\n"
                      "        default main;\n    }\n    # main site\n    server {\n",
                      self.real("nginx/nginx.conf"))       # above the server's comment

    def test_set_text_after_and_before_a_sibling(self):
        n = ("--nginx", "nginx.conf")
        block = "upstream api {\n    server 127.0.0.1:9000;\n}"
        self.run_cc(*n, "set", "http.upstream[api]", block, "--text", "--after",
                    "http.sendfile", "--spacing", "01", "-i")
        self.assertIn("    sendfile on;\n    upstream api {\n        server 127.0.0.1:9000;\n"
                      "    }\n\n    keepalive_timeout", self.read("nginx.conf"))
        self.run_cc(*n, "set", "http.upstream[web]", block.replace("api", "web"), "--text",
                    "--before", "http.server[shop.example.org]", "-i")
        self.assertIn("    }\n\n    upstream web {\n        server 127.0.0.1:9000;\n    }\n\n"
                      "    server {\n        listen 443 ssl;", self.read("nginx.conf"))
        self.assertIn("--spacing", self.run_cc(*n, "set", "http.upstream[x]",
                                               block.replace("api", "x"), "--text", "--after",
                                               "http.sendfile", "--spacing", "yes", rc=2)[1])

    def test_a_block_with_mixed_tabs_and_spaces_is_indented_by_nesting(self):
        self.shadow("nginx/nginx.conf", "http {\n    server {\n\tserver_name b.example.com;\n"
                    "\n        listen 127.0.0.1:443;\n\thttp2 on;\n    }\n}\n")
        self.run_cc("shadow", "apply", "-i", "--no-reload")
        self.assertIn("    }\n\n    server {\n        server_name b.example.com;\n\n"
                      "        listen 127.0.0.1:443;\n        http2 on;\n    }\n}",
                      self.real("nginx/nginx.conf"))

    def test_a_new_block_gets_a_blank_line(self):
        self.run_cc("--nginx", "nginx.conf", "set", "http.server[b.example.com].listen", "80",
                    "-i")
        self.assertIn("    }\n\n    server {\n        server_name b.example.com;\n"
                      "        listen 80;\n    }\n}", self.read("nginx.conf"))


class Services(unittest.TestCase):
    """Reload or restart: what a change needs."""

    def test_a_port_needs_a_restart_without_a_list(self):
        from confctl.plugin import App
        from confctl.services import needs_restart
        app = App(name="x")
        self.assertIsNone(needs_restart(app, {"main.workers": ["workers = 4"]}))
        self.assertIn("a port", needs_restart(app, {"main.port": ["port = 8081"]}))
        self.assertIn("a port", needs_restart(app, {"http.listen_addr": ["listen_addr = x"]}))
        self.assertIn("a port", needs_restart(app, {"main.args": ["args = -a :8081"]}))
        self.assertIn("a port", needs_restart(app, {"main.up": ["up = [::1]:8081"]}))
        self.assertIn("a port", needs_restart(app, {"main.up": ["up = 192.0.2.1:80"]}))
        self.assertIn("a port", needs_restart(app, {"main.up": ["up = www.example.com:80"]}))
        self.assertIsNone(needs_restart(app, {"main.time": ["time = 12:30"]}))
        self.assertIsNone(needs_restart(app, {"main.at": ["at = 12:30:15"]}))
        self.assertIsNone(needs_restart(App(name="y", restart=()), {"main.port": ["port = 1"]}))
        docker = App(name="d", restart=("*",), reloadable=("debug",))
        self.assertIsNone(needs_restart(docker, {"debug": ["true"]}))
        self.assertEqual(needs_restart(docker, {"data-root": ["/srv"]}), "data-root changed")

    def test_restart_wins_over_reload_for_one_unit(self):
        from confctl.plugin import App, load_plugins
        from confctl.services import plan
        reg = load_plugins()

        class X(App):
            def owns(self, path):
                return True
        app = X(name="x", format="ini", units=("x",))
        noted = [(app, "/etc/x/a.conf", "[m]\nworkers = 2\n", "[m]\nworkers = 4\n")]
        self.assertEqual(plan(reg, noted), [("x", "reload", "", None)])
        noted.append((app, "/etc/x/b.conf", "[m]\nport = 80\n", "[m]\nport = 8081\n"))
        noted.append((app, "/etc/x/c.conf", "[m]\nworkers = 2\n", "[m]\nworkers = 4\n"))
        [(unit, action, why, _)] = plan(reg, noted)
        self.assertEqual((unit, action), ("x", "restart"))
        self.assertIn("m.port changed (a port)", why)

    def test_unit_of_a_drop_in(self):
        from confctl.services import _unit_of
        self.assertEqual(_unit_of("/etc/systemd/system/varnish.service.d/o.conf"), "varnish")
        self.assertEqual(_unit_of("/etc/systemd/system/a.socket"), "a.socket")


class TabsInDiffs(unittest.TestCase):
    def test_nano_puts_spaces_for_a_tab(self):
        from confctl.edit import editor
        env = {k: os.environ.pop(k) for k in ("CONFCTL_EDITOR", "VISUAL", "EDITOR")
               if k in os.environ}
        try:
            self.assertEqual(editor(), ["nano", "--tabstospaces", "--tabsize=4"])
            os.environ["EDITOR"] = "nano -w"
            self.assertEqual(editor(), ["nano", "-w"])        # yours, as it is
        finally:
            os.environ.pop("EDITOR", None)
            os.environ.update(env)

    def test_mixed_indent(self):
        from confctl.edit import mixed_indent
        self.assertIsNone(mixed_indent("a {\n    b;\n}\n"))
        self.assertIsNone(mixed_indent("a {\n\tb;\n}\n"))
        self.assertEqual(mixed_indent("a {\n    b;\n\tc;\n    d;\n}\n"),
                         "line 3: indented with a tab, the others with spaces")

    def test_a_terminal_sees_tabs_as_the_file_shows_them(self):
        from confctl.commit import for_terminal
        lines = ["--- a/x\n", "+++ b/x\n", "@@ -1 +1 @@\n", " \tb;\n", "+        c;\n"]

        class Tty:
            def __init__(self, tty):
                self.tty = tty

            def isatty(self):
                return self.tty
        self.assertEqual(list(for_terminal(lines, Tty(True)))[3:],
                         [" " + " " * 8 + "b;\n", "+        c;\n"])
        self.assertEqual(list(for_terminal(lines, Tty(False))), lines)   # a patch


class ShadowEdit(ShadowBase):
    """edit opens the shadow file, as a copy; saving applies it."""

    def editor(self, script):
        ed = os.path.join(self.tmp, "ed")
        with open(ed, "w") as f:
            f.write("#!/bin/sh\nfor a; do f=$a; done\n" + script)
        os.chmod(ed, 0o755)
        self.env["CONFCTL_EDITOR"] = ed

    def test_edit_without_file_opens_the_default_shadow(self):
        self.editor('printf "worker_processes 3;\\n" >> "$f"\n')
        out = self.out("--nginx", "edit")                    # no terminal: it saves
        self.assertIn("+worker_processes 3;", out)          # both diffs first
        self.assertIn("-worker_processes auto;", out)
        with open(os.path.join(self.sh, "nginx", "nginx.conf")) as f:
            self.assertEqual(f.read(), "worker_processes 3;\n")
        self.assertIn("worker_processes 3;", self.real("nginx/nginx.conf"))
        hist = self.out("--nginx", "history")
        self.assertIn("confctl --nginx edit", hist)
        self.assertNotIn("#2 ", hist)

    def test_edit_a_new_file_the_config_includes(self):
        with open(os.path.join(self.etc, "nginx", "nginx.conf"), "w") as f:
            f.write("events {\n}\nhttp {\n    include conf.d/*.conf;\n}\n")
        self.editor('printf "server {\\n    server_name example.com;\\n}\\n" > "$f"\n')
        new = os.path.join(self.sh, "nginx", "conf.d", "app.conf")
        self.run_cc("--nginx", new, "edit", "--no-reload", "--no-validate")
        self.assertEqual(self.real("nginx/conf.d/app.conf"),
                         "server {\n    server_name example.com;\n}\n")
        self.assertIn("in step", self.run_cc("shadow", "status")[1])
        self.assertIn("no change", self.run_cc("shadow", "apply", "-i", "--no-reload",
                                                "--no-validate")[1])

    def test_edit_works_on_a_copy(self):
        self.editor('case "$f" in */shadow/*) exit 9;; esac\necho "# note" >> "$f"\n')
        self.run_cc("--nginx", "edit")
        with open(os.path.join(self.sh, "nginx", "nginx.conf")) as f:
            self.assertEqual(f.read(), "# note\n")

    def test_mixed_tabs_and_spaces_are_pointed_out(self):
        self.shadow("nginx/nginx.conf", "http {\n    server {\n        server_name b.example.com;\n"
                    "        listen 80;\n\thttp2 on;\n    }\n}\n")
        self.editor('sed -i "s/listen 80/listen 81/" "$f"\n')
        err = self.run_cc("--nginx", "edit")[1]
        self.assertIn("line 5: indented with a tab, the others with spaces", err)

    def test_a_broken_shadow_is_not_saved(self):
        self.shadow("nginx/nginx.conf", "worker_processes 2;\n")
        self.editor('echo "x {{ frob }};" >> "$f"\n')
        err = self.run_cc("--nginx", "edit", rc=2)[1]
        self.assertIn("{{ frob }}: not a command", err)
        with open(os.path.join(self.sh, "nginx", "nginx.conf")) as f:
            self.assertEqual(f.read(), "worker_processes 2;\n")

    def test_an_edit_that_is_not_saved_is_kept(self):
        self.shadow("nginx/nginx.conf", "worker_processes 2;\n")
        self.editor('echo "events {" >> "$f"\n')               # does not read: not saved
        err = self.run_cc("--nginx", "edit", rc=2)[1]
        self.assertIn("your edit is kept in", err)
        edits = os.path.join(self.tmp, "edits")
        kept = os.listdir(edits)
        self.assertEqual(len(kept), 1)
        self.assertTrue(kept[0].endswith("__shadow__nginx__nginx.conf"))
        self.assertEqual(os.stat(os.path.join(edits, kept[0])).st_mode & 0o777, 0o600)
        with open(os.path.join(edits, kept[0])) as f:
            self.assertEqual(f.read(), "worker_processes 2;\nevents {\n")
        self.run_cc("--nginx", "edit", rc=2)                     # the same text: kept once
        self.assertEqual(len(os.listdir(edits)), 1)
        self.editor("exit 3\n")                                  # the editor fails
        self.assertIn("exited with 3", self.run_cc("--nginx", "edit", rc=3)[1])
        with open(os.path.join(self.sh, "nginx", "nginx.conf")) as f:
            self.assertEqual(f.read(), "worker_processes 2;\n")

    def test_a_saved_edit_is_not_kept(self):
        self.shadow("nginx/nginx.conf", "worker_processes 2;\n")
        self.editor('echo "events {\n}" >> "$f"\n')
        err = self.run_cc("--nginx", "edit", "--changed-exit", "3", rc=3)[1]  # 3: it changed
        self.assertNotIn("kept", err)
        self.assertFalse(os.path.isdir(os.path.join(self.tmp, "edits")))
        with open(os.path.join(self.sh, "nginx", "nginx.conf")) as f:
            self.assertEqual(f.read(), "worker_processes 2;\nevents {\n}\n")

    def test_saving_a_kept_edit_takes_the_older_ones(self):
        from confctl import edit
        edits = os.path.join(self.tmp, "edits")
        os.makedirs(edits)
        path = os.path.join(self.sh, "nginx", "nginx.conf")
        name = edit._rescue_name(path)
        for stamp in ("20261201-100000-", "20261202-100000-", "20261203-100000-"):
            open(os.path.join(edits, stamp + name), "w").close()
        open(os.path.join(edits, "20261201-100000-other.conf"), "w").close()
        os.environ["CONFCTL_EDITS"] = edits
        try:
            edit.forget(path, os.path.join(edits, "20261202-100000-" + name))
        finally:
            del os.environ["CONFCTL_EDITS"]
        self.assertEqual(sorted(os.listdir(edits)), ["20261201-100000-other.conf",
                                                     "20261203-100000-" + name])

    def test_no_change(self):
        self.shadow("nginx/nginx.conf", "worker_processes 2;\n")
        self.editor("true\n")
        self.assertIn("no change", self.run_cc("--nginx", "edit")[1])

    def test_paths(self):
        self.editor('echo "# x" >> "$f"\n')
        cc = [sys.executable, os.path.join(ROOT, "bin", "confctl"), "--nginx", "nginx.conf",
              "edit"]
        p = subprocess.run(cc, cwd=self.tmp, env=self.env, capture_output=True, text=True,
                           start_new_session=True)
        self.assertEqual(p.returncode, 2)                    # relative, outside /.etc
        self.assertIn("give the file as an absolute path", p.stderr)
        real = os.path.join(self.etc, "nginx", "nginx.conf")
        self.run_cc("--nginx", real, "edit")                 # the real file itself
        self.assertTrue(self.real("nginx/nginx.conf").endswith("# x\n"))
        self.assertFalse(os.path.exists(os.path.join(self.sh, "nginx", "nginx.conf")))
        d = os.path.join(self.sh, "nginx")
        os.makedirs(d)
        p = subprocess.run(cc, cwd=d, env=self.env, capture_output=True, text=True,
                           start_new_session=True)
        self.assertEqual(p.returncode, 0, p.stderr)          # relative inside /.etc
        with open(os.path.join(d, "nginx.conf")) as f:
            self.assertEqual(f.read(), "# x\n")


class ShadowUnits(ShadowBase):
    """shadow enable/disable, reload after apply, lint drift."""

    def setUp(self):
        super().setUp()
        self.log = os.path.join(self.tmp, "sc.log")
        stub = os.path.join(self.tmp, "systemctl")
        with open(stub, "w") as f:                  # every unit is active
            f.write(f'#!/bin/sh\necho "$*" >> {self.log}\nexit 0\n')
        os.chmod(stub, 0o755)
        self.env["CONFCTL_SYSTEMCTL"] = stub
        self.shadow("nginx/nginx.conf", "worker_processes 4;\n")

    def calls(self):
        if not os.path.exists(self.log):
            return []
        with open(self.log) as f:
            return f.read().splitlines()

    def test_apply_reloads_what_changed(self):
        self.run_cc("shadow", "apply")                          # a dry run reloads nothing
        self.assertEqual(self.calls(), [])
        err = self.run_cc("shadow", "apply", "-i")[1]
        self.assertEqual(self.calls(), ["is-active --quiet nginx", "reload nginx"])
        self.assertIn("reloaded nginx", err)
        self.run_cc("shadow", "apply", "-i")                    # no change: no reload
        self.assertEqual(len(self.calls()), 2)

    def test_apply_restarts_for_a_unit_drop_in(self):
        lib = os.path.join(self.tmp, "lib")
        os.makedirs(lib)
        with open(os.path.join(lib, "varnish.service"), "w") as f:
            f.write("[Service]\nExecStart=/usr/sbin/varnishd -a :80 -s malloc,256m\n")
        self.env["SYSTEMD_UNIT_PATH"] = f"{self.etc}/systemd/system:{lib}"
        self.shadow("systemd/system/varnish.service.d/override.conf", """\
            [Service]
            ExecStart=
            ExecStart=/usr/sbin/varnishd -a :8081 -s malloc,256m
            """)
        err = self.run_cc("shadow", "apply", "-i", "--no-validate")[1]
        self.assertIn("-a :8081", self.real("systemd/system/varnish.service.d/override.conf"))
        self.assertIn("is-active --quiet varnish", self.calls())
        self.assertIn("restart varnish", self.calls())
        self.assertIn("reload nginx", self.calls())
        self.assertIn("restarted varnish: ExecStart changed", err)
        self.assertEqual(self.calls()[0], "daemon-reload")

    def test_apply_restarts_docker_unless_the_setting_reloads(self):
        os.remove(self.shadow("nginx/nginx.conf", ""))
        self.shadow("docker/daemon.json", """\
            {"log-driver": "json-file", "log-opts": {"max-size": "10m"}, "debug": true}
            """)
        err = self.run_cc("shadow", "apply", "-i", "--no-validate")[1]
        self.assertEqual(self.calls(), ["is-active --quiet docker", "reload docker"])
        self.shadow("docker/daemon.json", """\
            {"log-driver": "json-file", "log-opts": {"max-size": "20m"}, "debug": true}
            """)
        err = self.run_cc("shadow", "apply", "-i", "--no-validate")[1]
        self.assertEqual(self.calls()[2:], ["is-active --quiet docker", "restart docker"])
        self.assertIn("restarted docker: log-opts.max-size changed", err)

    def test_apply_runs_the_reload_command(self):
        os.makedirs(os.path.join(self.etc, "gitlab"))
        shutil.copy(os.path.join(DATA, "gitlab.rb"), os.path.join(self.etc, "gitlab"))
        stub = os.path.join(self.tmp, "bin", "gitlab-ctl")
        os.makedirs(os.path.dirname(stub))
        with open(stub, "w") as f:
            f.write(f'#!/bin/sh\necho "gitlab-ctl $*" >> {self.log}\n')
        os.chmod(stub, 0o755)
        self.env["PATH"] = os.path.dirname(stub) + os.pathsep + self.env["PATH"]
        self.shadow("gitlab/gitlab.rb", """\
            external_url 'https://gitlab.example.com'
            nginx['listen_port'] = '8080'
            gitlab_rails['initial_root_password'] = {{ rm }}
            nginx['listen_addresses'] = {{ add 10.0.0.1 }}
            """)
        err = self.run_cc("--gitlab", "shadow", "apply", "-i", "--no-validate")[1]
        self.assertEqual(self.calls(), ["gitlab-ctl reconfigure"])
        self.assertIn("ran gitlab-ctl reconfigure", err)
        text = self.real("gitlab/gitlab.rb")
        self.assertIn("\nexternal_url 'https://gitlab.example.com'\n", text)
        self.assertIn("nginx['listen_port'] = '8080'\n", text)       # a string stays one
        self.assertIn("nginx['listen_addresses'] = ['*', '[::]', '10.0.0.1']\n", text)
        self.assertNotIn("initial_root_password", text)
        self.run_cc("--gitlab", "shadow", "apply", "-i", "--no-validate")
        self.assertEqual(len(self.calls()), 1)                  # no change: not again
        self.run_cc("--gitlab", "set", "nginx.listen_port", "9090", "-i", "--no-validate")
        with open(os.path.join(self.sh, "gitlab", "gitlab.rb")) as f:
            self.assertIn("nginx['listen_port'] = 9090\n", f.read())
        self.assertIn("nginx['listen_port'] = 9090\n", self.real("gitlab/gitlab.rb"))

    def test_a_ruby_string_is_no_number_or_boolean(self):
        os.makedirs(os.path.join(self.etc, "gitlab"))
        with open(os.path.join(self.etc, "gitlab", "gitlab.rb"), "w") as f:
            f.write("letsencrypt['enable'] = 'false'\ngitlab_rails['gitlab_shell_ssh_port'] = 2222\n"
                    "gitlab_rails['time_zone'] = \"UTC\"\nnginx['listen_addresses'] = ['*', '[::]']\n")
        self.shadow("gitlab/gitlab.rb", """\
            letsencrypt['enable'] = false
            gitlab_rails['gitlab_shell_ssh_port'] = '2222'
            gitlab_rails['time_zone'] = 'UTC'
            nginx['listen_addresses'] = ["*", "[::]"]  # the same, other quotes
            """)
        self.assertIn("drift", self.run_cc("shadow", "status", rc=1)[0])
        self.run_cc("shadow", "apply", "-i", "--no-reload", "--no-validate")
        self.assertEqual(self.real("gitlab/gitlab.rb"),
                         "letsencrypt['enable'] = false\n"
                         "gitlab_rails['gitlab_shell_ssh_port'] = '2222'\n"
                         "gitlab_rails['time_zone'] = \"UTC\"\n"           # same string: kept
                         "nginx['listen_addresses'] = ['*', '[::]']\n")
        self.assertIn("no change", self.run_cc("shadow", "apply", "-i", "--no-reload",
                                                "--no-validate")[1])

    def test_no_reload(self):
        self.run_cc("shadow", "apply", "-i", "--no-reload")
        self.assertEqual(self.calls(), [])

    def test_enable_and_disable(self):
        self.run_cc("shadow", "enable")
        units = os.path.join(self.etc, "systemd", "system")
        with open(os.path.join(units, "confctl-shadow.path")) as f:
            path_unit = f.read()
        self.assertIn(f"PathChanged={self.sh}\n", path_unit)
        self.assertIn(f"PathChanged={self.sh}/nginx\n", path_unit)
        with open(os.path.join(units, "confctl-shadow.service")) as f:
            service = f.read()
        self.assertIn("shadow apply -i -q", service)
        self.assertIn(f"Environment=CONFCTL_SHADOW={self.sh}", service)
        self.assertEqual(self.calls(), ["daemon-reload", "enable --now confctl-shadow.path",
                                        "enable confctl-shadow.service"])
        self.shadow("docker/daemon.json", '{"debug": true}\n')  # a new directory
        self.run_cc("shadow", "apply", "-i", "--no-reload")
        with open(os.path.join(units, "confctl-shadow.path")) as f:
            self.assertIn(f"PathChanged={self.sh}/docker\n", f.read())
        self.assertIn("restart confctl-shadow.path", self.calls())
        self.run_cc("shadow", "disable")
        self.assertEqual(os.listdir(units), [])
        self.assertIn("disable --now confctl-shadow.path confctl-shadow.service", self.calls())

    def test_lint_reports_drift(self):
        out = self.out("--nginx", "lint", rc=1)
        self.assertIn("nginx.conf: drift: not as", out)
        self.run_cc("shadow", "apply", "-i", "--no-reload")
        self.run_cc("--nginx", "lint")
        self.assertEqual(self.out("shadow", "status", "-o", "json").count("nginx.conf"), 1)

    def test_completion(self):
        p = subprocess.run([sys.executable, os.path.join(ROOT, "bin", "confctl"), "__complete",
                            "confctl shadow ", ""], env=self.env, capture_output=True, text=True)
        self.assertEqual(p.stdout.split("\n")[1:6], ["apply", "disable", "enable", "list",
                                                       "status"])

    def test_read_only_hint(self):
        import errno
        sys.path.insert(0, ROOT)
        from confctl.shadow import read_only_hint
        msg = read_only_hint(OSError(errno.EROFS, "Read-only file system"), "/.etc/x")
        self.assertIn("CONFCTL_SHADOW=", msg)


class GrepOptions(Base):
    N = ("--nginx", "nginx.conf", "grep")

    def lines(self, *args, rc=0):
        return self.run_cc(*self.N, *args, rc=rc)[0].splitlines()

    def test_ignore_case_is_i_for_grep_only(self):
        self.assertEqual(self.lines("-i", "SSL"), [
            "nginx.conf:23: http.server[shop.example.org].listen: listen 443 ssl;"])
        self.assertEqual(self.lines("--ignore-case", "SENDFILE"),
                         ["nginx.conf:5: http.sendfile: sendfile on;"])
        self.lines("SSL", rc=1)
        _, err = self.run_cc(*self.N, "x", "-i.bak", rc=2)
        self.assertIn("grep writes nothing", err)
        _, err = self.run_cc("--nginx", "nginx.conf", "list", "--ignore-case", rc=2)
        self.assertIn("--ignore-case only applies to grep", err)
        self.cc_set = self.run_cc("--nginx", "nginx.conf", "set", "worker_processes", "2", "-i",
                                  "-q", "--no-validate")
        self.assertIn("worker_processes 2;", self.read("nginx.conf"))

    def test_whole_word_and_invert(self):
        self.lines("-w", "pass", rc=1)
        self.assertEqual(len(self.lines("-w", "proxy_pass")), 2)
        self.assertEqual(len(self.lines("-iw", "PROXY_PASS")), 2)
        # -v with PATH: the blocks it names with no ssl anywhere in them
        self.assertEqual(self.lines("-v", "ssl", "http.server"),
                         ["nginx.conf:9: http.server[example.com]: server {"])
        self.assertEqual(self.lines("-v", "ssl", "http.server", "-l")[0],
                         "http.server[example.com].listen = 80")
        # without PATH: every setting without it
        out = self.lines("-v", "-E", "ssl|www|/")
        self.assertIn("nginx.conf:2: worker_processes: worker_processes auto;", out)
        self.assertNotIn("listen 443 ssl", "\n".join(out))
        self.assertEqual(self.lines("-vc", "-E", ".", rc=1), ["0"])

    def test_key_and_value(self):
        self.assertEqual(len(self.lines("--key", "listen")), 2)
        self.lines("--key", "ssl", rc=1)
        self.assertEqual(len(self.lines("--value", "ssl")), 1)
        self.lines("--value", "listen", rc=1)
        self.assertEqual(self.lines("--value", "-E", "^/api$"), [
            "nginx.conf:17: http.server[example.com].location[/api]: location /api {",
            "nginx.conf:26: http.server[shop.example.org].location[/api]: location /api {"])
        _, err = self.run_cc(*self.N, "x", "--key", "--value", rc=2)
        self.assertIn("not allowed with argument", err)

    def test_comments(self):
        self.lines("main", rc=1)
        self.assertEqual(self.lines("--comments", "main"), ["nginx.conf:8: http: # main site"])
        with open(os.path.join(self.dir, "sshd_config"), "w") as f:
            f.write("# top\n#PermitRootLogin yes\nPort 22 # ssh port\n#Port 2222\n")
        out = self.out("--sshd", "sshd_config", "grep", "--comments", "-i", "permitroot")
        self.assertEqual(out, "sshd_config:2: #PermitRootLogin yes")
        out = self.out("--sshd", "sshd_config", "grep", "--comments", "--key", "Port")
        self.assertEqual(out.splitlines(), ["sshd_config:3: Port: Port 22 # ssh port",
                                            "sshd_config:4: #Port 2222"])
        self.assertEqual(self.out("--sshd", "sshd_config", "grep", "--comments", "ssh port"),
                         "sshd_config:3: Port: Port 22 # ssh port")
        self.run_cc("--sshd", "sshd_config", "grep", "--comments", "--key", "top", rc=1)
        recs = json.loads(self.out("--sshd", "sshd_config", "grep", "--comments", "Root",
                                   "-o", "json"))
        self.assertEqual(recs, [{"path": None, "file": "sshd_config", "line": 2,
                                 "comment": True, "text": "#PermitRootLogin yes"}])

    def test_count_and_quiet(self):
        self.assertEqual(self.lines("-c", "example"), ["2"])
        self.assertEqual(self.lines("-c", "nothing", rc=1), ["0"])
        self.assertEqual(json.loads(self.out(*self.N, "-c", "api", "-o", "json")), {"count": 2})
        self.assertEqual(self.run_cc(*self.N, "-q", "api"), ("", ""))
        self.assertEqual(self.run_cc(*self.N, "-q", "nothing", rc=1), ("", ""))
        self.assertEqual(self.out("--mysql", "mysql", "grep", "-c", "port").splitlines(),
                         ["mysql/my.cnf:1", "mysql/conf.d/60-local.cnf:1"])
        _, err = self.run_cc(*self.N, "x", "-l", "-c", rc=2)
        self.assertIn("-l and -c do not go together", err)
        _, err = self.run_cc("--nginx", "nginx.conf", "list", "--count", rc=2)
        self.assertIn("-c only applies to grep", err)

    def test_context_and_headers(self):
        self.assertEqual(self.lines("-C1", "proxy_pass"), [
            "nginx.conf-17-         location /api {",
            "nginx.conf:18: http.server[example.com].location[/api].proxy_pass: "
            "proxy_pass http://127.0.0.1:8080;",
            "nginx.conf-19-         }",
            "--",
            "nginx.conf-26-         location /api {",
            "nginx.conf:27: http.server[shop.example.org].location[/api].proxy_pass: "
            "proxy_pass http://127.0.0.1:9090;",
            "nginx.conf-28-         }"])
        # overlapping groups are one; -A / -B one side only
        out = self.lines("-B", "1", "-E", "^(listen|server_name)$", "--key")
        self.assertEqual(out[:3], [
            "nginx.conf-9-     server {",
            "nginx.conf:10: http.server[example.com].listen: listen 80;",
            "nginx.conf:11: http.server[example.com].server_name: "
            "server_name example.com www.example.com;"])
        self.assertEqual(self.lines("-A1", "sendfile"),
                         ["nginx.conf:5: http.sendfile: sendfile on;",
                          "nginx.conf-6-     keepalive_timeout 75 20;"])
        self.assertEqual(self.lines("--headers", "-w", "-E", "listen|proxy_pass")[:4], [
            "nginx.conf-4- http: http {",
            "nginx.conf-9- http.server[example.com]: server {",
            "nginx.conf:10: http.server[example.com].listen: listen 80;",
            "nginx.conf-17- http.server[example.com].location[/api]: location /api {"])
        rec = json.loads(self.out(*self.N, "sendfile", "-C1", "--headers", "-o", "json"))[0]
        self.assertEqual(rec["context"], [{"line": 4, "text": "http {"},
                                          {"line": 6, "text": "    keepalive_timeout 75 20;"}])
        self.assertEqual(rec["headers"], [{"path": "http", "file": "nginx.conf", "line": 4,
                                           "text": "http {"}])
        _, err = self.run_cc(*self.N, "x", "-l", "-C2", rc=2)
        self.assertIn("do not go with -l", err)

    def test_color(self):
        out = self.out(*self.N, "--color=always", "sendfile")
        self.assertIn("\033[01;31msendfile\033[m", out)
        self.assertEqual(self.out(*self.N, "sendfile", "--color", "always"), out)
        self.assertNotIn("\033[", self.out(*self.N, "--color=never", "sendfile"))
        self.assertNotIn("\033[", self.out(*self.N, "--color", "sendfile"))    # auto: no tty
        self.env["NO_COLOR"] = "1"
        self.assertEqual(self.out(*self.N, "--colour=always", "sendfile"), out)

    def test_short_options_elsewhere_stay_values(self):
        out = self.out("--nginx", "nginx.conf", "set", "http.x", "-v")
        self.assertIn("+    x -v;", out)

    def test_batch_line(self):
        p = subprocess.run([sys.executable, os.path.join(ROOT, "bin", "confctl"), "--nginx",
                            "nginx.conf", "batch", "-q"], input="grep -ic SENDFILE\n",
                           cwd=self.dir, env=self.env, capture_output=True, text=True)
        self.assertEqual(p.stdout, "1\n")


class GrepEveryApp(ShadowBase):
    def test_every_installed_application(self):
        out = self.out("grep", "-w", "80")
        self.assertIn(":10: http.server[example.com].listen: listen 80;", out)
        self.assertTrue(out.startswith(os.path.join(self.etc, "nginx", "nginx.conf")))
        out = self.out("grep", "-c", "-E", "max-size|sendfile")
        self.assertEqual([ln.rsplit(":", 1)[1] for ln in out.splitlines()], ["1", "1"])
        recs = json.loads(self.out("grep", "-c", "sendfile", "-o", "json"))
        self.assertEqual([(r["app"], r["count"]) for r in recs], [("nginx", 1)])
        self.assertEqual(self.run_cc("grep", "-q", "nothing-anywhere", rc=1), ("", ""))
        _, err = self.run_cc("grep", "x", "http", rc=2)
        self.assertIn("PATH needs the application", err)

    def test_shadow_tree_counts(self):
        self.shadow("nginx/nginx.conf", "http {\n    gzip on;\n}\n")
        self.shadow("redis/redis.conf", "maxmemory 1gb\n")     # only in the shadow tree
        out = self.out("grep", "-E", "gzip|maxmemory")
        self.assertIn("http.gzip: gzip on;", out)
        self.assertIn("maxmemory: maxmemory 1gb", out)


if __name__ == "__main__":
    unittest.main()
