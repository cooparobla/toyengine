# toyproject -- set up, manage and write toyengine projects from Python

Two things in one uv project: a **command line** that creates and manages projects (`toy`), and
a **library** that writes their assets (`toyproject`).

```bash
toy new mygame --worktree                     a project with an engine worktree of its own
toy new mygame --worktree --base planetoy     ...branched off planetoy's engine work
toy adopt ~/git/oldgame                       make a folder a project, and bring it up to date
toy doctor mygame --fix                       check it over, run the safe repairs
toy sync mygame --diff                        what the engine's template has that it lacks
toy worktrees                                 every engine worktree, and whose it is
toy projects                                  every listed project, its engine, its state
toy editor mygame                             open it
```

`toyproject` is the same command under the name every project's `bin/toyproject` already
reaches, so `bin/toyproject doctor` works from inside a project with no engine path to type.

## The command line

**Creating a project and moving its engine is `tools/toyhub`'s, and this delegates to it.**
That bash script is the one implementation of what a project is -- the GUI hub
(`build/toyengine_hub`) drives it too -- and a second definition in Python would be a second
thing to keep in step. `toy new`, `copy`, `forget`, `delete`, `link`, `worktree`, `own`, `upgrade`,
`build`, `run`, `editor`, `package`, `open` and `rebuild` all hand straight to it, and
`toy <command> --help` prints toyhub's own entry for one of them.

What the command line adds is the things that had no implementation anywhere:

| | |
|---|---|
| `toy sync` | A project's scripts (`build.sh`, `run.sh`, `editor.sh`, `setup.sh`, `clean.sh`, `package.sh`, `.toyenv.sh`, `bin/`) were copied from `templates/project/` when it was created, and `toyhub new` / `toyhub add` **never overwrite a file that is already there** -- right when setting a folder up around existing content, and also why a project made months ago still runs that month's scripts. `sync` compares them against the engine's current template and writes the difference. See *stale, or edited on purpose?* below. |
| `toy doctor` | The handful of things that have to agree about a project -- the `.toy`, the engine `engine.link` names, the `.libs/toyengine` symlink, an engine worktree's registration and branch, the `.gitignore` that keeps that engine out of the project's history, `assets/`, the scripts, the toolchain -- each checked, each naming its fix. `--fix` runs the safe three. |
| `toy update` | "Bring it current" over one project, several, or `--all` listed ones. Per project: `toyhub upgrade` (fast-forward a shared checkout -- once per run, however many projects link it -- merge `main` or `--base R` into an engine branch, `--rebase` to rebase instead), then a template sync against the engine it now builds (edited files held back, as in `sync`), an optional `--build`, and the doctor's non-ok checks. `--dry-run` says what it would do. One project failing does not stop the rest; the summary names each, and any listed folder that is gone. |
| `toy projects` | Also `list` / `ls`: every listed project, its engine, whether that engine is in place, and how many of its scripts are stale. |
| `toy worktrees` | The engine-side view: every git worktree of the engine checkout, the branch it holds, the project it is the engine of, and the two ways those disagree (a worktree whose project folder is gone but which still holds its branch; a project whose `.toy` says `worktree` but which has none). |

`toy adopt <dir>` is those in the order that turns any folder into a working, current project,
and is safe to re-run: list it, lay the template in if it has no `.toy`, sync the scripts, then
put the engine in place.

### Stale, or edited on purpose?

A script that differs from the template is one of two things, and its contents cannot say
which: an untouched copy of an **older** template, or one the project has **edited**. Treating
an edit as staleness overwrites work -- planetlandia had written its own scene-path guidance
into `run.sh` and its `bake` tool into `bin/README.md`, and a refresh took both out.

So the engine's own git history decides. A copy whose contents match some past revision of that
template file was never touched, and fast-forwarding it is safe. A copy matching no revision the
template ever had carries edits: `sync` reports it, holds it back, and only `--force` overwrites
it (still keeping a `.toybak`). When no history is available at all -- a non-git engine checkout
-- every difference is held back, because the undecidable case must not be the destructive one.

A project that would rather not be told at all names the file in its `.toy`:

```yaml
template:
  keep: build.sh, package.sh
```

The files the project owns outright are never compared this way: the `.toy`, `CMakeLists.txt`,
`README.md`, `CLAUDE.md`, and `src/game_module.cpp` (which is only ever written into a project
with no C++ of its own -- its `TOY_MODULE()` would otherwise be a second one).

### Engine worktrees, and basing one on another project's branch

A project in `worktree` mode has its own git worktree of a toyengine checkout at
`<project>/engine`, on its own branch, with `.libs/toyengine` symlinked to it -- so the project
builds the engine tree it edits, engine commits land on that branch in the checkout's own
history, and no other project sees them until they are merged. It costs no second clone: a
worktree shares the checkout's object store.

The branch it **starts at** is `--base`, and it does not have to be `main`:

