"""The `.toy` project file: what it records, and how it is read.

Every toyengine project is identified by one `.toy` file at its root, which names the CMake
target the project builds and the engine it builds against. It is flat YAML on purpose -- a
`section:` with indented `key: value` lines under it, one scalar per key, nothing nested
further -- because three separate readers parse it and only one of them is in a language with
a YAML library: this module, the `toy_get` awk function in a project's `.toyenv.sh`, and the
same function in `tools/toyhub`.

    format: toyproject
    version: 1
    target: mygame                 # build/mygame, build/mygame_editor
    engine:
      source: git@github.com:cooparobla/toyengine.git
      ref: main                    # commit, tag or branch the engine sits at
      link: /home/me/git/toyengine # where the engine is (absolute: shared; relative: its own)
      mode: linked                 # linked | worktree | own
      branch: mygame               # worktree / own: the branch this project's engine work is on

So this reader is deliberately the same shape as the awk one, inline `# comments` and optional
quoting included, rather than a general YAML parse that would accept documents the other two
silently misread.

## Writing

This module reads. `tools/toyhub` writes the `engine:` block -- `toyhub link`, `toyhub
worktree`, `toyhub own` and `toyhub upgrade` each rewrite it as part of putting the engine they
describe in place, and an engine block that does not match what is actually on disk is the one
failure mode worth avoiding here. `ENGINE_MODES` documents what each mode means.
"""

import pathlib

#: What each `engine.mode` means for where the engine is and who else sees edits to it.
ENGINE_MODES = {
    "linked": "shares a toyengine checkout with every other linked project on this machine",
    "worktree": "its own git worktree of a local checkout, on its own branch, inside the project",
    "own": "its own clone of the engine, inside the project, independent of this machine",
    "pinned": "no engine of its own: ./setup.sh clones engine.ref into .libs/toyengine",
}


def parse(text):
    """Reads a `.toy` document into a flat `{"key": value, "section.key": value}` mapping.

    Mirrors the `toy_get` awk function in `.toyenv.sh` and `tools/toyhub`, which is the point:
    a key this returns is a key those read the same way. Comments, blank lines and anything
    without a `:` are skipped, an inline `# comment` is stripped, and one layer of surrounding
    quotes is removed. Keys at indent zero are sections; indented keys belong to the section
    above them.

    Args:
        text (str): The file's contents.

    Returns:
        dict: Every key found, the first occurrence winning, as it does in awk.
    """
    found = {}
    section = ""
    for raw in text.splitlines():
        line = raw
        if line.lstrip().startswith("#"):
            continue
        cut = _inline_comment(line)
        if cut is not None:
            line = line[:cut]
        if not line.strip():
            continue
        indent = len(line) - len(line.lstrip(" "))
        body = line.lstrip(" ")
        if ":" not in body:
            continue
        key, _, value = body.partition(":")
        key = key.strip()
        value = value.strip()
        if len(value) >= 2 and value[0] == value[-1] and value[0] in "\"'":
            value = value[1:-1]
        if indent == 0:
            section = key
            full = key
        else:
            full = f"{section}.{key}" if section else key
        found.setdefault(full, value)
    return found


def _inline_comment(line):
    """The index at which an inline ` # comment` starts, or None when there is not one."""
    for i, char in enumerate(line):
        if char == "#" and i > 0 and line[i - 1] in " \t":
            return i - 1
    return None


class ToyFile:
    """One project's `.toy` file.

    Args:
        path (str | pathlib.Path): The file to read.

    Raises:
        FileNotFoundError: If `path` does not exist.
    """

    def __init__(self, path):
        self.path = pathlib.Path(path)
        self.keys = parse(self.path.read_text())

    def get(self, key, default=""):
        """One scalar, by `key` or `section.key`.

        Args:
            key (str): The key, e.g. `"target"` or `"engine.branch"`.
            default (str): What to return when the key is absent or empty.

        Returns:
            str: The value, or `default`.
        """
        return self.keys.get(key) or default

    @property
    def target(self):
        """str: The CMake target and executable name the project builds."""
        return self.get("target")

    @property
    def engine_source(self):
        """str: The git remote a project's own engine is cloned from and pushed to."""
        return self.get("engine.source")

    @property
    def engine_ref(self):
        """str: The commit, tag or branch the engine sits at."""
        return self.get("engine.ref")

    @property
    def engine_link(self):
        """str: Where the engine is -- absolute for a shared checkout, project-relative for the
        project's own. Empty in `pinned` mode."""
        return self.get("engine.link").rstrip("/")

    @property
    def engine_branch(self):
        """str: The engine branch this project's engine work goes on (`worktree` / `own`)."""
        return self.get("engine.branch")

    @property
    def engine_mode(self):
        """str: One of the keys of `ENGINE_MODES`.

        Taken from `engine.mode` when it is there. A `.toy` written before that key existed is
        read from its `link:` alone, exactly as `tools/toyhub`'s `engine_mode` does it: absolute
        is `linked`, relative is `own`, and none at all is `pinned`.
        """
        mode = self.get("engine.mode")
        if mode:
            return mode
        link = self.engine_link
        if not link:
            return "pinned"
        return "linked" if link.startswith("/") else "own"

    @property
    def engine_path(self):
        """pathlib.Path | None: The engine checkout `engine.link` names, resolved against the
        project root. None in `pinned` mode, where there is no link to resolve."""
        link = self.engine_link
        if not link:
            return None
        path = pathlib.Path(link)
        return path if path.is_absolute() else self.path.parent / path

    def describe_engine(self):
        """A one-line summary of the engine this project builds, for a listing.

        Returns:
            str: e.g. `"worktree: engine (mygame)"`.
        """
        mode = self.engine_mode
        link = self.engine_link
        branch = f" ({self.engine_branch})" if self.engine_branch else ""
        if mode == "linked":
            return f"linked: {link}"
        if mode in ("worktree", "own"):
            return f"{mode}: {link}{branch}"
        return self.engine_ref[:12] if self.engine_ref else "(no engine pin)"

    def __repr__(self):
        return f"ToyFile({str(self.path)!r})"
