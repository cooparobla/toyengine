"""Reading a `.toy` file the same way the awk readers in bash do.

The flat-YAML form is parsed three times over -- here, in a project's `.toyenv.sh`, and in
`tools/toyhub` -- so what matters is not that this reader is correct YAML but that it agrees
with those two: same inline-comment rule, same quote stripping, same first-occurrence-wins, and
the same derivation of the engine mode from a `.toy` written before `mode:` existed.
"""

import pytest

from toyproject.toyfile import ToyFile, parse

FULL = """\
# mygame -- a toyengine project
format: toyproject
version: 1
target: mygame                 # CMake / executable name
engine:
  source: git@github.com:cooparobla/toyengine.git
  ref: main                    # commit, tag or branch
  link: engine                 # the project's own engine
  mode: worktree
  branch: mygame
"""


class TestParse:
    def test_a_section_s_keys_are_qualified_by_it(self):
        keys = parse(FULL)
        assert keys["target"] == "mygame"
        assert keys["engine.ref"] == "main"
        assert keys["engine.branch"] == "mygame"

    def test_an_inline_comment_is_not_part_of_the_value(self):
        assert parse("target: mygame   # the name\n")["target"] == "mygame"

    def test_a_hash_with_no_space_before_it_stays_in_the_value(self):
        # The awk readers cut on whitespace-then-hash, so a value may contain a bare '#'.
        assert parse("target: a#b\n")["target"] == "a#b"

    def test_a_whole_line_comment_is_skipped(self):
        assert "target" not in parse("# target: no\n")

    def test_one_layer_of_quotes_is_removed(self):
        assert parse('target: "my game"\n')["target"] == "my game"
        assert parse("target: 'my game'\n")["target"] == "my game"

    def test_the_first_occurrence_of_a_key_wins(self):
        assert parse("target: one\ntarget: two\n")["target"] == "one"

    def test_a_line_without_a_colon_is_skipped(self):
        assert parse("nonsense\ntarget: ok\n")["target"] == "ok"


@pytest.fixture
def toy(tmp_path):
    """A project file in worktree mode."""
    path = tmp_path / "mygame.toy"
    path.write_text(FULL)
    return ToyFile(path)


class TestFields:
    def test_it_reads_the_target_and_the_engine_block(self, toy):
        assert toy.target == "mygame"
        assert toy.engine_source.endswith("toyengine.git")
        assert toy.engine_ref == "main"
        assert toy.engine_branch == "mygame"

    def test_a_missing_key_falls_back_to_the_default(self, toy):
        assert toy.get("engine.nothing", "fallback") == "fallback"

    def test_a_relative_link_resolves_against_the_project_root(self, toy):
        assert toy.engine_path == toy.path.parent / "engine"

    def test_it_describes_the_engine_for_a_listing(self, toy):
        assert toy.describe_engine() == "worktree: engine (mygame)"


class TestEngineMode:
    def test_an_explicit_mode_is_used_as_written(self, tmp_path):
        path = tmp_path / "a.toy"
        path.write_text("target: a\nengine:\n  mode: own\n  link: /elsewhere\n")
        assert ToyFile(path).engine_mode == "own"

    def test_an_absolute_link_with_no_mode_is_a_shared_checkout(self, tmp_path):
        path = tmp_path / "a.toy"
        path.write_text("target: a\nengine:\n  link: /home/me/git/toyengine\n")
        assert ToyFile(path).engine_mode == "linked"

    def test_a_relative_link_with_no_mode_is_the_project_s_own(self, tmp_path):
        path = tmp_path / "a.toy"
        path.write_text("target: a\nengine:\n  link: engine\n")
        assert ToyFile(path).engine_mode == "own"

    def test_no_link_at_all_is_pinned_to_a_ref(self, tmp_path):
        path = tmp_path / "a.toy"
        path.write_text("target: a\nengine:\n  ref: v1\n")
        file = ToyFile(path)
        assert file.engine_mode == "pinned"
        assert file.engine_path is None
        assert file.describe_engine() == "v1"
