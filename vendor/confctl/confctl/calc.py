"""Calculations: numbers, sizes, times and settings combined with + - * /
(get EXPR, set PATH EXPR, PATH += EXPR)."""
import re

from . import core
from .sysfacts import SYS_PREFIX, system_fact
from .tree import ConfError, NotFound, parse_path

# set PATH EXPR / get EXPR:  numbers, quantities and other settings combined
# with + - * / and parentheses, e.g.  mysqld.innodb_buffer_pool_size / 4
#   - operators stand alone (spaces around them); '1G/4' also works when
#     every part is a number
#   - a quantity is a number with a unit glued to it: a size, a time or any
#     other word (a custom unit: 5req, 80%, 1231313custom-unit)
#   - a setting takes part when its value begins with a number: its first
#     word is the quantity; the rest is ignored, and kept by += -= *= /=
#   - sizes: K M G T P E in any spelling (M, MB, MiB, m, mb, mib, ...) are
#     powers of 1024, as MySQL, nginx, Java and PostgreSQL read them
#   - times: ns us ms s m h d w M y (M = 30 days, y = 365 days, as nginx);
#     a plain number next to a time counts as seconds
#   - 'm' and 'M' follow the other units of the expression, then the setting
#     names (*timeout, *_time, *Sec -> minutes / months; *size, *buffer*
#     -> mega); with no hint m is minutes and M is mega
#   - custom units are only combined with the same unit or plain numbers
#   - the result is written in the largest unit of the expression, in the
#     same spelling, with the decimals cut off (1G / 3 -> 341M); a time
#     with decimals goes one unit lower first (3m / 2 -> 90s); only when
#     nothing is left before the decimal point (0.xxx) is one unit lower
#     used, and so on down to bytes / ns:  1G / 4 -> 256M,  1h / 4 -> 15m
#   - a result that is a whole number in a bigger unit uses that unit:
#     512M * 4 -> 2G, 90s * 80 -> 2h  (only when exact: 1536M stays 1536M;
#     months are only used when the expression uses them)
#   - custom units and plain numbers are cut off too, except below 1

CALC_OPS = ("+", "-", "*", "/")
CALC_ASSIGN = ("+=", "-=", "*=", "/=")
UNITS = "KMGTPE"
SECOND = 10 ** 9                            # times are counted in ns
TIME_UNITS = (("ns", 1), ("us", 10 ** 3), ("ms", 10 ** 6), ("s", SECOND),
              ("m", 60 * SECOND), ("h", 3600 * SECOND), ("d", 86400 * SECOND),
              ("w", 7 * 86400 * SECOND), ("M", 30 * 86400 * SECOND),
              ("y", 365 * 86400 * SECOND))
TIME_RANK = {name: i for i, (name, _) in enumerate(TIME_UNITS)}
NUM_RE = re.compile(r"([+-]?(?:\d+(?:\.\d*)?|\.\d+))(.*)", re.S)
SIZE_SUFFIX = re.compile(r"[KMGTPEkmgtpe](?:[iI]?[bB])?|[bB]")
FLOAT_RE = re.compile(r"([+-]?(?:\d+(?:\.\d*)?|\.\d+))f(.+)", re.S)
CUSTOM_SUFFIX = re.compile(r"(?:[^\W\d]|%)[^\s()\[\]]*")
TIME_HINT = re.compile(r"time|interval|delay|ttl|expir|period|wait|linger|"
                       r"keepalive|duration|idle|(?:^|_)age$|sec$", re.I)
SIZE_HINT = re.compile(r"size|buffer|mem|cache|heap|pool|packet|bytes|space|"
                       r"zone|_rate$", re.I)


class CalcSyntax(ConfError):
    pass


def suffix_family(suf):
    """The kind of unit a suffix is: None (plain number), 'size', 'time',
    'either' (m / M), 'custom', or 'bad' (not a unit: 1.2.3, 10/20)."""
    if not suf:
        return None
    if suf in ("m", "M"):
        return "either"
    if suf in TIME_RANK:
        return "time"
    if SIZE_SUFFIX.fullmatch(suf):
        return "size"
    if CUSTOM_SUFFIX.fullmatch(suf):
        return "custom"
    return "bad"


