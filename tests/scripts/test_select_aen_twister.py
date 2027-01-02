# SPDX-License-Identifier: Apache-2.0
import re
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "scripts"))
import select_aen_twister as s  # noqa: E402

B803 = "zephyr/boards/alp/e1m_aen803_m55_he/board.yml"
B801 = "zephyr/boards/alp/e1m_aen801_m55_hp/board.yml"
BV2N = "zephyr/boards/alp/e1m_v2n101_m33_sm/board.yml"
ALL = list(s.LEGS)
FULL = sum(leg.shards for leg in s.LEGS.values())
FULL_ARGS = ("--testsuite-root alp-sdk/examples --testsuite-root alp-sdk/tests/zephyr/aen_se_soc_reset"
             " --testsuite-root alp-sdk/tests/zephyr/wdt_aen_expiry"
             " --testsuite-root alp-sdk/tests/zephyr/aen_fix_probes"
             " --testsuite-root alp-sdk/tests/zephyr/aen_hwinfo_secure_storage"
             " --testsuite-root alp-sdk/tests/zephyr/aen_persistent_psa_keys"
             " --testsuite-root alp-sdk/tests/zephyr/aen_i2c_spi_safety"
             " --testsuite-root alp-sdk/tests/zephyr/aen_uart_write_timeout"
             " --testsuite-root alp-sdk/tests/zephyr/aen_adc_limit")


def test_no_paths_runs_both():
    assert s.affected_skus([]) == ALL


def test_sku_exclusive_board_runs_only_that_sku():
    assert s.affected_skus([B803]) == ["aen803"]
    assert s.affected_skus([B801, "changelog.d/1.md"]) == ["aen801"]
    assert s.affected_skus([BV2N]) == ["aen401-v2n"]


def test_shared_path_runs_both():
    assert s.affected_skus([B803, "west.yml"]) == ALL
    assert s.affected_skus([B801, B803]) == ["aen801", "aen803"]


def test_only_neutral_paths_run_nothing():
    assert s.affected_skus(["examples/aen/x/README.md", "docs/a.rst"]) == []
    assert s.matrix([]) == []


def test_matrix_shape():
    legs = s.matrix(["aen803"])
    assert [(x["sku"], x["subset"]) for x in legs] == [("aen803", i) for i in range(1, s.LEGS["aen803"].shards + 1)]
    assert {x["subsets"] for x in legs} == {s.LEGS["aen803"].shards}
    assert "alp_e1m_aen803_m55_hp/ae822fa0e5597ls0/rtss_hp" in legs[0]["platform_flags"]
    assert legs[0]["roots"] == FULL_ARGS


def test_full_roots_exist_and_are_in_the_path_filter():
    """#3273: a board-only program outside examples/ must also trigger the
    workflow, for pull requests and pushes."""
    wf = (REPO / ".github" / "workflows" / "pr-twister-aen.yml").read_text(encoding="utf-8")
    for root in s.FULL_ROOTS:
        assert (REPO / root).is_dir()
        assert wf.count(f"- '{root}/**'") == 2, root
        if root != s.ROOT:
            assert s.narrowed_roots([f"{root}/src/main.c"], REPO) is None
    # What those programs test.
    for path in ("src/backends/wdt/**", "src/wdt_dispatch.c", "include/alp/wdt.h",
                 "src/backends/gpio/**", "src/backends/i2s/**",
                 "src/gpio_dispatch.c", "src/i2s_dispatch.c"):
        assert wf.count(f"- '{path}'") == 2, path
    assert s.narrowed_roots(["src/backends/wdt/zephyr_drv.c"], REPO) is None


def test_ci_builds_only_two_of_the_watchdog_programs():
    """The ten scenarios differ only in the steps they run (#3273)."""
    yaml = pytest.importorskip("yaml")
    text = (REPO / "tests/zephyr/wdt_aen_expiry/testcase.yaml").read_text(encoding="utf-8")
    built = [n.rsplit(".", 1)[1] for n, t in yaml.safe_load(text)["tests"].items() if not t.get("skip")]
    assert built == ["fast", "race_soc_restart"]


def test_md_and_tests_scripts_neutral():
    assert s.affected_skus([B803.replace("board.yml", "README.md")]) == []
    assert s.affected_skus(["tests/scripts/test_x.py"]) == []


def test_selector_change_runs_both():
    assert s.affected_skus(["scripts/select_aen_twister.py"]) == ALL


