"""Checking a project over: what is wrong with it, and which command fixes that.

A toyengine project is a handful of independent things that each have to agree -- a `.toy` file,
an engine checkout somewhere else on disk, a `.libs/toyengine` symlink to it, a git worktree
registered with the checkout that owns it, a `.gitignore` that keeps that engine out of the
project's history, an `assets/` tree, and a set of scripts that came from a template. Any one of
them can be out of step on its own, and most of the ways they go wrong are silent: a symlink
left dangling by an interrupted `setup.sh`, a worktree whose branch is not the one the `.toy`
records, a project missing from the hub's list, scripts from an older engine.

Each check answers one question, reports `ok`, `warn` or `error`, and -- when it is not ok --
names the command that closes it. Three of those commands are safe enough to run for you with
`--fix`: `./setup.sh`, a template sync, and listing the project with `toyhub add`. Nothing in
here switches a project's engine mode, removes a worktree or touches `assets/`.
"""

import pathlib
import shutil

from . import hub, template, toyfile

#: Severity levels, in the order a report sorts them.
LEVELS = ("error", "warn", "ok")


class Check:
    """One answered question about a project.

    Args:
        name (str): A short label, e.g. `"engine link"`.
        level (str): One of `LEVELS`.
        detail (str): What was found.
        fix (str): The command that would close it, empty when there is nothing to do.
        action (str): A key `run_fixes()` knows -- `"setup"`, `"sync"` or `"register"` -- when
            this check is one it can close itself.
    """

    def __init__(self, name, level, detail, fix="", action=""):
        self.name = name
        self.level = level
        self.detail = detail
        self.fix = fix
        self.action = action

    def __repr__(self):
        return f"Check({self.name!r}, {self.level!r})"


def _which(*names):
    """The first of `names` found on PATH, or `""`."""
    for name in names:
        if shutil.which(name):
            return name
    return ""


def inspect(root, engine, toy=None, git=None, template_engine=None, unmodified=None):
    """Runs every check against a project.

    Args:
        root (str | pathlib.Path): The project root.
        engine (str | pathlib.Path): The engine checkout this tool belongs to, which is what an
            engine worktree's owner is compared against.
        toy (toyproject.toyfile.ToyFile): The project's `.toy`, read by the caller. None means
            the folder has none, which every later check reads as "not a project yet".
        git (toyproject.hub.Git): The git to ask, defaulting to a real one.
        template_engine (str | pathlib.Path): The checkout whose `templates/project/` the
            project's scripts are compared against -- the project's OWN engine, since that is
            the engine its scripts have to work with. Defaults to `engine`.
        unmodified (callable): The provenance test `toyproject.template.plan` uses to tell a
            stale script from one the project edited. Without it every difference reads as
            stale, which would report a project's own edits as a problem to fix.

    Returns:
        list: `Check` objects, in the order they were run.
    """
    root = pathlib.Path(root)
    engine = pathlib.Path(engine)
    git = git or hub.Git()
    out = []

    if toy is None:
        out.append(Check(
            "project file", "error", f"no .toy file in {root}",
            f"toyproject adopt {root}"))
        return out
    if not toy.target:
        out.append(Check(
            "project file", "error", f"{toy.path.name} has no target:",
            f"toyproject sync {root} --write"))
    else:
        out.append(Check("project file", "ok", f"{toy.path.name}, target {toy.target}"))

    out.append(_check_listed(root))
    out.extend(_check_engine(root, engine, toy, git))
    out.append(_check_template(root, template_engine or engine, toy, unmodified))
    out.append(_check_assets(root))
    out.append(_check_agent_rules(root))
    out.append(_check_toolchain())
    out.append(_check_build(root, toy))
    return out


def _check_listed(root):
    """Whether the hub and `toyhub list` know about this project."""
    listed = [p.resolve() for p in hub.read_registry()]
    if root.resolve() in listed:
        return Check("listed", "ok", "in the hub's project list")
    return Check("listed", "warn", "not in the hub's project list (the hub will not show it)",
                 f"toyhub add {root}", action="register")