def word_family(word):
    m = NUM_RE.fullmatch((word or "").strip())
    return suffix_family(m.group(2)) if m else "bad"


def float_mark(word):
    """'1fG' -> '1G': an f between a number and a size or time unit asks for
    a result with decimals.  None when `word` has no such f."""
    m = FLOAT_RE.fullmatch((word or "").strip())
    if m and suffix_family(m.group(2)) in ("size", "time", "either"):
        return m.group(1) + m.group(2)
    return None


def parse_quantity(text, ctx=None, custom=True):
    """'256M' -> (268435456.0, ('size', 2, 'M'));  '30s' -> (3e10, ('time', 3, 's'));
    '5req' -> (5.0, ('custom', 0, 'req'));  '42' -> (42.0, None);  else None.
    ctx tells what an ambiguous 'm' / 'M' is: 'time' (minute, month),
    'size' (mega) or None (m = minute, M = mega).  custom=False accepts only
    numbers, sizes and times."""
    m = NUM_RE.fullmatch((text or "").strip())
    if not m:
        return None
    n, suf = float(m.group(1)), m.group(2)
    fam = suffix_family(suf)
    if fam is None:
        return n, None
    if fam == "either":
        fam = ctx or ("time" if suf == "m" else "size")
    if fam == "time":
        r = TIME_RANK[suf]
        return n * TIME_UNITS[r][1], ("time", r, suf)
    if fam == "size":
        if suf in ("b", "B"):
            return n, ("size", 0, suf)
        p = UNITS.index(suf[0].upper()) + 1
        return n * 1024 ** p, ("size", p, suf)
    if fam == "custom" and custom:
        return n, ("custom", 0, suf)
    return None


def is_number(word):
    """A number, size or time (not a custom unit): used to split '1G/4'."""
    return parse_quantity(float_mark(word) or word, custom=False) is not None


def leading_quantity(value, ctx=None):
    """The first word of a value as a quantity, and the text after it:
    '75 20' -> ((75.0, None), ' 20').  None when it is not a number."""
    m = re.match(r"\s*(\S+)(.*)", value or "", re.S)
    if not m:
        return None
    q = parse_quantity(m.group(1), ctx)
    return (q, m.group(2).rstrip()) if q else None


def unit_name(unit):
    if unit is None:
        return "a plain number"
    return f"'{unit[2]}'" if unit[0] == "custom" else f"a {unit[0]}"


def same_kind(a, b):
    """Can quantities with units a and b be added or compared?"""
    if not a or not b:
        return True
    return a[0] == b[0] and (a[0] != "custom" or a[2] == b[2])


def quantity_pair(a, b):
    """Both texts as comparable quantities (512M < 1G, 90s > 1m), else None."""
    fams = {word_family(a), word_family(b)}
    ctx = "time" if "time" in fams else "size" if "size" in fams else None
    qa, qb = parse_quantity(a, ctx), parse_quantity(b, ctx)
    if not qa or not qb or not same_kind(qa[1], qb[1]):
        return None
    x, y = qa[0], qb[0]
    if (qa[1] or qb[1] or ("",))[0] == "time":  # a plain number: seconds
        x = x * SECOND if qa[1] is None else x
        y = y * SECOND if qb[1] is None else y
    return x, y


def _whole(x):
    return abs(x - round(x)) <= 1e-9 * max(1.0, abs(x))


def _unit_suffix(style, p):
    """The suffix for power p in the spelling of `style` (M/MB/MiB/m/mb/...)."""
    if style in ("b", "B"):                 # bytes: B -> KB/MB, b -> kb/mb
        u = UNITS[p - 1] if p else ""
        return (u if style.isupper() else u.lower()) + style
    letter, rest = style[0], style[1:]
    if p == 0:
        return rest[-1:]                    # MiB -> B, mb -> b, M -> (none)
    u = UNITS[p - 1]
    return (u if letter.isupper() else u.lower()) + rest


