"""Unit tests for the flash-once and selector logic in tests/conftest.py.

Each test builds a small project in tmp_path with a copy of the real
tests/conftest.py and runs it in an inner pytest session through pytester. A
minimal fake embedded plugin (fake_embedded.py, loaded with -p fake_embedded)
stands in for pytest-embedded. It provides count, app_path, build_dir and dut,
records every flash, write and match, and feeds serial output from a script.
FakeDut.expect() delivers scripted chunks one at a time and tries the pattern
after each chunk, like pexpect, so a regex that is not anchored to the end of
the line can match a line that is still incomplete.

Run with:
    PYTEST_DISABLE_PLUGIN_AUTOLOAD=1 python -m pytest .github/scripts/ci_testing/test_selector_conftest.py
"""

import importlib.util
import json
import os
import shutil
import xml.etree.ElementTree as ET
from pathlib import Path
from types import SimpleNamespace

import pytest

pytest_plugins = ["pytester"]

REPO_ROOT = Path(__file__).resolve().parents[3]
CONFTEST = REPO_ROOT / "tests" / "conftest.py"

FAKE_EMBEDDED = r'''"""Minimal stand-in for pytest-embedded used by test_selector_conftest.py.

Provides the fixtures that tests/conftest.py relies on (count, app_path,
build_dir, dut) and a FakeDut whose serial output comes from a JSON script.
Events (flashes, writes, matches) are appended to the JSON lines file named by
FAKE_DUT_EVENTS so the outer test can check them.
"""

import json
import os
import re

import pytest


class FakeTimeout(Exception):
    """Raised by FakeDut.expect() when the scripted output never matches."""


def _events_path():
    return os.environ["FAKE_DUT_EVENTS"]


def _log(event):
    with open(_events_path(), "a", encoding="utf-8") as f:
        f.write(json.dumps(event) + "\n")


def _load_script():
    path = os.environ.get("FAKE_DUT_SCRIPT")
    if path and os.path.isfile(path):
        with open(path, encoding="utf-8") as f:
            return json.load(f)
    return {}


def _text(value):
    return value.decode("utf-8", errors="replace") if isinstance(value, bytes) else str(value)


class FakeDut:
    """One fake DUT. Chunks are delivered one by one, and each expect() searches after every chunk."""

    def __init__(self, index, count, test_name, spec, suite):
        self.index = index
        self.test_name = test_name
        self.spec = spec
        self.logfile = spec.get("logfile")
        self.buffer = ""
        self.chunks = []
        self.case = None
        boot = spec.get("boot")
        if boot is None:
            if count == 2:
                role = f"{suite}_{'server' if index == 0 else 'client'}"
            else:
                role = "dut"
            boot = [f"BOOT_READY role={role} target=esp32s3 stack=nimble addr=aa:bb:cc:dd:ee:0{index} caps=\r\n"]
        self.chunks.extend(boot)

    def _record(self, kind, **fields):
        _log({"event": kind, "test": self.test_name, "dut": self.index, **fields})

    def write(self, data):
        text = _text(data)
        self._record("write", data=text)
        parts = text.split(" ", 1)
        cmd = parts[0].strip()
        arg = parts[1].strip() if len(parts) > 1 else ""
        if cmd == "NAME":
            self.chunks.append(self.spec.get("name_reply", f"OK NAME {arg}") + "\r\n")
        elif cmd == "RESET":
            self.chunks.append(self.spec.get("reset_reply", "OK RESET") + "\r\n")
        elif cmd == "RUN":
            self.case = arg
            if self.index not in self.spec.get("begin_timeout", []):
                self.chunks.append(f"BEGIN {arg}\r\n")
        elif cmd == "CASE_DONE":
            outcome = self.spec.get("result", "PASS")
            self.chunks.append(f"RESULT {self.case} {outcome}\r\n")

    def _search(self, pattern, exact):
        if exact:
            needle = _text(pattern)
            pos = self.buffer.find(needle)
            if pos < 0:
                return None
            return needle, pos + len(needle)
        regex = pattern if hasattr(pattern, "search") else re.compile(_text(pattern))
        match = regex.search(self.buffer)
        if match is None:
            return None
        return match, match.end()

    def _expect(self, pattern, exact):
        while True:
            found = self._search(pattern, exact)
            if found is not None:
                result, end = found
                matched = self.buffer[:end]
                self.buffer = self.buffer[end:]
                self._record("match", pattern=_text(getattr(pattern, "pattern", pattern)), matched=matched)
                return result
            if not self.chunks:
                self._record("timeout", pattern=_text(getattr(pattern, "pattern", pattern)), buffer=self.buffer)
                raise FakeTimeout(f"timeout waiting for {pattern!r}, buffer={self.buffer!r}")
            self.buffer += self.chunks.pop(0)

    def expect(self, pattern, timeout=None):
        if "RESULT" in _text(getattr(pattern, "pattern", pattern)):
            _log({"event": "result_timeout", "test": self.test_name, "timeout": timeout})
        return self._expect(pattern, exact=False)

    def expect_exact(self, pattern, timeout=None):
        self._expect(pattern, exact=True)
        return None


def pytest_configure(config):
    config.addinivalue_line("markers", "fake_build_dir(path): build_dir returned for this test")
    config.addinivalue_line("markers", "fake_app_path(path): app_path returned for this test")


def pytest_addoption(parser):
    parser.addoption("--count", type=int, default=1)
    parser.addoption("--skip-autoflash", default=None)
    parser.addoption("--app-path", default="app_a")
    parser.addoption("--build-dir", default="build_a")


@pytest.fixture(autouse=True)
def count(request):
    # Like pytest-embedded, the count fixture only applies the option and returns None.
    return None


@pytest.fixture
def app_path(request):
    marker = request.node.get_closest_marker("fake_app_path")
    return marker.args[0] if marker else request.config.getoption("--app-path")


@pytest.fixture
def build_dir(request):
    marker = request.node.get_closest_marker("fake_build_dir")
    return marker.args[0] if marker else request.config.getoption("--build-dir")


@pytest.fixture
def dut(request, skip_autoflash, app_path, build_dir):
    count = request.config.getoption("--count")
    test_name = request.node.name
    script = _load_script().get(test_name, {})
    specs = script.get("duts", {})
    suite = request.path.parent.name
    if count == 1:
        skips = [skip_autoflash]
    else:
        skips = list(skip_autoflash) if isinstance(skip_autoflash, (tuple, list)) else [skip_autoflash] * count
    duts = []
    for index in range(count):
        spec = dict(specs.get(str(index), {}))
        if "logfile" in spec:
            spec["logfile"] = os.path.join(str(request.path.parent), spec["logfile"])
        duts.append(FakeDut(index, count, test_name, spec, suite))
        if skips[index] is not True:
            _log({"event": "flash", "test": test_name, "dut": index, "suite": suite})
    if script.get("setup_error"):
        _log({"event": "setup_error", "test": test_name})
        raise RuntimeError(f"fake dut setup failed for {test_name}")
    _log({"event": "dut_created", "test": test_name})
    return duts[0] if count == 1 else tuple(duts)
'''


