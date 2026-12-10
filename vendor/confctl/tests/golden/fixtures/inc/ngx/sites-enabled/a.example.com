server {
    listen      80;
    server_name a.example.com;

    location / {
        root /var/www/a;
    }
}