def _trunc(x):
    """Cut the decimals off (toward zero); tolerant of float noise such as
    255.99999999997."""
    return int(round(x)) if _whole(x) else int(x)


def _fraction(x):
    """x as text with decimals (an f in the expression), cut, not rounded:
    the first two decimals when one of them is not 0 (3.8279 -> 3.82,
    0.05 -> 0.05), else every decimal up to the first that is not 0
    (0.0039 -> 0.003, 1.004 -> 1.004); a whole number has none (2.0 -> 2)."""
    x = float(f"{x:.12g}")                  # float noise: 0.69999999999 -> 0.7
    if _whole(x):
        return str(int(round(x)))
    whole, frac = f"{abs(x):.15f}".split(".")
    if frac[:2] != "00":
        frac = frac[:2]
    else:
        k = next((i for i, c in enumerate(frac) if c != "0"), None)
        frac = frac[:k + 1] if k is not None else ""
    frac = frac.rstrip("0")
    return ("-" if x < 0 else "") + whole + ("." + frac if frac else "")


def _cut(x, decimals):
    """x cut to a whole number, or with decimals (see _fraction), as text."""
    return _fraction(x) if decimals else str(_trunc(x))


def format_quantity(q, decimals=False, pin=None):
    """Decimals are cut off and the unit kept, as long as something is left
    before the decimal point; a result of 0.xxx in a unit is written one unit
    lower instead, and so on down to bytes / ns:  1G/3 -> 341M,  1G/4 -> 256M,
    1h/4 -> 15m.  A result that is a whole number in a bigger unit uses that
    unit: 512M*4 -> 2G, 90s*80 -> 2h (only when nothing is lost: 1536M stays
    1536M).  Plain numbers and custom units are cut off the same way; below 1
    they keep their decimals.
    decimals (an f in the expression: 1fG) keeps decimals instead of cutting
    them off (see _fraction), in the largest unit: 1fG / 3 -> 0.33G,
    3fm / 2 -> 1.5m, 4G + 0fT -> 0.003T.
    pin (the unit of a 0 in the expression: + 0M) is the unit of the result,
    neither bigger nor smaller: 4G + 0M -> 4096M, 4G + 0T -> 0T."""
    n, unit = q
    if unit is None or unit[0] == "custom":
        suffix = unit[2] if unit else ""
        if decimals or _whole(n) or abs(n) >= 1:
            return f"{_cut(n, decimals)}{suffix}"
        return f"{n:.6f}".rstrip("0").rstrip(".") + suffix
    fam, r, style = pin if pin and pin[0] == unit[0] else unit
    if fam == "size":
        ladder = [(_unit_suffix(style, p), 1024 ** p) for p in range(len(UNITS) + 1)]
    else:                                   # months only when written as M
        ladder = [(name, f) for name, f in TIME_UNITS if name != "M" or style == "M"]
        r = [name for name, _ in ladder].index(style)
    if pin and pin[0] == fam:               # + 0M: exactly that unit
        return f"{_cut(n / ladder[r][1], decimals)}{ladder[r][0]}"
    while r + 1 < len(ladder) and n and _whole(n / ladder[r + 1][1]):
        r += 1                              # exact in a bigger unit: 2048M -> 2G
    if decimals:                            # 1fG / 3 -> 0.33G: stays in its unit
        return f"{_fraction(n / ladder[r][1])}{ladder[r][0]}"
    if fam == "time" and r > 0 and not _whole(n / ladder[r][1]):
        r -= 1                              # times: 1.5m -> 90s, then cut off
    while r > 0:
        v = _trunc(n / ladder[r][1])
        if v != 0:
            return f"{v}{ladder[r][0]}"
        r -= 1                              # 0.xxx: one unit lower
    return f"{_trunc(n / ladder[0][1])}{ladder[0][0]}"


GLUED_LEAD = re.compile(r"(\+=|-=|\*=|/=|[-+*/])(.+)")
GLUED_TAIL = re.compile(r"(.*?[^-+*/=])(\+=|-=|\*=|/=|[+*/])(.*)")


