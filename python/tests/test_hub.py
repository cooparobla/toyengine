"""Finding the engine, reading the project list, and the git questions asked of a checkout.

Git is reached through a `Git` object precisely so these can be tested without a repository:
every case below hands in a stub that answers the exact argument lists the code under test is
expected to use, which also pins those argument lists. `Toyhub` is not exercised here -- it
exists to run the real `tools/toyhub`, and a stub of that would only test the stub.
"""

import pathlib

import pytest

from toyproject import hub


class FakeGit:
    """A `Git` that answers from a table, and records what it was asked.

    Args:
        answers (dict): `(tuple of args) -> (returncode, stdout, stderr)`. Anything not in the
            table answers like a git that failed, which is what an unknown ref looks like.
    """

    def __init__(self, answers=None):
        self.answers = answers or {}
        self.asked = []
        #: list: What each call was fed on stdin, None for most of them.
        self.fed = []

    def run(self, args, cwd=None, stdin=None):
        key = tuple(str(a) for a in args)
        self.asked.append(key)
        self.fed.append(stdin)
        return self.answers.get(key, (1, "", "fatal: no"))

    def text(self, args, cwd=None, stdin=None):
        code, out, _ = self.run(args, cwd, stdin)
        return out if code == 0 else ""

    def lines(self, args, cwd=None, stdin=None):
        return [line for line in self.text(args, cwd, stdin).splitlines() if line.strip()]


def make_checkout(root):
    """Makes `root` look like a toyengine checkout to `is_toyengine_checkout`."""
    (root / "src" / "toyengine").mkdir(parents=True)
    (root / "CMakeLists.txt").write_text("project(toyengine CXX)\n")
    return root


class TestIsCheckout:
    def test_both_the_cmake_file_and_the_engine_sources_are_required(self, tmp_path):
        assert not hub.is_toyengine_checkout(tmp_path)
        (tmp_path / "CMakeLists.txt").write_text("")
        assert not hub.is_toyengine_checkout(tmp_path)
        (tmp_path / "src" / "toyengine").mkdir(parents=True)
        assert hub.is_toyengine_checkout(tmp_path)


class TestFindEngine:
    def test_the_environment_overrides_the_search(self, tmp_path, monkeypatch):
        engine = make_checkout(tmp_path / "elsewhere")
        monkeypatch.setenv("TOYENGINE_DIR", str(engine))
        assert hub.find_engine() == engine.resolve()

    def test_an_override_that_is_not_a_checkout_is_an_error(self, tmp_path, monkeypatch):
        monkeypatch.setenv("TOYENGINE_DIR", str(tmp_path))
        with pytest.raises(FileNotFoundError, match="not a toyengine checkout"):
            hub.find_engine()

    def test_it_walks_up_to_the_checkout_it_is_installed_in(self, tmp_path, monkeypatch):
        monkeypatch.delenv("TOYENGINE_DIR", raising=False)
        engine = make_checkout(tmp_path / "engine")
        deep = engine / "python" / "src" / "toyproject"
        deep.mkdir(parents=True)
        assert hub.find_engine(deep / "hub.py") == engine

    def test_it_finds_the_real_checkout_from_the_installed_package(self, monkeypatch):
        monkeypatch.delenv("TOYENGINE_DIR", raising=False)
        found = hub.find_engine()
        assert (found / "tools" / "toyhub").is_file()
        assert (found / "templates" / "project").is_dir()


class TestRegistry:
    def test_it_reads_quoted_paths_and_skips_the_header(self, tmp_path):
        listing = tmp_path / "projects.yaml"
        listing.write_text(
            '# Projects listed by the hub\n'
            'projects:\n'
            '  - "/home/me/git/one"\n'
            '  - "/home/me/git/two"\n')
        assert hub.read_registry(listing) == [
            pathlib.Path("/home/me/git/one"), pathlib.Path("/home/me/git/two")]

    def test_duplicates_are_dropped_in_order(self, tmp_path):
        listing = tmp_path / "projects.yaml"
        listing.write_text('projects:\n  - "/a"\n  - "/b"\n  - "/a"\n')
        assert hub.read_registry(listing) == [pathlib.Path("/a"), pathlib.Path("/b")]

    def test_a_missing_list_is_no_projects_rather_than_an_error(self, tmp_path):
        assert hub.read_registry(tmp_path / "nothing.yaml") == []


