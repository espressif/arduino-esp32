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
from generate_missing_junits import required_runs  # noqa: E402
from gitlab_api import GitLabAPI, GitLabError  # noqa: E402
from runtime_test_config import (  # noqa: E402
    MISSING_HW_RUNNER_PAIRS,
    discover_tests,
    platform_allowed,
    runner_tags,
)


@pytest.mark.parametrize("preceding", [30, 101])
@pytest.mark.parametrize("isolated_binaries", [False, True])
def test_github_artifact_lookup(tmp_path, preceding, isolated_binaries):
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
    env.pop("ARTIFACT_DEST", None)
    dest = tmp_path / (".arduino/tests/esp32c3" if not isolated_binaries else "job/hw-test-binaries/esp32c3")
    if isolated_binaries:
        env["ARTIFACT_DEST"] = str(dest)
    subprocess.run(
        ["bash", ROOT / ".gitlab/scripts/get_artifacts.sh"], env=env, check=True
    )
    assert (dest / "gpio/build.tmp/sdkconfig").is_file()


def test_s31_hil_excludes_wifi_router_but_keeps_softap():
    groups = discover_groups(["esp32s31", "esp32c6"], ["validation"], None, set(), True)
    assert ("esp32s31", "validation", ("esp32s31", "wifi_router")) not in groups
    assert groups[("esp32c6", "validation", ("esp32c6", "wifi_router"))]
    assert {"tests/validation/webserver", "tests/validation/wifi_ap"} <= set(
        groups[("esp32s31", "validation", ("esp32s31", "two_duts"))]
    )


@pytest.mark.parametrize("bin_live", [True, False])
def test_build_info_artifact_lookup_verifies_binaries_without_downloading_them(
    tmp_path, bin_live
):
    with ZipFile(tmp_path / "meta.zip", "w") as archive:
        archive.writestr("sdkconfig.base", 'CONFIG_IDF_TARGET="esp32c3"\n')
        archive.writestr("firmware-sha", "a" * 40 + "\n")
        archive.writestr("gpio/build.tmp/sdkconfig", 'CONFIG_IDF_TARGET="esp32c3"\n')
    (tmp_path / "curl").write_text(
        f"""#!{sys.executable}
import json, shutil, sys
args = sys.argv[1:]
if '--get' in args:
    if 'name=test-bin-esp32c3-validation' in args:
        records = [dict(id=10, name='test-bin-esp32c3-validation', expired={not bin_live})]
    elif 'name=test-build-info-esp32c3-validation' in args:
        records = [dict(id=20, name='test-build-info-esp32c3-validation', expired=False)]
    else:
        raise AssertionError(f'Unexpected artifact query: {{args}}')
    print(json.dumps(dict(artifacts=records)))
else:
    assert args[-1].endswith('/artifacts/20/zip'), f'Should download metadata only: {{args}}'
    shutil.copyfile({str(tmp_path / 'meta.zip')!r}, args[args.index('--output')+1])
"""
    )
    (tmp_path / "curl").chmod(0o755)
    dest = tmp_path / "meta-dest"
    env = dict(
        os.environ,
        HOME=str(tmp_path),
        PATH=f"{tmp_path}:{os.environ['PATH']}",
        TEST_CHIP="esp32c3",
        TEST_TYPE="validation",
        ARTIFACT_PREFIX="test-build-info",
        ARTIFACT_DEST=str(dest),
        GITHUB_DOWNLOAD_PAT="test",
        GITHUB_REPOSITORY="espressif/arduino-esp32",
        GITHUB_FIRMWARE_SHA="a" * 40,
        BINARIES_RUN_ID="1",
    )
    proc = subprocess.run(
        ["bash", ROOT / ".gitlab/scripts/get_artifacts.sh"],
        env=env,
        capture_output=True,
        text=True,
    )
    if bin_live:
        assert proc.returncode == 0, proc.stderr
        assert (dest / "gpio/build.tmp/sdkconfig").is_file()
    else:
        assert proc.returncode != 0
        assert "test-bin-esp32c3-validation" in proc.stderr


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


