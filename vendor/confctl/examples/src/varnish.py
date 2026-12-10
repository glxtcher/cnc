TITLE = "varnish: VCL"

INTRO = """
`confctl --varnish` reads `/etc/varnish/default.vcl`. Its settings are the
attributes of `backend` and `probe` blocks (`.host = "..."`) and the entries
of `acl` blocks. `sub` blocks are code: they can be shown, tested for and
removed as a whole, and are never reformatted. Strings get their quotes
from confctl: `set backend[app1].host 10.0.3.9` writes `.host = "10.0.3.9";`.
"""

DEFAULTS = {"varnish": "/etc/varnish/default.vcl"}

FILES = {
    "/etc/varnish/default.vcl": """\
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
""",
}

LEVELS = [
    ("Reading", """
Backends, probes and ACLs as paths.
""", [
        {"title": "Everything that has a value",
         "cmd": "confctl --varnish list",
         "why": ["The quotes and `;` of VCL are not part of a value.",
                 "A `sub` is listed as a block (`{}`): its code is no setting."]},
        {"title": "The probe a backend uses, inline or named",
         "cmd": "confctl --varnish get -q backend[app2].probe.interval && confctl --varnish get -q probe[health].interval",
         "why": ["`backend[app2].probe` is the block inside the backend, `probe[health]` "
                 "a named probe on its own."]},
        {"title": "Which backends have a probe?",
         "cmd": "confctl --varnish list --paths 'backend[?exists probe]'",
         "why": ["`[?exists probe]` keeps the blocks that have one, inline or by name."]},
        {"title": "A subroutine, as written",
         "cmd": "confctl --varnish get 'sub[vcl_recv]'",
         "why": ["`get` of a `sub` prints its code unchanged."]},
    ]),
    ("Changing", """
Backends with quotes added, calculated timeouts, conditions per block, ACL entries.
""", [
        {"title": "A new backend, with its quotes",
         "cmd": "confctl --varnish set backend[app3].host 10.0.3.3 -i && confctl --varnish set backend[app3].port 8080 -i && confctl --varnish set backend[app3].probe health -i",
         "why": ["`.host` and `.port` are strings in VCL; confctl quotes them. `.probe = "
                 "health` names the probe, so it stays bare.",
                 "The new backend goes after the other backends and the ACL, before the "
                 "`sub` code."]},
        {"title": "A timeout calculated from another backend's",
         "cmd": "confctl --varnish set backend[app2].first_byte_timeout 'backend[app1].first_byte_timeout / 2' -i",
         "why": ["`60s / 2` = `30s`; the attribute is added to `app2`."]},
        {"title": "Probe faster, but only where it is slow",
         "cmd": "confctl --varnish set 'backend.probe.interval' 5s --if 'backend.probe.interval > 5s' --all -i",
         "why": ["`backend.probe` looks at the inline probes of every backend; `--if` keeps "
                 "those with an interval above 5s: only `app2`."]},
        {"title": "One more address that may purge",
         "cmd": "confctl --varnish set acl[purge].ip '\"192.0.2.10\"' --add -i",
         "why": ["An ACL entry is written as given, so a single address needs its quotes. "
                 "`\"10.0.3.0\"/24` shows why: the mask is outside them."]},
        {"title": "Move a backend to another host, if it is still the old one",
         "cmd": "confctl --varnish mod backend[app1].host 10.0.3.9 --if 'backend[app1].host[?@ =~ ^10\\.0\\.3\\.]'",
         "why": ["`mod` with a VALUE sets, and `--if` makes it safe to run twice.",
                 "A dry run: the diff shows `.host = \"10.0.3.9\";`."]},
    ]),
    ("Checking and taking back", """
Checks, JSON for scripts, history, and removing a block.
""", [
        {"title": "Does the config still purge?",
         "cmd": "confctl --varnish test 'exists sub[vcl_recv] and count acl[purge].ip >= 2'",
         "why": ["`exists` works for code blocks too."]},
        {"title": "The backends, as JSON",
         "cmd": "confctl --varnish list backend -o json | jq -r '.[] | select(.path | endswith(\".host\")) | .value'",
         "why": ["`-o json` gives each value with its file and line."]},
        {"title": "What changed in the timeouts",
         "cmd": "confctl --varnish history 'backend[app2].probe.interval'",
         "why": ["The history of one attribute: `10s -> 5s`."]},
        {"title": "Remove the third backend completely",
         "cmd": "confctl --varnish rm 'backend[app3]' -i",
         "why": ["The whole block goes. An `undo -i` would bring it back."]},
    ]),
]