class TestWorktrees:
    PORCELAIN = (
        "worktree /home/me/git/toyengine\n"
        "HEAD 1111111111111111111111111111111111111111\n"
        "branch refs/heads/main\n"
        "\n"
        "worktree /home/me/git/mygame/engine\n"
        "HEAD 2222222222222222222222222222222222222222\n"
        "branch refs/heads/mygame\n"
        "\n"
        "worktree /home/me/git/other/engine\n"
        "HEAD 3333333333333333333333333333333333333333\n"
        "detached\n")

    def test_it_reads_each_worktree_s_path_and_branch(self):
        git = FakeGit({("worktree", "list", "--porcelain"): (0, self.PORCELAIN, "")})
        trees = hub.list_worktrees("/home/me/git/toyengine", git)
        assert [t.branch for t in trees] == ["main", "mygame", ""]
        assert trees[1].path == pathlib.Path("/home/me/git/mygame/engine")
        assert trees[2].detached

    def test_a_checkout_that_is_not_a_repository_has_none(self):
        assert hub.list_worktrees("/nowhere", FakeGit()) == []

    def test_a_worktree_s_owner_is_the_checkout_holding_its_git_dir(self, tmp_path):
        tree = tmp_path / "mygame" / "engine"
        tree.mkdir(parents=True)
        (tree / ".git").write_text("gitdir: /home/me/git/toyengine/.git/worktrees/engine\n")
        git = FakeGit({
            ("rev-parse", "--git-common-dir"): (0, "/home/me/git/toyengine/.git", ""),
            ("rev-parse", "--absolute-git-dir"):
                (0, "/home/me/git/toyengine/.git/worktrees/engine", ""),
        })
        assert hub.worktree_owner(tree, git) == pathlib.Path("/home/me/git/toyengine")

    def test_a_clone_is_not_a_worktree(self, tmp_path):
        clone = tmp_path / "engine"
        (clone / ".git").mkdir(parents=True)
        assert hub.worktree_owner(clone, FakeGit()) is None

    def test_the_main_worktree_is_not_its_own_worktree(self, tmp_path):
        # Its .git is a directory, not a file: the cheap test comes first and short-circuits.
        root = tmp_path / "toyengine"
        (root / ".git").mkdir(parents=True)
        assert hub.worktree_owner(root, FakeGit()) is None


class TestResolveBase:
    def test_a_local_branch_is_used_as_written(self):
        git = FakeGit({("show-ref", "--verify", "--quiet", "refs/heads/planetoy"): (0, "", "")})
        assert hub.resolve_base("/engine", "planetoy", git) == ("local", "planetoy")

    def test_a_branch_only_on_the_remote_is_spelled_with_origin(self):
        git = FakeGit({
            ("show-ref", "--verify", "--quiet", "refs/remotes/origin/planetoy"): (0, "", ""),
        })
        assert hub.resolve_base("/engine", "planetoy", git) == ("remote", "origin/planetoy")

    def test_a_commit_or_tag_resolves_as_a_commit(self):
        git = FakeGit({("rev-parse", "--verify", "--quiet", "v1.2^{commit}"): (0, "abc", "")})
        assert hub.resolve_base("/engine", "v1.2", git) == ("commit", "v1.2")

    def test_a_base_git_does_not_know_is_unknown(self):
        assert hub.resolve_base("/engine", "nope", FakeGit()) == ("unknown", "nope")

    def test_a_local_branch_is_preferred_over_the_remote_one(self):
        git = FakeGit({
            ("show-ref", "--verify", "--quiet", "refs/heads/planetoy"): (0, "", ""),
            ("show-ref", "--verify", "--quiet", "refs/remotes/origin/planetoy"): (0, "", ""),
        })
        assert hub.resolve_base("/engine", "planetoy", git)[1] == "planetoy"


class TestWorkState:
    def test_an_untracked_file_counts_as_uncommitted_work(self):
        git = FakeGit({
            ("status", "--porcelain", "--ignore-submodules=dirty"): (0, "?? new.cpp", ""),
        })
        assert hub.is_dirty("/engine", git)

    def test_a_clean_checkout_is_not_dirty(self):
        git = FakeGit({("status", "--porcelain", "--ignore-submodules=dirty"): (0, "", "")})
        assert not hub.is_dirty("/engine", git)

    def test_unpushed_commits_are_listed(self):
        git = FakeGit({
            ("log", "--oneline", "--max-count=20", "HEAD", "--branches", "--not", "--remotes"):
                (0, "abc1234 a change\ndef5678 another\n", ""),
        })
        assert len(hub.unpushed("/engine", git)) == 2

    def test_the_branch_is_empty_when_detached(self):
        assert hub.current_branch("/engine", FakeGit()) == ""