class InnerRun:
    """Result of one inner pytest session."""

    def __init__(self, result, events, junit):
        self.result = result
        self.events = events
        self.junit = junit
        self.output = result.stdout.str() + result.stderr.str()

    def flashes(self, test=None):
        return [e for e in self.events if e["event"] == "flash" and (test is None or e["test"] == test)]

    def writes(self, test=None, dut=None):
        return [
            e["data"]
            for e in self.events
            if e["event"] == "write" and (test is None or e["test"] == test) and (dut is None or e["dut"] == dut)
        ]

    def matches(self, test=None):
        return [e for e in self.events if e["event"] == "match" and (test is None or e["test"] == test)]

    def properties(self, test):
        """JUnit properties recorded for the test named test, as {name: value}."""
        for case in self.junit.iter("testcase"):
            if case.get("name") == test:
                return {p.get("name"): p.get("value") for p in case.iter("property")}
        raise AssertionError(f"no junit testcase named {test}\n{self.output}")

    def case_status(self, test):
        """Element tag (failure, error, skipped) of the junit testcase, or None when it passed."""
        for case in self.junit.iter("testcase"):
            if case.get("name") == test:
                for tag in ("failure", "error", "skipped"):
                    if case.find(tag) is not None:
                        return tag
                return None
        raise AssertionError(f"no junit testcase named {test}\n{self.output}")


@pytest.fixture
def project(pytester, monkeypatch):
    """Inner project root with tests/conftest.py copied from the repository."""
    root = pytester.path
    (root / "tests").mkdir()
    shutil.copy(CONFTEST, root / "tests" / "conftest.py")
    (root / "fake_embedded.py").write_text(FAKE_EMBEDDED, encoding="utf-8")
    monkeypatch.delenv("CI_JOB_ID", raising=False)
    return root