def test_gitlab_orchestration_jobs_use_brno_runners_and_build_metadata():
    import yaml

    parent = yaml.safe_load(
        (ROOT / ".gitlab/workflows/hardware_tests_dynamic.yml").read_text()
    )
    for job_name in ("generate-hw-tests", "collect-hw-results"):
        assert set(parent[job_name].get("tags", [])) >= {
            "brno",
            "internet",
            "build_brno",
        }
    assert 'ARTIFACT_PREFIX="test-build-info"' in "\n".join(
        parent["generate-hw-tests"]["script"]
    )

    # Provenance contract: the build must check out the commit it records as
    # `firmware-sha`, otherwise every artifact looks mismatched. A PR's default
    # checkout is the merge ref, whose `rev-parse HEAD` would never equal the
    # run's head_sha, so the checkout ref has to be the PR head explicitly.
    build_yml = (ROOT / ".github/workflows/tests_build.yml").read_text()
    assert (
        "FIRMWARE_SHA: ${{ github.event.pull_request.head.sha || github.sha }}"
        in build_yml
    )
    assert "ref: ${{ env.FIRMWARE_SHA }}" in build_yml

    templates = yaml.safe_load(
        (ROOT / ".gitlab/workflows/hw_test_template.yml").read_text()
    )
    fetch_tpl = templates["hw-fetch-template"]
    assert fetch_tpl["stage"] == "fetch"
    assert set(fetch_tpl["tags"]) >= {"brno", "internet", "build_brno"}
    assert "*.elf" in "\n".join(fetch_tpl["script"])
    tools_tpl = templates["hw-fetch-tools-template"]
    assert tools_tpl["stage"] == "fetch"
    assert set(tools_tpl["tags"]) >= {"brno", "internet", "build_brno"}
    tools_script = "\n".join(tools_tpl["script"])
    for yq_bin in ("yq_linux_amd64", "yq_linux_arm64", "yq_linux_arm"):
        assert yq_bin in tools_script
    assert "fetch_hw_python.sh hw-tools/python" in tools_script
    test_before = "\n".join(templates["hw-test-template"]["before_script"])
    assert "FETCHED_BINARIES_DIR" in test_before
    assert "FETCHED_TOOLS_DIR" in test_before
    assert 'install --no-index' in test_before
    assert '--find-links "$FETCHED_TOOLS_DIR/python" -r tests/requirements.txt' in test_before
    assert "GITHUB_FIRMWARE_SHA" in test_before
    assert "install-arduino-ide.sh" not in (
        ROOT / ".github/scripts/tests_run.sh"
    ).read_text()


def test_install_dependencies_prefetched_tools_skips_apt_and_wget(tmp_path):
    fake_bin = tmp_path / "bin"
    fake_bin.mkdir()
    for forbidden in ("apt-get", "wget", "pip3", "python3"):
        tool = fake_bin / forbidden
        tool.write_text(
            f"#!/usr/bin/env bash\necho '{forbidden} must not run' >&2\nexit 99\n"
        )
        tool.chmod(0o755)
    uname = fake_bin / "uname"
    uname.write_text("#!/usr/bin/env bash\necho armv7l\n")
    uname.chmod(0o755)

    tools_dir = tmp_path / "hw-tools"
    tools_dir.mkdir()
    prefetched_yq = tools_dir / "yq_linux_arm"
    prefetched_yq.write_text(
        "#!/usr/bin/env bash\necho 'yq (https://github.com/mikefarah/yq/) version v4.48.1'\n"
    )
    prefetched_yq.chmod(0o755)

    installed_yq = tmp_path / "installed-yq"
    env = dict(
        os.environ,
        PATH=f"{fake_bin}:{os.environ['PATH']}",
        YQ_INSTALL_PATH=str(installed_yq),
    )
    subprocess.run(
        [
            "bash",
            ROOT / ".gitlab/scripts/install_dependencies.sh",
            "--prefetched-tools",
            str(tools_dir),
        ],
        env=env,
        check=True,
    )
    assert installed_yq.is_file()

    # Missing binary for another arch fails closed.
    uname.write_text("#!/usr/bin/env bash\necho aarch64\n")
    proc = subprocess.run(
        [
            "bash",
            ROOT / ".gitlab/scripts/install_dependencies.sh",
            "--prefetched-tools",
            str(tools_dir),
        ],
        env=env,
        capture_output=True,
        text=True,
    )
    assert proc.returncode != 0
    assert "yq_linux_arm64" in proc.stderr