```bash
toy new mygame --worktree --base planetoy          # on top of planetoy's engine work
toy worktree mygame --branch mygame-ui --base v0.4 # a tag or a commit, on an existing project
toy worktree mygame --from ~/git/other-toyengine   # branch from another checkout entirely
```

A base that exists only on the remote is fetched and taken as `origin/<base>`, because a bare
name never resolves to a remote branch in git. `--ref` is accepted as a spelling of `--base`.

## The library

A toyengine project is self-contained in its `assets/` tree. Scenes, objects, materials,
meshes, textures, UI, animations and the rest are YAML and PNG the engine loads directly, and
the only thing outside that tree is whatever C++ the project adds in `src/`. So any program that
can write those files can author a game's content -- no compiler, no engine, no bindings.

That is all this package is: a writer for those files, carrying the schemas and the formatting
conventions the committed assets already use.

**It does not talk to the engine.** There are no bindings and no embedded interpreter, and
nothing in `src/` imports it. It emits files; the engine reads them on its next load.

## Using it

```bash
cd python
uv sync                      # creates .venv and installs toyproject (editable) + numpy
uv run toyproject info       # where am I, and what does this project hold
uv run pytest                # the test suite
```

```python
from toyproject import Project, Scene, Obj, Material

project = Project.find()                       # walks up to the nearest *.toy
Material(albedo=(0.85, 0.15, 0.12), roughness=0.3).write(project, "basic/red_plastic")
(Scene("demo", header="Run: ./run.sh demo")
    .add(Obj("ground").transform(scale=(10, 10, 1)).mesh("plane"))
    .add(Obj("prop").transform(position=(0, 0, 1))
         .mesh("cube", material="materials/red_plastic"))
    .add(Obj("camera").transform(position=(0, -10, 6), rotation=(65, 0, 0)).camera())
    .add(Obj("sun").transform(position=(0, 0, 20)).directional_light())
    .write(project, "effects/demo"))
print(project.report())
```

From a project rather than the engine, reach it through the engine symlink every project
already has -- `.libs/toyengine/python` -- which is what `bin/toypy` in a project does for you.

## What is here

| Module | For |
|---|---|
| `toyproject.cli` | the command line: `cli.manage` for projects, `cli.assets` for `info` / `new-scene` |
| `toyproject.hub` | finding the engine, reading the project list, driving `tools/toyhub`, asking git |
| `toyproject.toyfile` | `ToyFile`: the `.toy` file, read the way the awk readers in bash read it |
| `toyproject.template` | comparing a project's scripts against `templates/project/`, and the write that closes the gap |
| `toyproject.doctor` | the project checks, and the fix each one names |
| `toyproject.project` | `Project`: finding a project, and where each of the 16 asset kinds belongs |
| `toyproject.yamlwrite` | the deterministic YAML emitter, `Flow`, and the number formats |
| `toyproject.png` | 8-bit RGBA and 16-bit greyscale PNGs, with no third-party dependency |
| `toyproject.assets` | typed builders for scenes, objects, materials, meshes and textures, and `write_asset` for every other kind |

Typed builders cover the five kinds the generators under `tools/` actually hammer. The other
eleven go through `write_asset`, which puts the file in the right place and emits it the same
way, leaving the document's shape to the caller. Promoting one to a builder is worth doing when
its key order starts mattering.

## Two things it deliberately will not do

**It does not validate component keys.** There is no reflection in the engine -- every key is
parsed by hand in C++ -- so a misspelled key, or one belonging to a component that was renamed,
is **silently ignored** at load. This package cannot see that. The authority on component keys
is [`.claude/skills/create-scene/reference/components.md`](../.claude/skills/create-scene/reference/components.md);
`Obj`'s convenience methods spell the common ones correctly by construction, and
`Obj.component()` passes anything through.

**It does not create a new project's starter assets.** `assets/config.yaml`, the first scene and
the base meshes come from the editor's own `--new-project`, which a project's `.toyenv.sh` runs
through `ensure_assets()`, so there is one definition of what a starter project holds. This
package writes into a project that already exists.

## Why the YAML is emitted by hand

Assets are reviewed as diffs, so output has to be stable, minimally quoted, and laid out the way
the committed assets are. A general-purpose serializer reorders keys, quotes freely and folds
lines, and that diff noise hides real changes.

The number format is an explicit parameter for the same reason, because the tree genuinely
holds more than one:

| Format | Spells `-1.0` as | Reproduces |
|---|---|---|
| `fmt_num` (default) | `-1.0` | scenes, objects, materials, and `tools/gen_water_grid_mesh.py`'s meshes |
| `fmt_g6` | `-1` | `tools/mesh_yaml.py`'s tile meshes |

`tools/mesh_yaml.py`'s docstring claimed its format matched `gen_water_grid_mesh.py`; it did
not, and the files on disk differ accordingly. `tests/test_mesh_matches_committed.py` pins both
down by regenerating `assets/meshes/water/water_grid.yaml` and comparing it byte for byte, which
is what makes it safe to port the existing generators onto this package: adopting it must not
rewrite a single committed asset.
