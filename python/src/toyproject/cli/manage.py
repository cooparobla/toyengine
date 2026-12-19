"""The project-management commands: create, adopt, sync, doctor, and the engine worktrees.

Every command here either **delegates** to `tools/toyhub` -- the one implementation of creating
a project and of moving its engine between the `linked`, `worktree` and `own` modes -- or does
something that has no implementation anywhere else:

| Command | Who does the work |
|---|---|
| `new`, `copy`, `forget`, `delete` | `tools/toyhub` |
| `link`, `worktree`, `own`, `upgrade` | `tools/toyhub` |
| `build`, `run`, `editor`, `package`, `open`, `rebuild` | `tools/toyhub`, which runs the project's own script |
| `adopt` | here: `toyhub add` + a template sync + `./setup.sh`, in the order that leaves a folder a working, current project |
| `update` | here: `toyhub upgrade`, then a template sync, then the doctor -- one project, several, or every listed one |
| `sync` | `toyproject.template` -- nothing else brings an existing project's scripts up to date |
| `doctor` | `toyproject.doctor` |
| `worktrees` | here: `git worktree list` in the engine, cross-referenced with the project list |
| `projects` (`list`, `ls`) | here: the project list, with each engine's state and stale-script count |

So the engine's behaviour is never duplicated, and this is one command line over all of it.
"""

import argparse
import pathlib
import sys

from .. import hub, template
from .. import doctor as doctor_mod
from ..toyfile import ToyFile

#: Commands handed straight to `tools/toyhub`, with their arguments untouched, and the line each
#: shows in `--help`. `<command> --help` prints toyhub's own entry for it.
PASSTHROUGH = {
    "copy": "a new project from a copy of one: renamed throughout, its own git repository and "
            "engine branch",
    "forget": "stop listing a project (its files stay), even one whose folder is gone",
    "delete": "move a project's folder to the Trash and stop listing it",
    "link": "switch a project to sharing a toyengine checkout",
    "own": "switch a project to its own clone of the engine, in <project>/engine",
    "upgrade": "bring one project's engine forward, as its mode allows (`update` wraps it)",
    "build": "build a project (its ./build.sh)",
    "run": "run a project's game (its ./run.sh)",
    "editor": "open a project in the editor (its ./editor.sh)",
    "package": "package a project for this platform (its ./package.sh)",
    "open": "build a project if needed, then launch its editor detached",
    "rebuild": "remove a project's build trees, then build it",
    "setup": "put a project's engine in place (its ./setup.sh)",
    "clean": "remove a project's build output (its ./clean.sh)",
    "install": "symlink toyhub and toy into ~/.local/bin",
}


class Context:
    """What every command needs: the engine checkout, and the toyhub inside it.

    Args:
        engine (str | pathlib.Path): The engine checkout, defaulting to the one this package is
            installed inside (`toyproject.hub.find_engine`).
    """

    def __init__(self, engine=None):
        self.engine = pathlib.Path(engine) if engine else hub.find_engine()
        self.toyhub = hub.Toyhub(self.engine)
        self.git = hub.Git()


def find_toy(root):
    """The `.toy` file of a project folder.

    Args:
        root (str | pathlib.Path): The folder to look in -- not its parents, because a project
            is the folder named on the command line and never one above it.

    Returns:
        ToyFile | None: The project file, or None when the folder is not a project.
    """
    found = sorted(pathlib.Path(root).glob("*.toy"))
    return ToyFile(found[0]) if found else None


def template_engine(ctx, root):
    """The engine checkout a project's template should be compared against.

    **The project's own**, reached through its `.libs/toyengine` symlink -- not the checkout this
    tool happens to be installed in. A project in `worktree` or `own` mode builds an engine of
    its own, on its own branch, and that engine's `templates/project/` is the one its scripts
    belong to: a `setup.sh` from another branch can expect a `.toy` key, or a `.toyenv.sh`
    helper, that the engine this project actually builds does not have.

    Args:
        ctx (Context): The engine context, whose own checkout is the fallback.
        root (str | pathlib.Path): The project root.

    Returns:
        pathlib.Path: The engine to read the template from -- the project's when it is set up,
            otherwise this tool's, which is all a project with no engine yet can be compared to.
    """
    own = pathlib.Path(root) / ".libs" / "toyengine"
    if hub.is_toyengine_checkout(own) and (own / "templates" / "project").is_dir():
        return own.resolve()
    return ctx.engine


