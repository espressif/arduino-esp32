"""Regression tests for tests_run.sh and tests_build.sh CLI flags and pytest selection.

Both scripts run in a temporary copy of the repository layout with stubbed
pytest (and sketch_utils.sh or tests_build.sh where a real build would start),
so no hardware or toolchain is needed.
"""

import json
import os
from pathlib import Path
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[3]
SCRIPTS = ROOT / ".github/scripts"
SUITE = "hil_sample"
TARGET = "esp32c5"

PYTEST_STUB = r"""#!/usr/bin/env python3
import json, os, sys
with open(os.path.join(os.environ["HOME"], "calls.jsonl"), "a") as fh:
    fh.write(json.dumps(sys.argv[1:]) + "\n")
sys.exit(int(os.environ.get("PYTEST_STUB_RC", "0")))
"""

ARG_LOGGER_STUB = r"""#!/usr/bin/env bash
printf '%s\0' "$@" >> "$STUB_CALLS"
printf '\0' >> "$STUB_CALLS"
"""


def write_exec(path, content):
    path.write_text(content)
    path.chmod(0o755)


def link_scripts(tmp_path, stubs=None):
    """Link the real scripts, replacing the named ones with stubs."""
    scripts = tmp_path / ".github/scripts"
    scripts.parent.mkdir(exist_ok=True)
    if not stubs:
        scripts.symlink_to(SCRIPTS, target_is_directory=True)
        return scripts
    scripts.mkdir()
    for src in SCRIPTS.iterdir():
        if src.name not in stubs:
            (scripts / src.name).symlink_to(src)
    for name, content in stubs.items():
        write_exec(scripts / name, content)
    return scripts


def make_build(build):
    build.mkdir(parents=True)
    (build / "sdkconfig").write_text(f'CONFIG_IDF_TARGET="{TARGET}"\n')


class Sandbox:
    def __init__(self, tmp_path, stubs=None):
        self.root = tmp_path
        self.scripts = link_scripts(tmp_path, stubs)
        self.suite = tmp_path / "tests/validation" / SUITE
        self.suite.mkdir(parents=True)
        (self.suite / f"{SUITE}.ino").touch()
        self.bin = tmp_path / "bin"
        self.bin.mkdir()
        write_exec(self.bin / "pytest", PYTEST_STUB)

    def add_tests(self, *names):
        for name in names:
            (self.suite / name).touch()

    def add_single_build(self):
        build = self.root / ".arduino/tests" / TARGET / SUITE / "build.tmp"
        make_build(build)
        (build / f"{SUITE}.ino.merged.bin").write_bytes(b"test")

    def add_multi_build(self):
        (self.suite / "ci.yml").write_text("multi_device:\n  device0: server\n  device1: client\n")
        for sketch in ("server", "client"):
            build = self.root / ".arduino/tests" / TARGET / SUITE / sketch / "build.tmp"
            make_build(build)
            (build / f"{sketch}.ino.merged.bin").write_bytes(b"test")
        for port in ("port1", "port2"):
            (self.root / port).touch()

    def env(self, multi=False, keep_home=False, **extra):
        env = dict(os.environ, PATH=f"{self.bin}:{os.environ['PATH']}", STUB_CALLS=str(self.root / "stub_calls"))
        # tests_build.sh installs the core under $HOME, so build runs keep the real HOME.
        if not keep_home:
            env["HOME"] = str(self.root)
        for var in ("ESPPORT", "ESPPORT1", "ESPPORT2", "ARDUINO_TEST_BINARIES_ROOT", "WIFI_SSID", "WIFI_PASSWORD"):
            env.pop(var, None)
        if multi:
            env["ESPPORT1"] = str(self.root / "port1")
            env["ESPPORT2"] = str(self.root / "port2")
        env.update(extra)
        return env

    def run(self, script, *args, multi=False, **extra):
        keep_home = script == "tests_build.sh"
        return subprocess.run(
            ["bash", str(self.scripts / script), *args],
            cwd=self.root,
            env=self.env(multi, keep_home, **extra),
            text=True,
            capture_output=True,
        )

    def run_suite(self, *args, multi=False, no_retry=True, **extra):
        retry = ["--no-retry"] if no_retry else []
        return self.run("tests_run.sh", "-s", SUITE, "-t", TARGET, *retry, *args, multi=multi, **extra)

    def pytest_calls(self):
        calls = self.root / "calls.jsonl"
        if not calls.exists():
            return []
        return [json.loads(line) for line in calls.read_text().splitlines()]

    def stub_calls(self):
        calls = self.root / "stub_calls"
        if not calls.exists():
            return []
        chunks = calls.read_bytes().decode().split("\0\0")
        return [chunk.lstrip("\0").split("\0") for chunk in chunks if chunk.strip("\0")]