@pytest.mark.parametrize(
    ("config", "port"),
    [
        ({"ESPPORT": "/dev/explicit", "ESPPORT1": "/dev/first"}, "/dev/explicit"),
        ({"ESPPORT1": "/dev/first"}, "/dev/first"),
        ({}, "/dev/ttyUSB0"),
    ],
)
@pytest.mark.parametrize("erase_rc", [0, 7])
@pytest.mark.parametrize("isolated_binaries", [False, True])
def test_hardware_erase_and_monitor_share_a_port(tmp_path, config, port, erase_rc, isolated_binaries):
    scripts = tmp_path / ".github/scripts"
    scripts.parent.mkdir()
    scripts.symlink_to(ROOT / ".github/scripts", target_is_directory=True)
    test_dir = tmp_path / "tests/validation/hil_sample"
    test_dir.mkdir(parents=True)
    (test_dir / "hil_sample.ino").touch()
    (test_dir / "test_hil_sample.py").touch()
    binaries_root = tmp_path / ("job/hw-test-binaries" if isolated_binaries else ".arduino/tests")
    build = binaries_root / "esp32c5/hil_sample/build.tmp"
    build.mkdir(parents=True)
    (build / "sdkconfig").write_text('CONFIG_IDF_TARGET="esp32c5"\n')
    (build / "hil_sample.ino.merged.bin").write_bytes(b"test")
    fake_bin = tmp_path / "bin"
    fake_bin.mkdir()
    for cmd, body in {
        "yq": "echo 'mikefarah/yq'",
        "esptool": f'printf "erase %s\\n" "$*" >>"$HOME/calls"; exit {erase_rc}',
        "pytest": 'printf "pytest %s\\n" "$*" >>"$HOME/calls"',
    }.items():
        stub = fake_bin / cmd
        stub.write_text(f"#!/usr/bin/env bash\n{body}\n")
        stub.chmod(0o755)

    env = dict(os.environ, HOME=str(tmp_path), PATH=f"{fake_bin}:{os.environ['PATH']}")
    for var in ("ESPPORT", "ESPPORT1", "ESPPORT2", "ARDUINO_TEST_BINARIES_ROOT"):
        env.pop(var, None)
    if isolated_binaries:
        env["ARDUINO_TEST_BINARIES_ROOT"] = str(binaries_root)
    env.update(config)
    proc = subprocess.run(
        ["bash", scripts / "tests_run.sh", "-s", "hil_sample", "-t", "esp32c5", "-e", "--no-retry"],
        cwd=tmp_path,
        env=env,
    )
    assert proc.returncode == erase_rc
    calls = (tmp_path / "calls").read_text().splitlines()
    assert calls[0] == f"erase -c esp32c5 -p {port} erase-flash"
    if erase_rc:
        assert len(calls) == 1
    else:
        assert len(calls) == 2
        assert f"--port {port} " in calls[1]
        assert f"--build-dir {build} " in calls[1]