def provenance(ctx, engine):
    """Builds the test that tells a stale project file from one the project has edited.

    A `MANAGED` file that differs from the current template is either an untouched copy of an
    older template or an edited one, and the contents cannot say which. The engine's own git
    history can: a copy matching some past revision of that template file was never touched.

    Args:
        ctx (Context): The engine context, for the git to ask.
        engine (str | pathlib.Path): The checkout whose template history to read.

    Returns:
        callable: `(rel, dest) -> bool`, True when `dest` holds a version the template really
            did publish. Always False when git cannot answer, which keeps an undecidable case
            on the side that does not overwrite anything.
    """
    history = hub.template_history(engine, ctx.git)

    def unmodified(rel, dest):
        known = history(rel)
        if not known:
            return False
        return hub.blob_hash(dest, ctx.git) in known

    return unmodified


def resolve_project(ctx, where):
    """The project directory a command argument names.

    Accepts a path, or the name of a project in the hub's list -- the same two spellings
    `tools/toyhub` takes, so `toyproject doctor habitat` works from anywhere.

    Args:
        ctx (Context): The engine context.
        where (str): A directory or a listed project's name. `""` means the current directory.

    Returns:
        pathlib.Path: The resolved directory.

    Raises:
        FileNotFoundError: If neither a directory nor a listed project matches.
    """
    candidate = pathlib.Path(where or ".")
    if candidate.is_dir():
        return candidate.resolve()
    for listed in hub.read_registry():
        if listed.name == where and listed.is_dir():
            return listed.resolve()
    raise FileNotFoundError(f"no such directory or listed project: {where}")


# --- engine options ----------------------------------------------------------------------------

def add_engine_options(parser):
    """Adds the three ways a project gets its engine to a parser.

    The same options `tools/toyhub new` and `toyhub add` take, so there is one vocabulary for
    them whichever command line is in use.

    Args:
        parser (argparse.ArgumentParser): The parser (or subparser) to add them to.
    """
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--link", nargs="?", const="", metavar="ENGINE_DIR",
                      help="share a toyengine checkout -- this one unless another is named "
                           "(the default)")
    mode.add_argument("--worktree", nargs="?", const="", metavar="BRANCH",
                      help="its own git worktree of a checkout, in <project>/engine, on a "
                           "branch of its own (default: the project's name)")
    mode.add_argument("--own", action="store_true",
                      help="its own clone of the engine, in <project>/engine, independent of "
                           "every checkout on this machine")
    parser.add_argument("--branch", metavar="B",
                        help="worktree / own: the engine branch this project's engine work "
                             "goes on")
    parser.add_argument("--base", "--ref", dest="base", metavar="REF",
                        help="the branch, tag or commit the engine starts at -- another "
                             "project's engine branch (e.g. --base planetoy) as readily as main")
    parser.add_argument("--from", dest="from_checkout", metavar="CHECKOUT",
                        help="worktree: the toyengine checkout to branch from (default: this one)")
    parser.add_argument("--path", dest="engine_path", metavar="P",
                        help="worktree / own: where in the project the engine goes "
                             f"(default {hub.ENGINE_SUBDIR})")


def engine_args(args):
    """Translates parsed engine options into `tools/toyhub` arguments.

    Returns the options for `toyhub new` / `toyhub add`, which take the mode as a flag.

    Args:
        args (argparse.Namespace): Parsed arguments carrying the options above.

    Returns:
        list: Arguments to append to a toyhub command, empty when none were given.
    """
    out = []
    if getattr(args, "link", None) is not None:
        out.append("--link")
        if args.link:
            out.append(args.link)
    elif getattr(args, "worktree", None) is not None:
        out.append("--worktree")
        if args.worktree:
            out.append(args.worktree)
    elif getattr(args, "own", False):
        out.append("--own")
    for flag, value in (("--branch", getattr(args, "branch", None)),
                        ("--ref", getattr(args, "base", None)),
                        ("--path", getattr(args, "engine_path", None))):
        if value:
            out.extend([flag, value])
    return out


def engine_mode_command(args):
    """Which `tools/toyhub` command the engine options ask for on an existing project.

    `toyhub link`, `toyhub worktree` and `toyhub own` each switch a project that already exists
    into that mode, dismantling whichever one it is in now. This maps the flags onto them.

    Args:
        args (argparse.Namespace): Parsed arguments carrying the engine options.

    Returns:
        tuple: `(command, options)`, or `(None, [])` when no mode was asked for.
    """
    if getattr(args, "link", None) is not None:
        return "link", [args.link] if args.link else []
    if getattr(args, "worktree", None) is not None:
        options = []
        branch = args.worktree or getattr(args, "branch", None)
        if branch:
            options += ["--branch", branch]
        if getattr(args, "base", None):
            options += ["--ref", args.base]
        if getattr(args, "from_checkout", None):
            options += ["--from", args.from_checkout]
        if getattr(args, "engine_path", None):
            options += ["--path", args.engine_path]
        return "worktree", options
    if getattr(args, "own", False):
        options = []
        for flag, value in (("--branch", getattr(args, "branch", None)),
                            ("--ref", getattr(args, "base", None)),
                            ("--path", getattr(args, "engine_path", None))):
            if value:
                options += [flag, value]
        return "own", options
    return None, []