def add_suite(project, suite, files, script=None, logs=None):
    """Create tests/validation/<suite>/ with the given test files, fake script and logfiles."""
    suite_dir = project / "tests" / "validation" / suite
    suite_dir.mkdir(parents=True, exist_ok=True)
    for name, source in files.items():
        (suite_dir / name).write_text(source, encoding="utf-8")
    for name, text in (logs or {}).items():
        (suite_dir / name).write_text(text, encoding="utf-8")
    if script:
        script_path = project / "fake_script.json"
        existing = json.loads(script_path.read_text(encoding="utf-8")) if script_path.exists() else {}
        existing.update(script)
        script_path.write_text(json.dumps(existing), encoding="utf-8")
    return suite_dir


def run_inner(pytester, project, *args, count=1, env=None, extra=()):
    events_path = project / "fake_events.jsonl"
    if events_path.exists():
        events_path.unlink()
    junit_path = project / "inner_junit.xml"
    if junit_path.exists():
        junit_path.unlink()
    run_env = {
        "FAKE_DUT_EVENTS": str(events_path),
        "FAKE_DUT_SCRIPT": str(project / "fake_script.json"),
        "PYTEST_DISABLE_PLUGIN_AUTOLOAD": "1",
    }
    run_env.update(env or {})
    with pytest.MonkeyPatch.context() as mp:
        for key, value in run_env.items():
            mp.setenv(key, value)
        # The inner rootdir is the tmp project, so add it to sys.path for "-p fake_embedded".
        mp.syspath_prepend(str(project))
        result = pytester.runpytest_inprocess(
            "-p",
            "fake_embedded",
            "-c",
            os.devnull,
            "--rootdir",
            str(project),
            f"--junitxml={junit_path}",
            "-o",
            "junit_family=xunit1",
            "-p",
            "no:cacheprovider",
            "--count",
            str(count),
            "-v",
            *extra,
            *args,
        )
    events = []
    if events_path.exists():
        events = [json.loads(line) for line in events_path.read_text(encoding="utf-8").splitlines() if line]
    junit = ET.parse(junit_path).getroot() if junit_path.exists() else ET.Element("empty")
    return InnerRun(result, events, junit)


def suite_path(suite, name=""):
    return os.path.join("tests", "validation", suite, name)


ONE_DUT_SELECTOR = """
def test_alpha(selector_dut):
    pass


def test_beta(selector_dut):
    pass
"""


# ---------------------------------------------------------------------------
# Flash-once
# ---------------------------------------------------------------------------


def test_01_one_dut_flash_once_across_split_files(pytester, project):
    add_suite(project, "ota", {"test_ota_a.py": ONE_DUT_SELECTOR, "test_ota_b.py": ONE_DUT_SELECTOR})
    run = run_inner(pytester, project, suite_path("ota"))
    run.result.assert_outcomes(passed=4)
    flashes = run.flashes()
    assert len(flashes) == 1, run.events
    assert flashes[0]["test"] == "test_alpha"


def test_02_two_dut_flash_once_webserver(pytester, project):
    source = """
def test_alpha(server, client):
    pass


def test_beta(server, client):
    pass
"""
    add_suite(project, "webserver", {"test_ws_a.py": source, "test_ws_b.py": source})
    run = run_inner(pytester, project, suite_path("webserver"), count=2)
    run.result.assert_outcomes(passed=4)
    flashes = run.flashes()
    assert sorted(e["dut"] for e in flashes) == [0, 1], run.events
    assert {e["test"] for e in flashes} == {"test_alpha"}


def test_03_plain_single_dut_isolation_and_flash_once_opt_in(pytester, project):
    plain = """
def test_plain_one(dut):
    pass


def test_plain_two(dut):
    pass
"""
    add_suite(project, "hello_world", {"test_plain.py": plain})
    run = run_inner(pytester, project, suite_path("hello_world"))
    run.result.assert_outcomes(passed=2)
    assert len(run.flashes()) == 2, run.events

    opt_in = """
import pytest


@pytest.mark.flash_once
def test_opt_one(dut):
    pass


@pytest.mark.flash_once
def test_opt_two(dut):
    pass
"""
    add_suite(project, "gpio", {"test_opt.py": opt_in})
    run = run_inner(pytester, project, suite_path("gpio"))
    run.result.assert_outcomes(passed=2)
    assert [e["test"] for e in run.flashes()] == ["test_opt_one"], run.events


def test_04_skip_autoflash_y_skips_every_flash(pytester, project):
    add_suite(project, "ota", {"test_ota_a.py": ONE_DUT_SELECTOR})
    run = run_inner(pytester, project, suite_path("ota"), extra=("--skip-autoflash", "y"))
    run.result.assert_outcomes(passed=2)
    assert run.flashes() == [], run.events