def is_setting(fmt, root, word):
    """Does `word` name an existing setting?"""
    try:
        return any(n.kind == "entry" for _, n in core.resolve(fmt, root, fmt.normalize(parse_path(word), root)))
    except ConfError:
        return False


def calc_tokens(text):
    """Split on blanks and parentheses outside [...].  Operators glued to a
    number are split off as well:
        1G/4  1024*1024       -> 1G / 4,  1024 * 1024
        port +4   port -4     -> port + 4  (after a value: binary, not a sign)
        port+4  port+=4  port*2  (but never a '-' inside a name: key-buffer)
    Other words stay whole, so 'log --oneline', 'logs/app.log' or '1/2page'
    are text.  Custom units need spaces around operators: 5req * 2."""
    toks, buf, depth = [], "", 0

    def after_value():
        return bool(toks) and toks[-1] not in CALC_OPS + CALC_ASSIGN + ("(",)

    def push():
        nonlocal buf
        word, buf = buf, ""
        if not word:
            return
        parts = re.split(r"([*/+])", word)
        lead, tail = GLUED_LEAD.fullmatch(word), GLUED_TAIL.fullmatch(word)
        if len(parts) > 1 and all(is_number(x) for x in parts[::2]):
            toks.extend(x for x in parts if x)
        elif lead and after_value() and is_number(lead.group(2)):
            toks.extend(lead.groups())
        elif (tail and parse_quantity(tail.group(1)) is None
              and tail.group(1).count("[") == tail.group(1).count("]")
              and (not tail.group(3) or is_number(tail.group(3)))):
            toks.extend(x for x in tail.groups() if x)
        else:
            toks.append(word)

    for ch in text:
        if ch == "[":
            depth += 1
        elif ch == "]":
            depth -= 1
        if depth == 0 and ch.isspace():
            push()
        elif depth == 0 and ch in "()":
            push()
            toks.append(ch)
        else:
            buf += ch
    push()
    return toks