# --- commands ----------------------------------------------------------------------------------

def cmd_passthrough(ctx, args):
    """Hands a command to `tools/toyhub` unchanged."""
    ctx.toyhub.run([args.command, *args.rest])
    return 0


def describe_base(ctx, base, engine=None):
    """Says what a base ref for a new engine branch resolves to, before toyhub starts.

    An engine worktree is usually branched off `main`, but branching off another project's
    engine branch is the point of the mode -- building on `planetoy`'s engine work, say. The
    three kinds of base read differently to git, and a bare name never resolves to a remote
    branch, so saying which one was found is worth a line: `toyhub worktree` is about to
    dismantle whatever engine the project has now, and "it started somewhere else than you
    meant" is cheaper to notice here.

    Advisory only. `tools/toyhub` is the authority on the base -- it fetches a ref this checkout
    has not heard of and fails with the definitive message -- so a base that looks unknown from
    here is reported, not refused.

    Args:
        ctx (Context): The engine context.
        base (str): The branch, tag or commit asked for. `""` says nothing.
        engine (str | pathlib.Path): The checkout to resolve in, defaulting to the context's.
    """
    if not base:
        return
    where = pathlib.Path(engine) if engine else ctx.engine
    kind, resolved = hub.resolve_base(where, base, ctx.git)
    if kind == "remote":
        print(f"[toyproject] basing on {resolved} -- the remote's {base}, not a local branch")
    elif kind == "unknown":
        print(f"[toyproject] {where.name} has no '{base}' yet; toyhub will fetch it from origin")


def cmd_new(ctx, args):
    """Creates a new project folder, through `toyhub new`.

    `--worktree --from <checkout>` is the one combination `toyhub new` cannot express -- it has
    no `--from` -- so it becomes the two steps `toyhub new` would otherwise run back to back:
    scaffold the project, then `toyhub worktree --from` it.

    Raises:
        ValueError: If `--from` is given without `--worktree`, the only mode it applies to.
    """
    if args.from_checkout and args.worktree is None:
        raise ValueError("--from names the checkout an engine worktree branches from; it needs "
                         "--worktree")
    if args.worktree is not None:
        describe_base(ctx, args.base, args.from_checkout)
    if args.from_checkout and args.worktree is not None:
        ctx.toyhub.run(["new", args.dir, *engine_args(args), "--no-setup"])
        command, options = engine_mode_command(args)
        ctx.toyhub.run([command, pathlib.Path(args.dir).resolve(), *options])
        return 0
    options = engine_args(args)
    if args.no_setup:
        options.append("--no-setup")
    ctx.toyhub.run(["new", args.dir, *options])
    return 0


def cmd_adopt(ctx, args):
    """Turns an existing folder into an up-to-date project.

    Three steps, each skipped when it is already done, which is what makes this runnable over
    and over on the same folder:

    1. `toyhub add` -- lists the folder, and lays the project template into it when it has no
       `.toy` yet (never overwriting a file that is there).
    2. a template sync -- brings the scripts of a project that was made by an older engine up to
       the current template. This is the step `toyhub add` deliberately does not do.
    3. the engine -- whichever mode the options ask for, or `./setup.sh` when the engine the
       `.toy` already names is not in place.
    """
    root = pathlib.Path(args.dir).resolve()
    if not root.is_dir():
        print(f"toyproject: {root} is not a folder (use `toyproject new {args.dir}` to create "
              f"one)", file=sys.stderr)
        return 1
    toy = find_toy(root)
    fresh = toy is None

    if fresh:
        print(f"[adopt] {root.name} has no .toy yet -- setting it up as a project in place")
        ctx.toyhub.run(["add", root, *engine_args(args), "--no-setup"])
        toy = find_toy(root)
        if toy is None:
            print("toyproject: toyhub add left no .toy file", file=sys.stderr)
            return 1
    else:
        print(f"[adopt] {root.name} is already a project ({toy.path.name})")
        ctx.toyhub.run(["add", root])

    engine = template_engine(ctx, root)
    changes = template.plan(root, engine, toy, unmodified=provenance(ctx, engine))
    pending = [c for c in changes if c.writes]
    if pending:
        written = template.apply(pending, engine, backup=not args.no_backup)
        for change in written:
            verb = "wrote" if change.state == "missing" else "refreshed"
            print(f"[adopt] {verb} {change.rel}")
    else:
        print("[adopt] scripts are already current with the engine's template")

    command, options = engine_mode_command(args)
    if command:
        if command == "worktree":
            describe_base(ctx, args.base, args.from_checkout)
        ctx.toyhub.run([command, root, *options])
    elif not hub.is_toyengine_checkout(root / ".libs" / "toyengine"):
        print("[adopt] putting the engine in place (./setup.sh)")
        ctx.toyhub.run(["setup", root])
    else:
        print(f"[adopt] engine: {ToyFile(toy.path).describe_engine()}")

    print()
    return report_checks(ctx, root, find_toy(root), fix=False)


