TITLE = "npm: ~/.npmrc"

INTRO = """
`confctl --npm` works on `~/.npmrc`: `key=value` lines without sections.
Keys may hold `@`, `:` and `/` (`@acme:registry`,
`//npm.example.com/:_authToken`); give them as they are. The file holds
registry tokens, so a file confctl creates is readable by its owner only,
and `lint` never prints a token.
"""

DEFAULTS = {}

FILES = {
    "~/.npmrc": """\
registry=https://registry.npmjs.org/
@acme:registry=https://npm.example.com/
//npm.example.com/:_authToken=npm_0123456789abcdef
save-exact=true
fund=false
always-auth=true
""",
}

LEVELS = [
    ("Reading", """
Keys with odd characters, read as they are.
""", [
        {"title": "Everything",
         "cmd": "confctl --npm list",
         "why": ["The dots of a host name are escaped (`\\.`) in `list`, so the line can be "
                 "pasted into `set`. Typing the key without them works too."]},
        {"title": "Which registry serves the @acme scope?",
         "cmd": "confctl --npm get -q '@acme:registry'",
         "why": ["A scoped registry is a key like any other."]},
    ]),
    ("Checking and fixing", """
A token in the file and outdated settings.
""", [
        {"title": "Findings",
         "cmd": "confctl --npm lint",
         "rc": 1,
         "why": ["`insecure`: the token is in the file in clear text. lint shows it as "
                 "`***`.",
                 "`deprecated`: npm ignores `always-auth` since version 7."]},
        {"title": "The token from the environment instead",
         "cmd": "confctl --npm set '//npm.example.com/:_authToken' '${NPM_TOKEN}' -i && confctl --npm rm always-auth -i",
         "why": ["npm replaces `${NPM_TOKEN}` with the variable when it reads the file; "
                 "CI sets it as a secret."]},
        {"title": "A second scope, only if it is missing",
         "cmd": "confctl --npm set '@tools:registry' https://npm.example.com/ --unless 'exists @tools:registry' -i",
         "why": ["`--unless 'exists ...'` makes the command safe to run on every machine."]},
        {"title": "Settings for CI in one batch",
         "cmd": """confctl --npm batch -i --changed-exit 3 <<'EOF'
set audit-level moderate
set engine-strict true
set fund false
EOF
echo "exit $?"
""",
         "why": ["`fund` is already `false`; the other two are new, so the batch writes "
                 "and exits 3."]},
    ]),
    ("Starting from nothing", """
On a new machine there is no `~/.npmrc` yet.
""", [
        {"title": "A project file, created with its first setting",
         "cmd": "mkdir -p ~/app && confctl --npm ~/app/.npmrc set '@acme:registry' https://npm.example.com/ -i && ls -l ~/app/.npmrc | cut -c1-10",
         "why": ["`--npm FILE` works on another file; it is created, readable by its owner "
                 "only (`-rw-------`), because npm files hold tokens."]},
        {"title": "Lint again",
         "cmd": "confctl --npm lint; echo \"exit $?\"",
         "why": ["The token is now a variable: no finding."]},
    ]),
]