def _check_engine(root, engine, toy, git):
    """The engine checks: the mode, the link, the symlink, the worktree and the .gitignore."""
    out = []
    mode = toy.engine_mode
    out.append(Check("engine mode", "ok",
                     f"{mode} -- {toyfile.ENGINE_MODES.get(mode, 'unrecognised mode')}"))

    link = toy.engine_path
    if link is None:
        out.append(Check("engine ref", "ok" if toy.engine_ref else "warn",
                         f"pinned at {toy.engine_ref}" if toy.engine_ref
                         else "no engine.ref and no engine.link",
                         "" if toy.engine_ref else f"toyhub link {root}"))
    elif not hub.is_toyengine_checkout(link):
        where = link if link.exists() else f"{link} (missing)"
        out.append(Check("engine link", "error", f"engine.link holds no engine checkout: {where}",
                         "./setup.sh", action="setup"))
    else:
        out.append(Check("engine link", "ok", str(link)))

    libs = root / ".libs" / "toyengine"
    if libs.is_symlink() and not libs.exists():
        out.append(Check(".libs/toyengine", "error", "dangling symlink",
                         "./setup.sh", action="setup"))
    elif not libs.exists():
        out.append(Check(".libs/toyengine", "error", "not set up",
                         "./setup.sh", action="setup"))
    elif not hub.is_toyengine_checkout(libs):
        out.append(Check(".libs/toyengine", "error", "is not an engine checkout",
                         "./setup.sh", action="setup"))
    else:
        kind = "symlink" if libs.is_symlink() else "clone"
        out.append(Check(".libs/toyengine", "ok", f"{kind} -> {libs.resolve()}"))

    if mode in ("worktree", "own") and link is not None and hub.is_toyengine_checkout(link):
        out.extend(_check_own_engine(root, engine, toy, link, git, mode))
    return out


def _check_own_engine(root, engine, toy, link, git, mode):
    """The checks that only apply to an engine the project keeps inside itself."""
    out = []
    owner = hub.worktree_owner(link, git)
    branch = hub.current_branch(link, git)
    if mode == "worktree":
        if owner is None:
            out.append(Check("engine worktree", "error",
                             f"{toy.engine_link} is not a git worktree, but engine.mode says it "
                             f"is (a clone? a copy?)",
                             f"toyhub worktree {root}"))
        else:
            same = owner.resolve() == engine.resolve()
            out.append(Check("engine worktree", "ok",
                             f"worktree of {owner}" + ("" if same else " (another checkout)")))
        if toy.engine_branch and branch and branch != toy.engine_branch:
            out.append(Check("engine branch", "warn",
                             f"on {branch}, but engine.branch says {toy.engine_branch}",
                             f"toyhub worktree {root} --branch {branch}"))
        elif branch:
            out.append(Check("engine branch", "ok", branch))
        else:
            out.append(Check("engine branch", "warn",
                             "detached HEAD -- engine commits would land on no branch",
                             f"toyhub worktree {root} --branch {toy.engine_branch or root.name}"))
    else:
        if owner is not None:
            out.append(Check("engine clone", "warn",
                             f"{toy.engine_link} is a worktree of {owner}, but engine.mode says "
                             f"own (it is not independent of this machine)",
                             f"toyhub own {root}"))
        else:
            out.append(Check("engine clone", "ok", f"{toy.engine_link} at {branch or 'detached'}"))

    if hub.is_dirty(link, git):
        out.append(Check("engine work", "warn",
                         f"uncommitted engine work in {toy.engine_link}",
                         f"commit it in {toy.engine_link}"))
    else:
        ahead = hub.unpushed(link, git)
        if ahead:
            out.append(Check("engine work", "warn",
                             f"{len(ahead)} engine commit(s) no remote holds",
                             f"git -C {toy.engine_link} push"))
        else:
            out.append(Check("engine work", "ok", "committed and pushed"))

    ignore = root / ".gitignore"
    sub = toy.engine_link
    lines = {line.strip() for line in ignore.read_text().splitlines()} if ignore.is_file() else set()
    if sub and not ({f"/{sub}/", f"{sub}/", f"/{sub}", sub} & lines):
        out.append(Check("engine ignored", "warn",
                         f"{sub}/ is not in .gitignore -- it is a git checkout of its own and "
                         f"would be committed into this project",
                         f"add /{sub}/ to .gitignore"))
    else:
        out.append(Check("engine ignored", "ok", f"/{sub}/ in .gitignore"))
    return out


def _check_template(root, engine, toy, unmodified=None):
    """How far the project's scripts have drifted from the engine's current template.

    A file the project has EDITED is not drift and is never a finding -- only an untouched copy
    of an older template is, because that is the only one a sync can safely fast-forward.
    """
    try:
        changes = template.plan(root, engine, toy, unmodified=unmodified)
    except FileNotFoundError as exc:
        return Check("template", "warn", str(exc))
    stale = [c.rel for c in changes if c.state == "stale"]
    missing = [c.rel for c in changes if c.state == "missing"]
    kept = [c.rel for c in changes if c.state == "kept"]
    own = [c.rel for c in changes if c.state == "customized"]
    if not stale and not missing:
        detail = "up to date with the engine's template"
        extra = []
        if own:
            extra.append(f"{len(own)} edited here")
        if kept:
            extra.append(f"{len(kept)} kept by template.keep")
        if extra:
            detail += f" ({', '.join(extra)})"
        return Check("template", "ok", detail)
    parts = []
    if stale:
        parts.append(f"{len(stale)} stale ({', '.join(stale[:4])}"
                     f"{'...' if len(stale) > 4 else ''})")
    if missing:
        parts.append(f"{len(missing)} missing ({', '.join(missing[:4])}"
                     f"{'...' if len(missing) > 4 else ''})")
    return Check("template", "warn", "; ".join(parts),
                 f"toyproject sync {root} --write", action="sync")


