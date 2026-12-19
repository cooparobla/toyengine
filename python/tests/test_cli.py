"""The command line: the toyhub arguments it builds, and the three commands that are its own.

The translation is the part worth pinning. Every project operation is carried out by
`tools/toyhub`, so a flag spelled wrongly here is a command that fails -- or worse, one that
succeeds at the wrong thing -- and no amount of Python testing downstream would catch it. The
cases assert the exact argument lists, including that `--base` (the branch a new engine worktree
starts at, which is how a project builds on another project's engine work) arrives as toyhub's
`--ref`, and that every passthrough command is one toyhub really has.

Beyond that: what `sync` reports and writes, the order `adopt` does its three steps in, and the
survey behind `worktrees`, which has to join two sources that can disagree -- git's worktree
list and the hub's project list.

Neither `tools/toyhub` nor git is ever run here. Both are stubbed, and the stubs are the point:
the cases below are about what this tool asks of them.
"""

import pytest

from toyproject import hub, template
from toyproject.cli import build_parser, manage, split_passthrough

from test_hub import FakeGit, make_checkout


def parse(*argv):
    """Parses a command line the way `main()` does."""
    return build_parser().parse_args(list(argv))


class TestEngineOptions:
    def test_the_default_is_no_engine_options_at_all(self):
        assert manage.engine_args(parse("new", "mygame")) == []

    def test_link_with_no_checkout_shares_this_one(self):
        assert manage.engine_args(parse("new", "mygame", "--link")) == ["--link"]

    def test_link_can_name_another_checkout(self):
        assert manage.engine_args(parse("new", "mygame", "--link", "/other/engine")) == [
            "--link", "/other/engine"]

    def test_worktree_takes_its_branch_as_a_value(self):
        assert manage.engine_args(parse("new", "mygame", "--worktree", "feature")) == [
            "--worktree", "feature"]

    def test_base_becomes_toyhub_s_ref(self):
        assert manage.engine_args(
            parse("new", "mygame", "--worktree", "--base", "planetoy")) == [
            "--worktree", "--ref", "planetoy"]

    def test_ref_is_accepted_as_a_spelling_of_base(self):
        assert manage.engine_args(parse("new", "mygame", "--own", "--ref", "v1.2")) == [
            "--own", "--ref", "v1.2"]

    def test_the_engine_path_inside_the_project_passes_through(self):
        assert manage.engine_args(parse("new", "mygame", "--own", "--path", "vendor")) == [
            "--own", "--path", "vendor"]

    def test_the_three_modes_are_mutually_exclusive(self):
        with pytest.raises(SystemExit):
            parse("new", "mygame", "--own", "--worktree")


class TestModeCommands:
    def test_worktree_options_map_onto_toyhub_worktree(self):
        command, options = manage.engine_mode_command(
            parse("adopt", "mygame", "--worktree", "--base", "planetoy", "--from", "/eng"))
        assert command == "worktree"
        assert options == ["--ref", "planetoy", "--from", "/eng"]

    def test_a_branch_given_as_the_worktree_s_value_is_used(self):
        _, options = manage.engine_mode_command(parse("adopt", "mygame", "--worktree", "feature"))
        assert options == ["--branch", "feature"]

    def test_link_to_a_named_checkout_maps_onto_toyhub_link(self):
        assert manage.engine_mode_command(parse("adopt", "mygame", "--link", "/eng")) == (
            "link", ["/eng"])

    def test_no_mode_asked_for_is_no_command(self):
        assert manage.engine_mode_command(parse("adopt", "mygame")) == (None, [])


class TestPassthrough:
    @pytest.mark.parametrize("command", manage.PASSTHROUGH)
    def test_every_passthrough_command_keeps_its_arguments(self, command):
        args = parse(command, "mygame", "--some-flag", "value")
        assert args.rest == ["mygame", "--some-flag", "value"]

    def test_a_passthrough_command_is_one_toyhub_actually_has(self):
        text = (hub.find_engine() / "tools" / "toyhub").read_text()
        cases = text.rsplit("cmd=\"${1:-help}\"", 1)[1]
        for command in manage.PASSTHROUGH:
            assert f"{command})" in cases or f"{command}|" in cases or f"|{command}" in cases


