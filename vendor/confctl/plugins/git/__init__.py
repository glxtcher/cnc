"""--git: git config files, [section "subsection"] and [include] path."""
from confctl.api import App, Ini


class GitConfig(Ini):
    """remote.origin.url is remote[origin].url; [include] path = FILE pulls
    in another file."""
    fmt_unit = "\t"                         # fmt: a tab, as git config writes

    def include_targets(self, parent, node):
        if (node.kind == "entry" and parent is not None and parent.kind == "section"
                and parent.name.lower() == "include" and node.name.lower() == "path"
                and node.value):
            return [(self.display(node), None)]
        return None


def register(confctl):
    confctl.add_format("git", GitConfig(indent="\t", sep=" = ", subsections=True,
                                        root_entries=False, comments="#;", quotes=True,
                                        fmt_indent=True))
    confctl.add_app(App(name="git", description="Git user config", format="git",
                        files=["~/.gitconfig", "~/.config/git/config"],
                        validate=["git", "config", "--file", "{file}", "--list"],
                        lint_rules=(("insecure", "sslVerify", r"^\s*(false|no|off|0)\s*$",
                                     "TLS certificates are not checked"),)))
