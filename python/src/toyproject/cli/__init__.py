"""`toy` / `toyproject`: set up and manage toyengine projects from one command line.

    toy new mygame --worktree             a new project with an engine worktree of its own
    toy new mygame --worktree --base planetoy     ...branched off planetoy's engine work
    toy adopt ~/git/oldgame               make an existing folder a project, and bring it current
    toy doctor mygame --fix               check it over and run the safe repairs
    toy sync mygame --diff                what the engine's template has that this project lacks
    toy worktrees                         every engine worktree, and the project each belongs to
    toy projects                          every listed project, its engine, whether it is current
    toy update --all                      every listed project: engine forward, scripts synced
    toy editor mygame                     open it

Both names run this: `toy` for typing, `toyproject` because that is what a project is called and
what every project's `bin/toyproject` already reaches.

## What is new here, and what is not

The operations that create a project and move its engine between the three modes -- `linked`
(sharing a checkout), `worktree` (its own branch of one, inside the project) and `own` (its own
clone) -- have one implementation, `tools/toyhub`, which the GUI hub drives too. This command
line **delegates every one of them** rather than reimplementing any; see `toyproject.cli.manage`
for the table of which command goes where.

Four things it adds, because nothing else does them:

- **`sync`** -- a project's scripts came from `templates/project/` when it was created, and
  `toyhub new` / `toyhub add` never overwrite a file that is already there. So a project made
  months ago still runs that month's `build.sh` and `.toyenv.sh`. This compares them against the
  engine's current template and writes the difference, keeping a `.toybak` of anything it
  replaces and leaving the files the project owns alone.
- **`doctor`** -- the handful of things that have to agree about a project (the `.toy`, the
  engine link, the `.libs/toyengine` symlink, the worktree's registration and branch, the
  `.gitignore`, `assets/`, the scripts, the toolchain), each checked and each naming its fix.
- **`update`** -- "bring this project current" as one command, over one project, several, or
  `--all`: `toyhub upgrade` moves the engine forward as far as its mode allows (fast-forwards a
  shared checkout once, merges `main` -- or `--base` -- into an engine branch), then the scripts
  are synced against the engine the project now builds, then the doctor reports what is left.
- **`worktrees`** -- the engine-side view: every worktree of the engine checkout, the branch it
  holds, the project it is the engine of, and the two ways those can disagree.

`adopt` is the three of them in the order that turns any folder into a working, current project,
and `toyproject.cli.assets` keeps the two asset commands (`info`, `new-scene`) this command line
has always had.
"""

import argparse
import pathlib
import sys

from .. import hub
from . import assets, manage


def _prog():
    """The name this was invoked as, for usage lines that match what was typed.

    The same command is installed as `toy` and as `toyproject`, and a project reaches it through
    `bin/toyproject`, so a hardcoded name would print a command the reader did not run.

    Returns:
        str: The invoked name, or `"toyproject"` when it is not a usable one (`python -m
            toyproject`, `-c`).
    """
    name = pathlib.Path(sys.argv[0]).name if sys.argv and sys.argv[0] else ""
    return name if name and not name.startswith(("-", "__")) else "toyproject"


def build_parser():
    """The argument parser for the whole command line.

    Returns:
        argparse.ArgumentParser: The parser, with every subcommand added.
    """
    parser = argparse.ArgumentParser(
        prog=_prog(),
        description="Set up and manage toyengine projects, and write their assets.",
        epilog="Project operations are carried out by tools/toyhub, which the GUI hub drives "
               "too; `toy sync`, `toy doctor` and `toy worktrees` are this tool's own.")
    parser.add_argument("--path",
                        help="the project root, for info / new-scene (default: found from the "
                             "cwd)")
    parser.add_argument("--engine", metavar="DIR",
                        help="the engine checkout to work from (default: the one this tool is "
                             "installed in; TOYENGINE_DIR also sets it)")
    sub = parser.add_subparsers(dest="command", required=True, metavar="<command>")
    manage.add_parsers(sub)
    assets.add_parsers(sub)
    return parser


#: Options of the top-level parser that take a value, for finding where the command starts.
_GLOBAL_VALUE_OPTIONS = ("--path", "--engine")


def split_passthrough(argv):
    """Splits off the arguments of a command handed to `tools/toyhub` untouched.

    argparse cannot be trusted with them: a `REMAINDER` positional refuses a first argument that
    looks like an option, so `toy own --force mygame` and `toy link --help` would die in the
    parser instead of reaching toyhub. They are cut off here before argparse sees them.

    Args:
        argv (list): The full argument list.

    Returns:
        tuple: `(head, rest)` -- `head` is the global options and the command, `rest` everything
            after a passthrough command. `(argv, None)` when the command is not a passthrough
            one (or there is none).
    """
    i = 0
    while i < len(argv):
        arg = argv[i]
        if arg in _GLOBAL_VALUE_OPTIONS:
            i += 2
            continue
        if arg.startswith("-"):
            i += 1
            continue
        if arg in manage.PASSTHROUGH:
            return argv[:i + 1], argv[i + 1:]
        break
    return argv, None


def main(argv=None):
    """Runs the command line.

    Args:
        argv (list): Arguments, defaulting to `sys.argv[1:]`.

    Returns:
        int: A process exit status.
    """
    argv = list(sys.argv[1:] if argv is None else argv)
    head, rest = split_passthrough(argv)
    parser = build_parser()
    args = parser.parse_args(head)
    if rest is not None:
        args.rest = rest
    try:
        ctx = manage.Context(args.engine)
        return args.func(ctx, args)
    except KeyboardInterrupt:
        print("\ntoyproject: interrupted", file=sys.stderr)
        return 130
    except (FileNotFoundError, NotADirectoryError, ValueError, KeyError,
            hub.ToyhubError) as exc:
        print(f"toyproject: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