def test_bad_base_fails_safe_to_all_legs(tmp_path, monkeypatch):
    out = tmp_path / "out"
    monkeypatch.setenv("GITHUB_OUTPUT", str(out))
    assert s.main(["--base", "no-such-rev", "--github-output"]) == 0
    line = out.read_text(encoding="utf-8").strip()
    assert line.startswith("matrix=")
    import json

    assert len(json.loads(line[len("matrix="):])) == FULL


def test_workflow_shuffles_subsets_with_a_fixed_seed():
    """#2885: twister slices its sorted configuration list, which clustered
    the heavy TFLM builds into one shard. The workflow must shuffle with a
    FIXED seed: an unseeded shuffle reshuffles every run, so no shard's
    per-subset ccache would match its previous contents."""
    wf = (REPO / ".github" / "workflows" / "pr-twister-aen.yml").read_text(encoding="utf-8")
    twister = wf[wf.index("python3 zephyr/scripts/twister"):]
    twister = twister[: twister.index("--inline-logs")]
    assert "--subset ${{ matrix.subset }}/${{ matrix.subsets }}" in twister
    m = re.search(r"--shuffle-tests --shuffle-tests-seed (\S+)", twister)
    assert m, "pr-twister-aen.yml twister call lost --shuffle-tests --shuffle-tests-seed"
    assert m.group(1).isdigit()


EX = "examples/ai/motor-current-signature"


def test_examples_only_change_narrows_to_its_own_root_and_sku():
    paths = [f"{EX}/src/main.c", f"{EX}/README.md", "changelog.d/x.md"]
    roots = s.narrowed_roots(paths, REPO)
    assert roots == [EX]
    counts = s.config_counts(roots, REPO)
    assert counts == {"aen801": 1, "aen803": 0, "aen401-v2n": 0}  # testcase.yaml names only AEN801
    legs = s.matrix(s.affected_skus(paths), roots, counts)
    assert [(x["sku"], x["subset"], x["subsets"]) for x in legs] == [("aen801", 1, 1)]
    assert legs[0]["roots"] == f"--testsuite-root alp-sdk/{EX}"


AI = [f"examples/ai/{d}" for d in (
    "ai-anomaly-detection-vibration", "motor-current-signature", "multimodal-fusion-pdm",
    "rail-predictive-maintenance", "visual-defect-detection", "wearable-activity-fall")]
MANY = sorted(p.parent.relative_to(REPO).as_posix()
              for p in (REPO / "examples/aen").glob("*/testcase.yaml"))


def test_narrowed_heavy_examples_still_shard():
    """#2885 review: the six TFLM examples in one unsplit leg would be the
    41 min shard again; a narrowed SKU keeps min(shards, configurations)
    shards (one configuration each today)."""
    roots = s.narrowed_roots([f"{d}/src/main.c" for d in AI], REPO)
    counts = s.config_counts(roots, REPO)
    assert counts["aen801"] == 6
    legs = [x for x in s.matrix(ALL, roots, counts) if x["sku"] == "aen801"]
    assert [x["subset"] for x in legs] == list(range(1, min(s.LEGS["aen801"].shards, 6) + 1))


def test_shards_follow_each_skus_configuration_count():
    # aen-trace-runner (with nested hp_vision) carries more AEN803 than
    # AEN801 configurations; one directory must not mean one leg.
    roots = ["examples/aen/aen-trace-runner"]
    counts = s.config_counts(roots, REPO)
    legs = s.matrix(ALL, roots, counts)
    for sku in ALL:
        n = len([x for x in legs if x["sku"] == sku])
        assert n == min(s.LEGS[sku].shards, counts[sku])
    assert counts["aen803"] > 1


def test_sku_with_no_configuration_gets_no_leg():
    roots = ["examples/audio/audio-wake-word"]
    counts = s.config_counts(roots, REPO)
    assert counts["aen803"] == 0
    assert {x["sku"] for x in s.matrix(ALL, roots, counts)} == {"aen801"}


def _repo_with_testcase(tmp_path, text):
    d = tmp_path / "examples" / "aen" / "demo"
    d.mkdir(parents=True)
    (d / "testcase.yaml").write_text(text, encoding="utf-8")
    return tmp_path, ["examples/aen/demo"]


