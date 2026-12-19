"""Where the engine is, which projects exist, and how to drive `tools/toyhub`.

Three things a command-line tool for managing projects needs before it can do anything, and
none of them are this package's to invent -- they already exist and are already shared:

| Question | Authority |
|---|---|
| where is the engine checkout? | the one this package is installed inside (`python/` is in it) |
| which projects exist? | `~/.toyengine/projects.yaml`, written by `tools/toyhub` and the hub |
| create / register / move a project's engine | `tools/toyhub`, run as a subprocess |

## Why toyhub rather than a rewrite

`tools/toyhub` is the single implementation of every operation that changes a project's engine:
creating one, switching it between the three engine modes (`linked`, `worktree`, `own`), and
dismantling the mode it was in on the way. The GUI hub (`build/toyengine_hub`) drives that same
script rather than duplicating it, and so does this package. `Toyhub.run()` is the whole bridge.

Reimplementing any of it in Python would mean two definitions of what a project is, which is
exactly the failure the hub already avoids by shelling out. What this package adds on top is in
`toyproject.template` and `toyproject.doctor`: bringing an existing project's scripts up to
date, and reporting on a project's state. Neither has an implementation anywhere else.

## Git

Every git invocation goes through a `Git` instance, which callers may substitute. That keeps the
subprocess boundary in one place and lets the worktree survey be tested without a repository.
"""

import os
import pathlib
import subprocess

#: The public remote a project records as `engine.source`, matching `tools/toyhub`.
ENGINE_SOURCE = "git@github.com:cooparobla/toyengine.git"

#: Where a project's own engine (a worktree or a clone) goes inside it, matching `tools/toyhub`.
ENGINE_SUBDIR = "engine"

#: The project list shared with `tools/toyhub` and the GUI hub (`src/hub/hub_core.h`).
REGISTRY = pathlib.Path.home() / ".toyengine" / "projects.yaml"


class ToyhubError(RuntimeError):
    """Raised when `tools/toyhub` cannot be found, or exits non-zero."""


def is_toyengine_checkout(path):
    """Whether `path` holds a toyengine checkout, by the same test `tools/toyhub` uses.

    Args:
        path (str | pathlib.Path): A directory, which need not exist.

    Returns:
        bool: True when it has a `CMakeLists.txt` and a `src/toyengine/`.
    """
    root = pathlib.Path(path)
    return (root / "CMakeLists.txt").is_file() and (root / "src" / "toyengine").is_dir()


def find_engine(start=None):
    """Locates the engine checkout this package belongs to.

    This file lives at `<engine>/python/src/toyproject/hub.py`, so the checkout is four parents
    up -- which holds whether the package is imported from the source tree, run through
    `uv run --project <engine>/python`, or reached from a project through the
    `.libs/toyengine/python` symlink every project has.

    Args:
        start (str | pathlib.Path): Where to look instead, for a checkout other than this one.

    Returns:
        pathlib.Path: The engine checkout.

    Raises:
        FileNotFoundError: If no toyengine checkout is found. The usual cause is an installed
            (non-editable) copy of the package, which is outside any checkout; `TOYENGINE_DIR`
            overrides the search.
    """
    override = os.environ.get("TOYENGINE_DIR")
    if override:
        root = pathlib.Path(override).expanduser().resolve()
        if not is_toyengine_checkout(root):
            raise FileNotFoundError(f"TOYENGINE_DIR={root} is not a toyengine checkout")
        return root
    here = pathlib.Path(start or __file__).resolve()
    for candidate in here.parents:
        if is_toyengine_checkout(candidate):
            return candidate
    raise FileNotFoundError(
        f"no toyengine checkout above {here} -- set TOYENGINE_DIR to one")