def test_05_always_flash_forces_one_flash_and_next_test_stays_cached(pytester, project):
    source = """
import pytest


def test_one(selector_dut):
    pass


@pytest.mark.always_flash
def test_two(selector_dut):
    pass


def test_three(selector_dut):
    pass


@pytest.mark.flash_once
@pytest.mark.always_flash
def test_four(dut):
    pass


def test_five(selector_dut):
    pass
"""
    add_suite(project, "ota", {"test_ota_a.py": source})
    run = run_inner(pytester, project, suite_path("ota"))
    run.result.assert_outcomes(passed=5)
    # always_flash wins over flash_once on test_four, and test_five sees the same binary still cached.
    assert [e["test"] for e in run.flashes()] == ["test_one", "test_two", "test_four"], run.events


def test_06_separate_flash_tracking_per_suite_build_dir_and_app_path(pytester, project):
    add_suite(project, "ota", {"test_ota_a.py": ONE_DUT_SELECTOR})
    add_suite(project, "signed_ota", {"test_signed_a.py": ONE_DUT_SELECTOR})
    run = run_inner(pytester, project, suite_path("ota"), suite_path("signed_ota"))
    run.result.assert_outcomes(passed=4)
    # Each suite flashes once for its own first test.
    assert [(e["suite"], e["test"]) for e in run.flashes()] == [("ota", "test_alpha"), ("signed_ota", "test_alpha")], (
        run.events
    )

    # A different build_dir or app_path inside one suite is a different binary and flashes once on its own.
    source = """
import pytest


def test_one(selector_dut):
    pass


def test_two(selector_dut):
    pass


@pytest.mark.fake_build_dir("build_b")
def test_three(selector_dut):
    pass


@pytest.mark.fake_build_dir("build_b")
def test_four(selector_dut):
    pass


@pytest.mark.fake_app_path("app_b")
def test_five(selector_dut):
    pass


@pytest.mark.fake_app_path("app_b")
def test_six(selector_dut):
    pass
"""
    add_suite(project, "timer", {"test_timer.py": source})
    run = run_inner(pytester, project, suite_path("timer"))
    run.result.assert_outcomes(passed=6)
    assert [e["test"] for e in run.flashes()] == ["test_one", "test_three", "test_five"], run.events


def test_07_failed_first_flash_is_not_cached(pytester, project):
    add_suite(project, "ota", {"test_ota_a.py": ONE_DUT_SELECTOR}, script={"test_alpha": {"setup_error": True}})
    run = run_inner(pytester, project, suite_path("ota"))
    run.result.assert_outcomes(errors=1, passed=1)
    assert [e["test"] for e in run.flashes()] == ["test_alpha", "test_beta"], run.events


def test_08_host_only_test_never_creates_dut_and_keeps_flash_state(pytester, project):
    source = """
def test_one(selector_dut):
    pass


def test_host_only():
    pass


def test_two(selector_dut):
    pass
"""
    add_suite(project, "ota", {"test_ota_a.py": source})
    run = run_inner(pytester, project, suite_path("ota"))
    run.result.assert_outcomes(passed=3)
    assert [e["test"] for e in run.flashes()] == ["test_one"], run.events
    assert "test_host_only" not in {e["test"] for e in run.events}


# ---------------------------------------------------------------------------
# Selector protocol
# ---------------------------------------------------------------------------


def test_09_one_dut_selector_protocol_order(pytester, project):
    add_suite(project, "ota", {"test_ota_a.py": "def test_alpha(selector_dut):\n    selector_dut.write('BODY\\n')\n"})
    run = run_inner(pytester, project, suite_path("ota"))
    run.result.assert_outcomes(passed=1)
    assert run.writes() == ["RESET\n", "RUN alpha\n", "BODY\n", "CASE_DONE\n"]
    matched = [e["matched"] for e in run.matches()]
    assert matched[0].startswith("BOOT_READY")
    assert "OK RESET" in matched[1]
    assert "BEGIN alpha" in matched[2]
    assert "RESULT alpha PASS" in matched[3]
    assert run.properties("test_alpha") == {"alpha": "PASS"}


def test_10_two_dut_selector_sends_name_to_both(pytester, project):
    source = "def test_alpha(server, client):\n    pass\n"
    add_suite(project, "webserver", {"test_ws_a.py": source})
    run = run_inner(pytester, project, suite_path("webserver"), count=2, env={"CI_JOB_ID": "4242"})
    run.result.assert_outcomes(passed=1)
    for index in (0, 1):
        assert run.writes(dut=index) == ["NAME WS_4242\n", "RESET\n", "RUN alpha\n", "CASE_DONE\n"]

    run = run_inner(pytester, project, suite_path("webserver"), count=2)
    run.result.assert_outcomes(passed=1)
    for index in (0, 1):
        writes = run.writes(dut=index)
        assert writes[0].startswith("NAME WS_") and len(writes[0]) == len("NAME WS_xxxx\n"), writes
        assert writes[1:] == ["RESET\n", "RUN alpha\n", "CASE_DONE\n"]