class Calc:
    """Evaluates an arithmetic expression over numbers, quantities and
    settings.  A value is (number, unit) with unit None or (kind, rank,
    spelling), kind 'size', 'time' or 'custom'; sizes count bytes, times ns.

    'PATH op= EXPR' (+= -= *= /=) updates that setting: its new value is
    used from then on in the expression and the assignment's value is the
    new value, as in C.  The updates are collected in `assigns` as
    (path, node, value, rest) for the caller to write, rest being the text
    after the setting's first word; nothing is changed here."""

    def __init__(self, fmt, root, text):
        self.fmt, self.root, self.text = fmt, root, text
        self.toks = calc_tokens(text)
        self.assigns = []
        self.decimals = any(float_mark(t) for t in self.toks)
        self.pin = None

    def has_assign(self):
        return any(t in CALC_ASSIGN for t in self.toks)

    def is_calc(self):
        """Has an operator and is well-formed (settings are not looked up)."""
        if not any(t in CALC_OPS or t in CALC_ASSIGN for t in self.toks):
            return False
        try:
            self._run(dry=True)
            return True
        except CalcSyntax:
            return False

    def value(self):
        return format_quantity(self._run(dry=False), self.decimals, self.pin)

    # -- parser
    def _run(self, dry):
        self.i, self.dry = 0, dry
        self.overrides, self.rests, self.assigns = {}, {}, []
        self.ctx = self._context()
        self.pin = self._pin()
        v = self._assign()
        if self.i < len(self.toks):
            raise CalcSyntax(f"unexpected {self.toks[self.i]!r} in {self.text!r}")
        return v

    def _context(self):
        """What 'm' / 'M' mean here: 'time' (minutes / months), 'size'
        (mega), or None (m = minutes, M = mega), from the other units of the
        expression, then from the names of the settings in it."""
        fams, hints = set(), set()
        for t in self.toks:
            if t in CALC_OPS + CALC_ASSIGN + ("(", ")"):
                continue
            if NUM_RE.fullmatch(t):
                fams.add(word_family(float_mark(t) or t))
                continue
            if t.startswith(SYS_PREFIX):    # memory facts are sizes
                hints |= {"size"} if t[len(SYS_PREFIX):].startswith(("mem.", "swap.")) else set()
                continue
            name = re.sub(r"\[[^\]]*\]", "", t).split(".")[-1]
            hints |= {"time"} if TIME_HINT.search(name) else set()
            hints |= {"size"} if SIZE_HINT.search(name) else set()
            if not self.dry:
                try:
                    node = self._entry(t)
                except ConfError:
                    continue
                fams.add(word_family((self.fmt.display(node).split() or [""])[0]))
        for kinds in (fams & {"time", "size"}, hints):
            if len(kinds) == 1:
                return kinds.pop()
            if kinds:
                return "size"
        return None

    def _pin(self):
        """The unit of the last 0 with a size or time unit written in the
        expression (+ 0M, + 0fT): the unit the result is written in."""
        pin = None
        for t in self.toks:
            if NUM_RE.fullmatch(t):
                q = parse_quantity(float_mark(t) or t, self.ctx, custom=False)
                if q and q[0] == 0 and q[1]:
                    pin = q[1]
        return pin

    def _peek(self, ahead=0):
        k = self.i + ahead
        return self.toks[k] if k < len(self.toks) else None

    def _take(self):
        t = self._peek()
        self.i += 1
        return t

    def _assign(self):
        """assign := PATH op= assign | expr      (right to left)"""
        if self._peek(1) in CALC_ASSIGN and self._peek() not in CALC_OPS + ("(", ")"):
            word, op = self._take(), self._take()
            if word.startswith(SYS_PREFIX):
                raise ConfError(f"'{word}' is a fact of this machine; it cannot be assigned")
            if NUM_RE.fullmatch(word):
                raise CalcSyntax(f"cannot assign to the number {word!r} in {self.text!r}")
            node, cur = self._lookup(word)
            new = self._apply(cur, op[0], self._assign())
            if not self.dry:
                self.overrides[id(node)] = new
                self.assigns.append((word, node, new, self.rests.get(id(node), "")))
            return new
        return self._expr()

    def _expr(self):
        v = self._term()
        while self._peek() in ("+", "-"):
            op = self._take()
            v = self._apply(v, op, self._term())
        return v

    def _term(self):
        v = self._factor()
        while self._peek() in ("*", "/"):
            op = self._take()
            v = self._apply(v, op, self._factor())
        return v

    def _factor(self):
        t = self._take()
        if t is None:
            raise CalcSyntax(f"incomplete expression {self.text!r}")
        if t in ("-", "+"):
            v = self._factor()
            return (-v[0] if t == "-" else v[0], v[1])
        if t == "(":
            v = self._assign()
            if self._take() != ")":
                raise CalcSyntax(f"missing ')' in {self.text!r}")
            return v
        if t in ("*", "/", ")") or t in CALC_ASSIGN:
            raise CalcSyntax(f"unexpected {t!r} in {self.text!r}")
        return self._operand(t)

    def _apply(self, v, op, w):
        (a, u), (b, x) = v, w
        if op in ("+", "-"):
            if not same_kind(u, x):
                raise ConfError(f"cannot {'add' if op == '+' else 'subtract'} "
                                f"{unit_name(u)} and {unit_name(x)} in {self.text!r}")
            unit = self._bigger(u, x)
            if unit and unit[0] == "time":  # a plain number next to a time: seconds
                a, b = (a * SECOND if u is None else a), (b * SECOND if x is None else b)
            return a + (b if op == "+" else -b), unit     # next to a size: bytes
        if op == "*":
            if u and x:
                raise ConfError(f"cannot multiply {unit_name(u)} by {unit_name(x)} "
                                f"in {self.text!r}")
            return a * b, u or x
        if b == 0:
            raise ConfError(f"division by zero in {self.text!r}")
        if x and not same_kind(u, x):
            raise ConfError(f"cannot divide {unit_name(u)} by {unit_name(x)} in {self.text!r}")
        return a / b, (None if x else u)    # quantity / quantity = ratio

    def _operand(self, word):
        if NUM_RE.fullmatch(word):
            q = parse_quantity(float_mark(word) or word, self.ctx)
            if q is None:
                raise CalcSyntax(f"{word!r} is not a number with a unit in {self.text!r}")
            return q
        return self._lookup(word)[1]

    def _entry(self, word):
        """The single setting `word` names."""
        try:
            segs = self.fmt.normalize(parse_path(word), self.root)
        except ConfError:
            raise CalcSyntax(f"{word!r} is neither a number nor a setting path")
        entries = [n for _, n in core.resolve(self.fmt, self.root, segs) if n.kind == "entry"]
        if not entries:
            raise NotFound(f"calculation: no setting '{word}' (use --raw to store "
                           "the text as it is)")
        if len(entries) > 1:
            raise ConfError(f"calculation: '{word}' has {len(entries)} values; pick one with [N]")
        return entries[0]

    def _lookup(self, word):
        """-> (node, value) of the setting `word` names (dry: a stand-in);
        sys:NAME is a fact of this machine (no node)."""
        if word.startswith(SYS_PREFIX):
            if self.dry:
                return None, (1.0, None)
            return None, parse_quantity(system_fact(word))
        if self.dry:
            try:
                self.fmt.normalize(parse_path(word))
            except ConfError:
                raise CalcSyntax(f"{word!r} is neither a number nor a setting path")
            return None, (1.0, None)
        node = self._entry(word)
        if id(node) in self.overrides:      # already assigned in this expression
            return node, self.overrides[id(node)]
        val = self.fmt.display(node)
        lead = leading_quantity(val, self.ctx)
        if lead is None:
            raise ConfError(f"calculation: {word} = {val!r} does not begin with a number")
        self.rests[id(node)] = lead[1]
        return node, lead[0]

    @staticmethod
    def _bigger(a, b):
        if a and b:
            return a if a[1] >= b[1] else b
        return a or b


