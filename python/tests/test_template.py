"""Comparing a project's scripts against the engine's project template, and closing the gap.

The thing being tested is a judgement rather than a transformation: which files the engine owns
and may refresh, which are the project's own and must survive a sync untouched, and which are
merged line by line. Getting that wrong either leaves a project stale (the bug this closes) or
overwrites someone's edited `build.sh` (a worse one), so each policy gets its own case.

The template is synthesised here rather than read from the real `templates/project/`: these
cases are about the policy, and pinning them to the committed template's contents would make
every edit to a project script a test failure. The real template is checked in `test_cli.py`'s
`TestTemplatePolicy`, which fails if a file is added to it without being given an owner.
"""

import pytest

from toyproject import template


@pytest.fixture
def engine(tmp_path):
    """A stand-in engine checkout with a small project template in it."""
    root = tmp_path / "engine"
    folder = root / "templates" / "project"
    (folder / "bin").mkdir(parents=True)
    (folder / "src").mkdir(parents=True)
    (folder / "build.sh").write_text("#!/usr/bin/env bash\n# version two\n")
    (folder / "build.sh").chmod(0o755)
    (folder / ".toyenv.sh").write_text("# shared helpers, version two\n")
    (folder / "bin" / "toypy").write_text("# toypy\n")
    (folder / "project.toy").write_text("target: @TARGET@\nengine:\n  ref: @REF@\n")
    (folder / "CMakeLists.txt").write_text("project(@TARGET@ CXX)  # @NAME@\n")
    (folder / "src" / "game_module.cpp").write_text("// @NAME@\n")
    (folder / ".gitignore").write_text("# trees\nbuild/\n# engines\n.libs/\n")
    return root


@pytest.fixture
def project(tmp_path):
    """A project made by an older engine: a .toy, one stale script, a thin .gitignore."""
    root = tmp_path / "oldgame"
    root.mkdir()
    (root / "oldgame.toy").write_text("target: oldgame\nengine:\n  ref: abc123\n")
    (root / "build.sh").write_text("#!/usr/bin/env bash\n# version one\n")
    (root / ".gitignore").write_text("build/\n")
    return root


def plan_by_name(root, engine, toy=None, only=()):
    """The plan as a `{relative path: Change}` mapping, for looking one file up."""
    return {change.rel: change for change in template.plan(root, engine, toy, only)}


class TestNames:
    @pytest.mark.parametrize("folder, target", [
        ("mygame", "mygame"),
        ("My Game", "my_game"),
        ("my-game.v2", "my_game_v2"),
        ("2048", "game_2048"),
        ("toyengine", "game_toyengine"),
        ("toyengine_hub", "game_toyengine_hub"),
        ("!!!", "game"),
    ])
    def test_a_folder_name_becomes_a_cmake_target(self, folder, target):
        assert template.target_name(folder) == target

    @pytest.mark.parametrize("folder, branch", [
        ("mygame", "mygame"),
        ("My Game", "my-game"),
        ("--weird--", "weird"),
        ("feature/thing", "feature/thing"),
    ])
    def test_a_folder_name_becomes_a_branch_name(self, folder, branch):
        assert template.branch_name(folder) == branch