def test_11_firmware_fail_fails_in_call_phase(pytester, project):
    add_suite(
        project,
        "webserver",
        {"test_ws_a.py": "def test_alpha(server, client):\n    pass\n"},
        script={"test_alpha": {"duts": {"1": {"result": "FAIL bad reply"}}}},
    )
    run = run_inner(pytester, project, suite_path("webserver"), count=2)
    run.result.assert_outcomes(failed=1)
    assert run.case_status("test_alpha") == "failure"
    assert "client: bad reply" in run.output
    assert run.properties("test_alpha") == {"alpha": "FAIL: client: bad reply"}


def test_12_body_failure_still_sends_case_done(pytester, project):
    source = "def test_alpha(selector_dut):\n    raise AssertionError('body broke')\n"
    add_suite(project, "ota", {"test_ota_a.py": source})
    run = run_inner(pytester, project, suite_path("ota"))
    run.result.assert_outcomes(failed=1)
    assert "body broke" in run.output
    assert run.writes() == ["RESET\n", "RUN alpha\n", "CASE_DONE\n"]
    assert not any("RESULT" in e["matched"] for e in run.matches())
    assert run.properties("test_alpha") == {}

    add_suite(
        project, "ble", {"test_ble_a.py": "def test_gamma(server, client):\n    raise AssertionError('ble broke')\n"}
    )
    run = run_inner(pytester, project, suite_path("ble"), count=2)
    run.result.assert_outcomes(failed=1)
    assert run.properties("test_gamma") == {"gamma": "FAIL: ble broke"}
    for index in (0, 1):
        assert run.writes(dut=index)[-1] == "CASE_DONE\n"


def test_13_allowed_skip_is_skipped_and_recorded(pytester, project):
    firmware_skip = "def test_alpha(selector_dut):\n    pass\n"
    add_suite(
        project,
        "ota",
        {"test_ota_a.py": firmware_skip},
        script={"test_alpha": {"duts": {"0": {"result": "SKIP no ipv6"}}}},
    )
    run = run_inner(pytester, project, suite_path("ota"))
    run.result.assert_outcomes(skipped=1)
    assert run.properties("test_alpha") == {"alpha": "SKIP: dut: no ipv6"}

    body_skip = """
import pytest


@pytest.mark.case(skip_reason="feature not built")
def test_beta(selector_dut, case):
    case.skipped = True
"""
    add_suite(project, "signed_ota", {"test_signed_a.py": body_skip})
    run = run_inner(pytester, project, suite_path("signed_ota"))
    run.result.assert_outcomes(skipped=1)
    assert run.properties("test_beta") == {"beta": "SKIP: feature not built"}


def _ble_audio_boot(server_caps, client_caps):
    return {
        "test_alpha": {
            "duts": {
                "0": {
                    "boot": [
                        f"BOOT_READY role=ble_audio_server target=esp32s3 stack=nimble addr=aa:bb:cc:dd:ee:00 caps={server_caps}\r\n"
                    ]
                },
                "1": {
                    "boot": [
                        f"BOOT_READY role=ble_audio_client target=esp32s3 stack=nimble addr=aa:bb:cc:dd:ee:01 caps={client_caps}\r\n"
                    ]
                },
            }
        }
    }


BLE_AUDIO_SKIP = "def test_alpha(server, client, case):\n    case.skipped = True\n"


def test_14_ble_audio_forbidden_skip_on_audio_required(pytester, project):
    add_suite(
        project,
        "ble_audio",
        {"test_ba_a.py": BLE_AUDIO_SKIP},
        script=_ble_audio_boot("audio_required=1", "audio_required=1"),
    )
    run = run_inner(pytester, project, suite_path("ble_audio"), count=2)
    run.result.assert_outcomes(failed=1)
    assert "skip-green is forbidden" in run.output

    add_suite(
        project,
        "ble_audio",
        {"test_ba_a.py": BLE_AUDIO_SKIP},
        script=_ble_audio_boot("audio_required=0", "audio_required=0"),
    )
    run = run_inner(pytester, project, suite_path("ble_audio"), count=2)
    run.result.assert_outcomes(skipped=1)


