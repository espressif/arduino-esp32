import json
import sys
from datetime import datetime, timedelta, timezone
from pathlib import Path
from xml.etree import ElementTree as ET

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from generate_missing_junits import (
    reconcile,
    required_runs,
    write_status_xml,
)  # noqa: E402
from runtime_table_generator import aggregate_performance, render  # noqa: E402

NOW = datetime(2026, 12, 3, tzinfo=timezone.utc)
SHA = "a" * 40
MATRIX = {
    "event": "pull_request",
    "firmware_sha": SHA,
    "harness_sha": SHA,
    "run_id": "1",
    "conclusion": "success",
    "hw_tests_enabled": True,
    "hw_targets": ["esp32c3"],
    "hw_types": ["validation"],
}
BASE = Path("tests/validation/smoke/esp32c3")
JOB = "hw-esp32c3-validation-generic"


@pytest.fixture
def paths(tmp_path):
    tests, builds, artifacts = (
        tmp_path / name for name in ("tests", "builds", "artifacts")
    )
    folder = tests / "validation/smoke"
    folder.mkdir(parents=True)
    (folder / "smoke.ino").touch()
    (folder / "ci.yml").write_text('requires: ["CONFIG_(WIFI|ETH)=y"]\n')
    build = builds / "test-build-info-esp32c3-validation"
    (build / "smoke/build.tmp").mkdir(parents=True)
    # A real build's sdkconfig is the SDK default plus the FQBN's own options.
    (build / "smoke/build.tmp/sdkconfig").write_text(
        'CONFIG_WIFI=y\nCONFIG_IDF_TARGET="esp32c3"\n'
    )
    (build / "firmware-sha").write_text(SHA)
    (build / "sdkconfig.base").write_text("CONFIG_WIFI=y\n")
    (artifacts / "test-results-hw").mkdir(parents=True)
    return tests, builds, artifacts


def collection(paths, state="scheduled", attempts=None, errors=None):
    payload = {
        "plan": {
            "groups": [
                {
                    "job": JOB,
                    "chip": "esp32c3",
                    "type": "validation",
                    "state": state,
                    "tags": ["esp32c3", "generic"],
                    "tests": ["tests/validation/smoke"],
                }
            ],
        },
        "attempts": attempts or [],
        "errors": errors or [],
    }
    (paths[2] / "test-results-hw/runtime-hw-results.json").write_text(
        json.dumps(payload)
    )


def test_current_catalog_excludes_deleted_tests_and_counts_fqbns(paths):
    tests, builds, _ = paths
    (tests / "validation/smoke/ci.yml").write_text(
        'requires: ["CONFIG_(WIFI|ETH)=y"]\nfqbn:\n  esp32c3:\n    - "z:board"\n    - "a:board"\n'
    )
    target = builds / "test-build-info-esp32c3-validation"
    (target / "smoke/build.tmp").rename(target / "smoke/build1.tmp")
    (target / "deleted_test/build.tmp").mkdir(parents=True)
    runs = list(required_runs(tests, builds, MATRIX, SHA))
    assert [(r["xml"], r["built"]) for r in runs] == [
        ("smoke0.xml", False),
        ("smoke1.xml", True),
    ]
    assert len({r["key"] for r in runs}) == 2
    # Judged on the built config: when smoke1 builds with an unmet config it is
    # reported as an explicit skip, while an unbuilt sibling FQBN (smoke0)
    # cannot use sdkconfig.base to hide a missing build artifact.
    (target / "sdkconfig.base").write_text("CONFIG_WIFI=n\n")
    (target / "smoke/build1.tmp/sdkconfig").write_text(
        'CONFIG_WIFI=n\nCONFIG_IDF_TARGET="esp32c3"\n'
    )
    runs = list(required_runs(tests, builds, MATRIX, SHA))
    assert [(r["xml"], r["built"], r["ineligible"]) for r in runs] == [
        ("smoke0.xml", False, False),
        ("smoke1.xml", True, True),
    ]
    # When the whole sketch is skipped at base (neither FQBN built), both are
    # reported as ineligible.
    (target / "smoke/build1.tmp/sdkconfig").unlink()
    runs = list(required_runs(tests, builds, MATRIX, SHA))
    assert [(r["xml"], r["built"], r["ineligible"]) for r in runs] == [
        ("smoke0.xml", False, True),
        ("smoke1.xml", False, True),
    ]