def test_hardware_rejects_two_aliases_for_the_same_device(tmp_path):
    scripts = tmp_path / ".github/scripts"
    scripts.parent.mkdir()
    scripts.symlink_to(ROOT / ".github/scripts", target_is_directory=True)
    test_dir = tmp_path / "tests/validation/hil_sample"
    test_dir.mkdir(parents=True)
    (test_dir / "ci.yml").write_text("multi_device: {device0: first, device1: second}\n")
    port = tmp_path / "port"
    port.touch()
    alias = tmp_path / "port-alias"
    alias.symlink_to(port)
    yq = tmp_path / "yq"
    yq.write_text(
        """#!/usr/bin/env bash
case "$1" in
    --version) echo mikefarah/yq ;;
    eval) case "$2" in
        '.multi_device') echo '{}' ;;
        '.multi_device | keys | .[]') printf 'device0\\ndevice1\\n' ;;
        *) echo null ;;
    esac ;;
esac
"""
    )
    yq.chmod(0o755)
    proc = subprocess.run(
        ["bash", scripts / "tests_run.sh", "-s", "hil_sample", "-t", "esp32c5", "-e"],
        cwd=tmp_path,
        env=dict(
            os.environ,
            HOME=str(tmp_path),
            PATH=f"{tmp_path}:{os.environ['PATH']}",
            ESPPORT1=str(port),
            ESPPORT2=str(alias),
        ),
        text=True,
        capture_output=True,
    )
    assert proc.returncode == 1
    assert "must refer to different devices" in proc.stdout


def test_plan_jobs_stages_brno_fetch_jobs_per_chip_and_type():
    import yaml

    templates = yaml.safe_load(
        (ROOT / ".gitlab/workflows/hw_test_template.yml").read_text()
    )
    groups = {
        ("esp32c3", "validation", ("esp32c3", "generic")): ["tests/validation/gpio"],
        ("esp32c3", "validation", ("esp32c3", "wifi")): ["tests/validation/wifi"],
        ("esp32c3", "performance", ("esp32c3", "generic")): ["tests/performance/pi"],
    }
    runners = [{"esp32c3", "generic"}, {"esp32c3", "wifi"}]
    jobs, plan = plan_jobs(
        groups,
        runners,
        templates["hw-test-template"],
        fetch_template=templates["hw-fetch-template"],
        tools_template=templates["hw-fetch-tools-template"],
    )
    assert jobs["stages"] == ["fetch", "test"]
    assert set(jobs) == {
        "stages",
        "fetch-tools",
        "fetch-esp32c3-validation",
        "fetch-esp32c3-performance",
        "hw-esp32c3-validation-generic",
        "hw-esp32c3-validation-wifi",
        "hw-esp32c3-performance-generic",
    }
    assert jobs["fetch-esp32c3-validation"]["variables"]["TEST_CHIP"] == "esp32c3"
    assert jobs["fetch-esp32c3-validation"]["variables"]["TEST_TYPE"] == "validation"
    for hw_name in ("hw-esp32c3-validation-generic", "hw-esp32c3-validation-wifi"):
        assert jobs[hw_name]["needs"] == [
            {"job": "fetch-esp32c3-validation", "artifacts": True},
            {"job": "fetch-tools", "artifacts": True},
        ]
        assert (
            jobs[hw_name]["variables"]["FETCHED_BINARIES_DIR"]
            == "hw-binaries/esp32c3/validation"
        )
        assert jobs[hw_name]["variables"]["FETCHED_TOOLS_DIR"] == "hw-tools"
    assert jobs["hw-esp32c3-performance-generic"]["needs"] == [
        {"job": "fetch-esp32c3-performance", "artifacts": True},
        {"job": "fetch-tools", "artifacts": True},
    ]
    assert all(group["state"] == "scheduled" for group in plan)

    empty_jobs, empty_plan = plan_jobs(
        groups,
        [],
        templates["hw-test-template"],
        fetch_template=templates["hw-fetch-template"],
        tools_template=templates["hw-fetch-tools-template"],
    )
    assert empty_jobs["stages"] == ["test"]
    assert set(empty_jobs) == {"stages", "no-op"}
    assert set(empty_jobs["no-op"]["tags"]) >= {"brno", "internet", "build_brno"}
    assert all(group["state"] == "no_runner" for group in empty_plan)


