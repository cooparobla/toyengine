"""Bringing an existing project's scripts up to date with the engine's project template.

`templates/project/` in the engine holds what a project is made of besides its own content: the
`build.sh` / `run.sh` / `editor.sh` / `setup.sh` / `clean.sh` / `package.sh` scripts, the
`.toyenv.sh` they all source, `bin/toypy` and `bin/toyproject`, and the starter `CMakeLists.txt`,
`.toy`, `README.md`, `CLAUDE.md` and `src/game_module.cpp`.

`tools/toyhub new` and `toyhub add` lay that template down, and both **deliberately never
overwrite a file that is already there** -- which is right when setting a folder up around
content that already exists, and is also why a project made months ago still runs the scripts
of that month. When `.toyenv.sh` learns a new helper, or `build.sh` learns to cap its job count
by installed RAM, an existing project does not get it. There was no way to ask for it short of
reading the template and copying by hand.

That is what this module is: a comparison of a project's template-derived files against the
engine's current template, and the write that closes the gap.

## Who owns which file

| Policy | Files | On sync |
|---|---|---|
| `MANAGED` | the scripts, `.toyenv.sh`, `bin/*` | written when missing, refreshed when stale, held back when the project has edited it |
| `SEED` | `.toy`, `CMakeLists.txt`, `README.md`, `CLAUDE.md` | written when missing, never touched again |
| `MERGE` | `.gitignore` | missing lines appended, existing ones left alone |
| `STARTER` | `src/game_module.cpp` | written only into a project with no C++ of its own |

## Stale, or edited on purpose?

A `MANAGED` file that differs from the current template is one of two things, and the contents
alone cannot say which: an untouched copy of an **older** template, or one the project has
**edited**. Treating an edit as staleness overwrites work -- planetlandia had written its own
scene-path guidance into `run.sh` and its `bake` tool into `bin/README.md`, and a refresh took
both out.

So the engine's own git history decides it. A project's copy whose contents match *some* past
revision of that template file is an older copy nobody touched, and fast-forwarding it is safe
(`stale`). One matching no revision the template ever had carries edits (`customized`): it is
reported, and only `--force` overwrites it. When no history is available at all, a difference is
`customized` -- the safe half of an undecidable question.

`SEED` is the project's to edit -- its CMake target list, its own agent notes -- so a difference
there is not staleness and is never reported as a problem. `STARTER` goes further: an example
module is a starting point for an empty project and a duplicate `TOY_MODULE()` in a project that
already has one, so it is skipped the moment `src/` holds a `.cpp`. `MANAGED` files are the
engine's, and a project that has edited one anyway says so in its `.toy`:

    template:
      keep: build.sh, package.sh     # sync leaves these alone

## What a refresh does not touch

Nothing outside this file list: no `assets/`, no `src/` beyond the starter module, and nothing
about the engine. Switching a project's engine is `tools/toyhub`'s (see `toyproject.hub`), and
the `.toy` file's `engine:` block is written only there.
"""

import difflib
import pathlib
import re
import stat

#: Files the engine owns: refreshed by a sync, because keeping them current is the point.
MANAGED = "managed"

#: Files written once and then the project's own: a difference is an edit, not staleness.
SEED = "seed"

#: Files whose lines are merged rather than replaced.
MERGE = "merge"

#: An example the engine writes into an EMPTY project and never again: a starter `TOY_MODULE()`.
#: A project that already has C++ of its own has a module registration somewhere in it, and a
#: second one declaring the same example component is not a starting point, it is a collision.
STARTER = "starter"

#: Every file of the project template, and who owns it after the project exists. A path the
#: template gains that is not listed here is treated as `SEED` -- written when missing, never
#: overwritten -- which is the safe half of the choice.
POLICY = {
    "build.sh": MANAGED,
    "run.sh": MANAGED,
    "editor.sh": MANAGED,
    "setup.sh": MANAGED,
    "clean.sh": MANAGED,
    "package.sh": MANAGED,
    ".toyenv.sh": MANAGED,
    "bin/toypy": MANAGED,
    "bin/toyproject": MANAGED,
    "bin/README.md": MANAGED,
    ".gitignore": MERGE,
    "project.toy": SEED,
    "CMakeLists.txt": SEED,
    "README.md": SEED,
    "CLAUDE.md": SEED,
    "src/game_module.cpp": STARTER,
}

#: The suffix a refreshed file's previous contents are kept under.
BACKUP_SUFFIX = ".toybak"

#: What a comparison found for one file.
#:
#: `same` needs nothing; `missing` is written by a sync; `stale` is a `MANAGED` file that
#: differs and whose contents are a version the template really did publish once, so a sync
#: fast-forwards it; `customized` is a `MANAGED` file that differs and matches NO past version,
#: so the project edited it and only `--force` overwrites it; `yours` is a `SEED` file that
#: differs; `kept` is a `MANAGED` file the `.toy` asks to skip; `declined` is a `STARTER`
#: example a project with C++ of its own has no use for.
STATES = ("same", "missing", "stale", "customized", "yours", "kept", "declined")