def selection(call):
    """Return the pytest targets and forwarded arguments of one pytest call."""
    start = call.index("-s") + 1
    end = min(call.index(opt) for opt in ("--build-dir", "--count") if opt in call)
    return [Path(arg).name if "/" in arg and "::" not in arg else arg for arg in call[start:end]]


def suite_paths(call):
    start = call.index("-s") + 1
    end = min(call.index(opt) for opt in ("--build-dir", "--count") if opt in call)
    return call[start:end]


@pytest.fixture
def single(tmp_path):
    box = Sandbox(tmp_path)
    box.add_single_build()
    return box


@pytest.fixture
def multi(tmp_path):
    box = Sandbox(tmp_path)
    box.add_multi_build()
    return box


# 1. Selection


@pytest.mark.parametrize("fixture", ["single", "multi"])
def test_discovers_test_files_in_sorted_order(fixture, request):
    box = request.getfixturevalue(fixture)
    box.add_tests("test_b.py", "test_a.py", "helper.py")
    proc = box.run_suite(multi=fixture == "multi")
    assert proc.returncode == 0, proc.stdout + proc.stderr
    calls = box.pytest_calls()
    assert len(calls) == 1
    targets = suite_paths(calls[0])
    assert [Path(t).name for t in targets] == ["test_a.py", "test_b.py"]
    assert all(Path(t).parent == box.suite for t in targets)
    if fixture == "multi":
        assert calls[0][calls[0].index("--count") + 1] == "2"


def suite_names(targets):
    """Strip the suite directory from targets that were resolved against it."""
    names = []
    for target in targets:
        path, sep, node = target.partition("::")
        if "/" in path and Path(path).parent.name == SUITE:
            path = Path(path).name
        names.append(path + sep + node)
    return names


@pytest.mark.parametrize("fixture", ["single", "multi"])
@pytest.mark.parametrize(
    ("args", "expected"),
    [
        (["--test-file", "test_b.py"], ["test_b.py"]),
        (["--test-file", "test_b.py::test_one"], ["test_b.py::test_one"]),
        (["--test-file", "test_b.py", "--test-file", "test_a.py::test_two"], ["test_b.py", "test_a.py::test_two"]),
    ],
)
def test_test_file_replaces_discovered_files(fixture, request, args, expected):
    box = request.getfixturevalue(fixture)
    box.add_tests("test_a.py", "test_b.py")
    proc = box.run_suite(*args, multi=fixture == "multi")
    assert proc.returncode == 0, proc.stdout + proc.stderr
    calls = box.pytest_calls()
    assert len(calls) == 1
    targets = suite_paths(calls[0])
    assert suite_names(targets) == expected
    assert all(Path(t.split("::")[0]).parent == box.suite for t in targets)


@pytest.mark.parametrize(
    "target",
    ["tests/validation/other/test_other.py", "tests/validation/other/test_other.py::test_one"],
)
def test_test_file_with_slash_is_passed_through(single, target):
    single.add_tests("test_a.py", "test_b.py")
    proc = single.run_suite("--test-file", target)
    assert proc.returncode == 0, proc.stdout + proc.stderr
    assert suite_paths(single.pytest_calls()[0]) == [target]


def test_test_file_combines_with_pytest_args(single):
    single.add_tests("test_a.py", "test_b.py")
    proc = single.run_suite("--test-file", "test_b.py", "--pytest-args", "-k", "one", "--tb=short")
    assert proc.returncode == 0, proc.stdout + proc.stderr
    calls = single.pytest_calls()
    assert len(calls) == 1
    selected = selection(calls[0])
    assert selected[1:] == ["-k", "one", "--tb=short"]
    assert suite_names(selected[:1]) == ["test_b.py"]


