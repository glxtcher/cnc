"""explain: how confctl reads a PATH, a calculation or a condition, step by
step, with what each step finds in the loaded files."""
import os

from .calc import CALC_ASSIGN, CALC_OPS, NUM_RE, Calc, calc_tokens, format_quantity
from .conditions import Cond, cond_tokens, is_cond
from .core import ConfError, kids, resolve
from .sysfacts import SYS_PREFIX, system_fact
from .tree import Part, is_index, parse_path, seg_error, seg_groups, seg_part, seg_ups

SHOWN = 12                                  # candidates listed per step

FACTS = {
    "nproc": "the CPUs this process may run on (its CPU affinity)",
    "cpus": "the CPUs of the machine",
    "mem.total": "MemTotal in /proc/meminfo: the memory the kernel manages",
    "mem.installed": "the kernel's memory blocks times their size "
                     "(/sys/devices/system/memory), at least mem.total",
    "mem.available": "MemAvailable in /proc/meminfo",
    "mem.free": "MemFree in /proc/meminfo",
    "mem.used": "mem.total - mem.available",
    "mem.limit": "the cgroup memory limit, or mem.total when that is smaller or none is set",
    "swap.total": "SwapTotal in /proc/meminfo",
    "swap.free": "SwapFree in /proc/meminfo",
    "swap.used": "swap.total - swap.free",
}


def kind_of(text):
    """'fact', 'calculation', 'condition' or 'path'."""
    try:
        toks = calc_tokens(text)
    except ConfError:
        toks = [text]
    if any(t in CALC_OPS + CALC_ASSIGN for t in toks):
        return "calculation"
    try:
        if len(cond_tokens(text)) > 1:
            return "condition"
    except ConfError:
        pass
    if text.startswith(SYS_PREFIX):
        return "fact"
    return "path"


def fact_source(word):
    name = word[len(SYS_PREFIX):]
    given = [kv.partition("=")[0].strip()
             for kv in (os.environ.get("CONFCTL_SYS") or "").split(",") if kv]
    if name in given:
        return "given in CONFCTL_SYS"
    return FACTS.get(name, "a fact of this machine")


class _Calc(Calc):
    """A Calc that notes each operand and each operation."""

    def _run(self, dry):
        self.operands, self.steps = [], []
        return super()._run(dry)

    def _operand(self, word):
        q = super()._operand(word)
        if not self.dry and NUM_RE.fullmatch(word):
            self.operands.append({"word": word, "value": _q(q),
                                  "from": "a number" if q[1] is None
                                  else f"a {q[1][0]} ({q[1][2]})"})
        return q

    def _lookup(self, word):
        node, q = super()._lookup(word)
        if not self.dry:
            if word.startswith(SYS_PREFIX):
                src = fact_source(word)
            else:
                src = node            # described by the caller (path, file, line)
            self.operands.append({"word": word, "value": _q(q), "from": src})
        return node, q

    def _apply(self, v, op, w):
        r = super()._apply(v, op, w)
        if not self.dry:
            self.steps.append({"step": f"{_q(v)} {op} {_q(w)}", "value": _q(r)})
        return r


class _Cond(Cond):
    """A Cond that notes each test it makes: its text, the values it saw
    and its result."""

    def __init__(self, fmt, text):
        self.trace, self._seen = [], []
        super().__init__(fmt, text)

    def _primary(self):
        start = self.i
        if self._peek() == ("op", "("):
            return super()._primary()           # a group: its tests are noted
        f = super()._primary()
        words = [repr(v) if k == "str" else v for k, v in self.toks[start:self.i]]
        text = " ".join(words)

        def noted(c):
            self._seen = []
            ok = f(c)
            self.trace.append({"test": text, "values": self._seen, "result": ok})
            return ok
        return noted

    def _values(self, ctx, path):
        vals = super()._values(ctx, path)
        self._seen.append({"path": path, "values": vals})
        return vals


def _q(q):
    """A quantity as text; a 0 keeps its unit (0K, not 0)."""
    if q[0] == 0 and q[1] is not None:
        return "0" + q[1][2]
    return format_quantity(q)


def _count(n, what="match"):
    return f"{n} {what}" + ("" if n == 1 else "es" if what.endswith("ch") else "s")


def _sel_text(sel):
    """What a selector [..] asks for, in words."""
    if sel is None:
        return "every one"
    if is_index(sel):
        i = int(sel)
        return ("the last one" if i == -1 else f"number {-i} from the end" if i < 0
                else f"number {i}, counted from 0")
    if is_cond(sel):
        return (f"those for which '{sel[1:]}' holds (in it a name is a setting inside the "
                "block, @ the block's argument or the setting's value)")
    return f"those whose argument or value is '{sel}'"