def target_name(folder_name):
    """The CMake target a project folder's name produces.

    Lower-cased, every run of other characters collapsed to `_`, and never starting with a digit
    or colliding with the engine's own target prefix. The same derivation `tools/toyhub`'s
    `scaffold` does, because the `.toy` it writes is what names `build/<target>`.

    Args:
        folder_name (str): The project folder's name.

    Returns:
        str: A valid CMake target and C identifier, `"game"` when nothing usable is left.
    """
    target = re.sub(r"[^a-z0-9_]+", "_", folder_name.lower()).strip("_")
    if not target:
        return "game"
    if target[0].isdigit():
        target = f"game_{target}"
    if target == "toyengine" or target.startswith("toyengine_"):
        target = f"game_{target}"
    return target


def branch_name(folder_name):
    """The git branch name an engine worktree for a project folder defaults to.

    The same derivation `tools/toyhub`'s `branch_name` does, so this package predicts the branch
    `toyhub worktree` will make rather than guessing at it.

    Args:
        folder_name (str): The project folder's name.

    Returns:
        str: A branch name, empty when nothing usable is left (pass `--branch` then).
    """
    name = re.sub(r"[^a-z0-9._/-]+", "-", folder_name.lower())
    return name.strip("-./")


def template_dir(engine):
    """The project template inside an engine checkout.

    Args:
        engine (str | pathlib.Path): The engine checkout.

    Returns:
        pathlib.Path: `<engine>/templates/project`.

    Raises:
        FileNotFoundError: If the template is not there.
    """
    folder = pathlib.Path(engine) / "templates" / "project"
    if not folder.is_dir():
        raise FileNotFoundError(f"{folder} is missing -- is {engine} a full engine checkout?")
    return folder


def template_files(engine):
    """Every file of the project template, as paths relative to it.

    Args:
        engine (str | pathlib.Path): The engine checkout.

    Returns:
        list: Relative POSIX paths, sorted, dotfiles included.
    """
    folder = template_dir(engine)
    return sorted(str(p.relative_to(folder).as_posix())
                  for p in folder.rglob("*") if p.is_file())


def render(engine, rel, name, target, source, ref):
    """One template file with its placeholders substituted.

    Args:
        engine (str | pathlib.Path): The engine checkout holding the template.
        rel (str): The file, relative to the template directory.
        name (str): The project's name, which is always its folder's name (`@NAME@`).
        target (str): The CMake target (`@TARGET@`).
        source (str): The engine git remote (`@SOURCE@`).
        ref (str): The engine ref (`@REF@`).

    Returns:
        str: The file's contents as they belong in the project.
    """
    text = (template_dir(engine) / rel).read_text()
    for token, value in (("@NAME@", name), ("@TARGET@", target),
                         ("@SOURCE@", source), ("@REF@", ref)):
        text = text.replace(token, value)
    return text


class Change:
    """What a sync found, and would do, for one template file.

    Args:
        rel (str): The file, relative to the project root (and to the template).
        dest (pathlib.Path): Where it belongs in the project.
        state (str): One of `STATES`.
        policy (str): `MANAGED`, `SEED`, `MERGE` or `STARTER`.
        text (str): The contents it would be written with.
        added (list): For a `MERGE` file, the lines that would be appended.
    """

    def __init__(self, rel, dest, state, policy, text="", added=()):
        self.rel = rel
        self.dest = dest
        self.state = state
        self.policy = policy
        self.text = text
        self.added = list(added)

    @property
    def writes(self):
        """bool: Whether applying the plan changes this file."""
        return self.state == "missing" or self.state == "stale" or bool(self.added)

    def diff(self, context=3):
        """A unified diff from what the project has to what a sync would write.

        Args:
            context (int): Lines of context either side.

        Returns:
            str: The diff, empty when the file would not change.
        """
        if not self.writes:
            return ""
        old = self.dest.read_text().splitlines() if self.dest.is_file() else []
        if self.added:
            new = old + self.added
        else:
            new = self.text.splitlines()
        return "\n".join(difflib.unified_diff(
            old, new, fromfile=f"a/{self.rel}", tofile=f"b/{self.rel}",
            lineterm="", n=context))

    def __repr__(self):
        return f"Change({self.rel!r}, {self.state!r})"


def _kept(toy):
    """The `MANAGED` files a project's `.toy` asks a sync to leave alone.

    Args:
        toy (toyproject.toyfile.ToyFile | None): The project's `.toy`, or None.

    Returns:
        set: Relative paths, empty when the key is absent.
    """
    if toy is None:
        return set()
    raw = toy.get("template.keep")
    return {part.strip() for part in raw.replace(",", " ").split() if part.strip()}