@pytest.mark.parametrize(
    "fetch_statuses, expect_fetch_error",
    [
        (["failed", "success"], False),
        (["failed", "failed"], True),
    ],
)
def test_collect_handles_fetch_stage_jobs(tmp_path, fetch_statuses, expect_fetch_error):
    class API:
        def pages(self, path, **params):
            if path.endswith("bridges"):
                return [{"name": "trigger-hw-tests", "downstream_pipeline": {"id": 3}}]
            jobs = [
                {
                    "id": 50,
                    "name": "fetch-tools",
                    "status": "success",
                    "artifacts_file": {"filename": "hw-tools.zip"},
                }
            ]
            jobs.extend(
                {
                    "id": jid,
                    "name": "fetch-esp32c3-validation",
                    "status": status,
                    "artifacts_file": {"filename": "hw-binaries.zip"}
                    if status == "success"
                    else None,
                }
                for jid, status in enumerate(fetch_statuses, start=1)
            )
            jobs.append(
                {
                    "id": 99,
                    "name": "hw-esp32c3-validation-generic",
                    "status": "skipped" if expect_fetch_error else "success",
                    "artifacts_file": None
                    if expect_fetch_error
                    else {"filename": "artifact.zip"},
                }
            )
            return iter(jobs)

        def get(self, path, archive):
            assert path.endswith("/99/artifacts")
            with ZipFile(archive, "w") as zip_file:
                zip_file.writestr("tests/validation/gpio/esp32c3/gpio.xml", "<ok/>")

    group = {
        "job": "hw-esp32c3-validation-generic",
        "state": "scheduled",
        "chip": "esp32c3",
        "type": "validation",
        "tests": ["tests/validation/gpio"],
    }
    summary = {"attempts": [], "errors": []}
    collect(API(), 1, 2, {"groups": [group]}, tmp_path / "hw-attempts", summary)
    assert [a["job"] for a in summary["attempts"]] == ["hw-esp32c3-validation-generic"]
    if expect_fetch_error:
        assert any(
            "Fetch job fetch-esp32c3-validation failed" in err
            for err in summary["errors"]
        )
        assert not summary["attempts"][0]["collected"]
    else:
        assert summary["errors"] == []
        assert summary["attempts"][0]["collected"]


def test_local_le_audio_host_is_excluded_from_ci(tmp_path):
    env = dict(
        os.environ,
        GITHUB_OUTPUT=str(tmp_path / "github-output"),
        IS_PR="false",
        PERFORMANCE_ENABLED="false",
        WOKWI_BETA_SMOKE="false",
    )
    subprocess.run(
        ["bash", ROOT / ".github/scripts/tests_matrix.sh"],
        cwd=tmp_path,
        env=env,
        check=True,
    )
    matrix = json.loads((tmp_path / "info/test_matrix.json").read_text())
    bench_sketch = "ble_audio_host/ble_audio_host.ino"
    assert (ROOT / "tests/local" / bench_sketch).is_file()
    build_types = {pair["type"] for pair in matrix["build_matrix"]}
    assert build_types
    assert not any(
        (ROOT / "tests" / kind / bench_sketch).is_file() for kind in build_types
    )

    chips = ["esp32s31", "esp32h4"]
    groups = discover_groups(chips, matrix["hw_types"], tmp_path, set(), True)
    assert not any(
        Path(test).name == "ble_audio_host"
        for tests in groups.values()
        for test in tests
    )
    for platform in ("hw", "wokwi", "qemu"):
        matrix[f"{platform}_tests_enabled"] = True
        matrix[f"{platform}_targets"] = chips
    assert not any(
        run["sketch"] == "ble_audio_host"
        for run in required_runs(ROOT / "tests", tmp_path, matrix, "sha")
    )