def test_15_non_selector_tests_get_no_selector_commands(pytester, project):
    add_suite(project, "esp_now", {"test_esp_now.py": "def test_alpha(dut):\n    pass\n"})
    run = run_inner(pytester, project, suite_path("esp_now"), count=2)
    run.result.assert_outcomes(passed=1)
    assert run.writes() == []

    add_suite(project, "hello_world", {"test_plain.py": "def test_plain(dut):\n    pass\n"})
    run = run_inner(pytester, project, suite_path("hello_world"))
    run.result.assert_outcomes(passed=1)
    assert run.writes() == []
    assert run.matches() == []


# ---------------------------------------------------------------------------
# Guardrails and edge cases
# ---------------------------------------------------------------------------


def test_16_multi_dut_non_selector_suite_flashes_once(pytester, project):
    source = "def test_alpha(dut):\n    pass\n\n\ndef test_beta(dut):\n    pass\n"
    add_suite(project, "esp_now", {"test_esp_now.py": source})
    run = run_inner(pytester, project, suite_path("esp_now"), count=2)
    run.result.assert_outcomes(passed=2)
    flashes = run.flashes()
    assert sorted(e["dut"] for e in flashes) == [0, 1], run.events
    assert {e["test"] for e in flashes} == {"test_alpha"}


def test_17_wrong_count_raises_usage_error(pytester, project):
    add_suite(project, "ota", {"test_ota_a.py": "def test_alpha(selector_dut):\n    pass\n"})
    # A UsageError raised inside fixture setup is reported as a setup error.
    run = run_inner(pytester, project, suite_path("ota"), count=2)
    run.result.assert_outcomes(errors=1)
    assert "pytest.UsageError" in run.output
    assert "selector_dut fixture needs --count 1" in run.output

    add_suite(project, "webserver", {"test_ws_a.py": "def test_alpha(server, client):\n    pass\n"})
    run = run_inner(pytester, project, suite_path("webserver"), count=1)
    run.result.assert_outcomes(errors=1)
    assert "pytest.UsageError" in run.output
    assert "server fixture needs --count 2" in run.output

    add_suite(project, "ota", {"test_ota_case.py": "def test_alpha(dut, case):\n    pass\n"})
    run = run_inner(pytester, project, suite_path("ota", "test_ota_case.py"), count=3)
    run.result.assert_outcomes(errors=1)
    assert "selector fixtures support --count 1 or --count 2, got --count 3" in run.output


def test_18_case_marker_options(pytester, project):
    source = """
import pytest


@pytest.mark.case(name="custom_case")
def test_alpha(selector_dut):
    pass


@pytest.mark.case(result_timeout=90)
def test_beta(selector_dut):
    pass
"""
    add_suite(project, "ota", {"test_ota_a.py": source})
    run = run_inner(pytester, project, suite_path("ota"))
    run.result.assert_outcomes(passed=2)
    assert "RUN custom_case\n" in run.writes("test_alpha")
    assert "RUN beta\n" in run.writes("test_beta")

    add_suite(
        project,
        "ota",
        {"test_ota_pos.py": "import pytest\n\n\n@pytest.mark.case('x')\ndef test_alpha(selector_dut):\n    pass\n"},
    )
    run = run_inner(pytester, project, suite_path("ota", "test_ota_pos.py"))
    run.result.assert_outcomes(errors=1)
    assert "accepts keyword options only" in run.output

    add_suite(
        project,
        "ota",
        {"test_ota_kw.py": "import pytest\n\n\n@pytest.mark.case(bogus=1)\ndef test_alpha(selector_dut):\n    pass\n"},
    )
    run = run_inner(pytester, project, suite_path("ota", "test_ota_kw.py"))
    run.result.assert_outcomes(errors=1)
    assert "unknown @pytest.mark.case() option(s) bogus" in run.output


def test_18b_result_timeout_is_passed_to_result_expect(pytester, project):
    # The fake does not record timeouts, so check the value through a wrapper in the inner conftest.
    source = """
import pytest


@pytest.mark.case(result_timeout=90)
def test_beta(selector_dut):
    pass
"""
    add_suite(project, "ota", {"test_ota_a.py": source})
    run = run_inner(pytester, project, suite_path("ota"))
    run.result.assert_outcomes(passed=1)
    timeouts = [e for e in run.events if e["event"] == "result_timeout"]
    assert [e["timeout"] for e in timeouts] == [90], run.events


