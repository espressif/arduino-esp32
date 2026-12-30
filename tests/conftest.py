import ipaddress
import logging
import os
import random
import re
import string
from pathlib import Path
from typing import Any

import pytest

LOGGER = logging.getLogger(__name__)

REGEX_IPV4 = r"(\b(?:(?:25[0-5]|2[0-4]\d|1\d{2}|[1-9]?\d)\.){3}(?:25[0-5]|2[0-4]\d|1\d{2}|[1-9]?\d)\b)"


# Pytest arguments
def pytest_addoption(parser):
    parser.addoption("--wifi-password", action="store", default=None, help="Wi-Fi password.")
    parser.addoption("--wifi-ssid", action="store", default=None, help="Wi-Fi SSID.")


# Fixtures
@pytest.fixture(scope="session")
def wifi_ssid(request):
    return request.config.getoption("--wifi-ssid")


@pytest.fixture(scope="session")
def wifi_pass(request):
    return request.config.getoption("--wifi-password")


@pytest.fixture(scope="session")
def ci_job_id(request):
    return os.environ.get("CI_JOB_ID")


# Helper functions
def is_valid_ipv4(ip):
    # Check if the IP address is a valid IPv4 address
    try:
        ipaddress.IPv4Address(ip)
        return True
    except ipaddress.AddressValueError:
        return False


def rand_str4():
    # Generate a random string of 4 characters
    return "".join(random.choices(string.ascii_letters + string.digits, k=4))


def expect_exact_and_capture(dut, pattern, timeout, captured=b""):
    # expect_exact() discards the output it consumes, so Unity results printed before the marker
    # would be missing from expect_unity_test_output(). Returns captured plus the consumed output,
    # to be passed later as expect_unity_test_output(extra_before=...).
    dut.expect_exact(pattern, timeout=timeout)
    return captured + dut.pexpect_proc.before


# ---------------------------------------------------------------------------
# Flash-once and test_selector.h fixtures for 1-DUT and 2-DUT suites
# ---------------------------------------------------------------------------
#
# Flash-once: the DUTs of a suite directory are flashed for the first test only.
# Later tests with the same app_path and build_dir skip flashing and rely on the
# reset done by the dut teardown and setup. The state is keyed by (suite
# directory, app_path, build_dir), so a different suite or a different binary is
# still flashed. --skip-autoflash y is always honoured, and
# @pytest.mark.always_flash makes one test flash again.
#
# Flash-once applies to every multi-DUT run (--count > 1) that uses dut. With
# --count 1 it applies only to selector tests, meaning tests that request
# selector_dut or case, and to tests marked @pytest.mark.flash_once. Other
# single-DUT suites, such as hello_world, keep the stock pytest-embedded
# skip_autoflash behavior and are flashed before every test.
#
# Selector suites drive one DUT (--count 1) or two DUTs (--count 2, such as
# bt_classic, ble_audio, and ble) that speak the protocol in
# tests/validation/common/test_selector.h. Each DUT prints BOOT_READY at boot,
# then accepts newline terminated commands (NAME, RESET, RUN). A running case
# ends when the host sends CASE_DONE, after which the DUT prints
# "RESULT <case> PASS|FAIL|SKIP [reason]".
#
# A test in these suites requests the fixtures it needs as normal arguments:
#
#   selector_dut  the single DUT of a 1-DUT selector test, already booted and
#                 reset. Requesting it with --count other than 1 is an error
#   server        the server DUT (dut[0]) of a 2-DUT selector test, already
#                 booted, named, and reset
#   client        the client DUT (dut[1]) of a 2-DUT selector test, already
#                 booted, named, and reset
#   case          the CaseOutcome of the running case, for 1-DUT and 2-DUT
#                 tests. A test that finds a feature unsupported sets
#                 case.skipped = True (or calls case.skip())
#
# A 1-DUT test can also request the plain dut fixture together with case, as in
# def test_foo(dut, case). Requesting server or client with --count other than 2
# is an error.
#
# NAME is sent to every DUT of a 2-DUT suite. A 1-DUT suite does not get NAME
# unless its suite settings set "send_name": True.
#
# All selector fixtures are lazy and share the internal _active_case fixture,
# which sets up dut_pair and prepares one _ActiveCase for the test. The firmware case
# name is the test name without the "test_" prefix. @pytest.mark.case(...) can
# override it and pass options:
#
#   @pytest.mark.case(name="other_case")          run a different firmware case
#   @pytest.mark.case(skip_reason="...")          reason recorded when the test sets case.skipped
#   @pytest.mark.case(result_timeout=90)          seconds to wait for each RESULT line
#
# The pytest_runtest_call hook wraps the test body and drives the case:
#
#   1. setup     requesting selector_dut, server, client, or case runs dut_pair,
#                which waits for BOOT_READY, sends NAME when enabled, sends
#                RESET, and creates _active_case
#   2. start     the hook sends "RUN <case>" to every DUT and waits for
#                "BEGIN <case>"
#   3. body      pytest runs the test body
#   4. done      the hook always sends CASE_DONE to every DUT, also when the
#                body raised
#   5. verify    when the body passed, the hook reads "RESULT <case>" from every
#                DUT, checks the ble stack error logs, applies the skip policy
#                of the suite, and records PASS, FAIL, or SKIP as a JUnit property
#
# The checks run while the test itself runs, so a firmware FAIL or a forbidden skip is a
# test failure, not a teardown error. Tests that request none of selector_dut,
# server, client, and case never create _active_case, so the hook passes them
# straight through. Plain single-DUT tests (dut only), host-only tests, and
# other multi-DUT suites such as esp_now or wifi_ap are therefore unaffected.