# 2. Selection errors


def test_suite_without_test_files_fails(single):
    proc = single.run_suite()
    assert proc.returncode == 1
    assert "ERROR: No test_*.py files found" in proc.stdout
    assert single.pytest_calls() == []


@pytest.mark.parametrize("args", [["--test-file"], ["--test-file", ""]])
def test_test_file_requires_a_value(single, args):
    single.add_tests("test_a.py")
    proc = single.run_suite(*args)
    assert proc.returncode == 1
    assert "ERROR: --test-file requires" in proc.stdout
    assert single.pytest_calls() == []


# 3. Forwarding pytest arguments


@pytest.mark.parametrize(
    "forwarded",
    [
        ["-k", "one"],
        ["-m", "slow"],
        ["--ignore", "test_other.py"],
        ["--deselect", "test_a.py::test_skip"],
        ["--junit-xml", "out.xml"],
        ["--override-ini", "log_cli=true"],
        ["-o", "cache_dir=c.py"],
        ["-p", "no:cacheprovider"],
        ["-W", "ignore::DeprecationWarning"],
        ["--tb=short"],
        ["-k", "test_a.py", "-m", "slow", "--ignore", "x.py", "--deselect", "test_b.py::test_y", "-x"],
    ],
)
def test_pytest_args_are_forwarded_verbatim_after_discovered_files(single, forwarded):
    single.add_tests("test_b.py", "test_a.py", "test_other.py")
    proc = single.run_suite("--pytest-args", *forwarded)
    assert proc.returncode == 0, proc.stdout + proc.stderr
    calls = single.pytest_calls()
    assert len(calls) == 1
    assert selection(calls[0]) == ["test_a.py", "test_b.py", "test_other.py", *forwarded]


def test_pytest_args_are_forwarded_verbatim_for_multi_device(multi):
    multi.add_tests("test_b.py", "test_a.py")
    proc = multi.run_suite("--pytest-args", "--deselect", "test_a.py::test_skip", multi=True)
    assert proc.returncode == 0, proc.stdout + proc.stderr
    calls = multi.pytest_calls()
    assert len(calls) == 1
    assert selection(calls[0]) == ["test_a.py", "test_b.py", "--deselect", "test_a.py::test_skip"]


def test_pytest_args_keep_test_file_like_values(single):
    single.add_tests("test_a.py", "test_b.py")
    # Values that look like test files are pytest arguments, never targets.
    proc = single.run_suite("--test-file", "test_a.py", "--pytest-args", "--basetemp", "tmp.py", "test_b.py")
    assert proc.returncode == 0, proc.stdout + proc.stderr
    selected = selection(single.pytest_calls()[0])
    assert suite_names(selected[:1]) == ["test_a.py"]
    assert selected[1:] == ["--basetemp", "tmp.py", "test_b.py"]


@pytest.mark.parametrize(
    "args",
    [
        ["-k", "one"],
        ["-m", "slow"],
        ["--pytest-arg", "-x"],
        ["--", "--tb=short"],
    ],
)
def test_removed_pytest_forwarding_flags_are_rejected(single, args):
    single.add_tests("test_a.py")
    proc = single.run_suite(*args)
    assert proc.returncode != 0, proc.stdout + proc.stderr
    assert single.pytest_calls() == []


# 3b. --build combined with --pytest-args


@pytest.fixture
def build_stub_box(tmp_path):
    box = Sandbox(tmp_path, stubs={"tests_build.sh": ARG_LOGGER_STUB})
    box.add_single_build()
    box.add_tests("test_a.py", "test_b.py")
    return box


def test_build_stops_collecting_at_pytest_args(build_stub_box):
    proc = build_stub_box.run_suite("--build", "-d", "verbose", "--pytest-args", "-k", "one", "--ignore", "x.py")
    assert proc.returncode == 0, proc.stdout + proc.stderr
    calls = build_stub_box.stub_calls()
    assert len(calls) == 1
    assert calls[0][-2:] == ["-d", "verbose"]
    assert "--pytest-args" not in calls[0]
    assert "-k" not in calls[0]
    assert selection(build_stub_box.pytest_calls()[0]) == ["test_a.py", "test_b.py", "-k", "one", "--ignore", "x.py"]


