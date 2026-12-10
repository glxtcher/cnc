server {
    listen      443 ssl;
    server_name b.example.com;
    include     snippets/ssl.conf;

    location / {
        root /srv/b;
    }
}