def test_19_setup_failures(pytester, project):
    add_suite(
        project,
        "ota",
        {"test_ota_a.py": "def test_alpha(selector_dut):\n    pass\n"},
        script={"test_alpha": {"duts": {"0": {"reset_reply": "ERR RESET"}}}},
    )
    run = run_inner(pytester, project, suite_path("ota"))
    run.result.assert_outcomes(errors=1)
    assert "failed to reset (ERR RESET)" in run.output

    wrong_role = _ble_audio_boot("", "")
    wrong_role["test_alpha"]["duts"]["1"]["boot"] = [
        "BOOT_READY role=ble_audio_server target=esp32s3 stack=nimble addr=x caps=\r\n"
    ]
    add_suite(project, "ble_audio", {"test_ba_a.py": "def test_alpha(server, client):\n    pass\n"}, script=wrong_role)
    run = run_inner(pytester, project, suite_path("ble_audio"), count=2)
    run.result.assert_outcomes(errors=1)
    assert "expected BOOT_READY role=ble_audio_client, got role=ble_audio_server" in run.output

    add_suite(
        project,
        "ble_audio",
        {"test_ba_a.py": "def test_alpha(server, client):\n    pass\n"},
        script=_ble_audio_boot("audio_required=1", "audio_required=0"),
    )
    run = run_inner(pytester, project, suite_path("ble_audio"), count=2)
    run.result.assert_outcomes(errors=1)
    assert "server/client target requirements disagree" in run.output


def test_20_ble_stack_error_logs(pytester, project):
    source = "def test_alpha(server, client):\n    pass\n"
    with_log = {"test_alpha": {"duts": {"0": {"logfile": "server.log"}}}}
    add_suite(
        project,
        "ble",
        {"test_ble_a.py": source},
        script=with_log,
        logs={"server.log": "I ok\nE ble_l2cap_coc_send rc=15\n"},
    )
    run = run_inner(pytester, project, suite_path("ble"), count=2)
    run.result.assert_outcomes(failed=1)
    assert "Library-triggered BLE stack ERROR logs emitted" in run.output
    assert run.properties("test_alpha")["alpha"].startswith("FAIL: ")

    # A missing logfile is ignored.
    add_suite(
        project, "ble", {"test_ble_a.py": source}, script={"test_alpha": {"duts": {"0": {"logfile": "missing.log"}}}}
    )
    (project / "tests" / "validation" / "ble" / "server.log").unlink()
    run = run_inner(pytester, project, suite_path("ble"), count=2)
    run.result.assert_outcomes(passed=1)

    # Other suites do not check the stack logs.
    add_suite(
        project,
        "webserver",
        {"test_ws_a.py": source},
        script=with_log,
        logs={"server.log": "E ble_l2cap_coc_send rc=15\n"},
    )
    run = run_inner(pytester, project, suite_path("webserver"), count=2)
    run.result.assert_outcomes(passed=1)


def test_21_bt_classic_skip_message(pytester, project):
    add_suite(
        project,
        "bt_classic",
        {"test_bt_a.py": "def test_alpha(server, client):\n    pass\n"},
        script={"test_alpha": {"duts": {"0": {"result": "SKIP unsupported"}}}},
    )
    run = run_inner(pytester, project, suite_path("bt_classic"), count=2)
    run.result.assert_outcomes(skipped=1)
    # The verbose progress line truncates the reason, so check the JUnit skip message.
    skipped = next(c.find("skipped") for c in run.junit.iter("testcase") if c.get("name") == "test_alpha")
    assert "case alpha skipped: server: unsupported" in (skipped.get("message", "") + (skipped.text or ""))


def _load_conftest_module():
    spec = importlib.util.spec_from_file_location("repo_tests_conftest", CONFTEST)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _request(option):
    config = SimpleNamespace(getoption=lambda name, default=None: option)
    return SimpleNamespace(config=config)


def test_22_stock_skip_autoflash_parsing():
    conftest = _load_conftest_module()
    assert conftest._stock_skip_autoflash(_request("n"), 1) is False
    assert conftest._stock_skip_autoflash(_request("y"), 1) is True
    assert conftest._stock_skip_autoflash(_request(None), 1) is None
    assert conftest._stock_skip_autoflash(_request("y|n"), 2) == (True, False)
    assert conftest._stock_skip_autoflash(_request("y"), 2) == (True, True)
    with pytest.raises(ValueError):
        conftest._stock_skip_autoflash(_request("y|n|y"), 2)


# ---------------------------------------------------------------------------
# Bugfix regression tests
# ---------------------------------------------------------------------------


def test_23_returning_to_earlier_suite_reflashes(pytester, project):
    add_suite(project, "ota", {"test_ota_a.py": "def test_a_one(selector_dut):\n    pass\n"})
    add_suite(project, "signed_ota", {"test_signed_a.py": "def test_b_one(selector_dut):\n    pass\n"})
    add_suite(project, "ota", {"test_ota_b.py": "def test_a_two(selector_dut):\n    pass\n"})
    run = run_inner(
        pytester,
        project,
        suite_path("ota", "test_ota_a.py"),
        suite_path("signed_ota"),
        suite_path("ota", "test_ota_b.py"),
    )
    run.result.assert_outcomes(passed=3)
    # signed_ota overwrote the chip, so the second ota test must flash ota again.
    assert [e["test"] for e in run.flashes()] == ["test_a_one", "test_b_one", "test_a_two"], run.events