def test_build_without_pytest_args_forwards_all_remaining_args(build_stub_box):
    proc = build_stub_box.run_suite("--build", "-d", "verbose", "-fa", "DebugLevel=none")
    assert proc.returncode == 0, proc.stdout + proc.stderr
    calls = build_stub_box.stub_calls()
    assert len(calls) == 1
    assert calls[0][-4:] == ["-d", "verbose", "-fa", "DebugLevel=none"]
    assert selection(build_stub_box.pytest_calls()[0]) == ["test_a.py", "test_b.py"]


# 4. Retries


def test_pytest_exit_5_is_not_retried(single):
    single.add_tests("test_a.py")
    proc = single.run_suite(no_retry=False, PYTEST_STUB_RC="5")
    assert proc.returncode == 5
    assert "Not retrying" in proc.stdout
    assert len(single.pytest_calls()) == 1


def test_pytest_failure_is_retried_once(single):
    single.add_tests("test_a.py")
    proc = single.run_suite(no_retry=False, PYTEST_STUB_RC="1")
    assert proc.returncode == 1
    assert len(single.pytest_calls()) == 2


# 5. Chunk flags

SCRIPTS_UNDER_TEST = ["tests_run.sh", "tests_build.sh"]


@pytest.mark.parametrize("script", SCRIPTS_UNDER_TEST)
@pytest.mark.parametrize(
    "args",
    [
        ["--chunk-index"],
        ["--chunk-max"],
        ["--chunk-index", "x"],
        ["--chunk-max", "two"],
    ],
)
def test_chunk_option_requires_a_number(tmp_path, script, args):
    box = Sandbox(tmp_path)
    proc = box.run(script, "--chunk", "--type", "validation", "-t", TARGET, *args)
    assert proc.returncode == 1
    assert f"ERROR: {args[0]} requires a number" in proc.stdout


@pytest.mark.parametrize(
    ("script", "flag"),
    [
        ("tests_run.sh", "-c"),
        ("tests_run.sh", "-i"),
        ("tests_build.sh", "-c"),
        ("tests_build.sh", "-i"),
        ("tests_build.sh", "-m"),
    ],
)
def test_removed_chunk_flags_are_rejected(tmp_path, script, flag):
    box = Sandbox(tmp_path)
    proc = box.run(script, flag, "1")
    assert proc.returncode == 1
    assert f"ERROR: {flag} was removed, use --chunk, --chunk-index <n> and --chunk-max <n>" in proc.stdout


def test_run_accepts_chunk_flags(single):
    single.add_tests("test_a.py")
    proc = single.run(
        "tests_run.sh",
        "--chunk",
        "--type",
        "validation",
        "-t",
        TARGET,
        "--chunk-index",
        "0",
        "--chunk-max",
        "1",
        "--no-retry",
    )
    assert proc.returncode == 0, proc.stdout + proc.stderr
    assert "was removed" not in proc.stdout
    assert len(single.pytest_calls()) == 1


def test_run_marker_option_is_forwarded_to_pytest(single):
    single.add_tests("test_a.py")
    proc = single.run_suite("--pytest-args", "-m", "smoke")
    assert proc.returncode == 0, proc.stdout + proc.stderr
    assert selection(single.pytest_calls()[0]) == ["test_a.py", "-m", "smoke"]


@pytest.fixture
def build_box(tmp_path):
    box = Sandbox(tmp_path, stubs={"sketch_utils.sh": ARG_LOGGER_STUB})
    (box.suite.parent / SUITE).mkdir(exist_ok=True)
    return box


def test_build_forwards_chunk_slice_to_sketch_utils(build_box):
    proc = build_box.run(
        "tests_build.sh",
        "--chunk",
        "--type",
        "validation",
        "-t",
        TARGET,
        "--chunk-index",
        "1",
        "--chunk-max",
        "3",
    )
    assert proc.returncode == 0, proc.stdout + proc.stderr
    chunk_calls = [call for call in build_box.stub_calls() if call and call[0] == "chunk_build"]
    assert len(chunk_calls) == 1
    call = chunk_calls[0]
    assert call[call.index("-i") + 1] == "1"
    assert call[call.index("-m") + 1] == "3"


