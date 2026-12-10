vcl 4.1;

import std;

probe health {
    .url = "/health";
    .interval = 5s;
    .timeout = 1s;
    .window = 5;
    .threshold = 3;
}

// the application servers
backend app1 {
    .host = "10.0.3.1";
    .port = "8080";
    .connect_timeout = 2s;
    .first_byte_timeout = 60s;
    .probe = health;
}

backend app2 {
    .host = "10.0.3.2";
    .port = "8080";
    .probe = {
        .url = "/";
        .interval = 10s;
    }
}

acl purge {
    "localhost";
    "10.0.3.0"/24;
}

sub vcl_recv {
    if (req.method == "PURGE") {
        if (!client.ip ~ purge) {
            return (synth(405, "Not allowed."));
        }
        return (purge);
    }
}