def _calc_piece(fmt, root, piece):
    """The value of `piece` when it is a calculation of numbers, sizes,
    times, sys: facts and settings (1g*10, 256m * 4); else None.  Text with
    an operator that is not one (x*2, a/b) stays as it is, and so do plain
    numbers alone (1280*720, 1920/2): in a command line they are text, a
    size, a ratio; a calculation has a size or time unit, a sys: fact or a
    setting."""
    calc = Calc(fmt, root, piece)
    if calc.has_assign() or not calc.is_calc():
        return None
    words = [t for t in calc.toks if t not in CALC_OPS + ("(", ")")]
    if not all(is_number(float_mark(t) or t) or t.startswith(SYS_PREFIX)
               or is_setting(fmt, root, t) for t in words):
        return None
    if not any(t.startswith(SYS_PREFIX) or _has_unit(t) or not is_number(t)
               for t in words):                  # not is_number: a setting
        return None
    return calc.value()


def _has_unit(word):
    """'1g', '30s', '1fG' -> True; '42', '1.5' -> False."""
    q = parse_quantity(float_mark(word) or word, custom=False)
    return bool(q and q[1])


def calc_in_command(fmt, root, text, line):
    """The calculations in the values of a command-line argument evaluated:
    '-s malloc,1g*10' -> '-s malloc,10g'.  line=True: `text` is a whole
    command line, each of its arguments is done.  None when nothing changed."""
    from .tree import _value_spans, cmd_spans
    args = cmd_spans(text) if line else [(0, len(text))]
    out, at, changed = [], 0, False
    for i, (s, e) in enumerate(args):
        arg = text[s:e]
        spans = _value_spans(arg, i if line else 1) or []
        new, pos = [], 0
        for vs, ve in spans:
            got = _calc_piece(fmt, root, arg[vs:ve].strip())
            if got is not None:
                new += [arg[pos:vs], got]
                pos, changed = ve, True
        out += [text[at:s], "".join(new) + arg[pos:]]
        at = e
    return "".join(out) + text[at:] if changed else None