@pytest.mark.parametrize(
    "chip, fixture_tags, wrong_tags",
    [
        ("esp32", {"eth_ip101"}, {"eth_lan8720"}),
        ("esp32p4", {"eth_ip101", "eco_default"}, {"eth_ip101", "esp32p4_rev1"}),
        ("esp32s31", {"eth_yt8531"}, {"eth_ip101"}),
    ],
)
def test_ethernet_selects_existing_compatible_fixture(
    tmp_path, chip, fixture_tags, wrong_tags
):
    groups = {
        key: tests
        for key, tests in discover_groups(
            [chip], ["validation"], tmp_path, set(), True
        ).items()
        if "tests/validation/ethernet" in tests
    }
    job_tags = {chip, *fixture_tags}
    jobs, plan = plan_jobs(groups, [job_tags], {"variables": {}})
    [group] = plan
    assert set(jobs[group["job"]]["tags"]) == job_tags
    assert group["state"] == "scheduled"
    _, plan = plan_jobs(groups, [{chip, *wrong_tags}], {"variables": {}})
    assert plan[0]["state"] == "no_runner"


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
def test_native_beta_matrix_limits_c5_and_keeps_s31_hil_enabled(tmp_path, beta):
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
    assert "esp32s31" in matrix["hw_targets"]
    assert not ({"esp32c2", "esp32c61"} & set(matrix["wokwi_targets"]))
    s31_builds = [pair for pair in matrix["build_matrix"] if pair["chip"] == "esp32s31"]
    assert {pair["type"]: pair["sketches"] for pair in s31_builds} == {
        "validation": "",
        "performance": "",
    }
    c5_builds = [pair for pair in matrix["build_matrix"] if pair["chip"] == "esp32c5"]
    assert all(not pair["sketches"] for pair in c5_builds)  # Shared with hardware.
    assert "esp32c5" in matrix["wokwi_targets"]
    if beta == "true":
        assert "esp32s31" in matrix["wokwi_targets"]
        assert matrix["wokwi_sketches"] == {
            "esp32c5": ["hello_world"],
            "esp32s31": ["hello_world", "gpio", "i2c_master", "sdcard", "spi"],
        }
    else:
        assert matrix["wokwi_sketches"] == {"esp32c5": ["hello_world"]}
        assert "esp32s31" not in matrix["wokwi_targets"]


def test_tests_build_requires_completion_marker_before_reusing_binaries():
    build_yml = (ROOT / ".github/workflows/tests_build.yml").read_text()
    assert '-f "$binary_dir/build-complete"' in build_yml
    assert "if: success() && steps.check-build.outputs.enabled == 'true'" in build_yml
    assert "~/.arduino/tests/${{ inputs.chip }}/build-complete" in build_yml


def test_discover_groups_judges_requires_on_built_fqbn_sdkconfig(tmp_path):
    pair = tmp_path / "esp32/validation"
    pair.mkdir(parents=True)
    # wifi has 2 FQBNs on esp32 (PSRAM=enabled and PSRAM=disabled), and psram
    # requires CONFIG_SPIRAM=y. Build psram with CONFIG_SPIRAM=n on its single
    # config so discover_groups drops it, while wifi keeps PSRAM=enabled.
    (pair / "sdkconfig.base").write_text(
        'CONFIG_IDF_TARGET="esp32"\nCONFIG_SOC_WIFI_SUPPORTED=y\nCONFIG_SPIRAM=y\n'
    )
    psram_build = pair / "psram/build.tmp"
    psram_build.mkdir(parents=True)
    (psram_build / "sdkconfig").write_text('CONFIG_IDF_TARGET="esp32"\nCONFIG_SPIRAM=n\n')

    for idx, wifi_cfg in enumerate(
        ("CONFIG_SOC_WIFI_SUPPORTED=n\n", "CONFIG_SOC_WIFI_SUPPORTED=y\n")
    ):
        wifi_build = pair / f"wifi/build{idx}.tmp"
        wifi_build.mkdir(parents=True)
        (wifi_build / "sdkconfig").write_text(wifi_cfg + 'CONFIG_IDF_TARGET="esp32"\n')

    groups = discover_groups(["esp32"], ["validation"], tmp_path, set(), False)
    assert "tests/validation/psram" not in groups.get(("esp32", "validation", ("esp32", "psram")), [])
    assert "tests/validation/wifi" in groups[("esp32", "validation", ("esp32", "wifi_router"))]