def read_registry(path=None):
    """The projects listed by `tools/toyhub` and the GUI hub, in order.

    Read-only on purpose: `new`, `add` and `forget` in `tools/toyhub` are the only writers, so
    there is one definition of what being listed means and no second writer to race with.

    Args:
        path (str | pathlib.Path): The list file, defaulting to `REGISTRY`.

    Returns:
        list: One `pathlib.Path` per listed project, duplicates dropped, including any whose
            folder no longer exists -- `toyproject doctor` is what reports those.
    """
    listing = pathlib.Path(path or REGISTRY)
    if not listing.is_file():
        return []
    out = []
    for raw in listing.read_text().splitlines():
        line = raw.strip()
        if not line.startswith("- "):
            continue
        value = line[2:].strip()
        if value.startswith('"') and value.endswith('"') and len(value) >= 2:
            value = value[1:-1].replace('\\"', '"')
        if not value:
            continue
        resolved = pathlib.Path(value)
        if resolved not in out:
            out.append(resolved)
    return out


class Git:
    """Runs git, with every invocation in one place so callers can substitute it.

    Args:
        executable (str): The git to run.
    """

    def __init__(self, executable="git"):
        self.executable = executable

    def run(self, args, cwd=None, stdin=None):
        """Runs one git command and captures it.

        Args:
            args (list): Arguments after the executable, e.g. `["rev-parse", "HEAD"]`.
            cwd (str | pathlib.Path): The directory to run in.
            stdin (str): Text to feed the command, for the batch forms (`cat-file
                --batch-check`) that take one request per line.

        Returns:
            tuple: `(returncode, stdout, stderr)`, both streams stripped of trailing newlines.
                A git that cannot be executed at all is `(127, "", <message>)` rather than an
                exception, because every caller here treats "no git" the same as "git said no".
        """
        try:
            done = subprocess.run(
                [self.executable, *[str(a) for a in args]],
                cwd=str(cwd) if cwd else None, input=stdin,
                capture_output=True, text=True, check=False)
        except OSError as exc:
            return 127, "", str(exc)
        return done.returncode, done.stdout.rstrip("\n"), done.stderr.rstrip("\n")

    def text(self, args, cwd=None, stdin=None):
        """The stdout of a git command, or `""` when it failed.

        Args:
            args (list): Arguments after the executable.
            cwd (str | pathlib.Path): The directory to run in.
            stdin (str): Text to feed the command.

        Returns:
            str: Captured stdout, empty on any failure.
        """
        code, out, _ = self.run(args, cwd, stdin)
        return out if code == 0 else ""

    def lines(self, args, cwd=None, stdin=None):
        """The stdout of a git command split into non-empty lines.

        Args:
            args (list): Arguments after the executable.
            cwd (str | pathlib.Path): The directory to run in.
            stdin (str): Text to feed the command.

        Returns:
            list: The lines, empty on any failure.
        """
        return [line for line in self.text(args, cwd, stdin).splitlines() if line.strip()]


def worktree_owner(path, git):
    """The checkout a git worktree belongs to.

    A worktree's `.git` is a *file* pointing into `<owner>/.git/worktrees/<name>`, which is what
    tells it apart from an ordinary clone -- and from a submodule, whose gitdir is under
    `.git/modules/`. Same test as `tools/toyhub`'s `worktree_owner`.

    Args:
        path (str | pathlib.Path): The directory to test.
        git (Git): The git to ask.

    Returns:
        pathlib.Path | None: The owning checkout, or None when `path` is not a worktree.
    """
    root = pathlib.Path(path)
    if not (root / ".git").is_file():
        return None
    common = git.text(["rev-parse", "--git-common-dir"], root)
    if not common:
        return None
    common_path = pathlib.Path(common)
    if not common_path.is_absolute():
        common_path = (root / common_path).resolve()
    own = git.text(["rev-parse", "--absolute-git-dir"], root)
    if own and pathlib.Path(own).resolve() == common_path:
        return None
    return common_path.parent


def current_branch(path, git):
    """The branch a checkout is on.

    Args:
        path (str | pathlib.Path): The checkout.
        git (Git): The git to ask.

    Returns:
        str: The branch name, or `""` when detached or not a repository.
    """
    return git.text(["symbolic-ref", "--short", "-q", "HEAD"], path)