def cmd_worktree(ctx, args):
    """Gives a project its own engine worktree, on its own branch, through `toyhub worktree`.

    The branch it starts at is the interesting part. `--base` takes anything git can resolve --
    `main`, a tag, a commit, or **another project's engine branch**, which is how a project
    builds on engine work that is not merged yet. A base git does not know about is usually a
    branch that exists on the remote and has not been fetched; this says so, and names the
    bases it does know, rather than letting git report a bad pathspec.
    """
    root = resolve_project(ctx, args.dir)
    describe_base(ctx, args.base, args.from_checkout)
    options = []
    branch = args.branch or args.worktree_branch
    if branch:
        options += ["--branch", branch]
    if args.base:
        options += ["--ref", args.base]
    if args.from_checkout:
        options += ["--from", args.from_checkout]
    if args.engine_path:
        options += ["--path", args.engine_path]
    if args.force:
        options.append("--force")
    ctx.toyhub.run(["worktree", root, *options])
    return 0


def cmd_sync(ctx, args):
    """Reports, and with `--write` closes, the gap between a project's scripts and the template.

    A report by default: these are the files a project is run by, and rewriting one without
    being asked is the kind of surprise that costs an afternoon. `--write` applies it, keeping
    each refreshed file's previous contents beside it as a `.toybak`.
    """
    root = resolve_project(ctx, args.dir)
    toy = find_toy(root)
    if toy is None:
        print(f"toyproject: {root} has no .toy file -- `toyproject adopt {root}` makes it a "
              f"project first", file=sys.stderr)
        return 1
    engine = template_engine(ctx, root)
    changes = template.plan(root, engine, toy, only=args.only or (),
                            unmodified=provenance(ctx, engine))
    if args.force:
        # The project edited these and the history proves it; the user is overriding that.
        for change in changes:
            if change.state == "customized":
                change.state = "stale"
    if args.only and not changes:
        print(f"toyproject: no template file matches {', '.join(args.only)}", file=sys.stderr)
        return 1

    width = max(len(c.rel) for c in changes)
    shown = 0
    for change in changes:
        if change.state == "same" and not args.verbose:
            continue
        shown += 1
        if change.added:
            note = f"{len(change.added)} line(s) the template has and this does not"
        else:
            note = {
                "missing": "missing -- would be written",
                "stale": "stale -- the engine's template has moved on",
                "yours": "yours (the project owns this file)",
                "customized": "this project has edited it -- held back (--force overwrites, "
                              "template.keep in the .toy silences)",
                "kept": "kept by template.keep in the .toy",
                "declined": "an example for an empty project; this one has C++ of its own",
                "same": "up to date",
            }[change.state]
        print(f"  {change.rel:<{width}}  {note}")
        if args.diff and change.writes:
            print()
            for line in change.diff().splitlines():
                print(f"    {line}")
            print()
    if not shown:
        print(f"{root.name}: every template file is up to date")
        return 0

    pending = [c for c in changes if c.writes]
    held = [c.rel for c in changes if c.state == "customized"]
    if not pending:
        own = sum(1 for c in changes if c.state in ("yours", "customized"))
        print(f"\n{root.name}: nothing to write ({own} file(s) are the project's own)")
        return 0
    if held:
        print(f"\n{len(held)} file(s) this project has edited are held back: "
              f"{', '.join(held)}")
    if not args.write:
        print(f"\n{len(pending)} file(s) would change. Re-run with --write to apply, or --diff "
              f"to see them.")
        return 0

    written = template.apply(pending, engine, backup=not args.no_backup)
    for change in written:
        if change.added:
            print(f"appended {len(change.added)} line(s) to {change.rel}")
            continue
        verb = "wrote" if change.state == "missing" else "refreshed"
        # Only a REPLACED file has a backup: a merge appends, so the previous contents are
        # still in the file itself and claiming a .toybak would send someone looking for one.
        kept = "" if args.no_backup or change.state == "missing" \
            else f" (previous contents in {change.rel}{template.BACKUP_SUFFIX})"
        print(f"{verb} {change.rel}{kept}")
    print(f"\n{len(written)} file(s) written -- this project now runs the engine's current "
          f"scripts.")
    return 0


