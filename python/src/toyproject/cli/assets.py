"""The asset-side commands: what a project's assets tree holds, and a starter scene in it.

`info` is the quick way to confirm a generator will find the project you think it will, and
`new-scene` is a runnable example of the library that produces something loadable. Everything
beyond these two is a script written against the library itself (`bin/toypy`), which is why
there is no third.
"""

import argparse

from .. import Material, Obj, Project, Scene, vec3
from ..project import ASSET_DIRS


def cmd_info(ctx, args):
    """Prints where the project is and what its assets tree holds."""
    project = Project(args.path) if args.path else Project.find()
    print(f"project   {project.name}")
    print(f"root      {project.root}")
    print(f"toy file  {project.toy_file or '(none -- an engine checkout)'}")
    print(f"engine    {project.engine_dir or '(not set up; run ./setup.sh)'}")
    print(f"assets    {project.assets}"
          f"{'' if project.assets.is_dir() else '   (does not exist yet)'}")
    if not project.assets.is_dir():
        print("\nA project with no assets/ has not been opened yet: ./editor.sh or ./run.sh "
              "creates the starter tree (config.yaml, a scene and the base meshes).")
        return 0
    print("\nkind                files")
    for kind in sorted(ASSET_DIRS):
        folder = project.dir_for(kind)
        if not folder.is_dir():
            continue
        count = sum(1 for p in folder.rglob("*") if p.is_file())
        print(f"  {kind:<18} {count:>5}  {folder.relative_to(project.root)}")
    return 0


def cmd_new_scene(ctx, args):
    """Writes a loadable starter scene: ground, a prop, an orbit camera and a sun."""
    project = Project(args.path) if args.path else Project.find()
    name = args.name
    scene_name = name.rsplit("/", 1)[-1]

    if not args.no_material:
        Material(albedo=(0.85, 0.15, 0.12), roughness=0.3,
                 header=f"Made by `toyproject new-scene {name}`.").write(
                     project, f"basic/{scene_name}_prop")

    scene = Scene(scene_name, header=(
        f"{scene_name} -- made by `toyproject new-scene {name}`.\n"
        f"\n"
        f"Run: ./run.sh {scene_name}"))
    scene.add(Obj("ground")
              .transform(position=(0, 0, 0), rotation=(0, 0, 0), scale=(10, 10, 1))
              .mesh("plane"))
    prop = Obj("prop").transform(position=(0, 0, 1), rotation=(0, 0, 0), scale=(1, 1, 1))
    if args.no_material:
        prop.mesh("cube")
    else:
        prop.mesh("cube", material=f"materials/{scene_name}_prop")
    scene.add(prop)
    scene.add(Obj("camera")
              .transform(position=(0, -10, 6), rotation=(65, 0, 0), scale=(1, 1, 1))
              .camera()
              .component("CameraController", mode="orbit", target=vec3((0, 0, 0.75)),
                         min_distance=2.0, max_distance=40.0))
    scene.add(Obj("sun")
              .transform(position=(0, 0, 20), rotation=(0, 0, 0), scale=(1, 1, 1))
              .directional_light())
    scene.write(project, name)
    print(project.report())
    return 0


def add_path_option(parser):
    """Adds `--path` (the project root) after the command as well as before it.

    The default is SUPPRESS, so a `toy --path P info` given before the command is not
    overwritten by this one's absent value: both spellings land in the same `args.path`.

    Args:
        parser (argparse.ArgumentParser): The subcommand's parser.
    """
    parser.add_argument("--path", default=argparse.SUPPRESS,
                        help="the project root (default: found from the cwd)")


def add_parsers(sub):
    """Adds the asset commands to a subparser set.

    Args:
        sub (argparse._SubParsersAction): The subcommand group to add to.
    """
    info = sub.add_parser("info", help="where this project is, and what its assets hold")
    add_path_option(info)
    info.set_defaults(func=cmd_info)

    new_scene = sub.add_parser("new-scene", help="write a loadable starter scene")
    new_scene.add_argument("name", help="path under assets/scenes, e.g. effects/my_demo")
    new_scene.add_argument("--no-material", action="store_true",
                           help="use the engine's default material instead of writing one")
    add_path_option(new_scene)
    new_scene.set_defaults(func=cmd_new_scene)
