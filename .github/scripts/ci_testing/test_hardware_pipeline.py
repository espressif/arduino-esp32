import json
import os
from pathlib import Path
import subprocess
import sys
from zipfile import ZipFile

import pytest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / ".gitlab" / "scripts"))

from collect_hw_results import collect  # noqa: E402
from gen_hw_jobs import discover_groups, online_runner_tags, plan_jobs  # noqa: E402
from gitlab_api import GitLabAPI, GitLabError  # noqa: E402


@pytest.mark.parametrize("preceding", [30, 101])
def test_github_artifact_lookup(tmp_path, preceding):
    with ZipFile(tmp_path / "source.zip", "w") as archive:
        archive.writestr("gpio/build.tmp/sdkconfig", 'CONFIG_IDF_TARGET="esp32c3"')
    (tmp_path / "curl").write_text(
        f"""#!{sys.executable}
import json, shutil, sys
args = sys.argv[1:]
if '--get' in args:
    assert 'name=test-bin-esp32c3-validation' in args
    fields = dict(arg.split('=', 1) for arg in args if '=' in arg)
    page, per = int(fields.get('page', 1)), int(fields.get('per_page', 30))
    records = [dict(id=i, name='test-bin-esp32c3-validation', expired=i != {preceding+1})
               for i in range(1, {preceding+2})]
    print(json.dumps(dict(artifacts=records[(page-1)*per:page*per])))
else:
    assert args[-1].endswith('/artifacts/{preceding+1}/zip')
    shutil.copyfile({str(tmp_path / 'source.zip')!r}, args[args.index('--output')+1])
"""
    )
    (tmp_path / "curl").chmod(0o755)
    env = dict(
        os.environ,
        HOME=str(tmp_path),
        PATH=f"{tmp_path}:{os.environ['PATH']}",
        TEST_CHIP="esp32c3",
        TEST_TYPE="validation",
        GITHUB_DOWNLOAD_PAT="test",
        GITHUB_REPOSITORY="espressif/arduino-esp32",
        BINARIES_RUN_ID="1",
    )
    subprocess.run(
        ["bash", ROOT / ".gitlab/scripts/get_artifacts.sh"], env=env, check=True
    )
    assert (tmp_path / ".arduino/tests/esp32c3/gpio/build.tmp/sdkconfig").is_file()


def test_gitlab_pages_continue_after_100(monkeypatch):
    monkeypatch.setenv("CI_API_V4_URL", "https://gitlab.invalid/api/v4")
    monkeypatch.setenv("CI_JOB_TOKEN", "test")
    api = GitLabAPI()
    monkeypatch.setattr(
        api,
        "get",
        lambda path: [{"id": n} for n in range(100 if path.endswith("page=1") else 1)],
    )
    assert (
        len(list(api.pages("projects/1/pipelines/2/jobs", include_retried="true")))
        == 101
    )


def test_missing_child_is_an_error(tmp_path):
    class API:
        def pages(self, path, **params):
            assert path.endswith("/bridges")
            return [{"name": "trigger-hw-tests", "downstream_pipeline": None}]

    summary = {"attempts": [], "errors": []}
    collect(API(), 1, 2, {"groups": []}, tmp_path, summary)
    assert summary["errors"] == ["No hardware child pipeline started"]


def test_preserves_attempts_and_reports_partial_collection(tmp_path):
    class API:
        def pages(self, path, **params):
            if path.endswith("bridges"):
                return [{"name": "trigger-hw-tests", "downstream_pipeline": {"id": 3}}]
            assert params == {"include_retried": "true"}
            jobs = [
                {
                    "id": jid,
                    "name": "hw-esp32c3-validation-generic",
                    "status": status,
                    "artifacts_file": {"filename": "artifact.zip"},
                }
                for jid, status in enumerate(
                    ["failed", "success", "failed", "failed"], start=10
                )
            ]
            return iter(jobs)

        def get(self, path, archive):
            jid = int(path.split("/")[-2])
            if jid == 12:
                archive.write_bytes(b"not a zip")
            elif jid == 13:
                raise GitLabError("HTTP 403")
            else:
                with ZipFile(archive, "w") as zip_file:
                    zip_file.writestr(
                        "tests/validation/gpio/esp32c3/gpio.xml", str(jid)
                    )

    out = tmp_path / "hw-attempts"
    group = {
        "job": "hw-esp32c3-validation-generic",
        "state": "scheduled",
        "chip": "esp32c3",
        "type": "validation",
        "tests": ["tests/validation/gpio"],
    }
    summary = {"attempts": [], "errors": []}
    collect(API(), 1, 2, {"groups": [group]}, out, summary)
    assert [attempt["collected"] for attempt in summary["attempts"]] == [
        True,
        True,
        False,
        False,
    ]
    assert [p.read_text() for p in sorted(out.rglob("gpio.xml"))] == ["10", "11"]
    assert len(summary["errors"]) == 2
    assert "HTTP 403" in json.dumps(summary["errors"])


