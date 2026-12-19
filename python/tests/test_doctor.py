"""The project checks: what each one notices, and the fix it names.

Most of what goes wrong with a project is silent -- a dangling `.libs/toyengine`, a worktree on
a different branch than the `.toy` records, an engine checkout that would be committed into the
project's own history -- so every case here puts one of those states on disk and asserts the
check catches it rather than that the report reads nicely. Git answers come from a stub, as in
`test_hub.py`.
"""

import pytest

from toyproject import doctor, hub
from toyproject.toyfile import ToyFile

from test_hub import FakeGit, make_checkout


@pytest.fixture
def engine(tmp_path):
    """A stand-in engine checkout with the real project template's shape."""
    root = make_checkout(tmp_path / "toyengine")
    folder = root / "templates" / "project"
    folder.mkdir(parents=True)
    (folder / "build.sh").write_text("# version two\n")
    (folder / "project.toy").write_text("target: @TARGET@\n")
    return root


@pytest.fixture
def empty_registry(tmp_path, monkeypatch):
    """No project is listed, so the `listed` check is predictable."""
    listing = tmp_path / "projects.yaml"
    listing.write_text("projects:\n")
    monkeypatch.setattr(hub, "REGISTRY", listing)
    return listing


@pytest.fixture
def project(tmp_path, engine, empty_registry):
    """A linked project with its engine in place and its scripts current."""
    root = tmp_path / "mygame"
    root.mkdir()
    (root / "mygame.toy").write_text(
        f"target: mygame\nengine:\n  link: {engine}\n  mode: linked\n")
    (root / "build.sh").write_text("# version two\n")
    (root / ".libs").mkdir()
    (root / ".libs" / "toyengine").symlink_to(engine)
    (root / "assets").mkdir()
    (root / "assets" / "config.yaml").write_text("window: { title: mygame }\n")
    (root / ".claude").symlink_to(engine / ".claude")
    (engine / ".claude").mkdir()
    return root


def checks(root, engine, git=None):
    """The checks as a `{name: Check}` mapping."""
    found = sorted(root.glob("*.toy"))
    toy = ToyFile(found[0]) if found else None
    return {c.name: c for c in doctor.inspect(root, engine, toy, git or FakeGit())}


class TestNotAProject:
    def test_a_folder_with_no_toy_file_is_the_only_finding(self, tmp_path, engine):
        found = checks(tmp_path, engine)
        assert list(found) == ["project file"]
        assert found["project file"].level == "error"
        assert "adopt" in found["project file"].fix


class TestHealthy:
    def test_a_project_in_order_has_nothing_at_error(self, project, engine):
        found = checks(project, engine)
        assert [c.name for c in found.values() if c.level == "error"] == []

    def test_the_engine_mode_is_explained(self, project, engine):
        assert "shares a toyengine checkout" in checks(project, engine)["engine mode"].detail

    def test_a_project_not_in_the_list_is_a_warning_the_doctor_can_fix(self, project, engine):
        listed = checks(project, engine)["listed"]
        assert listed.level == "warn"
        assert listed.action == "register"


class TestEngineLink:
    def test_a_dangling_libs_symlink_is_an_error(self, project, engine):
        libs = project / ".libs" / "toyengine"
        libs.unlink()
        libs.symlink_to(project / "gone")
        found = checks(project, engine)[".libs/toyengine"]
        assert found.level == "error"
        assert found.action == "setup"

    def test_an_engine_link_pointing_nowhere_is_an_error(self, project, engine, tmp_path):
        (project / "mygame.toy").write_text(
            f"target: mygame\nengine:\n  link: {tmp_path / 'moved'}\n  mode: linked\n")
        found = checks(project, engine)["engine link"]
        assert found.level == "error"
        assert "missing" in found.detail