def test_fqbn_requirement_is_judged_on_the_built_config(paths):
    """An FQBN can enable an option the SDK default lacks (e.g. PSRAM=opi)."""
    tests, builds, artifacts = paths
    (tests / "validation/smoke/ci.yml").write_text(
        'requires: ["CONFIG_SPIRAM=y"]\nfqbn:\n  esp32c3:\n    - "PSRAM=disabled"\n    - "PSRAM=opi"\n'
    )
    target = builds / "test-build-info-esp32c3-validation"
    (target / "smoke/build.tmp").rename(target / "smoke/build0.tmp")
    (target / "smoke/build1.tmp").mkdir(parents=True)
    # The SDK default has no PSRAM, but one FQBN turns it on.
    (target / "sdkconfig.base").write_text("CONFIG_SPIRAM=n\n")
    for index, built in enumerate(("CONFIG_SPIRAM=n\n", "CONFIG_SPIRAM=y\n")):
        (target / f"smoke/build{index}.tmp/sdkconfig").write_text(
            built + 'CONFIG_IDF_TARGET="esp32c3"\n'
        )
    runs = list(required_runs(tests, builds, MATRIX, SHA))
    # The eligible configuration still runs; the other is reported as an
    # explicit skip instead of disappearing from the table.
    assert [(r["xml"], r["ineligible"]) for r in runs] == [
        ("smoke0.xml", True),
        ("smoke1.xml", False),
    ], runs

    # If the PSRAM-enabling FQBN fails to build, it must report a missing build
    # artifact rather than falling back to sdkconfig.base and looking skipped.
    (target / "smoke/build1.tmp/sdkconfig").unlink()
    collection(paths)
    coverage = reconcile(tests, builds, artifacts, MATRIX, {}, NOW)
    assert [(r["xml"], r["status"], r["message"]) for r in coverage["runs"]] == [
        ("smoke0.xml", "ineligible", "Requirements not met for this configuration"),
        ("smoke1.xml", "error", "Build artifact missing or mismatched"),
    ]


@pytest.mark.parametrize(
    "state,days,errors,status",
    [
        ("no_runner", 6, [], "maintenance"),
        ("no_runner", 7, [], "error"),
        ("no_runner", None, [], "error"),
        ("no_runner", 1, ["artifact corrupt"], "error"),
        ("runner_lookup_failed", 1, [], "error"),
        ("scheduled", 1, [], "error"),
    ],
)
def test_only_confirmed_missing_runner_gets_grace(
    paths, tmp_path, state, days, errors, status
):
    collection(paths, state, errors=errors)
    key = next(required_runs(*paths[:2], MATRIX, SHA))["key"]
    old = (
        {key: {"timestamp": (NOW - timedelta(days=days)).isoformat()}}
        if days is not None
        else {}
    )
    coverage = reconcile(*paths, MATRIX, {"last_passes": old}, NOW)
    run = coverage["runs"][0]
    assert run["status"] == status
    assert coverage["last_passes"] == old
    write_status_xml(tmp_path, run, skipped=status == "maintenance")
    tag = "skipped" if status == "maintenance" else "error"
    assert ET.parse(next(tmp_path.glob("*.xml"))).find(f"testcase/{tag}") is not None
    markdown = render(
        dict(
            coverage,
            degraded=status == "maintenance",
            failed=status == "error",
            firmware_sha=SHA,
            harness_sha=SHA,
        ),
        MATRIX,
    )
    assert "0/1" in markdown
    if status == "maintenance":
        assert "Runner unavailable — last passed on 2026-11-27" in markdown


def test_failure_clears_runner_grace(paths):
    key = next(required_runs(*paths[:2], MATRIX, SHA))["key"]
    old = {key: {"timestamp": (NOW - timedelta(days=1)).isoformat(), "sha": SHA}}
    collection(paths, attempts=[{"job": JOB, "id": 10, "status": "failed"}])
    results = paths[2] / "test-results-hw/hw-attempts/10" / BASE
    results.mkdir(parents=True)
    (results / "smoke.xml").write_text(
        '<testsuite><testcase name="first"><failure/></testcase></testsuite>'
    )
    (results / "result_smoke.attempts.json").write_text('{"first_exit": 1}')
    coverage = reconcile(*paths, MATRIX, {"last_passes": old}, NOW)
    assert coverage["runs"][0]["status"] == "failed"
    # The cached pass is dropped, so a later missing runner cannot downgrade the
    # failure to maintenance through the seven-day grace window.
    assert coverage["last_passes"] == {}
    collection(paths, state="no_runner")
    coverage = reconcile(*paths, MATRIX, {"last_passes": coverage["last_passes"]}, NOW)
    assert coverage["runs"][0]["status"] == "error"


