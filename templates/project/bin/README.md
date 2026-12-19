# bin/ -- this project's executables

Things you run, as opposed to things the engine loads. New executables belong here.

| | |
|---|---|
| [`toypy`](toypy) | Python with this project's asset API (`toyproject`) importable -- a script, `-c '<code>'`, or a REPL |
| [`toyproject`](toyproject) | the project command line: `update`, `doctor`, `sync`, `worktrees`, `info`, `new-scene` |

The six scripts at the project root -- `build.sh`, `run.sh`, `editor.sh`, `setup.sh`,
`clean.sh`, `package.sh` -- stay where they are. `toyhub` and the hub invoke them by those exact
paths (`tools/toyhub` execs `<project>/build.sh` and friends), so they are part of a project's
interface rather than a free choice of layout.

## Keeping the project itself in order

`bin/toyproject doctor` checks over the things that have to agree about a project and are silent
when they do not: the `.toy` file, the engine `.libs/toyengine` points at, an engine worktree's
registration and the branch it is on, the `.gitignore` that keeps that engine out of this
project's history, `assets/`, and the toolchain. Each finding names the command that closes it,
and `--fix` runs the safe ones.

`bin/toyproject sync` is the other half. The scripts at this project's root came from the
engine's `templates/project/` when the project was made, and nothing overwrites them afterwards
-- so a project made months ago still runs that month's `build.sh` and `.toyenv.sh`. `sync`
reports what the engine's template has moved on to, `--diff` shows it, and `--write` applies it,
keeping a `.toybak` of anything it replaces.

**A script this project has edited is held back automatically.** A difference alone cannot say
whether a script is an old copy or an edited one, so the engine's git history decides: a copy
matching some past revision of the template was never touched and is safe to fast-forward, and
one matching no revision it ever had is this project's and is left alone (`--force` overrides).
Files this project owns outright -- the `.toy`, `CMakeLists.txt`, `README.md`, `CLAUDE.md`,
`src/game_module.cpp` -- are never compared at all. To stop being told about a file:

```yaml
template:
  keep: build.sh
```

## The asset API

A toyengine project is self-contained in its `assets/` tree: scenes, objects, materials, meshes,
textures, UI and animations are YAML and PNG the engine reads directly, and the only thing
outside it is whatever C++ the project adds in `src/`. So a program that writes those files can
author the project's whole content, with nothing compiled and no engine running.

```bash
bin/toyproject info
bin/toypy -c 'from toyproject import Project, Scene, Obj
p = Project.find()
Scene("demo").add(Obj("sun").transform(position=(0, 0, 20)).directional_light()).write(p, "effects/demo")
print(p.report())'
```

The environment is uv-managed and lives in the engine checkout
(`.libs/toyengine/python/.venv`), created on first use, so every project on the machine shares
one install. The API and its reference are documented in
[`.libs/toyengine/python/README.md`](../.libs/toyengine/python/README.md).

**It will not catch a misspelled component key.** The engine has no reflection -- every key is
parsed by hand in C++ -- so an unknown key is silently ignored at load. The authority on
component keys is the `create-scene` skill's `reference/components.md` in the engine checkout.