class TestWorktreeMode:
    @pytest.fixture
    def worktree_project(self, project, engine):
        """The same project, switched to its own engine worktree in engine/."""
        (project / "mygame.toy").write_text(
            "target: mygame\nengine:\n  link: engine\n  mode: worktree\n  branch: mygame\n")
        own = make_checkout(project / "engine")
        (own / ".git").write_text(f"gitdir: {engine}/.git/worktrees/engine\n")
        (project / ".gitignore").write_text("/engine/\n")
        return project

    def _git(self, engine, branch="mygame", dirty="", ahead=""):
        """A stub answering as a worktree of `engine` on `branch`."""
        return FakeGit({
            ("rev-parse", "--git-common-dir"): (0, f"{engine}/.git", ""),
            ("rev-parse", "--absolute-git-dir"): (0, f"{engine}/.git/worktrees/engine", ""),
            ("symbolic-ref", "--short", "-q", "HEAD"): (0, branch, ""),
            ("status", "--porcelain", "--ignore-submodules=dirty"): (0, dirty, ""),
            ("log", "--oneline", "--max-count=20", "HEAD", "--branches", "--not", "--remotes"):
                (0, ahead, ""),
        })

    def test_a_worktree_in_order_reports_its_owner_and_branch(self, worktree_project, engine):
        found = checks(worktree_project, engine, self._git(engine))
        assert found["engine worktree"].level == "ok"
        assert found["engine branch"].detail == "mygame"
        assert found["engine work"].level == "ok"

    def test_a_branch_that_is_not_the_one_the_toy_records_is_a_warning(
            self, worktree_project, engine):
        found = checks(worktree_project, engine, self._git(engine, branch="experiment"))
        assert found["engine branch"].level == "warn"
        assert "engine.branch says mygame" in found["engine branch"].detail

    def test_a_detached_worktree_is_a_warning(self, worktree_project, engine):
        found = checks(worktree_project, engine, self._git(engine, branch=""))
        assert found["engine branch"].level == "warn"
        assert "detached" in found["engine branch"].detail

    def test_uncommitted_engine_work_is_reported(self, worktree_project, engine):
        found = checks(worktree_project, engine, self._git(engine, dirty="?? new.cpp"))
        assert found["engine work"].level == "warn"
        assert "uncommitted" in found["engine work"].detail

    def test_commits_no_remote_holds_are_reported(self, worktree_project, engine):
        found = checks(worktree_project, engine, self._git(engine, ahead="abc1234 wip"))
        assert found["engine work"].level == "warn"
        assert "no remote holds" in found["engine work"].detail

    def test_an_engine_the_project_would_commit_is_a_warning(self, worktree_project, engine):
        (worktree_project / ".gitignore").write_text("build/\n")
        found = checks(worktree_project, engine, self._git(engine))
        assert found["engine ignored"].level == "warn"
        assert ".gitignore" in found["engine ignored"].detail

    def test_a_clone_where_the_toy_says_worktree_is_an_error(self, worktree_project, engine):
        # No gitdir file: an ordinary clone, which does not share the checkout's history.
        (worktree_project / "engine" / ".git").unlink()
        (worktree_project / "engine" / ".git").mkdir()
        found = checks(worktree_project, engine, FakeGit())
        assert found["engine worktree"].level == "error"


class TestTemplateCheck:
    def test_a_stale_script_is_a_warning_the_doctor_can_fix(self, project, engine):
        (project / "build.sh").write_text("# version one\n")
        found = checks(project, engine)["template"]
        assert found.level == "warn"
        assert found.action == "sync"
        assert "build.sh" in found.detail

    def test_current_scripts_pass(self, project, engine):
        assert checks(project, engine)["template"].level == "ok"


class TestAssetsAndRules:
    def test_a_project_never_opened_has_no_assets_yet(self, project, engine):
        (project / "assets" / "config.yaml").unlink()
        found = checks(project, engine)["assets"]
        assert found.level == "warn"
        assert "not been opened" in found.detail

    def test_a_missing_claude_link_is_a_warning(self, project, engine):
        (project / ".claude").unlink()
        assert checks(project, engine)["agent rules"].level == "warn"