def test_test_without_platform_allow_cannot_be_narrowed(tmp_path):
    """twister builds such a test for every -p platform, so dropping a SKU
    could skip it: config_counts refuses and main() runs the full split."""
    repo, roots = _repo_with_testcase(tmp_path, "tests:\n  demo.any:\n    build_only: true\n")
    assert s.config_counts(roots, repo) is None


def test_common_platform_allow_and_comments(tmp_path):
    repo, roots = _repo_with_testcase(tmp_path, (
        "# mentions alp_e1m_aen803_m55_he only in a comment\n"
        "common:\n  platform_allow: alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp native_sim\n"
        "tests:\n  demo.a: {}\n  demo.b:\n    platform_allow: [native_sim]\n"))
    # demo.a inherits common's AEN801 target; demo.b's list is appended to
    # common's (twister concatenates), so it builds AEN801 too.  The
    # comment-only AEN803 mention counts for nothing.
    assert s.config_counts(roots, repo) == {"aen801": 2, "aen803": 0, "aen401-v2n": 0}


def test_path_with_its_own_testcase_outside_examples_runs_full_split():
    # firmware/alp-stock-shim has a testcase.yaml but is not an example root.
    assert s.narrowed_roots(["firmware/alp-stock-shim/src/main.c", f"{EX}/x.c"], REPO) is None


def test_exactly_narrow_max_examples_still_narrows():
    many = MANY[: s.NARROW_MAX]
    assert len(s.narrowed_roots([f"{d}/x.c" for d in many], REPO)) == s.NARROW_MAX


def test_unsafe_directory_name_runs_full_split(tmp_path):
    bad = tmp_path / "examples" / "aen" / "bad name"
    bad.mkdir(parents=True)
    (bad / "testcase.yaml").write_text("tests: {}\n", encoding="utf-8")
    assert s.narrowed_roots(["examples/aen/bad name/src/main.c"], tmp_path) is None


def _run_main(monkeypatch, tmp_path, changed):
    out = tmp_path / "out"
    monkeypatch.setenv("GITHUB_OUTPUT", str(out))

    class Done:
        stdout = "\n".join(changed) + "\n"

    monkeypatch.setattr(s.subprocess, "run", lambda *a, **k: Done())
    assert s.main(["--base", "base", "--github-output"]) == 0
    import json

    return json.loads(out.read_text(encoding="utf-8").strip()[len("matrix="):])


def test_main_narrows_an_examples_only_diff(monkeypatch, tmp_path):
    legs = _run_main(monkeypatch, tmp_path, [f"{EX}/src/main.c"])
    assert [(x["sku"], x["subsets"], x["roots"]) for x in legs] == [
        ("aen801", 1, f"--testsuite-root alp-sdk/{EX}")]


def test_main_runs_full_split_on_shared_code(monkeypatch, tmp_path):
    legs = _run_main(monkeypatch, tmp_path, [f"{EX}/src/main.c", "src/alp.c"])
    assert len(legs) == FULL and legs[0]["roots"] == FULL_ARGS


def test_nested_testcase_dir_is_its_own_root():
    assert s.narrowed_roots(["examples/multicore/mproc-mailbox/peer/src/main.c"], REPO) == [
        "examples/multicore/mproc-mailbox/peer"]


def test_shared_code_runs_full_split():
    assert s.narrowed_roots([f"{EX}/src/main.c", "src/backends/mproc/x.c"], REPO) is None


def test_example_file_without_testcase_runs_full_split():
    assert s.narrowed_roots(["examples/aen/common/shared.h"], REPO) is None


def test_v2n_example_runs_only_the_v2n_leg():
    """#3256: V2N and AEN401 scenarios had no GCC build in CI."""
    paths = ["examples/multicore/microros-ros2-v2n/m33_sm/src/main.c"]
    roots = s.narrowed_roots(paths, REPO)
    legs = s.matrix(s.affected_skus(paths), roots, s.config_counts(roots, REPO))
    assert {x["sku"] for x in legs} == {"aen401-v2n"}
    assert "-p alp_e1m_v2n101_m33_sm/r9a09g056n48gbg/cm33" in legs[0]["platform_flags"]


def test_too_many_examples_runs_full_split():
    many = MANY[: s.NARROW_MAX + 1]
    assert len(many) == s.NARROW_MAX + 1
    assert s.narrowed_roots([f"{d}/src/main.c" for d in many], REPO) is None