def is_dirty(path, git):
    """Whether a checkout holds uncommitted work, untracked files included.

    Untracked files count because they are work nothing else holds a copy of -- the same reason
    `tools/toyhub` refuses to dismantle an engine checkout that has them.

    Args:
        path (str | pathlib.Path): The checkout.
        git (Git): The git to ask.

    Returns:
        bool: True when `git status --porcelain` reports anything.
    """
    return bool(git.lines(["status", "--porcelain", "--ignore-submodules=dirty"], path))


def unpushed(path, git):
    """Commits in a checkout that no remote-tracking ref holds.

    Args:
        path (str | pathlib.Path): The checkout.
        git (Git): The git to ask.

    Returns:
        list: Up to twenty `"<short sha> <subject>"` lines, newest first.
    """
    return git.lines(
        ["log", "--oneline", "--max-count=20", "HEAD", "--branches", "--not", "--remotes"], path)


class Worktree:
    """One entry of `git worktree list` in an engine checkout.

    Args:
        path (pathlib.Path): The worktree's directory.
        branch (str): The branch it is on, `""` when detached.
        head (str): The commit it is at.
        detached (bool): Whether it is in detached HEAD.
        bare (bool): Whether it is the bare main worktree.
    """

    def __init__(self, path, branch="", head="", detached=False, bare=False):
        self.path = pathlib.Path(path)
        self.branch = branch
        self.head = head
        self.detached = detached
        self.bare = bare
        #: pathlib.Path | None: The project this worktree is the engine of, set by a survey.
        self.project = None

    @property
    def exists(self):
        """bool: Whether the worktree's directory is still on disk."""
        return self.path.is_dir()

    def __repr__(self):
        return f"Worktree({str(self.path)!r}, branch={self.branch!r})"


def list_worktrees(engine, git):
    """Every git worktree of an engine checkout, main worktree included.

    Args:
        engine (str | pathlib.Path): The engine checkout to ask.
        git (Git): The git to ask.

    Returns:
        list: One `Worktree` each, in the order git reports them -- which puts the main
            worktree first. Empty when `engine` is not a git repository.
    """
    out = []
    current = None
    for line in git.lines(["worktree", "list", "--porcelain"], engine):
        key, _, value = line.partition(" ")
        if key == "worktree":
            current = Worktree(value)
            out.append(current)
        elif current is None:
            continue
        elif key == "HEAD":
            current.head = value
        elif key == "branch":
            current.branch = value.rsplit("/", 1)[-1]
        elif key == "detached":
            current.detached = True
        elif key == "bare":
            current.bare = True
    return out


def resolve_base(engine, ref, git):
    """What a ref a new engine branch would start at resolves to, if anything.

    An engine worktree is usually branched off `main`, but branching off another project's
    engine branch is the point of the mode -- building on `planetoy`'s engine work, say. That
    base may be a local branch, a tag, a commit, or a branch that exists only on the remote and
    has been fetched (`origin/planetoy`), and the three read differently to git.

    Args:
        engine (str | pathlib.Path): The checkout the branch would be made in.
        ref (str): The base: a branch, tag or commit.
        git (Git): The git to ask.

    Returns:
        tuple: `(kind, name)` where `kind` is `"local"`, `"remote"`, `"commit"` or `"unknown"`
            and `name` is the spelling to hand to git (`"origin/planetoy"` for a remote branch).
            `("unknown", ref)` means git does not know it -- usually an unfetched branch.
    """
    if git.run(["show-ref", "--verify", "--quiet", f"refs/heads/{ref}"], engine)[0] == 0:
        return "local", ref
    if git.run(["show-ref", "--verify", "--quiet", f"refs/remotes/origin/{ref}"], engine)[0] == 0:
        return "remote", f"origin/{ref}"
    if git.run(["rev-parse", "--verify", "--quiet", f"{ref}^{{commit}}"], engine)[0] == 0:
        return "commit", ref
    return "unknown", ref