def cmd_doctor(ctx, args):
    """Checks a project over, naming the command that closes anything wrong."""
    root = resolve_project(ctx, args.dir)
    return report_checks(ctx, root, find_toy(root), fix=args.fix)


def report_checks(ctx, root, toy, fix=False):
    """Prints a project's checks and, when asked, runs the fixes they name.

    Args:
        ctx (Context): The engine context.
        root (pathlib.Path): The project root.
        toy (ToyFile | None): The project's `.toy`.
        fix (bool): Run the fixes the checks ask for, then check again.

    Returns:
        int: 1 when a check is at `error` after any fixes, else 0.
    """
    own = template_engine(ctx, root)
    checks = doctor_mod.inspect(root, ctx.engine, toy, ctx.git, template_engine=own,
                                unmodified=provenance(ctx, own))
    _print_checks(root, checks)
    if fix and any(c.action and c.level != "ok" for c in checks):
        print()
        doctor_mod.run_fixes(root, ctx.engine, checks, toy, template_engine=own,
                             unmodified=provenance(ctx, own))
        print()
        checks = doctor_mod.inspect(root, ctx.engine, find_toy(root), ctx.git,
                                    template_engine=own, unmodified=provenance(ctx, own))
        _print_checks(root, checks)
    worst = [c for c in checks if c.level == "error"]
    if worst and not fix:
        print("\n--fix runs the safe repairs above (list, sync, ./setup.sh).")
    return 1 if worst else 0


def _print_checks(root, checks):
    """Prints one project's checks as an aligned report."""
    marks = {"ok": "ok  ", "warn": "warn", "error": "FAIL"}
    width = max(len(c.name) for c in checks)
    print(f"{root.name}  ({root})")
    for check in checks:
        print(f"  [{marks[check.level]}] {check.name:<{width}}  {check.detail}")
        if check.fix and check.level != "ok":
            print(f"         {' ' * width}  -> {check.fix}")


def cmd_worktrees(ctx, args):
    """Every engine worktree of a checkout, and which project each one is the engine of.

    The view that does not exist anywhere else. A project in `worktree` mode has an engine
    worktree inside it, on a branch of its own, and the worktree is registered with the checkout
    it was branched from -- so the two halves can disagree: a worktree whose project folder has
    been deleted stays registered (and keeps holding its branch, which is what stops another
    project reusing that branch name), and a project whose `.toy` says `worktree` can have no
    worktree at all after a clone of the project.
    """
    engine = ctx.engine.resolve()
    worktrees = hub.list_worktrees(engine, ctx.git)
    if not worktrees:
        print(f"toyproject: {engine} reports no git worktrees (not a git repository?)",
              file=sys.stderr)
        return 1

    projects = {}
    for path in hub.read_registry():
        toy = find_toy(path) if path.is_dir() else None
        if toy is not None:
            projects[path.resolve()] = toy

    for tree in worktrees:
        resolved = tree.path.resolve() if tree.exists else tree.path
        for root, toy in projects.items():
            own = toy.engine_path
            if own is not None and own.is_dir() and own.resolve() == resolved:
                tree.project = root
                break
        else:
            # A worktree whose folder has gone cannot be resolved against a project's
            # engine.link, so fall back to which project it sits inside.
            for root in projects:
                if root in resolved.parents:
                    tree.project = root
                    break

    print(f"engine worktrees of {engine}\n")
    width = max(len(w.branch or "(detached)") for w in worktrees)
    for tree in worktrees:
        label = tree.branch or "(detached)"
        who = "the engine checkout itself" if tree.path.resolve() == engine.resolve() \
            else (f"project {tree.project.name}" if tree.project else "no listed project")
        gone = "" if tree.exists else "   MISSING on disk"
        print(f"  {label:<{width}}  {tree.path}")
        print(f"  {'':<{width}}  {who}{gone}")

    stranded = [w for w in worktrees if not w.exists]
    if stranded:
        print(f"\n{len(stranded)} worktree(s) no longer on disk still hold their branch:")
        print(f"  git -C {engine} worktree prune")

    orphans = []
    for root, toy in projects.items():
        if toy.engine_mode != "worktree":
            continue
        own = toy.engine_path
        if own is None or not hub.is_toyengine_checkout(own):
            orphans.append((root, toy))
    if orphans:
        print(f"\n{len(orphans)} project(s) want an engine worktree but have none:")
        for root, toy in orphans:
            print(f"  {root.name:<20} {toy.describe_engine()}")
            print(f"  {'':<20} -> toyproject worktree {root}"
                  + (f" --branch {toy.engine_branch}" if toy.engine_branch else ""))
    return 0