class TestPlan:
    def test_a_managed_file_that_differs_is_stale(self, project, engine):
        assert plan_by_name(project, engine)["build.sh"].state == "stale"

    def test_a_managed_file_that_is_absent_is_missing(self, project, engine):
        assert plan_by_name(project, engine)[".toyenv.sh"].state == "missing"

    def test_a_seed_file_the_project_has_edited_is_its_own(self, project, engine):
        # The .toy is the project's identity: a sync must never rewrite it.
        assert plan_by_name(project, engine)["oldgame.toy"].state == "yours"

    def test_the_template_s_project_toy_is_named_after_the_target(self, project, engine):
        plan = plan_by_name(project, engine)
        assert "oldgame.toy" in plan
        assert "project.toy" not in plan

    def test_a_managed_file_the_toy_asks_to_keep_is_kept(self, project, engine):
        (project / "oldgame.toy").write_text(
            "target: oldgame\ntemplate:\n  keep: build.sh\n")
        from toyproject.toyfile import ToyFile
        toy = ToyFile(project / "oldgame.toy")
        assert plan_by_name(project, engine, toy)["build.sh"].state == "kept"

    def test_a_starter_module_is_written_into_a_project_with_no_c_of_its_own(
            self, project, engine):
        assert plan_by_name(project, engine)["src/game_module.cpp"].state == "missing"

    def test_a_starter_module_is_declined_by_a_project_that_has_sources(self, project, engine):
        # Its TOY_MODULE() would be a second one, declaring the example component again.
        (project / "src").mkdir()
        (project / "src" / "mygame_module.cpp").write_text("// TOY_MODULE lives here\n")
        change = plan_by_name(project, engine)["src/game_module.cpp"]
        assert change.state == "declined"
        assert not change.writes

    def test_only_restricts_the_plan_to_one_file(self, project, engine):
        plan = plan_by_name(project, engine, only=["build.sh"])
        assert list(plan) == ["build.sh"]

    def test_placeholders_are_substituted_from_the_toy(self, project, engine):
        from toyproject.toyfile import ToyFile
        toy = ToyFile(project / "oldgame.toy")
        text = plan_by_name(project, engine, toy)["CMakeLists.txt"].text
        assert text == "project(oldgame CXX)  # oldgame\n"

    def test_a_gitignore_reports_only_the_lines_it_lacks(self, project, engine):
        change = plan_by_name(project, engine)[".gitignore"]
        assert change.policy == template.MERGE
        assert ".libs/" in change.added
        assert "build/" not in change.added

    def test_a_comment_travels_with_the_line_it_explains(self, project, engine):
        added = plan_by_name(project, engine)[".gitignore"].added
        assert added == ["# engines", ".libs/"]

    def test_a_diff_shows_what_would_change(self, project, engine):
        diff = plan_by_name(project, engine)["build.sh"].diff()
        assert "-# version one" in diff
        assert "+# version two" in diff


class TestApply:
    def test_it_writes_what_the_plan_found(self, project, engine):
        changes = template.plan(project, engine)
        template.apply([c for c in changes if c.writes], engine)
        assert (project / ".toyenv.sh").read_text() == "# shared helpers, version two\n"
        assert (project / "build.sh").read_text().endswith("# version two\n")

    def test_a_refreshed_file_s_previous_contents_are_kept_beside_it(self, project, engine):
        template.apply(template.plan(project, engine), engine)
        kept = project / f"build.sh{template.BACKUP_SUFFIX}"
        assert kept.read_text() == "#!/usr/bin/env bash\n# version one\n"

    def test_the_template_s_executable_bit_carries_over(self, project, engine):
        template.apply(template.plan(project, engine), engine)
        import os
        assert os.access(project / "build.sh", os.X_OK)
        assert not os.access(project / ".toyenv.sh", os.X_OK)

    def test_a_gitignore_is_appended_to_rather_than_replaced(self, project, engine):
        template.apply(template.plan(project, engine), engine)
        lines = (project / ".gitignore").read_text().splitlines()
        assert lines[0] == "build/"
        assert ".libs/" in lines

    def test_the_project_s_own_files_are_left_alone(self, project, engine):
        before = (project / "oldgame.toy").read_text()
        template.apply(template.plan(project, engine), engine)
        assert (project / "oldgame.toy").read_text() == before

    def test_a_second_run_changes_nothing(self, project, engine):
        template.apply(template.plan(project, engine), engine)
        again = template.plan(project, engine)
        assert [c.rel for c in again if c.writes] == []

    def test_nested_directories_are_created(self, project, engine):
        template.apply(template.plan(project, engine), engine)
        assert (project / "bin" / "toypy").is_file()
        assert (project / "src" / "game_module.cpp").is_file()

    def test_backups_can_be_turned_off(self, project, engine):
        template.apply(template.plan(project, engine), engine, backup=False)
        assert not (project / f"build.sh{template.BACKUP_SUFFIX}").exists()


class TestTemplateDir:
    def test_a_checkout_without_the_template_says_so(self, tmp_path):
        with pytest.raises(FileNotFoundError, match="templates/project"):
            template.template_files(tmp_path)