def _check_assets(root):
    """Whether the project has the `assets/` tree the engine loads."""
    config = root / "assets" / "config.yaml"
    if config.is_file():
        scenes = root / "assets" / "scenes"
        count = sum(1 for p in scenes.rglob("scene.yaml")) if scenes.is_dir() else 0
        return Check("assets", "ok", f"config.yaml, {count} scene(s)")
    return Check("assets", "warn",
                 "no assets/config.yaml -- the project has not been opened yet",
                 "./editor.sh   (or ./run.sh, which creates the starter tree)")


def _check_agent_rules(root):
    """Whether the engine's `.claude` rules are reachable from the project root."""
    rules = root / ".claude"
    if rules.is_symlink() and rules.exists():
        return Check("agent rules", "ok", f".claude -> {rules.readlink()}")
    if rules.is_dir():
        return Check("agent rules", "ok", ".claude is the project's own")
    if rules.is_symlink():
        return Check("agent rules", "warn", ".claude is a dangling symlink",
                     "./setup.sh", action="setup")
    return Check("agent rules", "warn",
                 "no .claude -- an agent working here never sees the engine's build rules",
                 "./setup.sh", action="setup")


def _check_toolchain():
    """Whether what a build needs is installed."""
    missing = []
    if not shutil.which("cmake"):
        missing.append("cmake")
    if not _which("c++", "clang++", "g++"):
        missing.append("c++")
    soft = [name for name in ("glslc", "uv") if not shutil.which(name)]
    if missing:
        return Check("toolchain", "error", f"missing {' '.join(missing)}",
                     "see ./setup.sh's install line for this platform")
    if soft:
        why = {"glslc": "the build would have no compiled shaders",
               "uv": "bin/toypy and bin/toyproject need it"}
        return Check("toolchain", "warn",
                     "; ".join(f"no {name} -- {why[name]}" for name in soft))
    return Check("toolchain", "ok", "cmake, c++, glslc, uv")


def _check_build(root, toy):
    """Whether the project has been built, and which binaries exist."""
    target = toy.target
    if not target:
        return Check("build", "warn", "no target: in the .toy, so nothing to look for")
    built = [name for name in (target, f"{target}_editor")
             if (root / "build" / name).is_file()]
    if not built:
        return Check("build", "warn", f"build/{target} is not built", "./build.sh")
    return Check("build", "ok", ", ".join(f"build/{name}" for name in built))


def run_fixes(root, engine, checks, toy=None, out=print, template_engine=None,
              unmodified=None):
    """Runs the fixes the checks asked for, in the order that makes them agree.

    Listing first (cheap, and the hub should know about a project being repaired), then the
    template sync, then `./setup.sh` -- in that order because `setup.sh` is itself one of the
    files a sync refreshes, and running the stale one would only have to be done again.

    Args:
        root (str | pathlib.Path): The project root.
        engine (str | pathlib.Path): The engine checkout.
        checks (list): `Check` objects from `inspect()`.
        toy (toyproject.toyfile.ToyFile): The project's `.toy`, for the sync's target.
        out (callable): Where progress lines go.
        template_engine (str | pathlib.Path): The checkout to sync the scripts from -- the
            project's own engine. Defaults to `engine`.
        unmodified (callable): The provenance test, so a fix never overwrites a script the
            project edited. `--fix` is explicitly the safe repairs; `sync --force` is not one.

    Returns:
        list: The action keys that were run, in order.
    """
    root = pathlib.Path(root)
    from_engine = template_engine or engine
    wanted = {check.action for check in checks if check.action and check.level != "ok"}
    done = []
    if "register" in wanted:
        out(f"[doctor] listing {root.name} with toyhub")
        hub.Toyhub(engine).run(["add", root])
        done.append("register")
    if "sync" in wanted:
        changes = template.plan(root, from_engine, toy, unmodified=unmodified)
        written = template.apply([c for c in changes if c.writes], from_engine)
        for change in written:
            out(f"[doctor] {'wrote' if change.state == 'missing' else 'refreshed'} {change.rel}")
        done.append("sync")
    if "setup" in wanted:
        setup = root / "setup.sh"
        if not setup.is_file():
            out("[doctor] no setup.sh to run (sync it in first)")
        else:
            out("[doctor] running ./setup.sh")
            hub.Toyhub(engine).run(["setup", root])
            done.append("setup")
    return done
