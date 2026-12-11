# How it works inside

Details for when you want to know *why* cnc behaves as it does. You do not
need this page to use cnc. (These sections were the long-form README before
the docs folder existed.)

## cnc serve

`cnc serve` runs one libtp task per connection on a few threads. A task
waiting on its socket is suspended and its thread runs other tasks, so idle
agents cost a little memory and no thread. Reads and completion run
`cnc get` / `cnc complete` as a child process: agents see exactly what the
command line shows. `cnc apply` hands the agents their work over
`$CNC_HOME/<cluster>/serve.sock`.

## Log pulls

- **A port per pull.** The `cnc analyse` process binds a random free port from `analyse.ports` (default `7600-7699`, `0` for any) and asks each node through `cnc serve` to connect back to it. The agent connects to the host it already reaches the controller at, with the same Noise_IK keys as its own connection. A connection is only taken from the key of a node that was asked, with the 32-byte token made for that node, and each token works once. The port closes when every node is done. Records never pass through `cnc serve`, and its connections to the agents stay free for applies and steps.
- **Firewalls.** Nodes must be able to reach the controller on `analyse.ports`. When one cannot, it says so at once: `cannot connect to ctl:7642 (is the controller's analyse.ports range open to this node?)`.
- **On the wire.** Records go in blocks of up to 256 KiB, delta-encoded and deflated (about a quarter of their size for typical log lines), each block readable on its own. `redact` patterns are applied on the node, before a record leaves it.
- **Clocks.** Each node reports its clock as it answers. A node whose clock is more than a second off is named after the records, and its times are left as it wrote them.

## Analysis sessions

- **Storage.** A session is `$store/analyse/NAME/`, with one segment per node and source (mode 0600). A segment is a run of blocks of up to 4096 records, each sorted by time and stored as columns (time and sequence deltas, levels, offsets, lengths, then the texts) under deflate: a million access log lines of 75 MB take about 11 MB. Only the block index stays in memory, so a query reads just the blocks in its time range (`around` on a million lines takes about 10 ms).
- **Merge.** `show` and the others merge the segments with a heap, decoding one block per segment at a time, so memory does not grow with the session. Lines a service writes slightly out of order are sorted as they are written; a block that still overlaps the one before it starts a new run, and the merge reads every run.

## Following

- **On the node.** The agent reads the source as a pull does, then keeps the newest file open at its end and is woken by inotify. A file renamed away (logrotate) is read to its end, then the new one from its start; a file cut shorter while open (`copytruncate`) is read again from its start; for a pattern, the newest file is followed; a journal source follows the journal. A record at the end waits until its file has been quiet for a second, as the lines after it may still belong to it.
- **Heartbeats.** Every 500 ms the agent sends what is new and its clock: everything written before then has been sent. A node that sends nothing for 60 s is given up, and an agent that stops ends its streams.
- **Order.** A record is printed once every node still followed has reported at least 2 s past it, so a slower node's lines land in their place and the output never stalls. A node that goes away is named on stderr and the others go on. `^C` stops.

## Checks

- **On the node.** Every check runs in a thread of its own, so a slow one does not hold up the rest; a command is killed with its children at the timeout. The agent sends a check's state when it changes, and a summary of all of them every minute. Checks go on while the agent is disconnected, and the controller gets a summary as soon as it is back.
- **Log checks.** The agent tails the check's sources the way `cnc analyse follow` does (through rotation and copytruncate), counting records at the level or matching the pattern within a sliding window; what was written in the window before the check started counts too. The sources come from the settings with the check, so the check reads only what `logs.source` declares, and the last matching records go with an alert as `lines`, after the source's `redact`. A log check runs every 10 s unless `every` says otherwise.
- **On the controller.** `cnc serve` sends each agent its checks when it connects and when a setting changes (within 10 s). It adds two checks for every enrolled node: `node-silent` goes crit when the agent has sent nothing for 3 minutes, and `skew` goes warn when the node's clock is more than 1 s off the controller's.
- **Where it is kept.** `$store/alerts/state` holds each check's state, since when, when it last ran, and its value, so `cnc mon` works without the server, and a restarted server keeps each state's since. Every change of state goes to the event log too (`cnc logs --failed`).

`$store` above is the cluster's store, `$CNC_HOME/<cluster>`.

## Wire protocol

Enrolled agents use `Noise_IK_25519_ChaChaPoly_BLAKE2b`; enrollment uses
`Noise_XXpsk3_25519_ChaChaPoly_BLAKE2b` with the one-time token as the
pre-shared key. After the handshake, messages are framed and typed with TLV
bodies (`src/conn.h`). The Noise code passes cacophony's test vectors.