def test_missing_pair_does_not_prevent_other_groups_from_scheduling(tmp_path):
    pair = tmp_path / "esp32c3/validation"
    build = pair / "hello_world/build.tmp"
    build.mkdir(parents=True)
    (pair / "sdkconfig.base").write_text('CONFIG_IDF_TARGET="esp32c3"\n')
    (build / "sdkconfig").write_text('CONFIG_IDF_TARGET="esp32c3"\n')
    (build / "hello_world.ino.merged.bin").write_bytes(b"fixture")
    groups = discover_groups(
        ["esp32", "esp32c3"],
        ["validation", "performance"],
        tmp_path,
        {"esp32:validation"},
        False,
    )
    jobs, plan = plan_jobs(groups, [{"esp32c3", "generic"}], {"variables": {}})
    assert set(jobs) == {"stages", "hw-esp32c3-validation-generic"}
    assert plan[0]["tests"] == ["tests/validation/hello_world"]


def test_only_project_eligible_online_runners_count():
    class API:
        def pages(self, path):
            return [
                {"id": 1, "status": "online", "paused": False},
                {"id": 2, "status": "stale", "paused": False},
                {"id": 3, "status": "offline", "paused": False},
                {"id": 4, "status": "online", "paused": True},
                {"id": 5, "status": "online", "paused": False},
            ]

        def get(self, path):
            assert path in {"runners/1", "runners/5"}
            access = "ref_protected" if path == "runners/5" else "not_protected"
            return {
                "status": "online",
                "paused": False,
                "tag_list": [path],
                "access_level": access,
            }

    assert online_runner_tags(API(), 1, False) == [{"runners/1"}]
    assert online_runner_tags(API(), 1, True) == [{"runners/1"}, {"runners/5"}]


def test_runner_api_permission_failure_is_not_an_empty_lab():
    class Denied:
        def pages(self, path):
            raise GitLabError("HTTP 403")

    with pytest.raises(GitLabError, match="HTTP 403"):
        online_runner_tags(Denied(), 1, True)


def test_preview_calls_candidate_workflow_files_and_cannot_publish():
    import yaml

    workflows = ROOT / ".github" / "workflows"
    runtime = yaml.safe_load((workflows / "tests.yml").read_text())
    caller_jobs = runtime["jobs"]
    for downstream in ("tests_hw_wokwi.yml", "tests_results.yml"):
        call = next(
            job
            for job in caller_jobs.values()
            if job.get("uses") == f"./.github/workflows/{downstream}"
        )
        assert "github.event_name == 'workflow_dispatch'" in call["if"]
        called = yaml.load((workflows / downstream).read_text(), Loader=yaml.BaseLoader)
        assert "workflow_call" in called["on"]
        assert call["permissions"].get("contents") != "write"
    publisher = yaml.safe_load((workflows / "tests_publish_dashboard.yml").read_text())
    assert (
        "github.event.workflow_run.event == 'workflow_run'"
        in publisher["jobs"]["publish"]["if"]
    )
    assert (
        "github.event.workflow_run.path == '.github/workflows/tests_results.yml'"
        in publisher["jobs"]["publish"]["if"]
    )


@pytest.mark.parametrize("beta", ["false", "true"])
def test_native_beta_smoke_pairs_are_preview_only(tmp_path, beta):
    env = dict(
        os.environ,
        IS_PR="false",
        PERFORMANCE_ENABLED="false",
        GITHUB_OUTPUT=str(tmp_path / "outputs"),
        WOKWI_BETA_SMOKE=beta,
    )
    subprocess.run(
        ["bash", ROOT / ".github/scripts/tests_matrix.sh"],
        env=env,
        cwd=tmp_path,
        check=True,
    )
    matrix = json.loads((tmp_path / "info/test_matrix.json").read_text())
    assert "esp32s31" not in matrix["hw_targets"]
    assert not ({"esp32c2", "esp32c61"} & set(matrix["wokwi_targets"]))
    s31_builds = [pair for pair in matrix["build_matrix"] if pair["chip"] == "esp32s31"]
    c5_builds = [pair for pair in matrix["build_matrix"] if pair["chip"] == "esp32c5"]
    assert all(not pair["sketches"] for pair in c5_builds)  # Shared with hardware.
    if beta == "true":
        assert matrix["wokwi_sketches"] == {
            "esp32c5": ["hello_world", "i2c_master"],
            "esp32s31": ["hello_world", "gpio", "i2c_master", "sdcard", "spi"],
        }
        assert s31_builds == [
            {
                "chip": "esp32s31",
                "type": "validation",
                "sketches": ",".join(matrix["wokwi_sketches"]["esp32s31"]),
            }
        ]
    else:
        assert not s31_builds and not matrix["wokwi_sketches"]
        assert not {"esp32c5", "esp32s31"} & set(matrix["wokwi_targets"])