def test_build_chunk_defaults_to_single_chunk(build_box):
    proc = build_box.run("tests_build.sh", "--chunk", "--type", "validation", "-t", TARGET)
    assert proc.returncode == 0, proc.stdout + proc.stderr
    chunk_calls = [call for call in build_box.stub_calls() if call and call[0] == "chunk_build"]
    assert len(chunk_calls) == 1
    call = chunk_calls[0]
    assert call[call.index("-i") + 1] == "0"
    assert call[call.index("-m") + 1] == "1"


# 6. Long CLI flags


@pytest.mark.parametrize(
    ("args", "message"),
    [
        (["--type"], "ERROR: --type requires a test type"),
        (["--wifi-ssid"], "ERROR: --wifi-ssid requires an SSID"),
        (["--wifi-password"], "ERROR: --wifi-password requires a password"),
    ],
)
def test_run_long_flags_require_a_value(single, args, message):
    proc = single.run_suite(*args)
    assert proc.returncode == 1
    assert message in proc.stdout


def test_run_long_flags_select_type_and_pass_wifi(single):
    single.add_tests("test_a.py")
    proc = single.run(
        "tests_run.sh",
        "-s",
        SUITE,
        "-t",
        TARGET,
        "--no-retry",
        "--type",
        "validation",
        "--wifi-ssid",
        "Wokwi-GUEST",
        "--wifi-password",
        "",
    )
    assert proc.returncode == 0, proc.stdout + proc.stderr
    call = single.pytest_calls()[0]
    assert call[call.index("--wifi-ssid") + 1] == "Wokwi-GUEST"
    # An empty password is accepted but not forwarded, the same as an unset one.
    assert "--wifi-password" not in call


def test_run_build_forwards_type_to_tests_build(tmp_path):
    box = Sandbox(tmp_path, stubs={"tests_build.sh": ARG_LOGGER_STUB})
    box.add_single_build()
    box.add_tests("test_a.py")
    proc = box.run_suite("--type", "validation", "--build")
    assert proc.returncode == 0, proc.stdout + proc.stderr
    calls = box.stub_calls()
    assert len(calls) == 1
    assert calls[0][calls[0].index("--type") + 1] == "validation"


def test_build_type_selects_test_folder(build_box):
    proc = build_box.run("tests_build.sh", "--chunk", "--type", "validation", "-t", TARGET)
    assert proc.returncode == 0, proc.stdout + proc.stderr
    chunk_calls = [call for call in build_box.stub_calls() if call and call[0] == "chunk_build"]
    assert Path(chunk_calls[0][chunk_calls[0].index("-p") + 1]).name == "validation"


def test_build_type_requires_a_value(tmp_path):
    box = Sandbox(tmp_path)
    proc = box.run("tests_build.sh", "--type")
    assert proc.returncode == 1
    assert "ERROR: --type requires a test type" in proc.stdout


def test_build_clean_removes_generated_files(tmp_path):
    box = Sandbox(tmp_path)
    cache = box.suite / "__pycache__"
    cache.mkdir()
    (box.suite / "result.xml").write_text("<testsuite/>")
    proc = box.run("tests_build.sh", "--clean")
    assert proc.returncode == 0, proc.stdout + proc.stderr
    assert not cache.exists()
    assert not (box.suite / "result.xml").exists()


@pytest.mark.parametrize(
    ("script", "flag"),
    [
        ("tests_run.sh", "-type"),
        ("tests_run.sh", "-wifi-ssid"),
        ("tests_run.sh", "-wifi-password"),
        ("tests_build.sh", "-type"),
        ("tests_build.sh", "-clean"),
    ],
)
def test_removed_single_dash_long_flags_are_rejected(tmp_path, script, flag):
    box = Sandbox(tmp_path)
    proc = box.run(script, flag, "validation")
    assert proc.returncode == 1
    assert f"ERROR: {flag} was removed, use -{flag}" in proc.stdout