def pytest_configure(config):
    config.addinivalue_line("markers", "always_flash: disable automatic flash-once for a test")
    config.addinivalue_line("markers", "flash_once: enable automatic flash-once for a single-DUT test")
    config.addinivalue_line(
        "markers",
        "case(name, skip_reason, result_timeout): options for the firmware case run around a selector test",
    )


def _dut_count(config: Any) -> int:
    return max(1, int(config.getoption("count", default=1) or 1))


def _stock_skip_autoflash(request: pytest.FixtureRequest, dut_count: int) -> Any:
    """Reproduce the pytest-embedded skip_autoflash fixture and parse_multi_dut_args()."""
    value = getattr(request, "param", None) or request.config.getoption("skip_autoflash", default=None) or None
    items = value.split("|") if isinstance(value, str) else [value]

    def to_bool(item: Any) -> Any:
        if isinstance(item, str) and item.lower() in ("y", "yes", "true"):
            return True
        if isinstance(item, str) and item.lower() in ("n", "no", "false"):
            return False
        return item

    if len(items) == 1:
        return to_bool(items[0]) if dut_count == 1 else tuple([to_bool(items[0])] * dut_count)
    if len(items) != dut_count:
        raise ValueError('The configuration has multi values but the amount is different from the "count" amount.')
    return tuple(to_bool(item) for item in items)


def _flash_key(request: pytest.FixtureRequest) -> tuple[str, str, str]:
    """Identify the binaries a multi-DUT test runs: (suite directory, app_path, build_dir)."""
    app_path = request.getfixturevalue("app_path")
    build_dir = request.getfixturevalue("build_dir")
    return (str(request.path.parent), repr(app_path), repr(build_dir))


def _flash_once_applies(request: pytest.FixtureRequest) -> bool:
    # Multi-DUT runs that use dut, and single-DUT selector tests or tests marked
    # flash_once. Tests marked always_flash always flash.
    if "dut" not in request.fixturenames or request.node.get_closest_marker("always_flash") is not None:
        return False
    dut_count = _dut_count(request.config)
    if dut_count > 1:
        return True
    return (
        "selector_dut" in request.fixturenames
        or "case" in request.fixturenames
        or request.node.get_closest_marker("flash_once") is not None
    )


@pytest.fixture(scope="session")
def _multi_dut_flash_state() -> dict[str, tuple[str, str, str] | None]:
    """Key of the binary currently on the DUTs, or None when it is unknown.

    Only the last flashed binary is tracked. When another binary or a test marked
    always_flash is flashed, the previous binary is overwritten, so a later test
    that needs the earlier binary must flash it again.
    """
    return {"last_key": None}


def _stock_skips_all(stock: Any, dut_count: int) -> bool:
    """True when the stock skip_autoflash value skips flashing on every DUT."""
    if dut_count == 1:
        return stock is True
    values = stock if isinstance(stock, tuple) else (stock,)
    return all(v is True for v in values)


