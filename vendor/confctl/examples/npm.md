# npm: ~/.npmrc

`confctl --npm` works on `~/.npmrc`: `key=value` lines without sections.
Keys may hold `@`, `:` and `/` (`@acme:registry`,
`//npm.example.com/:_authToken`); give them as they are. The file holds
registry tokens, so a file confctl creates is readable by its owner only,
and `lint` never prints a token.

**How to read the examples:** each level builds on the one before, and the commands run one after another on the same files, so each one sees what the ones before it changed. The output under each command is what it prints. Commands without `-i` only show a diff and change nothing.

## Contents

1. [Reading](#level-1-reading)
2. [Checking and fixing](#level-2-checking-and-fixing)
3. [Starting from nothing](#level-3-starting-from-nothing)

## The config these examples start from

The files are in [configs/npm/](configs/npm/); here they are where the application keeps them.

<details><summary><code>~/.npmrc</code></summary>

```
registry=https://registry.npmjs.org/
@acme:registry=https://npm.example.com/
//npm.example.com/:_authToken=npm_0123456789abcdef
save-exact=true
fund=false
always-auth=true
```

</details>

## Level 1: Reading

Keys with odd characters, read as they are.

### 1.1 Everything

```console
$ confctl --npm list
registry = https://registry.npmjs.org/
@acme:registry = https://npm.example.com/
//npm\.example\.com/:_authToken = npm_0123456789abcdef
save-exact = true
fund = false
always-auth = true
```

- The dots of a host name are escaped (`\.`) in `list`, so the line can be pasted into `set`. Typing the key without them works too.

### 1.2 Which registry serves the @acme scope?

```console
$ confctl --npm get -q '@acme:registry'
https://npm.example.com/
```

- A scoped registry is a key like any other.

## Level 2: Checking and fixing

A token in the file and outdated settings.

### 2.1 Findings

```console
$ confctl --npm lint
.npmrc:3: insecure: //npm\.example\.com/:_authToken = ***: a token in clear text: use ${NPM_TOKEN} and set it in the environment
.npmrc:6: deprecated: always-auth = true: ignored since npm 7
(exit 1)
```

- `insecure`: the token is in the file in clear text. lint shows it as `***`.
- `deprecated`: npm ignores `always-auth` since version 7.

### 2.2 The token from the environment instead

```console
$ confctl --npm set '//npm.example.com/:_authToken' '${NPM_TOKEN}' -i && confctl --npm rm always-auth -i
.npmrc: updated
.npmrc: updated
```

- npm replaces `${NPM_TOKEN}` with the variable when it reads the file; CI sets it as a secret.

### 2.3 A second scope, only if it is missing

```console
$ confctl --npm set '@tools:registry' https://npm.example.com/ --unless 'exists @tools:registry' -i
.npmrc: updated
```

- `--unless 'exists ...'` makes the command safe to run on every machine.

### 2.4 Settings for CI in one batch

```console
$ confctl --npm batch -i --changed-exit 3 <<'EOF'
  set audit-level moderate
  set engine-strict true
  set fund false
  EOF
  echo "exit $?"
batch: line 3 (set fund false): no change
.npmrc: updated
exit 3
```

- `fund` is already `false`; the other two are new, so the batch writes and exits 3.

## Level 3: Starting from nothing

On a new machine there is no `~/.npmrc` yet.

### 3.1 A project file, created with its first setting

```console
$ mkdir -p ~/app && confctl --npm ~/app/.npmrc set '@acme:registry' https://npm.example.com/ -i && ls -l ~/app/.npmrc | cut -c1-10
app/.npmrc: updated
-rw-------
```

- `--npm FILE` works on another file; it is created, readable by its owner only (`-rw-------`), because npm files hold tokens.

### 3.2 Lint again

```console
$ confctl --npm lint; echo "exit $?"
exit 0
```

- The token is now a variable: no finding.