class TestBaseDescription:
    """What a `--base` resolves to is said out loud, but never refused here -- `tools/toyhub`
    fetches a ref this checkout has not heard of, so refusing would make a remote-only base
    (another project's engine branch, pushed but never fetched here) impossible to use."""

    def context(self, tmp_path, git):
        ctx = manage.Context(make_checkout(tmp_path / "engine"))
        ctx.git = git
        return ctx

    def test_a_local_branch_needs_no_remark(self, tmp_path, capsys):
        ctx = self.context(tmp_path, FakeGit({
            ("show-ref", "--verify", "--quiet", "refs/heads/planetoy"): (0, "", "")}))
        manage.describe_base(ctx, "planetoy")
        assert capsys.readouterr().out == ""

    def test_a_remote_only_branch_says_which_ref_is_being_used(self, tmp_path, capsys):
        ctx = self.context(tmp_path, FakeGit({
            ("show-ref", "--verify", "--quiet", "refs/remotes/origin/planetoy"): (0, "", "")}))
        manage.describe_base(ctx, "planetoy")
        assert "origin/planetoy" in capsys.readouterr().out

    def test_an_unknown_base_says_toyhub_will_fetch_it(self, tmp_path, capsys):
        ctx = self.context(tmp_path, FakeGit())
        manage.describe_base(ctx, "planetoy")
        assert "fetch it from origin" in capsys.readouterr().out

    def test_no_base_at_all_says_nothing(self, tmp_path, capsys):
        manage.describe_base(self.context(tmp_path, FakeGit()), "")
        assert capsys.readouterr().out == ""


class TestSyncCommand:
    @pytest.fixture
    def setup(self, tmp_path, monkeypatch):
        """An engine with a template, and a project running an older copy of it."""
        engine = make_checkout(tmp_path / "engine")
        folder = engine / "templates" / "project"
        folder.mkdir(parents=True)
        (folder / "run.sh").write_text("# version two\n")
        (folder / "project.toy").write_text("target: @TARGET@\n")
        project = tmp_path / "mygame"
        project.mkdir()
        (project / "mygame.toy").write_text("target: mygame\n")
        (project / "run.sh").write_text("# version one\n")
        monkeypatch.setattr(hub, "REGISTRY", tmp_path / "none.yaml")
        # The synthetic engine is not a git repository, so the real provenance test can answer
        # nothing about it. These cases are about what a sync does with a file the history says
        # is an untouched older copy; TestProvenance covers the other answer.
        monkeypatch.setattr(manage, "provenance", lambda ctx, engine: lambda rel, dest: True)
        return manage.Context(engine), project

    def test_a_report_does_not_write_anything(self, setup, capsys):
        ctx, project = setup
        assert manage.cmd_sync(ctx, parse("sync", str(project))) == 0
        assert (project / "run.sh").read_text() == "# version one\n"
        assert "--write to apply" in capsys.readouterr().out

    def test_write_refreshes_the_stale_script(self, setup):
        ctx, project = setup
        assert manage.cmd_sync(ctx, parse("sync", str(project), "--write")) == 0
        assert (project / "run.sh").read_text() == "# version two\n"
        assert (project / f"run.sh{template.BACKUP_SUFFIX}").read_text() == "# version one\n"

    def test_a_folder_that_is_not_a_project_says_to_adopt_it(self, setup, capsys):
        ctx, project = setup
        (project / "mygame.toy").unlink()
        assert manage.cmd_sync(ctx, parse("sync", str(project))) == 1
        assert "adopt" in capsys.readouterr().err

    def test_a_merge_append_does_not_claim_a_backup_it_did_not_write(self, setup, capsys):
        # apply() only backs up a file it REPLACES; a .gitignore is appended to, so its previous
        # contents are still in it and there is no .toybak to point anyone at.
        ctx, project = setup
        (ctx.engine / "templates" / "project" / ".gitignore").write_text("build/\noutput/\n")
        (project / ".gitignore").write_text("build/\n")
        manage.cmd_sync(ctx, parse("sync", str(project), "--write"))
        out = capsys.readouterr().out
        assert "appended 1 line(s) to .gitignore" in out
        assert f".gitignore{template.BACKUP_SUFFIX}" not in out
        assert not (project / f".gitignore{template.BACKUP_SUFFIX}").exists()