def test_23b_failed_always_flash_clears_last_key(pytester, project):
    source = """
import pytest


def test_one(selector_dut):
    pass


@pytest.mark.always_flash
def test_two(selector_dut):
    pass


def test_three(selector_dut):
    pass
"""
    add_suite(project, "ota", {"test_ota_a.py": source}, script={"test_two": {"setup_error": True}})
    run = run_inner(pytester, project, suite_path("ota"))
    run.result.assert_outcomes(passed=2, errors=1)
    # test_two started flashing and failed, so the chip state is unknown and test_three flashes again.
    assert [e["test"] for e in run.flashes()] == ["test_one", "test_two", "test_three"], run.events


def test_23c_failed_other_binary_clears_last_key(pytester, project):
    add_suite(project, "ota", {"test_ota_a.py": "def test_a_one(selector_dut):\n    pass\n"})
    add_suite(
        project,
        "signed_ota",
        {"test_signed_a.py": "def test_b_one(selector_dut):\n    pass\n"},
        script={"test_b_one": {"setup_error": True}},
    )
    add_suite(project, "ota", {"test_ota_b.py": "def test_a_two(selector_dut):\n    pass\n"})
    run = run_inner(
        pytester,
        project,
        suite_path("ota", "test_ota_a.py"),
        suite_path("signed_ota"),
        suite_path("ota", "test_ota_b.py"),
    )
    run.result.assert_outcomes(passed=2, errors=1)
    assert [e["test"] for e in run.flashes()] == ["test_a_one", "test_b_one", "test_a_two"], run.events


def test_24_chunked_boot_ready_reads_audio_required(pytester, project):
    script = _ble_audio_boot("audio_required=1", "audio_required=1")
    script["test_alpha"]["duts"]["0"]["boot"] = [
        "BOOT_READY role=ble_audio_server target=esp32s3 stack=nimble addr=aa:bb:cc:dd:ee:ff caps=",
        "audio_required=1\r\n",
    ]
    add_suite(project, "ble_audio", {"test_ba_a.py": BLE_AUDIO_SKIP}, script=script)
    run = run_inner(pytester, project, suite_path("ble_audio"), count=2)
    run.result.assert_outcomes(failed=1)
    assert "skip-green is forbidden" in run.output
    boot = [e["matched"] for e in run.matches() if "BOOT_READY" in e["matched"]]
    assert boot[0].endswith("caps=audio_required=1\r\n"), boot


def test_24b_non_role_boot_ready_waits_for_line_end(pytester, project):
    script = {
        "test_alpha": {"duts": {"0": {"boot": ["BOOT_READY role=dut target=esp32c3 stack= addr=", "aa:bb:cc\r\n"]}}}
    }
    add_suite(project, "ota", {"test_ota_a.py": "def test_alpha(selector_dut):\n    pass\n"}, script=script)
    run = run_inner(pytester, project, suite_path("ota"))
    run.result.assert_outcomes(passed=1)
    boot = [e["matched"] for e in run.matches() if "BOOT_READY" in e["matched"]]
    assert boot == ["BOOT_READY role=dut target=esp32c3 stack= addr=aa:bb:cc\r\n"], boot


def test_25_begin_timeout_on_second_dut_still_sends_case_done(pytester, project):
    add_suite(
        project,
        "webserver",
        {"test_ws_a.py": "def test_alpha(server, client):\n    pass\n"},
        script={"test_alpha": {"duts": {"1": {"begin_timeout": [1]}}}},
    )
    run = run_inner(pytester, project, suite_path("webserver"), count=2)
    run.result.assert_outcomes(failed=1)
    assert "CASE_DONE\n" in run.writes(dut=0), run.events
    assert "CASE_DONE\n" in run.writes(dut=1), run.events


def test_25b_ble_start_failure_records_junit_fail(pytester, project):
    add_suite(
        project,
        "ble",
        {"test_ble_a.py": "def test_alpha(server, client):\n    pass\n"},
        script={"test_alpha": {"duts": {"1": {"begin_timeout": [1]}}}},
    )
    run = run_inner(pytester, project, suite_path("ble"), count=2)
    run.result.assert_outcomes(failed=1)
    assert "CASE_DONE\n" in run.writes(dut=0), run.events
    prop = run.properties("test_alpha").get("alpha", "")
    assert prop.startswith("FAIL: "), run.properties("test_alpha")