@pytest.fixture
def skip_autoflash(request: pytest.FixtureRequest, count: Any, _multi_dut_flash_state: dict) -> Any:
    """Skip flashing the binary that is already on the DUTs.

    Applies to multi-DUT runs and to single-DUT selector tests or tests marked
    flash_once. See _flash_once_applies().

    Returns the same type as the pytest-embedded fixture: a scalar for
    count == 1 and a tuple of length count otherwise.
    """
    # The count fixture only sets pytest-embedded's global count and returns None.
    del count
    dut_count = _dut_count(request.config)
    stock = _stock_skip_autoflash(request, dut_count)
    state = _multi_dut_flash_state
    if not _flash_once_applies(request):
        # A test that flashes outside flash-once, such as a test marked always_flash
        # or a plain single-DUT test, overwrites the chip. Forget the cached key
        # before that flash so a failed flash cannot leave a stale key behind.
        if "dut" in request.fixturenames and not _stock_skips_all(stock, dut_count):
            state["last_key"] = None
        return stock

    # --skip-autoflash y never flashes, so it leaves the cached key unchanged.
    if _stock_skips_all(stock, dut_count):
        return True if dut_count == 1 else stock
    if _flash_key(request) == state["last_key"]:
        # A single DUT gets a scalar, the same type as the stock fixture.
        return True if dut_count == 1 else tuple([True] * dut_count)

    # This test is about to flash. Clear the slot first so a failed flash is not cached.
    state["last_key"] = None
    return stock


@pytest.fixture(autouse=True)
def _mark_flashed(request: pytest.FixtureRequest, _multi_dut_flash_state: dict) -> None:
    """Record the binary of a test as the one on the DUTs once dut setup finished without error.

    This includes tests that flash outside flash-once, such as tests marked
    always_flash, so the next flash-once test with the same binary skips flashing.
    dut is resolved lazily so host-only tests that never use a DUT are unaffected.
    """
    if "dut" not in request.fixturenames:
        return
    request.getfixturevalue("dut")
    stock = request.getfixturevalue("skip_autoflash")
    if not _stock_skips_all(stock, _dut_count(request.config)):
        _multi_dut_flash_state["last_key"] = _flash_key(request)


def _decode(value: Any) -> str:
    return value.decode("utf-8", errors="replace") if isinstance(value, bytes) else str(value)


def _has_cap(caps: str, name: str) -> bool:
    """True when caps (comma or space separated key=value items) reports name as set."""
    for item in re.split(r"[,\s]+", caps.strip()):
        key, _, value = item.partition("=")
        if key == name:
            return value.lower() not in ("0", "false", "no")
    return False


# Library-triggered stack ERROR logs that must never appear in either DUT log (ble suite).
FALSE_ERROR_PATTERNS = (
    "ble_l2cap_coc_send rc=15",
    "BTA_GATTC_DeregisterForNotifications registration not found",
)


def _check_stack_error_logs(duts: tuple[tuple[str, Any], ...]) -> None:
    """Fail when any DUT logfile contains a library-triggered BLE stack ERROR log."""
    unexpected_errors = []
    for tag, d in duts:
        tag = tag.upper()
        logfile = getattr(d, "logfile", None)
        if not logfile or not Path(logfile).is_file():
            continue
        with open(logfile, encoding="utf-8", errors="replace") as f:
            for lineno, line in enumerate(f, 1):
                if any(pat in line for pat in FALSE_ERROR_PATTERNS):
                    unexpected_errors.append(f"  [{tag}:{lineno}] {line.rstrip()}")
    if unexpected_errors:
        pytest.fail("Library-triggered BLE stack ERROR logs emitted:\n" + "\n".join(unexpected_errors[:20]))


# Per-suite settings for dut_pair and the case lifecycle, keyed by the suite directory name.
# name_prefix is the prefix of the unique NAME sent to the DUTs. send_name controls
# whether NAME is sent: None means only for multi-DUT runs, True or False forces it.
# yield_case records whether the suite tests use the case fixture, and selects the
# skip message format. Suites not listed use the defaults.
_SELECTOR_DEFAULTS: dict[str, Any] = {
    "send_name": None,
    "name_prefix": None,
    "boot_timeout": 120.0,
    "result_timeout": 60.0,
    "check_roles": False,
    "audio_required": False,
    "stack_error_logs": False,
    "record_body_failure": False,
    "yield_case": True,
    "default_skip_reason": "case skipped by the test",
}
_SELECTOR_SUITES: dict[str, dict[str, Any]] = {
    "bt_classic": {
        "name_prefix": "BT",
        "boot_timeout": 30.0,
        "result_timeout": 30.0,
        "yield_case": False,
    },
    "ble_audio": {
        "name_prefix": "BLEAU",
        "check_roles": True,
        "audio_required": True,
        "default_skip_reason": "",
    },
    "ble": {
        "name_prefix": "BLE",
        "stack_error_logs": True,
        "record_body_failure": True,
    },
    # 1-DUT suite. send_name stays at the default None, so NAME is not sent.
    "signed_ota": {
        "boot_timeout": 30.0,
        "result_timeout": 300.0,
    },
    # 2-DUT SoftAP suite. send_name stays at the default None, so NAME WS_<suffix> is sent to both DUTs.
    "webserver": {
        "name_prefix": "WS",
        "boot_timeout": 30.0,
        "result_timeout": 120.0,
    },
    # 1-DUT suite. send_name stays at the default None, so NAME is not sent.
    "ota": {
        "boot_timeout": 30.0,
        "result_timeout": 120.0,
    },
}