class TestTemplatePolicy:
    def test_every_file_of_the_real_template_has_a_declared_owner(self):
        # A template file with no policy falls to SEED -- written once, never refreshed -- which
        # is the safe default but is also how a new project script would silently never update.
        engine = hub.find_engine()
        for rel in template.template_files(engine):
            assert rel in template.POLICY, (
                f"templates/project/{rel} has no entry in toyproject.template.POLICY: say "
                f"whether a sync owns it (MANAGED) or the project does (SEED)")

    def test_the_policy_names_no_file_the_template_has_dropped(self):
        engine = hub.find_engine()
        present = set(template.template_files(engine))
        assert set(template.POLICY) <= present


class FakeToyhub:
    """A `Toyhub` that records commands instead of running `tools/toyhub`.

    The point of the commands below is the orchestration -- which toyhub command is run, with
    what, and in what order relative to the template sync -- so the script itself is stubbed.
    """

    def __init__(self, engine):
        self.engine = engine
        self.calls = []

    def run(self, args, capture=False):
        self.calls.append([str(a) for a in args])
        return ""


class TestAdopt:
    @pytest.fixture
    def setup(self, tmp_path, monkeypatch):
        """An engine with a template, and a folder that is already a project but is stale."""
        engine = make_checkout(tmp_path / "engine")
        folder = engine / "templates" / "project"
        folder.mkdir(parents=True)
        (folder / "run.sh").write_text("# version two\n")
        (folder / "setup.sh").write_text("# setup, version two\n")
        (folder / "project.toy").write_text("target: @TARGET@\n")
        project = tmp_path / "oldgame"
        project.mkdir()
        (project / "oldgame.toy").write_text(f"target: oldgame\nengine:\n  link: {engine}\n")
        (project / "run.sh").write_text("# version one\n")
        (project / ".libs").mkdir()
        (project / ".libs" / "toyengine").symlink_to(engine)
        monkeypatch.setattr(hub, "REGISTRY", tmp_path / "none.yaml")
        monkeypatch.setattr(manage, "provenance", lambda ctx, engine: lambda rel, dest: True)
        ctx = manage.Context(engine)
        ctx.toyhub = FakeToyhub(engine)
        return ctx, project

    def test_an_existing_project_is_listed_and_its_scripts_refreshed(self, setup):
        ctx, project = setup
        manage.cmd_adopt(ctx, parse("adopt", str(project)))
        assert ctx.toyhub.calls[0][0] == "add"
        assert (project / "run.sh").read_text() == "# version two\n"

    def test_an_engine_already_in_place_is_not_set_up_again(self, setup):
        ctx, project = setup
        manage.cmd_adopt(ctx, parse("adopt", str(project)))
        assert [c[0] for c in ctx.toyhub.calls] == ["add"]

    def test_a_project_whose_engine_is_missing_gets_setup_sh(self, setup):
        ctx, project = setup
        (project / ".libs" / "toyengine").unlink()
        manage.cmd_adopt(ctx, parse("adopt", str(project)))
        assert [c[0] for c in ctx.toyhub.calls] == ["add", "setup"]

    def test_the_scripts_are_synced_before_setup_sh_runs(self, setup):
        # setup.sh is itself one of the files a sync refreshes, so running the stale one first
        # would only have to be done again.
        ctx, project = setup
        (project / ".libs" / "toyengine").unlink()
        manage.cmd_adopt(ctx, parse("adopt", str(project)))
        assert (project / "setup.sh").read_text() == "# setup, version two\n"

    def test_an_engine_mode_asked_for_switches_the_project_to_it(self, setup):
        ctx, project = setup
        manage.cmd_adopt(ctx, parse("adopt", str(project), "--worktree", "--base", "planetoy"))
        assert ctx.toyhub.calls[-1][0] == "worktree"
        assert "--ref" in ctx.toyhub.calls[-1]
        assert "planetoy" in ctx.toyhub.calls[-1]

    def test_a_folder_with_no_toy_is_scaffolded_by_toyhub_first(self, setup):
        ctx, project = setup
        (project / "oldgame.toy").unlink()
        # toyhub is stubbed, so it writes no .toy: adopt must say so rather than carry on.
        assert manage.cmd_adopt(ctx, parse("adopt", str(project))) == 1
        assert ctx.toyhub.calls[0][0] == "add"
        assert "--no-setup" in ctx.toyhub.calls[0]

    def test_a_path_that_is_not_a_folder_is_refused(self, setup, capsys):
        ctx, project = setup
        args = parse("adopt", str(project / "nope"))
        assert manage.cmd_adopt(ctx, args) == 1
        assert "not a folder" in capsys.readouterr().err

    def test_it_is_safe_to_run_twice(self, setup):
        ctx, project = setup
        manage.cmd_adopt(ctx, parse("adopt", str(project)))
        before = (project / "run.sh").read_text()
        manage.cmd_adopt(ctx, parse("adopt", str(project)))
        assert (project / "run.sh").read_text() == before