def cmd_projects(ctx, args):
    """Every listed project with its engine, read from the list rather than through toyhub.

    Also `list` and `ls`. `toyhub list` is the plain listing; this adds the state a management
    tool wants at a glance -- whether the engine is actually in place, and whether the scripts are
    current -- without running a check suite per project.
    """
    rows = []
    for path in hub.read_registry():
        toy = find_toy(path) if path.is_dir() else None
        if toy is None:
            rows.append((path.name, path, "(folder gone)" if not path.is_dir() else "(no .toy)",
                         ""))
            continue
        engine_ok = hub.is_toyengine_checkout(path / ".libs" / "toyengine")
        try:
            own = template_engine(ctx, path)
            stale = sum(1 for c in template.plan(path, own, toy,
                                                 unmodified=provenance(ctx, own))
                        if c.state == "stale")
        except FileNotFoundError:
            stale = 0
        notes = []
        if not engine_ok:
            notes.append("engine not set up")
        if stale:
            notes.append(f"{stale} stale script(s)")
        rows.append((path.name, path, toy.describe_engine(), ", ".join(notes)))
    if not rows:
        print("no projects listed -- `toyproject new <dir>` or `toyproject adopt <dir>`")
        return 0
    name_w = max(len(r[0]) for r in rows)
    eng_w = max(len(r[2]) for r in rows)
    for name, path, engine, notes in rows:
        print(f"  {name:<{name_w}}  {engine:<{eng_w}}  {path}"
              + (f"\n  {'':<{name_w}}  {notes}" if notes else ""))
    return 0


# --- update ------------------------------------------------------------------------------------

def update_targets(ctx, args):
    """The projects an `update` covers.

    Args:
        ctx (Context): The engine context.
        args (argparse.Namespace): Parsed `update` arguments.

    Returns:
        tuple: `(roots, gone)` -- the project folders to update, in order and without repeats,
            and (with `--all`) the listed folders that no longer exist.

    Raises:
        ValueError: If both `--all` and named projects are given.
        FileNotFoundError: If a named project resolves to nothing.
    """
    if args.all and args.dirs:
        raise ValueError("update takes --all or a list of projects, not both")
    if args.all:
        listed = hub.read_registry()
        roots = [p for p in listed if p.is_dir() and find_toy(p) is not None]
        gone = [p for p in listed if not p.is_dir()]
    else:
        roots = [resolve_project(ctx, d) for d in (args.dirs or ["."])]
        gone = []
    seen, ordered = set(), []
    for root in roots:
        root = root.resolve()
        if root not in seen:
            seen.add(root)
            ordered.append(root)
    return ordered, gone


def engine_head(root, git):
    """The commit a project's `.libs/toyengine` is at, or `""` when it has no engine in place."""
    libs = pathlib.Path(root) / ".libs" / "toyengine"
    return git.text(["rev-parse", "HEAD"], libs) if hub.is_toyengine_checkout(libs) else ""


def update_engine(ctx, root, toy, args, shared):
    """Moves one project's engine forward through `toyhub upgrade`.

    A shared checkout is fast-forwarded once per run however many listed projects link to it:
    `shared` maps each one already handled to the project that handled it.

    Args:
        ctx (Context): The engine context.
        root (pathlib.Path): The project root.
        toy (ToyFile): The project's `.toy`.
        args (argparse.Namespace): Parsed `update` arguments.
        shared (dict): Shared checkouts already updated this run, updated in place.

    Returns:
        str: A one-line account of what happened to the engine.

    Raises:
        hub.ToyhubError: If `toyhub upgrade` fails, e.g. on a merge conflict it aborted.
    """
    command = ["upgrade", root]
    note = ""
    if toy.engine_mode == "linked":
        key = toy.engine_path.resolve() if toy.engine_path else None
        if key in shared:
            return f"shared checkout, handled with {shared[key]}"
        shared[key] = root.name
        if args.base or args.rebase:
            note = " (--base / --rebase do not move a shared checkout)"
    else:
        if args.base:
            command += ["--ref", args.base]
        if args.rebase:
            command.append("--rebase")
    if args.dry_run:
        return "would run toyhub " + " ".join(str(c) for c in command) + note
    before = engine_head(root, ctx.git)
    try:
        ctx.toyhub.run(command)
    except hub.ToyhubError:
        if toy.engine_mode == "linked":
            shared[key] = f"{root.name} (which failed)"
        raise
    after = engine_head(root, ctx.git)
    if not before or not after:
        return "updated" + note
    return ("unchanged" if before == after else f"{before[:9]} -> {after[:9]}") + note


