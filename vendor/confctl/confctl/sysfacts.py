"""sys:NAME: facts of the machine confctl runs on."""
import os
import re

from .tree import ConfError

# sys:NAME is a fact of the machine confctl runs on, usable wherever a
# setting's value is read: calculations, conditions, get, @values.
#   sys:nproc      processors this process may use (as nproc prints)
#   sys:cpus       processors the machine has
#   sys:mem.installed  the installed memory (memory blocks; MemTotal is less)
#   sys:mem.total, sys:mem.available, sys:mem.free, sys:mem.used (total -
#   available), sys:mem.limit (the cgroup's memory limit, else mem.total),
#   sys:swap.total, sys:swap.free, sys:swap.used      memory in bytes
# CONFCTL_SYS="nproc=16,mem.total=64G" sets facts instead (another machine,
# tests); sizes there may have a unit.  Once it names a memory fact, this
# machine's memory is left out; used and limit follow from what it gives.

SYS_PREFIX = "sys:"
SYS_NAMES = ("nproc", "cpus", "mem.total", "mem.installed", "mem.available", "mem.free",
             "mem.used", "mem.limit", "swap.total", "swap.free", "swap.used")
MEMORY_BLOCKS = "/sys/devices/system/memory"


def _meminfo():
    out = {}
    try:
        with open("/proc/meminfo") as f:
            for line in f:
                key, _, rest = line.partition(":")
                words = rest.split()
                if words and words[0].isdigit():
                    out[key] = int(words[0]) * (1024 if words[1:2] == ["kB"] else 1)
    except OSError:
        pass
    return out


def _cgroup_limit():
    for p in ("/sys/fs/cgroup/memory.max", "/sys/fs/cgroup/memory/memory.limit_in_bytes"):
        try:
            with open(p) as f:
                v = f.read().strip()
        except OSError:
            continue
        if v.isdigit() and int(v) < 1 << 60:
            return int(v)
    return None


def _installed():
    """The installed memory in bytes: the kernel's memory blocks times their
    size (MemTotal leaves out what firmware and the kernel keep).  None when
    the kernel does not list its memory blocks."""
    try:
        with open(os.path.join(MEMORY_BLOCKS, "block_size_bytes")) as f:
            size = int(f.read().strip(), 16)
        blocks = sum(1 for n in os.listdir(MEMORY_BLOCKS)
                     if re.fullmatch(r"memory\d+", n))
    except (OSError, ValueError):
        return None
    return size * blocks or None


def _machine():
    """The facts of this machine that can be read: name -> int."""
    try:
        nproc = len(os.sched_getaffinity(0))
    except (AttributeError, OSError):
        nproc = os.cpu_count() or 1
    out = {"nproc": nproc, "cpus": os.cpu_count() or 1}
    info = _meminfo()
    total = info.get("MemTotal")
    if total is None:
        try:
            total = os.sysconf("SC_PHYS_PAGES") * os.sysconf("SC_PAGE_SIZE")
        except (ValueError, OSError, AttributeError):
            total = None
    installed = _installed()
    if installed is not None and total is not None:
        installed = max(installed, total)
    for name, value in (("mem.total", total), ("mem.installed", installed),
                        ("mem.available", info.get("MemAvailable")),
                        ("mem.free", info.get("MemFree")), ("swap.total", info.get("SwapTotal")),
                        ("swap.free", info.get("SwapFree")), ("mem.cgroup", _cgroup_limit())):
        if value is not None:
            out[name] = value
    return out


def system_fact(word):
    """sys:NAME -> its value as text (bytes for memory); None for another
    word.  Raises for a name that is no fact or cannot be read here.
    CONFCTL_SYS gives facts of another machine: what it names replaces this
    machine's, and used / limit follow from the facts given."""
    if not word.startswith(SYS_PREFIX):
        return None
    name = word[len(SYS_PREFIX):]
    if name not in SYS_NAMES:
        raise ConfError(f"no fact '{word}'; there are: "
                        + ", ".join(SYS_PREFIX + n for n in SYS_NAMES))
    from .calc import parse_quantity            # calc reads facts too
    given = {}
    for kv in filter(None, (os.environ.get("CONFCTL_SYS") or "").split(",")):
        key, eq, val = kv.partition("=")
        q = parse_quantity(val.strip(), "size") if eq else None
        if q is None or key.strip() not in SYS_NAMES:
            raise ConfError(f"CONFCTL_SYS: '{kv}' is not NAME=NUMBER with a NAME of: "
                            + ", ".join(SYS_NAMES))
        given[key.strip()] = int(q[0])
    facts = _machine()
    if any(k.startswith(("mem.", "swap.")) for k in given):    # another machine's memory:
        facts = {k: v for k, v in facts.items() if k in ("nproc", "cpus")}   # none of ours
    facts.update(given)
    if "mem.used" not in facts and {"mem.total", "mem.available"} <= set(facts):
        facts["mem.used"] = facts["mem.total"] - facts["mem.available"]
    if "swap.used" not in facts and {"swap.total", "swap.free"} <= set(facts):
        facts["swap.used"] = facts["swap.total"] - facts["swap.free"]
    if "mem.installed" not in facts and "mem.total" in facts:
        facts["mem.installed"] = facts["mem.total"]     # blocks not listed
    if "mem.limit" not in facts:
        limits = [facts[k] for k in ("mem.cgroup", "mem.total") if k in facts]
        if limits:
            facts["mem.limit"] = min(limits)
    if name not in facts:
        raise ConfError(f"'{word}' cannot be read here (give it with CONFCTL_SYS={name}=...)")
    return str(facts[name])