class TestWorktreesSurvey:
    """The engine-side view, which has to join two sources that can disagree: git's worktree
    list and the hub's project list."""

    @pytest.fixture
    def survey(self, tmp_path, monkeypatch):
        engine = make_checkout(tmp_path / "toyengine")
        # One project whose engine worktree is really there...
        live = tmp_path / "mygame"
        (live / "engine").mkdir(parents=True)
        (live / "mygame.toy").write_text(
            "target: mygame\nengine:\n  link: engine\n  mode: worktree\n  branch: mygame\n")
        # ...and one whose .toy says worktree but which has none (a fresh clone of it).
        bare = tmp_path / "othergame"
        bare.mkdir()
        (bare / "othergame.toy").write_text(
            "target: othergame\nengine:\n  link: engine\n  mode: worktree\n  branch: other\n")
        listing = tmp_path / "projects.yaml"
        listing.write_text(f'projects:\n  - "{live}"\n  - "{bare}"\n')
        monkeypatch.setattr(hub, "REGISTRY", listing)
        porcelain = (
            f"worktree {engine}\nHEAD 1111\nbranch refs/heads/main\n\n"
            f"worktree {live}/engine\nHEAD 2222\nbranch refs/heads/mygame\n\n"
            f"worktree {tmp_path}/gone/engine\nHEAD 3333\nbranch refs/heads/deleted\n")
        ctx = manage.Context(engine)
        ctx.git = FakeGit({("worktree", "list", "--porcelain"): (0, porcelain, "")})
        return ctx, live, bare

    def test_a_worktree_is_attributed_to_the_project_it_is_the_engine_of(self, survey, capsys):
        ctx, live, _ = survey
        assert manage.cmd_worktrees(ctx, parse("worktrees")) == 0
        out = capsys.readouterr().out
        assert "project mygame" in out

    def test_the_engine_s_own_main_worktree_is_named_as_such(self, survey, capsys):
        ctx, _, _ = survey
        manage.cmd_worktrees(ctx, parse("worktrees"))
        assert "the engine checkout itself" in capsys.readouterr().out

    def test_a_worktree_whose_folder_has_gone_is_reported_with_the_prune(self, survey, capsys):
        ctx, _, _ = survey
        manage.cmd_worktrees(ctx, parse("worktrees"))
        out = capsys.readouterr().out
        assert "MISSING on disk" in out
        assert "worktree prune" in out

    def test_a_project_wanting_a_worktree_it_does_not_have_is_reported(self, survey, capsys):
        ctx, _, bare = survey
        manage.cmd_worktrees(ctx, parse("worktrees"))
        out = capsys.readouterr().out
        assert "want an engine worktree but have none" in out
        assert bare.name in out

    def test_a_checkout_git_knows_nothing_about_is_an_error(self, tmp_path, capsys, monkeypatch):
        monkeypatch.setattr(hub, "REGISTRY", tmp_path / "none.yaml")
        ctx = manage.Context(make_checkout(tmp_path / "engine"))
        ctx.git = FakeGit()
        assert manage.cmd_worktrees(ctx, parse("worktrees")) == 1
        assert "no git worktrees" in capsys.readouterr().err