def test_workflow_builds_the_whole_examples_tree():
    wf = (REPO / ".github" / "workflows" / "pr-twister-aen.yml").read_text(encoding="utf-8")
    assert wf.count(f"- '{s.ROOT}/**'") == 2
    for platform in s.PLATFORMS:
        board = platform.split("/")[0].removeprefix("alp_")
        assert (REPO / "zephyr/boards/alp" / board).is_dir(), board
        assert wf.count(f"- 'zephyr/boards/alp/{board}/**'") == 2, board
    call = _twister_call("pr-twister-aen.yml")
    assert "${{ matrix.roots }}" in call
    assert "${{ matrix.platform_flags }}" in call
    assert "--testsuite-root" not in call, "the roots come from select_aen_twister.py, not the workflow"


def _twister_call(name):
    """The arguments of the workflow's first twister call, the examples build."""
    wf = (REPO / ".github" / "workflows" / name).read_text(encoding="utf-8")
    call = wf[wf.index("python3 zephyr/scripts/twister"):]
    return call[: call.index("--no-detailed-test-id")]


def test_workflow_runs_for_kconfig_and_library_profile_changes():
    """Both set what the examples build: arena sizes (#3229), library options."""
    wf = (REPO / ".github" / "workflows" / "pr-twister-aen.yml").read_text(encoding="utf-8")
    for path in ("zephyr/kconfigs", "metadata/library-profiles"):
        assert (REPO / path).is_dir(), path
        assert wf.count(f"- '{path}/**'") == 2, path


def test_ram_or_flash_overflow_fails_the_job():
    """#3229: without the flag twister reports an overflow as skipped."""
    for name in ("pr-twister-aen.yml", "pr-twister-llvm.yml"):
        assert "--overflow-as-errors" in _twister_call(name), name


def test_gcc_and_clang_jobs_build_the_same_boards():
    wf = (REPO / ".github" / "workflows" / "pr-twister-llvm.yml").read_text(encoding="utf-8")
    assert set(re.findall(r"^\s+-p (\S+) ", wf, re.M)) == set(s.PLATFORMS)


def test_nested_testcase_configurations_count_toward_the_parent_root():
    """twister walks a root recursively, so mproc-mailbox also builds peer/."""
    parent = s.config_counts(["examples/multicore/mproc-mailbox"], REPO)
    peer = s.config_counts(["examples/multicore/mproc-mailbox/peer"], REPO)
    assert peer["aen801"] >= 1
    assert parent["aen801"] > peer["aen801"]


def test_main_runs_full_split_when_configurations_cannot_be_counted(monkeypatch, tmp_path):
    repo, _ = _repo_with_testcase(tmp_path, "tests:\n  demo.any:\n    build_only: true\n")
    monkeypatch.setattr(s, "REPO", repo)
    legs = _run_main(monkeypatch, tmp_path, ["examples/aen/demo/src/main.c"])
    assert len(legs) == FULL and legs[0]["roots"] == FULL_ARGS


def test_common_and_test_platform_allow_are_concatenated(tmp_path):
    """twister appends a test's platform_allow to common's; counting only one
    would drop the other SKU's leg (#2885 review round 3)."""
    repo, roots = _repo_with_testcase(tmp_path, (
        "common:\n  platform_allow: alp_e1m_aen801_m55_hp/ae822fa0e5597ls0/rtss_hp\n"
        "tests:\n  demo.a:\n    platform_allow: alp_e1m_aen803_m55_hp/ae822fa0e5597ls0/rtss_hp\n"))
    assert s.config_counts(roots, repo) == {"aen801": 1, "aen803": 1, "aen401-v2n": 0}


def test_matrix_refuses_roots_without_counts():
    import pytest

    with pytest.raises(ValueError):
        s.matrix(["aen801"], [EX])


def test_tflm_dim_bound_scenario_runs_in_the_job():
    wf = (REPO / ".github" / "workflows" / "pr-twister-aen.yml").read_text(encoding="utf-8")
    assert wf.count("- 'tests/zephyr/inference_tflm_dim_bound/**'") == 2
    for trigger in ("src/backends/inference/**", "include/alp/inference.h", "src/inference_dispatch.c"):
        assert wf.count(f"- '{trigger}'") == 2
    assert "-T alp-sdk/tests/zephyr/inference_tflm_dim_bound" in wf
    assert (REPO / "tests/zephyr/inference_tflm_dim_bound/testcase.yaml").is_file()