def test_tests_run_skips_ineligible_fqbn_without_running_pytest(tmp_path):
    scripts = tmp_path / ".github/scripts"
    scripts.parent.mkdir()
    scripts.symlink_to(ROOT / ".github/scripts", target_is_directory=True)
    test_dir = tmp_path / "tests/validation/hil_sample"
    test_dir.mkdir(parents=True)
    (test_dir / "hil_sample.ino").touch()
    (test_dir / "test_hil_sample.py").touch()
    (test_dir / "ci.yml").write_text(
        'requires: ["CONFIG_SPIRAM=y"]\nfqbn:\n  esp32c3:\n    - "PSRAM=disabled"\n    - "PSRAM=opi"\n'
    )
    binaries_root = tmp_path / ".arduino/tests"
    for idx, spiram in enumerate(("CONFIG_SPIRAM=n\n", "CONFIG_SPIRAM=y\n")):
        build = binaries_root / f"esp32c3/hil_sample/build{idx}.tmp"
        build.mkdir(parents=True)
        (build / "sdkconfig").write_text(spiram + 'CONFIG_IDF_TARGET="esp32c3"\n')
        (build / "hil_sample.ino.merged.bin").write_bytes(b"test")

    fake_bin = tmp_path / "bin"
    fake_bin.mkdir()
    (fake_bin / "yq").write_text(
        """#!/usr/bin/env python3
import sys, yaml
from pathlib import Path
args = sys.argv[1:]
if args == ["--version"]:
    print("mikefarah/yq")
    sys.exit(0)
expr, path = args[1], Path(args[2])
data = yaml.safe_load(path.read_text()) or {}
if expr == ".fqbn.esp32c3 | length":
    print(len(data.get("fqbn", {}).get("esp32c3", [])))
elif expr.startswith(".fqbn.esp32c3 | sort | .["):
    idx = int(expr.split(".[")[1].rstrip("]"))
    print(sorted(data["fqbn"]["esp32c3"])[idx])
elif expr == ".requires[]":
    for item in data.get("requires", []):
        print(item)
else:
    print("null")
"""
    )
    (fake_bin / "yq").chmod(0o755)
    (fake_bin / "pytest").write_text(
        '#!/usr/bin/env bash\nprintf "pytest %s\\n" "$*" >>"$HOME/calls"\n'
    )
    (fake_bin / "pytest").chmod(0o755)

    env = dict(os.environ, HOME=str(tmp_path), PATH=f"{fake_bin}:{os.environ['PATH']}")
    env.pop("ARDUINO_TEST_BINARIES_ROOT", None)
    proc = subprocess.run(
        ["bash", scripts / "tests_run.sh", "-s", "hil_sample", "-t", "esp32c3", "--no-retry"],
        cwd=tmp_path,
        env=env,
        capture_output=True,
        text=True,
        check=True,
    )
    assert "Skipping hil_sample configuration 0: requirements not met" in proc.stdout
    calls = (tmp_path / "calls").read_text().splitlines()
    assert len(calls) == 1
    assert "build1.tmp" in calls[0]


# Hardware capabilities that are definitively absent on each SoC so `ci_testing`
# can evaluate `requires` / `requires_any` before checking `MISSING_HW_RUNNER_PAIRS`
# without downloaded `sdkconfig.base` files. Any unknown Kconfig defaults to
# potentially satisfied so missing-runner checks fail safe.
KNOWN_UNSUPPORTED_CONFIGS = {
    "esp32h2": {
        "CONFIG_SOC_WIFI_SUPPORTED=y",
        "CONFIG_ESP_HOSTED_ENABLED=y",
        "CONFIG_BT_CLASSIC_ENABLED=y",
        "CONFIG_BT_SPP_ENABLED=y",
    },
    "esp32p4": {
        "CONFIG_SOC_WIFI_SUPPORTED=y",
        "CONFIG_SOC_BLE_SUPPORTED=y",
        "CONFIG_BT_CLASSIC_ENABLED=y",
        "CONFIG_BT_SPP_ENABLED=y",
        "CONFIG_SOC_IEEE802154_SUPPORTED=y",
        "CONFIG_OPENTHREAD_ENABLED=y",
        "CONFIG_ZB_ENABLED=y",
    },
    "esp32s31": {
        "CONFIG_SOC_WIFI_SUPPORTED=y",
        "CONFIG_BT_CLASSIC_ENABLED=y",
        "CONFIG_BT_SPP_ENABLED=y",
    },
}