class TestTemplateEngine:
    """Which engine a project's scripts are compared against.

    The project's own, not the one this tool is installed in. A project in `worktree` or `own`
    mode builds an engine on its own branch, and that branch's `templates/project/` is what its
    scripts have to work with -- syncing main's `setup.sh` into a project whose engine is three
    months of divergence away is how a project gets a script expecting a `.toy` key its own
    engine never parses.
    """

    def test_a_project_with_its_own_engine_is_compared_against_that(self, tmp_path):
        tool_engine = make_checkout(tmp_path / "toyengine")
        (tool_engine / "templates" / "project").mkdir(parents=True)
        own = make_checkout(tmp_path / "mygame" / "engine")
        (own / "templates" / "project").mkdir(parents=True)
        project = tmp_path / "mygame"
        (project / ".libs").mkdir()
        (project / ".libs" / "toyengine").symlink_to(own)
        ctx = manage.Context(tool_engine)
        assert manage.template_engine(ctx, project) == own.resolve()

    def test_a_project_with_no_engine_set_up_falls_back_to_this_tool_s(self, tmp_path):
        tool_engine = make_checkout(tmp_path / "toyengine")
        (tool_engine / "templates" / "project").mkdir(parents=True)
        project = tmp_path / "mygame"
        project.mkdir()
        ctx = manage.Context(tool_engine)
        assert manage.template_engine(ctx, project) == tool_engine

    def test_an_engine_without_a_template_is_not_used(self, tmp_path):
        # A checkout too old (or too shallow) to carry templates/project/ would make every
        # template file read as "missing" and a sync would write the lot.
        tool_engine = make_checkout(tmp_path / "toyengine")
        (tool_engine / "templates" / "project").mkdir(parents=True)
        own = make_checkout(tmp_path / "mygame" / "engine")
        project = tmp_path / "mygame"
        (project / ".libs").mkdir()
        (project / ".libs" / "toyengine").symlink_to(own)
        ctx = manage.Context(tool_engine)
        assert manage.template_engine(ctx, project) == tool_engine

    def test_sync_reads_the_project_s_own_engine_template(self, tmp_path, monkeypatch):
        monkeypatch.setattr(hub, "REGISTRY", tmp_path / "none.yaml")
        tool_engine = make_checkout(tmp_path / "toyengine")
        (tool_engine / "templates" / "project").mkdir(parents=True)
        (tool_engine / "templates" / "project" / "run.sh").write_text("# main's run.sh\n")
        own = make_checkout(tmp_path / "mygame" / "engine")
        (own / "templates" / "project").mkdir(parents=True)
        (own / "templates" / "project" / "run.sh").write_text("# this branch's run.sh\n")
        project = tmp_path / "mygame"
        (project / "mygame.toy").write_text("target: mygame\n")
        (project / ".libs").mkdir(exist_ok=True)
        (project / ".libs" / "toyengine").symlink_to(own)
        ctx = manage.Context(tool_engine)
        assert manage.cmd_sync(ctx, parse("sync", str(project), "--write")) == 0
        assert (project / "run.sh").read_text() == "# this branch's run.sh\n"