def explain_path(fmt, root, text, where):
    """where(node) -> {"path", "file", "line"}."""
    segs = fmt.normalize(parse_path(text), root)
    out = {"kind": "path", "expression": text, "steps": []}
    parents = [root]
    for i, seg in enumerate(segs):
        name, sel, last = seg[0], seg[1], i == len(segs) - 1
        groups = seg_groups(seg)
        step = {"segment": name + "".join(f"[{g}]" for g in groups), "means": []}
        out["steps"].append(step)
        here = "at the top" if i == 0 else "in each of them"
        if last and fmt.command(name):
            step["means"].append(f"'{name}' is a command line: {name}[LINE][ARG][VALUE] picks "
                                 "a line, an argument of it and a comma-separated value")
            for g, level in zip(groups, ("line", "argument", "value")):
                what = _sel_text(g).replace("those", f"the {level}s").replace(
                    "number", f"{level} number").replace("the last one", f"the last {level}")
                step["means"].append(f"[{g}]: {what}".replace(
                    "a name is a setting inside the block, @ the block's argument or the "
                    "setting's value", f"@ is the {level}"))
        elif seg_error(seg):
            raise ConfError(seg_error(seg))
        else:
            kind = "settings or blocks" if last else "blocks"
            step["means"].append(f"the '{name}' {kind} {here}: {_sel_text(sel)}")
            if seg_part(seg) is not None:
                step["means"].append(
                    f"then [{seg_part(seg)}]: on a setting, word {seg_part(seg)} of its value "
                    f"(counted from 0); on blocks, the {seg_part(seg)}-th of those found")
            for k, up in enumerate(seg_ups(seg)):
                outer = "the block it is in" if k == 0 else f"the block {k + 1} levels up"
                step["means"].append(f"and '{up}' holds for {outer}")
            if sel is not None and not is_index(sel):
                cands = [c for p in parents for c in kids(fmt, p)
                         if c.is_item and fmt.eq(c.name, name)
                         and (last or c.kind == "section")]
                cond = _Cond(fmt, sel[1:]) if is_cond(sel) else None
                step["candidates"] = []
                for c in cands[:SHOWN]:
                    rec = dict(where(c))
                    if cond is not None:
                        cond.trace = []
                        rec["result"] = bool(cond(c))
                        rec["tests"] = cond.trace
                    else:
                        rec["result"] = fmt.matches(c, sel)
                        rec["argument"] = fmt.sel_key(c) if c.kind == "section" \
                            else fmt.display(c)
                    step["candidates"].append(rec)
                if len(cands) > SHOWN:
                    step["more"] = len(cands) - SHOWN
        hits = resolve(fmt, root, segs[:i + 1], every=not last)
        if not last:
            hits = [(p, n) for p, n in hits if n.kind == "section"]
        else:
            every = resolve(fmt, root, segs, every=True)
            if len(every) > len(hits):
                step["means"].append(
                    f"{_count(len(every) - len(hits), 'definition')} found are overridden by "
                    "one that counts (a later file or section of the same name), so left out")
        if last and is_index(sel) and hits and all(isinstance(n, Part) for _, n in hits) \
                and seg_part(seg) is None and not fmt.command(name):
            step["means"].append(f"'{name}' occurs once in its block, so [{sel}] is word "
                                 f"{sel} of its value (counted from 0)")
        step["matches"] = [where(n) for _, n in hits]
        parents = [n for _, n in hits]
        if not hits:
            break
    out["result"] = out["steps"][-1]["matches"] if len(out["steps"]) == len(segs) else []
    return out


def explain_calc(fmt, root, text, where):
    calc = _Calc(fmt, root, text)
    if not calc.is_calc():
        raise ConfError(f"'{text}' is not a well-formed calculation")
    value = calc.value()
    for op in calc.operands:
        if not isinstance(op["from"], str):
            op["from"] = where(op["from"])
    ctx = {"time": "minutes and months", "size": "mega (MiB)"}.get(
        calc.ctx, "m minutes, M mega")
    words = [op["word"] for op in calc.operands] + [str(op["value"]) for op in calc.operands]
    either = any((NUM_RE.fullmatch(w) or [None] * 3)[2] in ("m", "M", "fm", "fM") for w in words)
    out = {"kind": "calculation", "expression": text, "operands": calc.operands,
           "steps": calc.steps,
           "m": f"{ctx} (from the other units, then the setting names)" if either else None,
           "decimals": calc.decimals,
           "unit": calc.pin[2] if calc.pin else None,
           "result": value}
    if calc.assigns:
        out["assigns"] = [{"path": p, "value": format_quantity(v) + rest}
                          for p, _, v, rest in calc.assigns]
    return out