def _suite_config(request: pytest.FixtureRequest) -> dict[str, Any]:
    suite = request.path.parent.name
    cfg = dict(_SELECTOR_DEFAULTS)
    cfg.update(_SELECTOR_SUITES.get(suite, {}))
    if cfg["name_prefix"] is None:
        cfg["name_prefix"] = suite.upper()
    cfg["suite"] = suite
    return cfg


class CaseOutcome:
    """Skip state of one running case, filled in by the test body.

    A test that detects an unsupported feature sets case.skipped = True or calls
    case.skip(). After the body, the pytest_runtest_call hook applies the skip
    policy of the suite.
    """

    def __init__(self) -> None:
        self.skipped = False

    def skip(self) -> None:
        """Mark this case as skipped by the test, same as case.skipped = True."""
        self.skipped = True


class _SelectorDuts:
    """The selector DUTs after boot, optional naming, and reset, plus suite settings.

    duts holds (tag, dut) pairs: (("dut", dut),) for --count 1 and
    (("server", dut[0]), ("client", dut[1])) for --count 2. audio_required is
    true for ble_audio when both DUTs report audio_required=1 in BOOT_READY.
    """

    def __init__(self, duts: tuple[tuple[str, Any], ...], cfg: dict[str, Any]) -> None:
        self.duts = duts
        self.cfg = cfg
        self.audio_required = False

    def by_tag(self, tag: str) -> Any:
        """Return the DUT stored under tag, or None when there is none."""
        for t, d in self.duts:
            if t == tag:
                return d
        return None

    @property
    def server(self) -> Any:
        return self.by_tag("server")

    @property
    def client(self) -> Any:
        return self.by_tag("client")


@pytest.fixture
def dut_pair(request, dut, ci_job_id):
    """Boot the selector DUT or DUTs, optionally name them, restore the baseline state, and return them.

    Returns a _SelectorDuts with one DUT for --count 1 and two DUTs for --count 2.
    Any other count raises pytest.UsageError. For ble_audio it holds
    audio_required, true when both DUTs report audio_required=1 in BOOT_READY
    (esp32s31). The fixture keeps the name dut_pair because the suite READMEs
    refer to it.
    """
    cfg = _suite_config(request)
    dut_count = _dut_count(request.config)
    if dut_count == 1:
        duts: tuple[tuple[str, Any], ...] = (("dut", dut),)
    elif dut_count == 2:
        duts = (("server", dut[0]), ("client", dut[1]))
    else:
        raise pytest.UsageError(f"selector fixtures support --count 1 or --count 2, got --count {dut_count}")
    pair = _SelectorDuts(duts, cfg)

    # stack and addr may be empty, for example in non-BT 1-DUT sketches.
    if cfg["check_roles"] and dut_count == 2:
        boot_re = re.compile(r"BOOT_READY role=(?P<role>\S+) target=\S+ stack=\S* addr=\S* caps=(?P<caps>\S*)\r?\n")
    else:
        boot_re = re.compile(r"BOOT_READY role=\S+ target=\S+ stack=\S* addr=\S*[^\r\n]*\r?\n")

    if cfg["check_roles"] and dut_count == 2:
        required = {}
        for role, d in ((f"{cfg['suite']}_server", pair.server), (f"{cfg['suite']}_client", pair.client)):
            match = d.expect(boot_re, timeout=cfg["boot_timeout"])
            reported = _decode(match.group("role"))
            if reported != role:
                pytest.fail(f"expected BOOT_READY role={role}, got role={reported}")
            required[role] = _has_cap(_decode(match.group("caps")), "audio_required")
            LOGGER.info("%s ready, audio_required=%d", role, required[role])
        server_required = required[f"{cfg['suite']}_server"]
        client_required = required[f"{cfg['suite']}_client"]
        assert server_required == client_required, "server/client target requirements disagree"
        pair.audio_required = server_required
    else:
        for tag, d in duts:
            d.expect(boot_re, timeout=cfg["boot_timeout"])
            LOGGER.info("%s ready", tag)

    # NAME is sent to 2-DUT suites by default. A 1-DUT suite opts in with "send_name": True.
    send_name = cfg["send_name"]
    if send_name is None:
        send_name = dut_count > 1
    if send_name:
        # Unique per CI job so parallel jobs on shared air space do not find each other.
        suffix = ci_job_id if ci_job_id else rand_str4()
        name = f"{cfg['name_prefix']}_{suffix}"
        LOGGER.info("%s test name: %s", cfg["suite"], name)
        for _, d in duts:
            d.write(f"NAME {name}\n")
        for _, d in duts:
            d.expect_exact(f"OK NAME {name}", timeout=10)

    # RESET tears down live state and clears bonds so every test starts from the baseline.
    for _, d in duts:
        d.write("RESET\n")
    for tag, d in duts:
        match = d.expect(re.compile(r"(OK|ERR) RESET"), timeout=15)
        if _decode(match.group(1)) != "OK":
            pytest.fail(f"{tag} failed to reset (ERR RESET)")
    return pair