class TestProvenance:
    """Telling a stale script from one the project wrote itself.

    This is the case that cost real work: planetlandia had put its own scene-path guidance into
    `run.sh` and its `bake` tool into `bin/README.md`, both differed from the template, and a
    sync read "differs" as "stale" and overwrote them. Content alone cannot tell the two apart,
    so the engine's git history decides -- and when it cannot answer, the answer is "the
    project's", which writes nothing.
    """

    @pytest.fixture
    def setup(self, tmp_path, monkeypatch):
        engine = make_checkout(tmp_path / "engine")
        folder = engine / "templates" / "project"
        folder.mkdir(parents=True)
        (folder / "run.sh").write_text("# the template's run.sh, version two\n")
        (folder / "project.toy").write_text("target: @TARGET@\n")
        project = tmp_path / "mygame"
        project.mkdir()
        (project / "mygame.toy").write_text("target: mygame\n")
        monkeypatch.setattr(hub, "REGISTRY", tmp_path / "none.yaml")
        return manage.Context(engine), project

    def _answer(self, monkeypatch, verdict):
        monkeypatch.setattr(manage, "provenance",
                            lambda ctx, engine: lambda rel, dest: verdict)

    def test_an_untouched_older_copy_is_refreshed(self, setup, monkeypatch):
        ctx, project = setup
        (project / "run.sh").write_text("# the template's run.sh, version one\n")
        self._answer(monkeypatch, True)
        manage.cmd_sync(ctx, parse("sync", str(project), "--write"))
        assert (project / "run.sh").read_text() == "# the template's run.sh, version two\n"

    def test_a_file_the_project_wrote_is_left_exactly_as_it_was(self, setup, monkeypatch, capsys):
        ctx, project = setup
        mine = "# run.sh, with THIS project's scene paths documented in it\n"
        (project / "run.sh").write_text(mine)
        self._answer(monkeypatch, False)
        assert manage.cmd_sync(ctx, parse("sync", str(project), "--write")) == 0
        assert (project / "run.sh").read_text() == mine
        out = capsys.readouterr().out
        assert "this project has edited it" in out

    def test_a_held_back_file_is_named_so_it_can_be_dealt_with(self, setup, monkeypatch, capsys):
        ctx, project = setup
        (project / "run.sh").write_text("# mine\n")
        (project / "setup.sh").write_text("# mine too\n")
        (ctx.engine / "templates" / "project" / "setup.sh").write_text("# theirs\n")
        self._answer(monkeypatch, False)
        manage.cmd_sync(ctx, parse("sync", str(project)))
        out = capsys.readouterr().out
        assert "run.sh" in out and "setup.sh" in out

    def test_force_overwrites_an_edited_file_and_keeps_a_backup(self, setup, monkeypatch):
        ctx, project = setup
        mine = "# mine\n"
        (project / "run.sh").write_text(mine)
        self._answer(monkeypatch, False)
        manage.cmd_sync(ctx, parse("sync", str(project), "--write", "--force"))
        assert (project / "run.sh").read_text() == "# the template's run.sh, version two\n"
        assert (project / f"run.sh{template.BACKUP_SUFFIX}").read_text() == mine

    def test_a_missing_file_is_still_written_without_force(self, setup, monkeypatch):
        # Nothing to lose: the project does not have this file at all.
        ctx, project = setup
        self._answer(monkeypatch, False)
        manage.cmd_sync(ctx, parse("sync", str(project), "--write"))
        assert (project / "run.sh").is_file()

    def test_an_engine_with_no_git_history_holds_everything_back(self, setup):
        # The real provenance test against a non-git checkout: it can prove nothing, so nothing
        # is overwritten. The undecidable case must not be the destructive one.
        ctx, project = setup
        (project / "run.sh").write_text("# mine\n")
        assert manage.cmd_sync(ctx, parse("sync", str(project), "--write")) == 0
        assert (project / "run.sh").read_text() == "# mine\n"

    def test_the_real_engine_can_prove_its_own_template_current(self):
        # End to end against this checkout: a file copied straight out of templates/project/ is
        # its current version, which history certainly holds.
        engine = hub.find_engine()
        ctx = manage.Context(engine)
        unmodified = manage.provenance(ctx, engine)
        current = engine / "templates" / "project" / "build.sh"
        assert unmodified("build.sh", current)

    def test_the_real_engine_rejects_content_it_never_published(self, tmp_path):
        engine = hub.find_engine()
        ctx = manage.Context(engine)
        unmodified = manage.provenance(ctx, engine)
        invented = tmp_path / "build.sh"
        invented.write_text("# a build.sh this engine has never had\n")
        assert not unmodified("build.sh", invented)