def update_scripts(ctx, root, toy, args):
    """Syncs one project's scripts with the template of the engine it now builds.

    Runs after the engine update, because a project's own engine (a worktree or a clone) brings
    its own `templates/project/`, and that is the one its scripts belong to. Files the project
    has edited are held back, exactly as `sync --write` holds them.

    Returns:
        str: A one-line account of what was written and what was held back.
    """
    engine = template_engine(ctx, root)
    changes = template.plan(root, engine, toy, unmodified=provenance(ctx, engine))
    pending = [c for c in changes if c.writes]
    held = [c.rel for c in changes if c.state == "customized"]
    if args.dry_run:
        parts = [f"{len(pending)} would be written ({', '.join(c.rel for c in pending)})"] \
            if pending else ["current"]
    else:
        written = template.apply(pending, engine, backup=not args.no_backup) if pending else []
        for change in written:
            if change.added:
                print(f"[update] appended {len(change.added)} line(s) to {change.rel}")
            else:
                verb = "wrote" if change.state == "missing" else "refreshed"
                print(f"[update] {verb} {change.rel}")
        parts = [f"{len(written)} written"] if written else ["current"]
    if held:
        parts.append(f"{len(held)} held back as edited ({', '.join(held)}; `sync --force`)")
    return ", ".join(parts)


def update_checks(ctx, root):
    """Runs the doctor over a project and prints only what is not ok.

    Returns:
        str: `"ok"`, `"warn"` or `"error"`, the worst level found.
    """
    own = template_engine(ctx, root)
    checks = doctor_mod.inspect(root, ctx.engine, find_toy(root), ctx.git, template_engine=own,
                                unmodified=provenance(ctx, own))
    bad = [c for c in checks if c.level != "ok"]
    for check in bad:
        print(f"[update] {check.level}: {check.name} -- {check.detail}"
              + (f" (-> {check.fix})" if check.fix else ""))
    if any(c.level == "error" for c in bad):
        return "error"
    return "warn" if bad else "ok"


def cmd_update(ctx, args):
    """Brings projects current: the engine forward, then the scripts, then a check.

    Per project, in this order: `toyhub upgrade` (whatever moving forward means for its engine
    mode), a template sync against the engine it then builds, an optional build, and the doctor.
    A failure in one project is reported and the run carries on with the next; the exit status
    says whether any failed.
    """
    roots, gone = update_targets(ctx, args)
    if not roots:
        print("no projects to update -- `toyproject new <dir>` or `toyproject adopt <dir>`")
        return 0
    shared = {}
    rows = []
    for root in roots:
        print(f"== {root.name}  ({root})")
        toy = find_toy(root)
        if toy is None:
            print(f"[update] {root} has no .toy file -- `toyproject adopt {root}` first")
            rows.append((root.name, "-", "-", "failed"))
            continue
        status, engine_note, scripts_note = "ok", "left alone", "left alone"
        if not args.no_engine:
            try:
                engine_note = update_engine(ctx, root, toy, args, shared)
            except hub.ToyhubError as exc:
                engine_note, status = str(exc), "failed"
        if not args.no_scripts:
            scripts_note = update_scripts(ctx, root, find_toy(root) or toy, args)
        if args.build and not args.dry_run and status != "failed":
            try:
                ctx.toyhub.run(["build", root])
            except hub.ToyhubError as exc:
                print(f"[update] {exc}")
                status = "failed"
        level = update_checks(ctx, root)
        if status != "failed" and level != "ok":
            status = level
        print(f"[update] engine: {engine_note}")
        print(f"[update] scripts: {scripts_note}")
        print()
        rows.append((root.name, engine_note, scripts_note, status))

    if len(rows) > 1 or gone:
        width = max(len(r[0]) for r in rows)
        print("summary")
        for name, engine_note, scripts_note, status in rows:
            print(f"  {status:<6} {name:<{width}}  engine: {engine_note}; scripts: {scripts_note}")
        for path in gone:
            print(f"  gone   {path}  (`toyproject forget {path}` stops listing it)")
    return 1 if any(r[3] in ("failed", "error") for r in rows) else 0