# Options accepted by @pytest.mark.case(...).
_CASE_MARKER_OPTIONS = ("name", "skip_reason", "result_timeout")


class _ActiveCase:
    """Controller of one firmware case that runs around a 1-DUT or 2-DUT selector test.

    Created by the _active_case fixture during setup. The pytest_runtest_call hook
    calls start() before the test body, send_done() after it, and verify_result()
    when the body passed.
    """

    def __init__(
        self,
        pair: _SelectorDuts,
        record_property: Any,
        case_name: str,
        *,
        skip_reason: str | None = None,
        result_timeout: float | None = None,
    ) -> None:
        self.pair = pair
        self.cfg = pair.cfg
        self.duts = pair.duts
        self.server = pair.server
        self.client = pair.client
        self.record_property = record_property
        self.case_name = case_name
        self.skip_reason = skip_reason
        self.result_timeout = self.cfg["result_timeout"] if result_timeout is None else result_timeout
        self.outcome = CaseOutcome()

    def start(self) -> None:
        """Send "RUN <case>" to every DUT and wait for "BEGIN <case>"."""
        cmd = f"RUN {self.case_name}"
        for tag, d in self.duts:
            LOGGER.info("Sending %r to %s", cmd, tag)
            d.write(cmd + "\n")
            d.expect_exact(f"BEGIN {self.case_name}", timeout=10)

    def on_body_error(self, exc: Exception) -> None:
        """Record a failure raised by the test body when the suite asks for it (ble)."""
        if self.cfg["record_body_failure"]:
            self.record_property(self.case_name, f"FAIL: {exc}")

    def send_done(self) -> None:
        """Send CASE_DONE to every DUT so the firmware ends the case, even after a failure."""
        for _, d in self.duts:
            try:
                d.write("CASE_DONE\n")
            except Exception:  # the port may already be closed after a crash
                LOGGER.warning("could not send CASE_DONE for %s", self.case_name)

    def verify_result(self) -> None:
        """Check "RESULT <case>" on every DUT, the suite log checks, and the skip policy.

        Records PASS, FAIL, or SKIP as a JUnit property. A firmware FAIL, a stack
        error log, or a skip on an audio_required target fails the test. A skip
        allowed by the suite marks the test as skipped.
        """
        case_name = self.case_name
        cfg = self.cfg
        pair = self.pair
        record_property = self.record_property
        case = self.outcome
        skip_reason = self.skip_reason

        pattern = re.compile(rf"RESULT {re.escape(case_name)} (PASS|FAIL|SKIP)(?: ([^\r\n]*))?")
        outcomes = {}
        for tag, d in self.duts:
            match = d.expect(pattern, timeout=self.result_timeout)
            outcomes[tag] = (_decode(match.group(1)), _decode(match.group(2) or "").strip())

        failures = [f"{tag}: {reason or 'FAIL'}" for tag, (status, reason) in outcomes.items() if status == "FAIL"]
        if failures:
            record_property(case_name, "FAIL: " + ", ".join(failures))
            pytest.fail(f"case {case_name} failed: " + ", ".join(failures))

        if cfg["stack_error_logs"]:
            try:
                _check_stack_error_logs(self.duts)
            except BaseException as exc:
                record_property(case_name, f"FAIL: {exc}")
                raise

        skips = [f"{tag}: {reason or 'SKIP'}" for tag, (status, reason) in outcomes.items() if status == "SKIP"]
        if case.skipped or skips:
            if cfg["audio_required"]:
                assert not pair.audio_required, f"esp32s31 validation must execute {case_name}, skip-green is forbidden"
            if skips:
                reason = ", ".join(skips)
            elif skip_reason:
                reason = skip_reason
            else:
                reason = cfg["default_skip_reason"]
            record_property(case_name, f"SKIP: {reason}")
            if cfg["yield_case"]:
                pytest.skip(f"{case_name}: {reason}")
            pytest.skip(f"case {case_name} skipped: " + ", ".join(skips))
        record_property(case_name, "PASS")


