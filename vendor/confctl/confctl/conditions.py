"""Conditions: test EXPR, --if / --unless, [?EXPR] selectors."""
import re

from . import core
from .calc import float_mark, quantity_pair
from .sysfacts import SYS_PREFIX, system_fact
from .tree import ConfError, parse_path

COND_OPS = ("==", "!=", "<=", ">=", "=~", "!~", "&&", "||", "<", ">", "=", "!")
CMP_OPS = {"==", "!=", "<", "<=", ">", ">=", "=~", "!~"}
TRUTHY = {"yes", "true", "on", "1", "enabled", "enable"}
FALSY = {"no", "false", "off", "0", "disabled", "disable"}


def is_cond(sel):
    return sel is not None and sel.startswith("?")


def cond_tokens(text):
    """-> [(kind, text)] with kind in op | word | str"""
    i, n, out = 0, len(text), []
    while i < n:
        c = text[i]
        if c.isspace():
            i += 1
            continue
        if out and out[-1] in (("op", "=~"), ("op", "!~")) and c not in "\"'" \
                and not any(text.startswith(o, i) for o in COND_OPS):   # =~= x: a typo
            j, depth = i, 0                 # a bare regex runs to the next blank, so it
            while j < n and not text[j].isspace() and \
                    not text.startswith(("&&", "||"), j):   # may hold = < > ! (feature=)
                if text[j] == "(":
                    depth += 1
                elif text[j] == ")":
                    if depth == 0:          # closes the condition's own group
                        break
                    depth -= 1
                j += 1
            out.append(("word", text[i:j]))
            i = j
            continue
        if c in "()":
            out.append(("op", c))
            i += 1
        elif (op := next((o for o in COND_OPS if text.startswith(o, i)), None)):
            out.append(("op", "==" if op == "=" else op))
            i += len(op)
        elif c in "\"'":
            j, buf = i + 1, ""
            while j < n and text[j] != c:
                if text[j] == "\\" and j + 1 < n:
                    # only \" (\') is an escape; other backslashes are kept,
                    # so regexes like "\.php$" or "\btest\b" work as written
                    buf += text[j + 1] if text[j + 1] == c else text[j:j + 2]
                    j += 2
                else:
                    buf += text[j]
                    j += 1
            if j >= n:
                raise ConfError(f"unterminated string in condition: {text!r}")
            out.append(("str", buf))
            i = j + 1
        else:                               # path or bare value, bracket-aware
            j, depth = i, 0
            while j < n:
                ch = text[j]
                if ch == "[":
                    depth += 1
                elif ch == "]":
                    depth -= 1
                elif depth == 0 and (ch.isspace() or ch in "()" or any(
                        text.startswith(o, j) for o in COND_OPS if o not in ("!", "&&", "||"))
                        or text.startswith("&&", j) or text.startswith("||", j)):
                    break
                j += 1
            out.append(("word", text[i:j]))
            i = j
    return out


def _num(s):
    try:
        return float(s)
    except (TypeError, ValueError):
        return None


def _ver(s):
    m = re.fullmatch(r"v?(\d+(?:\.\d+)+)", s.strip())
    return tuple(int(x) for x in m.group(1).split(".")) if m else None


def compare(a, op, b, rx=None):
    a = "" if a is None else a
    if op == "=~":
        return rx.search(a) is not None
    if op == "is":
        v, kind = a.strip().lower(), b.lower()
        tests = {"true": v in TRUTHY, "false": v in FALSY, "empty": v == "",
                 "number": _num(a) is not None}
        if kind not in tests:
            raise ConfError(f"'is' expects true, false, empty or number, not {b!r}")
        return tests[kind]
    x, y = _num(a), _num(b)
    if x is None or y is None:              # quantities: 512M < 1G, 90s > 1m
        pair = quantity_pair(a, b)
        if pair:
            x, y = pair
    if x is None or y is None:
        x, y = _ver(a), _ver(b)
        if x is None or y is None:
            x, y = a, b
    return {"==": x == y, "<": x < y, "<=": x <= y, ">": x > y, ">=": x >= y}[op]


