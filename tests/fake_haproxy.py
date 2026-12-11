#!/usr/bin/env python3
"""fake_haproxy.py - a stand-in for HAProxy's runtime API, for the e2e tests

    fake_haproxy.py SOCKET LOG BACKEND/SERVER=SESSIONS[!] ...

Answers "set server B/S state ready|drain|maint", "set server B/S health up|down"
and "show stat" on a unix
socket, one command per connection, as HAProxy does in non-interactive mode.
A draining server loses one session per "show stat"; with "!" it never does.
Every command goes to LOG.
"""
import os
import socket
import sys

sock_path, log_path = sys.argv[1], sys.argv[2]
servers = {}
for spec in sys.argv[3:]:
    name, n = spec.split("=")
    stuck = n.endswith("!")
    servers[name] = {"scur": int(n.rstrip("!")), "stuck": stuck, "state": "ready"}


def status(s):
    if s.get("down") and s["state"] == "ready":
        return "DOWN"
    return {"ready": "UP", "drain": "DRAIN", "maint": "MAINT"}[s["state"]]


def answer(cmd):
    words = cmd.split()
    if words[:2] == ["set", "server"] and len(words) == 5 and words[3] == "state":
        s = servers.get(words[2])
        if not s:
            return "No such server.\n"
        if words[4] not in ("ready", "drain", "maint"):
            return "'set server <srv> state' expects 'ready', 'drain' and 'maint'.\n"
        s["state"] = words[4]
        return ""
    if words[:2] == ["set", "server"] and len(words) == 5 and words[3] == "health":
        s = servers.get(words[2])
        if not s:
            return "No such server.\n"
        s["down"] = words[4] == "down"
        return ""
    if cmd == "show stat":
        out = ["# pxname,svname,qcur,qmax,scur,smax,status,"]
        for name, s in sorted(servers.items()):
            if s["state"] == "drain" and not s["stuck"] and s["scur"] > 0:
                s["scur"] -= 1
            be, sv = name.split("/")
            out.append("%s,%s,0,0,%d,9,%s," % (be, sv, s["scur"], status(s)))
        return "\n".join(out) + "\n\n"
    return "Unknown command.\n"


if os.path.exists(sock_path):
    os.unlink(sock_path)
srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
srv.bind(sock_path)
srv.listen(8)
while True:
    conn, _ = srv.accept()
    data = b""
    while not data.endswith(b"\n"):
        chunk = conn.recv(4096)
        if not chunk:
            break
        data += chunk
    cmd = data.decode().strip()
    with open(log_path, "a") as f:
        f.write(cmd + "\n")
    conn.sendall(answer(cmd).encode())
    conn.close()
