#
# This is an example VCL file for Varnish.
#
vcl 4.1;

import std;

// Default backend definition.
backend default {
    .host = "127.0.0.1";
    .port = "8080";
    .connect_timeout = 5s;
    .probe = {
        .url = "/health";
        .interval = 5s;
        .timeout = 1s;
        .window = 5;
        .threshold = 3;
    }
}

backend api {
    .host = "10.0.0.20";
    .port = "9000";
}

probe slow {
    .request = "HEAD / HTTP/1.1"
               "Host: example.org"
               "Connection: close";
    .interval = 10s;
}

/* Purging is allowed from localhost only */
acl purge {
    "localhost";
    "127.0.0.1";
}

sub vcl_recv {
    if (req.method == "PURGE") {
        if (!client.ip ~ purge) {
            return (synth(405, "Not allowed."));
        }
        return (purge);
    }
    if (req.url ~ "^/api/") {
        set req.backend_hint = api;
    }
    set req.http.X-Note = {"a "quoted" value; with { braces }"};
}

sub vcl_backend_response {
    set beresp.ttl = 120s;
}