class Cond:
    """Compiles a condition string into a predicate over a context node."""

    def __init__(self, fmt, text):
        self.fmt, self.text = fmt, text
        self.toks, self.i = cond_tokens(text), 0
        if not self.toks:
            raise ConfError("empty condition")
        self.top, self.anchor = None, ()
        self.fn = self._or()
        if self.i < len(self.toks):
            raise ConfError(f"unexpected {self.toks[self.i][1]!r} in condition {text!r}")

    def __call__(self, ctx, anchor=()):
        """anchor: the blocks of a set/rm target, see core.resolve()."""
        self.top, self.anchor = ctx, anchor
        return self.fn(ctx)

    # -- token helpers
    def _peek(self):
        return self.toks[self.i] if self.i < len(self.toks) else (None, None)

    def _accept(self, *vals):
        kind, val = self._peek()
        if kind in ("op", "word") and val in vals:
            self.i += 1
            return True
        return False

    def _expect(self, val):
        if not self._accept(val):
            raise ConfError(f"expected {val!r} in condition {self.text!r}")

    def _path(self):
        paren = self._accept("(")
        kind, val = self._peek()
        if kind != "word":
            raise ConfError(f"expected a setting path in condition {self.text!r}")
        self.i += 1
        if paren:
            self._expect(")")
        return val

    def _literal(self):
        kind, val = self._peek()
        if kind not in ("word", "str"):
            raise ConfError(f"expected a value in condition {self.text!r}")
        self.i += 1
        return val

    # -- grammar
    def _or(self):
        f = self._and()
        while self._accept("or", "||"):
            g = self._and()
            f = (lambda a, b: lambda c: a(c) or b(c))(f, g)
        return f

    def _and(self):
        f = self._not()
        while self._accept("and", "&&"):
            g = self._not()
            f = (lambda a, b: lambda c: a(c) and b(c))(f, g)
        return f

    def _not(self):
        if self._accept("not", "!"):
            f = self._not()
            return lambda c: not f(c)
        return self._primary()

    def _primary(self):
        if self._accept("("):
            f = self._or()
            self._expect(")")
            return f
        if self._accept("exists"):
            p = self._path()
            return lambda c: bool(self._values(c, p))
        if self._accept("missing"):
            p = self._path()
            return lambda c: not self._values(c, p)
        if self._accept("count"):
            p = self._path()
            op = self._cmp_op(required=True)
            n = self._literal()
            if _num(n) is None:
                raise ConfError(f"count needs a number, not {n!r}")
            return lambda c: compare(str(len(self._values(c, p))), op, n)
        quant = "all" if self._accept("all") else ("any" if self._accept("any") else None)
        p = self._path()
        op = self._cmp_op(required=quant is not None)
        if op is None:                      # bare PATH == exists PATH
            return lambda c: bool(self._values(c, p))
        negate = False
        if op == "is" and self._accept("not"):
            negate = True
        elif op in ("!=", "!~"):            # "no value matches"
            op, negate, quant = {"!=": "==", "!~": "=~"}[op], True, "any"
        kind, val = self._peek()
        if kind == "op" and val not in "()":
            raise ConfError(f"'{op}' must be followed by a value in condition {self.text!r}; "
                            "comparisons: == != =~ !~ < <= > >=; also: and or not exists "
                            "missing count all any")
        quoted = self._peek()[0] == "str"
        lit = self._literal()
        if not quoted and lit.startswith(SYS_PREFIX) and op != "=~":
            lit = system_fact(lit)          # sys:NAME on the right: its number
        elif not quoted and op != "=~":
            lit = float_mark(lit) or lit    # 1fG compares as 1G
        rx = None
        if op == "=~":
            try:
                rx = re.compile(lit)
            except re.error as e:
                raise ConfError(f"bad regular expression {lit!r}: {e}")
        agg = all if quant == "all" else any

        def test(c):
            vals = self._values(c, p)
            ok = bool(vals) and agg(compare(v, op, lit, rx) for v in vals)
            return not ok if negate else ok
        return test

    def _cmp_op(self, required=False):
        kind, val = self._peek()
        if (kind == "op" and val in CMP_OPS) or (kind == "word" and val == "is"):
            self.i += 1
            return val
        if required:
            raise ConfError(f"expected a comparison operator in condition {self.text!r}")
        return None

    def _values(self, ctx, path):
        fmt = self.fmt
        if path.startswith(SYS_PREFIX):
            return [system_fact(path)]
        if path == "@":
            nodes = [ctx]
        else:
            anchor = self.anchor if ctx is self.top else ()
            nodes = [n for _, n in core.resolve(fmt, ctx, fmt.normalize(parse_path(path), ctx), anchor)]
        return [fmt.display(n) if n.kind == "entry" else fmt.sel_key(n) for n in nodes]