def test_attempt_not_unity_count_and_retry_does_not_replace_failure(paths):
    collection(
        paths,
        attempts=[
            {"job": JOB, "id": 10, "status": "failed"},
            {"job": JOB, "id": 11, "status": "success"},
        ],
    )
    results = paths[2] / "test-results-hw/hw-attempts"
    failed, passed = (results / str(jid) / BASE for jid in (10, 11))
    failed.mkdir(parents=True)
    passed.mkdir(parents=True)
    (failed / "smoke.xml").write_text(
        '<testsuite><testcase name="first"><failure/></testcase></testsuite>'
    )
    (failed / "smoke.retry.xml").write_text(
        '<testsuite><testcase name="first"/></testsuite>'
    )
    (passed / "smoke.xml").write_text(
        '<testsuite><testcase name="first"/><testcase name="second"/></testsuite>'
    )
    (failed / "result_smoke.attempts.json").write_text(
        '{"first_exit": 1, "retry_exit": 0}'
    )
    (passed / "result_smoke.attempts.json").write_text('{"first_exit": 0}')
    coverage = reconcile(*paths, MATRIX, {}, NOW)
    assert len(coverage["runs"]) == 1
    run = coverage["runs"][0]
    assert run["status"] == "failed"
    assert "only on retry" in run["message"]
    assert len(run["attempts"]) == 3
    assert coverage["last_passes"] == {}


def test_wrong_firmware_sha_cannot_be_a_cached_pass(paths):
    key = next(required_runs(*paths[:2], MATRIX, SHA))["key"]
    collection(paths, "no_runner")
    coverage = reconcile(
        *paths,
        {**MATRIX, "firmware_sha": "b" * 40},
        {"last_passes": {key: {"timestamp": NOW.isoformat()}}},
        NOW,
    )
    assert coverage["runs"][0]["message"] == "Build artifact missing or mismatched"


def test_wokwi_artifact_preserves_tests_directory_with_runtime_metadata(paths):
    matrix = {
        **MATRIX,
        "hw_tests_enabled": False,
        "wokwi_tests_enabled": True,
        "wokwi_targets": ["esp32c3"],
        "wokwi_types": ["validation"],
    }
    artifact = paths[2] / "test-results-wokwi-esp32c3-validation"
    folder = artifact / "tests/validation/smoke/esp32c3"
    folder.mkdir(parents=True)
    (folder / "smoke.xml").write_text(
        '<testsuite><testcase name="first"/><testcase name="second"/></testsuite>'
    )
    (folder / "result_smoke.attempts.json").write_text('{"first_exit": 0}')
    (artifact / "wokwi-runtime.json").write_text('{"wokwi_client": "test-version"}')
    coverage = reconcile(*paths, matrix, {}, NOW)
    assert coverage["runs"][0]["status"] == "passed"
    assert coverage["runs"][0]["counts"]["cases"] == 2
    assert len(coverage["last_passes"]) == 1
    assert (
        coverage["wokwi_runtime"]["esp32c3-validation"]["wokwi_client"]
        == "test-version"
    )


@pytest.mark.parametrize("old_report", [[], ["legacy"], {"last_passes": []}])
def test_invalid_previous_report_cannot_supply_grace(paths, old_report):
    collection(paths, "no_runner")
    coverage = reconcile(*paths, MATRIX, old_report, NOW)
    assert coverage["runs"][0]["status"] == "error"
    assert coverage["last_passes"] == {}


def test_performance_average_respects_sample_counts_and_settings():
    def report(settings, runs, value):
        return {
            "settings": settings,
            "runs": runs,
            "metrics": [{"name": "time", "value": value, "unit": "ms"}],
        }

    reports = [
        report("single core", 3, 10),
        report("single core", 1, 2),
        report("dual core", 1, 3),
    ]
    assert {
        settings: (samples, metrics)
        for settings, samples, metrics in aggregate_performance(reports)
    } == {
        "single core": (4, [("time", 8.0, "ms")]),
        "dual core": (1, [("time", 3.0, "ms")]),
    }


def test_render_handles_sparse_matrix_and_ineligible_cells():
    coverage = {
        "failed": False,
        "degraded": False,
        "errors": [],
        "firmware_sha": SHA,
        "harness_sha": SHA,
        "runs": [
            {
                "platform": "hardware",
                "type": "validation",
                "sketch": "alpha",
                "chip": "esp32",
                "status": "passed",
                "message": "",
            },
            {
                "platform": "hardware",
                "type": "validation",
                "sketch": "alpha",
                "chip": "esp32",
                "status": "ineligible",
                "message": "Requirements not met for this configuration",
            },
            {
                "platform": "hardware",
                "type": "validation",
                "sketch": "beta",
                "chip": "esp32c3",
                "status": "ineligible",
                "message": "Requirements not met for this configuration",
            },
        ],
    }
    markdown = render(coverage, MATRIX)
    assert "Fresh configurations: **1/1**" in markdown
    assert "**2 configuration(s) skipped:**" in markdown
    assert (
        "alpha|1/1 :white_check_mark: — 1 configuration(s) skipped: requirements not met|—"
        in markdown
    )
    assert (
        "beta|—|0/0 :fast_forward: — Requirements not met for this configuration"
        in markdown
    )