def explain_cond(fmt, root, text):
    cond = _Cond(fmt, text)
    ok = bool(cond(root))
    return {"kind": "condition", "expression": text, "tests": cond.trace, "result": ok}


def explain(fmt, root, text, where):
    kind = kind_of(text)
    if kind == "calculation":
        return explain_calc(fmt, root, text, where)
    if kind == "condition":
        return explain_cond(fmt, root, text)
    if kind == "fact":
        return {"kind": "fact", "expression": text, "from": fact_source(text),
                "result": system_fact(text)}
    if fmt is None:
        raise ConfError(f"'{text}' is a PATH: choose an application, e.g. --nginx")
    out = explain_path(fmt, root, text, where)
    if not out["result"]:
        out["not_found"] = True
    return out


# ------------------------------------------------------------------ text

def _at(rec):
    if not isinstance(rec, dict):
        return str(rec)
    loc = rec.get("file") or ""
    if rec.get("line"):
        loc += f":{rec['line']}"
    return rec["path"] + (f"  ({loc})" if loc else "")


def _tests(tests, pad):
    lines = []
    for t in tests:
        seen = "; ".join(f"{v['path']} = " + (", ".join(repr(x) for x in v["values"])
                                                 if v["values"] else "(none)")
                         for v in t["values"])
        lines.append(f"{pad}{'true ' if t['result'] else 'false'}  {t['test']}"
                     + (f"   [{seen}]" if seen else ""))
        left, eq, right = t["test"].partition(" == ")
        if eq and not t["result"] and any(
                str(x).split()[:1] == [right.strip("'\"")] and len(str(x).split()) > 1
                for v in t["values"] for x in v["values"]):
            lines.append(f"{pad}       == compares the whole value; to test its first word: "
                         f"{left} =~ '^{right.strip(chr(39) + chr(34))}\\b'")
    return lines


def render(d):
    """The explanation as lines of text."""
    out = []
    if d["kind"] == "fact":
        return [f"{d['expression']}: {d['from']}", f"= {d['result']}"]
    if d["kind"] == "condition":
        out.append(f"condition: {d['expression']}")
        out += _tests(d["tests"], "  ")
        out.append(f"= {'true' if d['result'] else 'false'}")
        return out
    if d["kind"] == "calculation":
        out.append(f"calculation: {d['expression']}")
        if d["m"]:
            out.append(f"  m / M mean {d['m']}")
        for op in d["operands"]:
            src = op["from"]
            if not isinstance(src, str):
                loc = src.get("file") or ""
                loc += f":{src['line']}" if src.get("line") else ""
                src = "the setting" + ("" if src["path"] == op["word"] else f" {src['path']}") \
                    + (f", {loc}" if loc else "")
            out.append(f"  {op['word']} = {op['value']}    ({src})")
        for s in d["steps"]:
            out.append(f"  {s['step']} = {s['value']}")
        if d["unit"]:
            out.append(f"  a 0 with a unit (0{d['unit']}): the result is written in {d['unit']}")
        elif not d["decimals"]:
            out.append("  the result: in the largest unit that leaves a whole number, "
                       "the decimals cut off")
        if d["decimals"]:
            out.append("  an f before a unit (1fG): the result keeps decimals (two, or up to "
                       "the first that is not 0)")
        for a in d.get("assigns", ()):
            out.append(f"  {a['path']} would become {a['value']} (explain changes nothing)")
        out.append(f"= {d['result']}")
        return out
    out.append(f"path: {d['expression']}")
    for k, s in enumerate(d["steps"], 1):
        out.append(f"{k}. {s['segment']}")
        out += [f"   {m}" for m in s["means"]]
        for c in s.get("candidates", ()):
            mark = "yes" if c["result"] else "no "
            arg = f"   [{c['argument']}]" if c.get("argument") is not None else ""
            out.append(f"     {mark} {_at(c)}{arg}")
            out += _tests(c.get("tests", ()), "           ")
        if s.get("more"):
            out.append(f"     ... and {s['more']} more")
        found = s["matches"]
        out.append(f"   -> {_count(len(found))}" + (":" if found else ""))
        out += [f"      {_at(m)}" for m in found[:SHOWN]]
        if len(found) > SHOWN:
            out.append(f"      ... and {len(found) - SHOWN} more")
    if d.get("not_found"):
        out.append("= not found")
    return out