class TestTemplateHistory:
    def test_it_collects_every_blob_a_template_file_has_held(self):
        git = FakeGit({
            ("log", "--max-count=80", "--format=%H", "--", "templates/project/run.sh"):
                (0, "aaa111\nbbb222\n", ""),
            ("cat-file", "--batch-check"):
                (0, "blob1 blob 120\nblob2 blob 118\n", ""),
        })
        history = hub.template_history("/engine", git)
        assert history("run.sh") == {"blob1", "blob2"}

    def test_a_path_with_no_history_is_an_empty_answer_not_a_guess(self):
        assert hub.template_history("/engine", FakeGit())("run.sh") == set()

    def test_each_file_is_asked_about_once(self):
        git = FakeGit({
            ("log", "--max-count=80", "--format=%H", "--", "templates/project/run.sh"):
                (0, "aaa111\n", ""),
            ("cat-file", "--batch-check"): (0, "blob1 blob 120\n", ""),
        })
        history = hub.template_history("/engine", git)
        history("run.sh")
        history("run.sh")
        assert git.asked.count(
            ("log", "--max-count=80", "--format=%H", "--", "templates/project/run.sh")) == 1

    def test_the_revisions_asked_about_are_that_file_s_path_at_each_commit(self):
        git = FakeGit({
            ("log", "--max-count=80", "--format=%H", "--", "templates/project/bin/toypy"):
                (0, "aaa111\n", ""),
            ("cat-file", "--batch-check"): (0, "blob1 blob 10\n", ""),
        })
        hub.template_history("/engine", git)("bin/toypy")
        fed = git.fed[git.asked.index(("cat-file", "--batch-check"))]
        assert fed == "aaa111:templates/project/bin/toypy\n"


class TestCommandLineShape:
    """Where an option lands, whichever side of the command it is typed on, and the passthrough
    commands argparse cannot be handed."""

    @pytest.mark.parametrize("argv, head, rest", [
        (["own", "--force", "mygame"], ["own"], ["--force", "mygame"]),
        (["link", "--help"], ["link"], ["--help"]),
        (["--engine", "/e", "upgrade", "mygame", "--rebase"], ["--engine", "/e", "upgrade"],
         ["mygame", "--rebase"]),
        (["doctor", "--fix"], ["doctor", "--fix"], None),
        ([], [], None),
    ])
    def test_a_passthrough_command_keeps_every_argument_after_it(self, argv, head, rest):
        assert split_passthrough(argv) == (head, rest)

    def test_the_engine_path_does_not_collide_with_the_project_root(self):
        args = parse("--path", "/project", "new", "mygame", "--own", "--path", "vendor")
        assert args.path == "/project"
        assert args.engine_path == "vendor"

    @pytest.mark.parametrize("argv", [
        ["--engine", "/e", "worktrees"],
        ["worktrees", "--engine", "/e"],
    ])
    def test_the_worktrees_engine_lands_in_the_context_either_way(self, argv):
        assert parse(*argv).engine == "/e"

    @pytest.mark.parametrize("argv", [
        ["--path", "/p", "info"],
        ["info", "--path", "/p"],
    ])
    def test_an_asset_command_takes_the_project_root_either_way(self, argv):
        assert parse(*argv).path == "/p"

    @pytest.mark.parametrize("name", ["projects", "list", "ls"])
    def test_list_is_the_projects_view(self, name):
        assert parse(name).func is manage.cmd_projects

    def test_from_without_worktree_is_refused(self, tmp_path):
        ctx = manage.Context(make_checkout(tmp_path / "engine"))
        ctx.toyhub = FakeToyhub(ctx.engine)
        with pytest.raises(ValueError, match="--worktree"):
            manage.cmd_new(ctx, parse("new", "mygame", "--from", "/other"))
        assert ctx.toyhub.calls == []