def _could_meet_requires(config, chip):
    unsupported = KNOWN_UNSUPPORTED_CONFIGS.get(chip, set())
    required = [req.strip() for req in config.get("requires", []) if req.strip()]
    if any(req in unsupported for req in required):
        return False
    alternatives = [
        req.strip() for req in config.get("requires_any", []) if req.strip()
    ]
    if alternatives and all(req in unsupported for req in alternatives):
        return False
    return True


def test_missing_hw_runner_pairs_are_not_used():
    violations = [
        (test_type, sketch, chip, tag)
        for test_type in ("validation", "performance")
        for sketch, config in discover_tests(ROOT / "tests", test_type)
        for chip, tag in MISSING_HW_RUNNER_PAIRS
        if config.get("targets", {}).get(chip) is not False
        and platform_allowed(config, "hardware", chip)
        and _could_meet_requires(config, chip)
        and tag in runner_tags(config, chip)
    ]
    assert not violations, (
        "Tests enable hardware (chip, tag) pairs with no lab runner: "
        f"{violations}"
    )


def test_missing_hw_runner_pairs_preserve_ineligible_runs(tmp_path):
    tests, builds = tmp_path / "tests", tmp_path / "builds"
    folder = tests / "validation/native_only"
    folder.mkdir(parents=True)
    (folder / "native_only.ino").touch()
    (folder / "ci.yml").write_text(
        "tags:\n  - two_duts\nrequires:\n  - CONFIG_SOC_BLE_SUPPORTED=y\n"
    )
    build = builds / "test-build-info-esp32p4-validation"
    build.mkdir(parents=True)
    (build / "firmware-sha").write_text("a" * 40)
    (build / "sdkconfig.base").write_text("CONFIG_SOC_BLE_SUPPORTED=n\n")
    matrix = {
        "event": "pull_request",
        "firmware_sha": "a" * 40,
        "harness_sha": "a" * 40,
        "run_id": "1",
        "conclusion": "success",
        "hw_tests_enabled": True,
        "hw_targets": ["esp32p4"],
        "hw_types": ["validation"],
    }
    runs = list(required_runs(tests, builds, matrix, "a" * 40))
    assert len(runs) == 1
    assert runs[0]["ineligible"] is True


def test_missing_hw_runner_pairs_are_excluded(tmp_path, monkeypatch):
    import runtime_test_config

    sample_pairs = {("esp32c3", "wifi_router")}
    monkeypatch.setattr(runtime_test_config, "MISSING_HW_RUNNER_PAIRS", sample_pairs)

    chips = sorted({chip for chip, _ in sample_pairs})
    groups = discover_groups(chips, ["validation", "performance"], None, set(), True)
    for chip, tag in sample_pairs:
        assert not any(
            group_chip == chip and tag in tags
            for group_chip, _type, tags in groups
        )

    matrix = {
        "event": "pull_request",
        "firmware_sha": "a" * 40,
        "harness_sha": "a" * 40,
        "run_id": "1",
        "conclusion": "success",
        "hw_tests_enabled": True,
        "hw_targets": chips,
        "hw_types": ["validation"],
    }
    runs = list(required_runs(ROOT / "tests", tmp_path, matrix, "a" * 40))
    for chip, tag in sample_pairs:
        assert not any(
            run["chip"] == chip and tag in run["tags"] for run in runs
        )