def _case_marker_options(node: pytest.Item) -> dict[str, Any]:
    """Return the keyword options of @pytest.mark.case(...) on a test, or an empty dict."""
    marker = node.get_closest_marker("case")
    if marker is None:
        return {}
    if marker.args:
        raise pytest.UsageError(f"{node.nodeid}: @pytest.mark.case() accepts keyword options only")
    unknown = sorted(set(marker.kwargs) - set(_CASE_MARKER_OPTIONS))
    if unknown:
        raise pytest.UsageError(
            f"{node.nodeid}: unknown @pytest.mark.case() option(s) {', '.join(unknown)}, "
            f"expected one of {', '.join(_CASE_MARKER_OPTIONS)}"
        )
    return dict(marker.kwargs)


@pytest.fixture
def _active_case(request, dut_pair, record_property):
    """Prepare the _ActiveCase of a test that requests selector_dut, server, client, or case.

    The firmware case name defaults to the test name without the "test_" prefix.
    @pytest.mark.case(...) can set name, skip_reason, and result_timeout. The controller is stored on the test item
    so the pytest_runtest_call hook can drive it around the test body.
    """
    options = _case_marker_options(request.node)
    case_name = options.get("name") or request.node.originalname.removeprefix("test_")
    active = _ActiveCase(
        dut_pair,
        record_property,
        case_name,
        skip_reason=options.get("skip_reason"),
        result_timeout=options.get("result_timeout"),
    )
    request.node._active_case = active
    return active


def _require_dut_count(request, expected: int, fixture_name: str) -> None:
    dut_count = _dut_count(request.config)
    if dut_count != expected:
        raise pytest.UsageError(
            f"{request.node.nodeid}: the {fixture_name} fixture needs --count {expected}, got --count {dut_count}"
        )


@pytest.fixture
def selector_dut(request, _active_case):
    """The single DUT of a 1-DUT selector test, booted and reset.

    Only available with --count 1. Requesting it makes the pytest_runtest_call
    hook run the firmware case named after the test around the test body.
    """
    _require_dut_count(request, 1, "selector_dut")
    return _active_case.duts[0][1]


@pytest.fixture
def server(request, _active_case):
    """The server DUT (dut[0]) of a two-DUT selector test, booted, named, and reset.

    Only available with --count 2. Requesting it makes the pytest_runtest_call
    hook run the firmware case named after the test around the test body.
    """
    _require_dut_count(request, 2, "server")
    return _active_case.server


@pytest.fixture
def client(request, _active_case):
    """The client DUT (dut[1]) of a two-DUT selector test, booted, named, and reset.

    Only available with --count 2. Requesting it makes the pytest_runtest_call
    hook run the firmware case named after the test around the test body.
    """
    _require_dut_count(request, 2, "client")
    return _active_case.client


@pytest.fixture
def case(_active_case):
    """The CaseOutcome of the running firmware case.

    A test that detects an unsupported feature sets case.skipped = True. The
    pytest_runtest_call hook then applies the skip policy of the suite.
    """
    return _active_case.outcome


@pytest.hookimpl(wrapper=True)
def pytest_runtest_call(item: pytest.Item):
    """Run the firmware case around the body of a test that requested selector_dut, server, client, or case.

    Sends RUN and waits for BEGIN, runs the body, always sends CASE_DONE, and
    checks RESULT when the body passed. Tests without an active case, which is
    every test that requests none of those fixtures, run unchanged.
    """
    active = getattr(item, "_active_case", None)
    if active is None:
        return (yield)
    try:
        active.start()
        result = yield
    except Exception as exc:
        active.on_body_error(exc)
        raise
    finally:
        active.send_done()
    active.verify_result()
    return result