class TestUpdate:
    @pytest.fixture
    def setup(self, tmp_path, monkeypatch):
        """An engine with a template, two projects linked to it, and one with its own engine."""
        engine = make_checkout(tmp_path / "engine")
        folder = engine / "templates" / "project"
        folder.mkdir(parents=True)
        (folder / "run.sh").write_text("# version two\n")
        (folder / "project.toy").write_text("target: @TARGET@\n")

        def project(name, engine_block):
            root = tmp_path / name
            root.mkdir()
            (root / f"{name}.toy").write_text(f"target: {name}\nengine:\n{engine_block}")
            (root / "run.sh").write_text("# version one\n")
            (root / ".libs").mkdir()
            (root / ".libs" / "toyengine").symlink_to(engine)
            return root

        roots = [
            project("alpha", f"  link: {engine}\n  mode: linked\n"),
            project("beta", f"  link: {engine}\n  mode: linked\n"),
            project("gamma", "  link: engine\n  mode: worktree\n  branch: gamma\n"),
        ]
        registry = tmp_path / "projects.yaml"
        listed = [*roots, tmp_path / "deleted"]
        registry.write_text("projects:\n" + "".join(f'  - "{p}"\n' for p in listed))
        monkeypatch.setattr(hub, "REGISTRY", registry)
        monkeypatch.setattr(manage, "provenance", lambda ctx, engine: lambda rel, dest: True)
        ctx = manage.Context(engine)
        ctx.toyhub = FakeToyhub(engine)
        ctx.git = FakeGit()
        return ctx, roots

    def test_a_shared_checkout_is_upgraded_once_however_many_projects_link_it(self, setup):
        ctx, roots = setup
        manage.cmd_update(ctx, parse("update", "--all"))
        upgraded = [c[1] for c in ctx.toyhub.calls if c[0] == "upgrade"]
        assert upgraded == [str(roots[0]), str(roots[2])]

    def test_the_base_reaches_an_engine_branch_but_not_a_shared_checkout(self, setup):
        ctx, roots = setup
        manage.cmd_update(ctx, parse("update", "--all", "--base", "planetoy", "--rebase"))
        calls = {c[1]: c for c in ctx.toyhub.calls if c[0] == "upgrade"}
        assert calls[str(roots[0])] == ["upgrade", str(roots[0])]
        assert calls[str(roots[2])] == ["upgrade", str(roots[2]), "--ref", "planetoy", "--rebase"]

    def test_scripts_are_synced_after_the_engine_moves(self, setup):
        # The engine a project builds brings its own template, so syncing first would compare
        # against the template it is about to leave.
        ctx, roots = setup
        seen = []
        ctx.toyhub.run = lambda args, capture=False: seen.append(
            (roots[0] / "run.sh").read_text())
        manage.cmd_update(ctx, parse("update", str(roots[0])))
        assert seen == ["# version one\n"]
        assert (roots[0] / "run.sh").read_text() == "# version two\n"

    def test_a_dry_run_changes_nothing(self, setup, capsys):
        ctx, roots = setup
        manage.cmd_update(ctx, parse("update", "--all", "--dry-run"))
        assert ctx.toyhub.calls == []
        assert all((r / "run.sh").read_text() == "# version one\n" for r in roots)
        assert "would run toyhub upgrade" in capsys.readouterr().out

    def test_one_failure_does_not_stop_the_rest(self, setup, capsys):
        ctx, roots = setup

        def run(args, capture=False):
            ctx.toyhub.calls.append([str(a) for a in args])
            if str(args[1]) == str(roots[0]):
                raise hub.ToyhubError("toyhub upgrade failed (1)")
            return ""

        ctx.toyhub.run = run
        assert manage.cmd_update(ctx, parse("update", "--all")) == 1
        # beta shares alpha's checkout, so it is not tried again -- but it is not called done.
        assert [c[1] for c in ctx.toyhub.calls] == [str(roots[0]), str(roots[2])]
        assert all((r / "run.sh").read_text() == "# version two\n" for r in roots)
        assert "handled with alpha (which failed)" in capsys.readouterr().out

    def test_a_listed_folder_that_is_gone_is_named_in_the_summary(self, setup, capsys):
        ctx, roots = setup
        manage.cmd_update(ctx, parse("update", "--all", "--no-engine"))
        assert "forget" in capsys.readouterr().out

    def test_all_and_named_projects_are_exclusive(self, setup):
        ctx, roots = setup
        with pytest.raises(ValueError):
            manage.cmd_update(ctx, parse("update", "--all", str(roots[0])))

    def test_build_runs_after_the_update(self, setup):
        ctx, roots = setup
        manage.cmd_update(ctx, parse("update", str(roots[2]), "--build"))
        assert [c[0] for c in ctx.toyhub.calls] == ["upgrade", "build"]
