TITLE = "docker: daemon.json"

INTRO = """
`confctl --docker` works on `/etc/docker/daemon.json`. An object is a block
(`log-opts.max-size`), an array is a list of values (`dns`, `dns[1]`), and an
array of objects is a list of blocks (`default-address-pools[0].size`).
A VALUE is read as JSON: `true`, `5` and `["a", "b"]` are a boolean, a number
and an array; anything that is no JSON is a string. Key order and the file's
layout stay as they are.
"""

DEFAULTS = {"docker": "/etc/docker/daemon.json"}

FILES = {
    "/etc/docker/daemon.json": """\
{
  "log-driver": "json-file",
  "log-opts": {
    "max-size": "10m",
    "max-file": "3"
  },
  "dns": ["192.0.2.53"],
  "insecure-registries": ["registry.example.com:5000"],
  "hosts": ["unix:///var/run/docker.sock", "tcp://0.0.0.0:2375"],
  "default-address-pools": [
    {"base": "172.30.0.0/16", "size": 24}
  ],
  "features": {"buildkit": true}
}
""",
}

LEVELS = [
    ("Reading", """
Objects, arrays and arrays of objects as paths.
""", [
        {"title": "Every value as a path",
         "cmd": "confctl --docker list",
         "why": ["An array with one element is listed without `[0]`; `hosts` has two."]},
        {"title": "One value inside an array of objects",
         "cmd": "confctl --docker get -q 'default-address-pools[0].base'",
         "why": ["`[0]` is the first object of the array, `.base` its key."]},
        {"title": "A check on counts and values",
         "cmd": "confctl --docker test 'count dns >= 2 or features.buildkit is true'",
         "why": ["One DNS server only, but BuildKit is on: true."]},
    ]),
    ("Changing", """
Values as JSON, arrays extended, one element removed.
""", [
        {"title": "A second DNS server",
         "cmd": "confctl --docker set dns 198.51.100.53 --add",
         "why": ["`--add` appends to the array. It stays on one line, as it was written."]},
        {"title": "Numbers or strings?",
         "cmd": "confctl --docker set log-opts.max-file '\"5\"' -i && confctl --docker set log-opts.max-size 50m -i && confctl --docker show log-opts",
         "why": ["Docker wants `max-file` as a string. `5` alone would be the JSON number "
                 "5, so the quotes are part of the VALUE.",
                 "`50m` is no JSON, so it is a string anyway."]},
        {"title": "A boolean and a whole array",
         "cmd": "confctl --docker set live-restore true -i && confctl --docker set registry-mirrors '[\"https://mirror.example.com\"]' -i",
         "why": ["`true` is a JSON boolean, `[...]` a JSON array: both are written as "
                 "such."]},
        {"title": "Close the Docker API without TLS",
         "cmd": "confctl --docker rm 'hosts[?@ =~ :2375]' -i",
         "why": ["`[?@ =~ :2375]` picks the element by its value; the other element and "
                 "the array's layout stay."]},
        {"title": "Bigger subnets for the address pool",
         "cmd": "confctl --docker set 'default-address-pools[0].size' 'default-address-pools[0].size - 4' -i",
         "why": ["A calculation with a number from the file: `/24` becomes `/20`."]},
    ]),
    ("Analysing", """
Findings, and the difference to a template.
""", [
        {"title": "Anything risky left?",
         "cmd": "confctl --docker lint; echo \"exit $?\"",
         "why": ["The API on port 2375 is gone, so there is no finding: exit 0."]},
        {"title": "Compare with what a template says",
         "cmd": """confctl --docker diff - <<'EOF'
{
  "log-driver": "local",
  "live-restore": true,
  "log-opts": {"max-size": "50m", "max-file": "5"},
  "dns": ["192.0.2.53", "198.51.100.53"],
  "hosts": ["unix:///var/run/docker.sock"],
  "features": {"buildkit": true}
}
EOF""",
         "rc": 1,
         "why": ["`diff -` reads the other config from stdin, here a template from a "
                 "configuration tool.",
                 "Key order and layout do not count, only the values: `~` differs, `-` only "
                 "this host has it, `+` only the template."]},
        {"title": "The file as it is now",
         "cmd": "cat /etc/docker/daemon.json",
         "why": ["Every one-line array and object is still on one line."]},
    ]),
    ("Taking back", """
What changed, and one value taken back.
""", [
        {"title": "The changes",
         "cmd": "confctl --docker history",
         "why": ["`#N` is the ID for `history N` and `undo N`."]},
        {"title": "One change, with its diff",
         "cmd": "confctl --docker history 2",
         "why": ["The command, and what it did to the file."]},
        {"title": "Undo the registry mirror",
         "cmd": "confctl --docker undo registry-mirrors -i",
         "why": ["The mirror did not exist before, so it is removed; nothing else "
                 "changes."]},
    ]),
]