def blob_hash(path, git):
    """The git blob id of a file's contents, whether or not it is in a repository.

    `git hash-object` is a pure hash of the bytes, so this identifies a project's copy of a
    template file even in a project folder that is not a git repository at all.

    Args:
        path (str | pathlib.Path): The file to hash.
        git (Git): The git to ask.

    Returns:
        str: The blob id, or `""` when it could not be computed.
    """
    return git.text(["hash-object", "--", str(path)])


def template_history(engine, git, limit=80):
    """A lookup of every version a template file has ever had in an engine checkout.

    This is what tells a **stale** project file from an **edited** one, which a straight
    comparison against the current template cannot do -- both simply "differ", and guessing
    wrong in the stale direction overwrites work. A project's copy that matches *some* past
    revision of the template is an older copy nobody has touched, and fast-forwarding it is
    safe. One that matches no revision ever published carries edits of its own.

    One `git log` and one batched `git cat-file --batch-check` per file, cached, rather than a
    process per revision.

    Args:
        engine (str | pathlib.Path): The engine checkout to read history from.
        git (Git): The git to ask.
        limit (int): How many revisions of each file to look back over.

    Returns:
        callable: `(rel) -> set` of blob ids this template file has held, newest first and
            including the current one. An empty set means git could not answer -- no repository,
            no history for that path -- which callers must read as "cannot tell", not as "edited".
    """
    cache = {}

    def history(rel):
        if rel in cache:
            return cache[rel]
        path = f"templates/project/{rel}"
        revs = git.lines(["log", f"--max-count={limit}", "--format=%H", "--", path], engine)
        found = set()
        if revs:
            request = "\n".join(f"{rev}:{path}" for rev in revs) + "\n"
            for line in git.lines(["cat-file", "--batch-check"], engine, stdin=request):
                parts = line.split()
                if len(parts) >= 2 and parts[1] == "blob":
                    found.add(parts[0])
        cache[rel] = found
        return found

    return history


class Toyhub:
    """Drives `tools/toyhub`, the one implementation of every project operation.

    Args:
        engine (str | pathlib.Path): The engine checkout whose `tools/toyhub` to run, defaulting
            to the one this package lives in.

    Raises:
        FileNotFoundError: If no engine checkout can be found.
    """

    def __init__(self, engine=None):
        self.engine = pathlib.Path(engine) if engine else find_engine()
        self.script = self.engine / "tools" / "toyhub"

    def run(self, args, capture=False):
        """Runs a toyhub command.

        Args:
            args (list): The command and its arguments, e.g. `["worktree", dir, "--ref", "x"]`.
            capture (bool): Capture stdout instead of letting it through to the terminal. Off by
                default: these commands clone, build and print progress as they go, and a
                captured clone looks like a hang.

        Returns:
            str: Captured stdout, or `""` when `capture` is False.

        Raises:
            ToyhubError: If the script is missing or exits non-zero.
        """
        if not self.script.is_file():
            raise ToyhubError(f"{self.script} is missing -- is {self.engine} a full checkout?")
        done = subprocess.run(
            [str(self.script), *[str(a) for a in args]],
            capture_output=capture, text=True, check=False)
        if done.returncode != 0:
            detail = (done.stderr or "").strip() if capture else ""
            raise ToyhubError(
                f"toyhub {args[0] if args else ''} failed ({done.returncode})"
                + (f": {detail}" if detail else ""))
        return done.stdout if capture else ""

    def projects(self):
        """The listed projects, as `tools/toyhub list --porcelain` reports them.

        Returns:
            list: `(name, path, engine)` tuples, skipping projects whose folder has gone.
        """
        rows = []
        for line in self.run(["list", "--porcelain"], capture=True).splitlines():
            parts = line.split("\t")
            if len(parts) >= 2:
                rows.append((parts[0], pathlib.Path(parts[1]), parts[2] if len(parts) > 2 else ""))
        return rows