def plan(root, engine, toy=None, only=(), unmodified=None):
    """Compares a project's template-derived files against the engine's current template.

    Args:
        root (str | pathlib.Path): The project root.
        engine (str | pathlib.Path): The engine checkout to compare against.
        toy (toyproject.toyfile.ToyFile): The project's `.toy`, which supplies the target the
            template renders with and any `template.keep` list. Derived from the folder name
            when not given, which is what a folder that is not a project yet has.
        only (list): Restrict the plan to these relative paths. Empty means all of them.
        unmodified (callable): `(rel, dest) -> bool` -- whether a differing `MANAGED` file is an
            untouched copy of an OLDER template rather than one the project has edited. The two
            are indistinguishable by content alone, and guessing "older" overwrites work, so
            this decides between the `stale` and `customized` states. Supplied by
            `toyproject.cli.manage` from the engine's git history. When not given, every
            difference is `stale` -- the caller is saying it has no provenance to go on.

    Returns:
        list: One `Change` per template file, in template order.
    """
    root = pathlib.Path(root)
    name = root.name
    target = (toy.target if toy else "") or target_name(name)
    source = (toy.engine_source if toy else "") or ""
    ref = (toy.engine_ref if toy else "") or "main"
    keep = _kept(toy)
    wanted = {str(pathlib.PurePosixPath(p)) for p in only}

    out = []
    for rel in template_files(engine):
        # The template's project.toy becomes <target>.toy in the project, which is also the file
        # that identifies it -- so it is only ever written for a folder that has no .toy at all.
        dest_rel = f"{target}.toy" if rel == "project.toy" else rel
        if wanted and dest_rel not in wanted and rel not in wanted:
            continue
        policy = POLICY.get(rel, SEED)
        dest = root / dest_rel
        text = render(engine, rel, name, target, source or "", ref)
        if policy == MERGE:
            added = _merge_lines(dest, text)
            state = "same" if not added else "stale"
            out.append(Change(dest_rel, dest, state, policy, text, added))
            continue
        if not dest.exists():
            state = "declined" if policy == STARTER and _has_sources(root) else "missing"
            out.append(Change(dest_rel, dest, state, policy, text))
            continue
        current = dest.read_text()
        if current == text:
            state = "same"
        elif policy in (SEED, STARTER):
            state = "yours"
        elif dest_rel in keep or rel in keep:
            state = "kept"
        elif unmodified is None or unmodified(rel, dest):
            state = "stale"
        else:
            state = "customized"
        out.append(Change(dest_rel, dest, state, policy, text))
    return out


def _has_sources(root):
    """Whether a project has C++ of its own, and so needs no starter module.

    Args:
        root (pathlib.Path): The project root.

    Returns:
        bool: True when any `.cpp` exists under `src/`.
    """
    src = root / "src"
    return src.is_dir() and any(src.rglob("*.cpp"))


def _merge_lines(dest, text):
    """The lines of a `MERGE` file's template that the project's copy does not already have.

    Comment and blank lines are carried along with the first new entry below them, so an
    appended `.gitignore` rule arrives with the comment that explains it rather than bare.

    Args:
        dest (pathlib.Path): The project's copy, which need not exist.
        text (str): The rendered template.

    Returns:
        list: Lines to append, empty when the project's copy already covers the template.
    """
    if not dest.is_file():
        return text.splitlines()
    have = {line.strip() for line in dest.read_text().splitlines() if line.strip()}
    pending = []
    out = []
    for line in text.splitlines():
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            pending.append(line)
            continue
        if stripped in have:
            pending = []
            continue
        out.extend(pending)
        pending = []
        out.append(line)
    return out


def apply(changes, engine, backup=True):
    """Writes the changes a plan found.

    A `MANAGED` file that is being refreshed has its previous contents kept beside it under
    `BACKUP_SUFFIX` first, so a project that had quietly edited one can get it back. The
    template's executable bit is carried over, which is what makes a freshly written `build.sh`
    runnable.

    Args:
        changes (list): `Change` objects, as `plan()` returns.
        engine (str | pathlib.Path): The engine checkout the template came from, for file modes.
        backup (bool): Keep a `.toybak` copy of each refreshed file.

    Returns:
        list: The `Change` objects that were written, in order.
    """
    folder = template_dir(engine)
    written = []
    for change in changes:
        if not change.writes:
            continue
        change.dest.parent.mkdir(parents=True, exist_ok=True)
        if change.added:
            existing = change.dest.read_text() if change.dest.is_file() else ""
            joined = "\n".join(change.added)
            if existing and not existing.endswith("\n"):
                existing += "\n"
            change.dest.write_text(f"{existing}{joined}\n")
            written.append(change)
            continue
        if backup and change.dest.is_file():
            change.dest.with_name(change.dest.name + BACKUP_SUFFIX).write_text(
                change.dest.read_text())
        change.dest.write_text(change.text)
        source = folder / ("project.toy" if change.rel.endswith(".toy") else change.rel)
        if source.is_file() and source.stat().st_mode & stat.S_IXUSR:
            mode = change.dest.stat().st_mode
            change.dest.chmod(mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
        written.append(change)
    return written
