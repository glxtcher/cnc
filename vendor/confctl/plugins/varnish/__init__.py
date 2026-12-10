"""--varnish: VCL (default.vcl).  The settings are the attributes of backend
and probe blocks and the entries of acl blocks; sub blocks are code, shown
and removed as a whole:

    backend[default].host             .host = "127.0.0.1";
    backend[default].probe.interval   .probe = { .interval = 5s; }
    probe[slow].interval
    acl[purge].ip[1]                  "127.0.0.1"; (set --add acl[purge].ip 10.0.0.0/8)
    sub[vcl_recv]                     the whole subroutine

Built on the nginx format, which reads the same 'name args { ... }' and
'statement;' structure: VCL adds // and /* */ comments, {"long strings"}
and '.name = value;' attributes."""
import re

from confctl.api import App, ConfError, Node, unquote

STRING_ATTRS = {"host", "port", "host_header", "url", "request", "path", "authority",
                "proxy_header", "via", "certificate", "ciphers"}
ATTR = re.compile(r"(\.([A-Za-z_]\w*)\s*=\s*)(.*?)(\s*;\s*)$", re.S)
ACL = re.compile(r"(.*?)(\s*;\s*)$", re.S)


def make_vcl(base):
    class Vcl(base):
        """VCL: nginx's block structure, VCL's comments, strings and attributes."""

        def commented_setting(self, raw, known=()):
            return None                         # comments in code stay comments

        def reformat(self, root, unit, align):
            return self.render(root)            # VCL is code: kept as written

        def _tokens(self, text):
            i, n = 0, len(text)
            while i < n:
                c, two = text[i], text[i:i + 2]
                if c.isspace():
                    i += 1
                elif c == "#" or two == "//":
                    j = text.find("\n", i)
                    j = n if j < 0 else j
                    yield "comment", i, j
                    i = j
                elif two == "/*":
                    j = text.find("*/", i + 2)
                    j = n if j < 0 else j + 2
                    yield "comment", i, j
                    i = j
                elif c in "{};" and two != '{"':
                    yield c, i, i + 1
                    i += 1
                else:
                    j = i
                    while j < n:
                        ch = text[j]
                        if text[j:j + 2] == '{"':          # {"long string"}
                            k = text.find('"}', j + 2)
                            j = n if k < 0 else k + 2
                        elif ch == '"':
                            k = text.find('"', j + 1)
                            j = n if k < 0 else k + 1
                        elif ch.isspace() or ch in "{};":
                            break
                        else:
                            j += 1
                    yield "word", i, min(j, n)
                    i = j

        def parse(self, text):
            root = super().parse(text)
            stack = [root]
            while stack:
                node = stack.pop()
                for c in node.children:
                    if c.kind == "section" and node is root and c.name == "sub":
                        body = Node("comment", raw=self._emit(c, []))   # code: one piece
                        body.ws = ""
                        c.children = [body]
                    elif c.kind == "section":
                        if c.name.startswith(".") and c.args.strip() == "=":
                            c.name, c.args = c.name[1:], ""     # .probe = { ... }
                        stack.append(c)
                    elif c.kind != "entry" or not c.text:
                        continue
                    elif node is not root and node.name == "acl":   # "10.0.0.0"/8;
                        m = ACL.match(c.text)
                        if m:
                            c.name, c.args = "ip", "acl"
                            c.pre, c.value, c.post = "", m.group(1), m.group(2)
                    elif c.text.startswith("."):                    # .host = "x";
                        m = ATTR.match(c.text)
                        if m:
                            c.name, c.args = m.group(2), "attr"
                            c.pre, c.value, c.post = m.group(1), m.group(3), m.group(4)
            return root

        def _emit(self, node, out):
            for c in node.children:
                out.append(c.ws)
                if c.kind == "comment":
                    out.append(c.raw)
                elif c.kind == "entry":
                    if c.text is not None:
                        out.append(c.text)
                    elif c.args == "attr":
                        out.append(f".{c.name} = {c.value};")
                    elif c.args == "acl":
                        out.append(f"{c.value};")
                    else:
                        out.append(f"{c.name}{' ' + c.value if c.value else ''};")
                elif c.kind == "section":
                    out.append(c.text if c.text is not None
                               else f"{c.name}{' ' + c.args if c.args else ''} {{")
                    self._emit(c, out)
                    out.append(c.close + "}")
            return "".join(out)

        def render(self, root):
            return self._emit(root, []) + root.close

        def display(self, node):
            v = super().display(node)
            if node.args == "acl":                  # ! "10.0.0.0"/8 -> !10.0.0.0/8
                return re.sub(r'\s+|"', "", v)
            if node.args != "attr":
                return v
            strings = re.findall(r'"[^"]*"', v)
            if len(strings) > 1 and re.fullmatch(r'\s*("[^"]*"\s*)+', v):
                return " ".join(strings)            # "line 1" "line 2"
            return unquote(v)

        def matches(self, node, sel):
            if node.kind == "entry" and node.args in ("attr", "acl"):
                return self.display(node) == unquote(sel)
            return super().matches(node, sel)

        def place(self, root, parent, pos, node):
            if parent is not root and parent.name == "sub":
                raise ConfError("sub blocks are code: confctl shows and removes them whole")
            decl = ("backend", "probe", "acl")
            if parent is root and node.kind == "section" and node.name in decl:
                last = [k for k, c in enumerate(root.children)      # declared before
                        if c.kind == "section" and c.name in decl]  # the subs use them
                if last and pos > last[-1]:
                    pos = last[-1] + 1
            super().place(root, parent, pos, node)

        def encode_setting(self, name, value):
            if name == "ip":                        # acl entry: !10.0.0.0/8
                m = re.fullmatch(r'\s*(!?)\s*"?([^"/\s]+)"?\s*(/\d+)?\s*', value)
                if not m:
                    raise ConfError(f"'{value}' is no acl entry (host, IP or IP/bits)")
                return f'{m.group(1) and "! "}"{m.group(2)}"{m.group(3) or ""}'
            if value[:1] == '"' or not (name in STRING_ATTRS or re.search(r'[\s"]', value)):
                return value                    # 5s, 300, true, a probe name
            if '"' in value:
                return '{"' + value + '"}'
            return f'"{value}"'

        def new_entry(self, name, value, depth):
            if depth == 0:
                raise ConfError(f"'{name}' must be inside a block, e.g. backend[NAME].{name}")
            n = Node("entry", name, value=value)
            n.args = "acl" if name == "ip" else "attr"
            return n

        def new_section(self, name, sel, depth):
            if depth == 0 and name in ("backend", "probe", "acl", "sub") and not sel:
                raise ConfError(f"{name} needs a name, e.g. {name}[default]")
            if depth > 0:                           # inside a block only .probe = { }
                if name != "probe" or sel:
                    raise ConfError("only .probe is a block inside a block in VCL")
                n = Node("section", "probe", "")
                n.text = ".probe = {"
                return n
            return Node("section", name, unquote(sel) if sel else "")

    return Vcl


def register(confctl):
    if "nginx" not in confctl.formats:
        raise ConfError("needs the nginx plugin (the VCL format builds on it)")
    confctl.add_format("vcl", make_vcl(type(confctl.formats["nginx"]))())
    confctl.add_app(App(name="varnish", description="Varnish VCL", format="vcl",
                        units=("varnish",), restart=(),     # VCL: always a reload (varnishd -a: the unit)
                        files=["/etc/varnish/default.vcl"],
                        validate=["varnishd", "-C", "-f", "{file}"]))