def add_parsers(sub):
    """Adds every management command to a subparser set.

    Args:
        sub (argparse._SubParsersAction): The subcommand group to add to.
    """
    new = sub.add_parser("new", help="create a folder as a new project")
    new.add_argument("dir", help="the project folder to create (its name is the project's)")
    new.add_argument("--no-setup", action="store_true",
                     help="write the project but do not put its engine in place yet")
    add_engine_options(new)
    new.set_defaults(func=cmd_new)

    adopt = sub.add_parser(
        "adopt", help="make an existing folder a project, and bring an existing one up to date")
    adopt.add_argument("dir", help="the folder to adopt")
    adopt.add_argument("--no-backup", action="store_true",
                       help="do not keep a .toybak of each refreshed script")
    add_engine_options(adopt)
    adopt.set_defaults(func=cmd_adopt)

    worktree = sub.add_parser(
        "worktree", help="give a project its own engine worktree, on its own branch")
    worktree.add_argument("dir", nargs="?", default=".",
                          help="the project (a path, or a listed project's name)")
    worktree.add_argument("worktree_branch", nargs="?", metavar="BRANCH",
                          help="the engine branch to put it on (default: the project's name)")
    worktree.add_argument("--branch", metavar="B", help="the engine branch to put it on")
    worktree.add_argument("--base", "--ref", dest="base", metavar="REF",
                          help="the branch, tag or commit the new engine branch starts at -- "
                               "another project's engine branch (--base planetoy) as readily "
                               "as main")
    worktree.add_argument("--from", dest="from_checkout", metavar="CHECKOUT",
                          help="the toyengine checkout to branch from (default: this one)")
    worktree.add_argument("--path", dest="engine_path", metavar="P",
                          help=f"where in the project the engine goes (default "
                               f"{hub.ENGINE_SUBDIR})")
    worktree.add_argument("--force", "-f", action="store_true",
                          help="throw away uncommitted work in the engine being replaced")
    worktree.set_defaults(func=cmd_worktree)

    sync = sub.add_parser(
        "sync", help="bring a project's scripts up to date with the engine's template")
    sync.add_argument("dir", nargs="?", default=".",
                      help="the project (a path, or a listed project's name)")
    sync.add_argument("--write", action="store_true", help="apply the changes (default: report)")
    sync.add_argument("--force", action="store_true",
                      help="overwrite files this project has edited too (they are held back by "
                           "default; a .toybak is still kept)")
    sync.add_argument("--diff", action="store_true", help="show what each change does")
    sync.add_argument("--only", action="append", metavar="FILE",
                      help="only this template file; repeatable")
    sync.add_argument("--no-backup", action="store_true",
                      help="do not keep a .toybak of each refreshed file")
    sync.add_argument("--verbose", "-v", action="store_true",
                      help="list files that are already up to date too")
    sync.set_defaults(func=cmd_sync)

    doctor = sub.add_parser("doctor", help="check a project over and name what fixes it")
    doctor.add_argument("dir", nargs="?", default=".",
                        help="the project (a path, or a listed project's name)")
    doctor.add_argument("--fix", action="store_true",
                        help="run the safe repairs: list it, sync its scripts, ./setup.sh")
    doctor.set_defaults(func=cmd_doctor)

    worktrees = sub.add_parser(
        "worktrees", help="every engine worktree, and the project each belongs to")
    # SUPPRESS, so `toy --engine X worktrees` is not overwritten by this one's absent value:
    # both spellings land in the same `args.engine` the Context is made from.
    worktrees.add_argument("--engine", metavar="DIR", default=argparse.SUPPRESS,
                           help="the engine checkout to survey (default: this one)")
    worktrees.set_defaults(func=cmd_worktrees)

    projects = sub.add_parser(
        "projects", aliases=["list", "ls"],
        help="every listed project, its engine, and whether it is current")
    projects.set_defaults(func=cmd_projects)

    update = sub.add_parser(
        "update", help="bring projects current: engine forward, scripts synced, then checked")
    update.add_argument("dirs", nargs="*", metavar="dir",
                        help="projects (paths or listed names; default: the current directory)")
    update.add_argument("--all", action="store_true", help="every listed project")
    update.add_argument("--base", "--ref", dest="base", metavar="REF",
                        help="worktree / own: what the engine branch takes in (default main); a "
                             "branchless own clone or pinned engine moves to it instead")
    update.add_argument("--rebase", action="store_true",
                        help="rebase an engine branch onto the base instead of merging it")
    update.add_argument("--no-engine", action="store_true", help="leave every engine where it is")
    update.add_argument("--no-scripts", action="store_true", help="leave the scripts as they are")
    update.add_argument("--no-backup", action="store_true",
                        help="do not keep a .toybak of each refreshed script")
    update.add_argument("--build", action="store_true",
                        help="build each project afterwards, one at a time")
    update.add_argument("--dry-run", "-n", action="store_true",
                        help="say what would happen and change nothing")
    update.set_defaults(func=cmd_update)

    for name, text in PASSTHROUGH.items():
        parser = sub.add_parser(name, help=text, add_help=False)
        parser.add_argument("rest", nargs=argparse.REMAINDER)
        parser.set_defaults(func=cmd_passthrough)
