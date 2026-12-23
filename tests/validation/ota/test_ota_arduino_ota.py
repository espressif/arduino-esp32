"""
ArduinoOTA validation for tests/validation/ota.

Each of the 9 tests runs one firmware case on the DUT through the selector_dut
fixture in tests/conftest.py. The firmware case name is the test name without the
"test_" prefix. tests/conftest.py sends "RUN <case>" before the test body, sends
CASE_DONE after it, and checks "RESULT <case> PASS|FAIL|SKIP". A case that the
firmware ignores, for example a native IPv6 case without global IPv6, ends with
"RESULT <case> SKIP" and is reported as skipped by pytest.

test_arduino_ota_begin_end runs online. The original sketch calls connectWiFi()
in that Unity test, so the selector case gets the same six configuration lines
as the upload cases and the host waits for CONFIG_OK, "WiFi connected", and
UNITY_CASE_DONE.

The other 8 tests upload firmware with tools/espota.py. After BEGIN the host sends
six configuration lines (SSID, PASS, URL, URL6, HOST_IPV6, HOST_IPV6_SOCK), waits
for CONFIG_OK and "WiFi connected", then serves every ARDUINO_OTA_BEGIN,
ARDUINO_OTA_BEGIN_MAPPED, or ARDUINO_OTA_BEGIN_BADAUTH request until the DUT
prints UNITY_CASE_DONE. The Wi-Fi credentials are wrapped so pytest tracebacks
never print them.

Requires Wi-Fi (--wifi-ssid) and LAN access between host and DUT for the upload tests.
"""

from __future__ import annotations

import logging
import os
import re
import socket
import subprocess
import sys
import time
from pathlib import Path

import pytest

LOGGER = logging.getLogger(__name__)

ESP32_ROOT = Path(__file__).resolve().parents[3]
ESPOTA = ESP32_ROOT / "tools" / "espota.py"

# IPv4 or IPv6 (may contain ':'); auth is last space-separated token.
# Require a newline so pexpect cannot match a truncated password (e.g. "test" of "test-ota-v6").
ARDUINO_OTA_BEGIN_RE = re.compile(rb"ARDUINO_OTA_BEGIN (\S+) ([0-9]+) (\S+)\r?\n")
ARDUINO_OTA_BEGIN_MAPPED_RE = re.compile(rb"ARDUINO_OTA_BEGIN_MAPPED (\S+) ([0-9]+) (\S+)\r?\n")
ARDUINO_OTA_BEGIN_BADAUTH_RE = re.compile(rb"ARDUINO_OTA_BEGIN_BADAUTH (\S+) ([0-9]+) (\S+)\r?\n")
UNITY_CASE_DONE_RE = re.compile(rb"UNITY_CASE_DONE failures=(\d+) ignores=(\d+)")


def _is_ipv6(addr: str) -> bool:
    host = addr.strip("[]")
    if "%" in host:
        host = host.split("%", 1)[0]
    try:
        socket.inet_pton(socket.AF_INET6, host)
        return True
    except OSError:
        return False


def _ipv4_mapped(addr: str) -> str:
    """Convert an IPv4 literal to an IPv4-mapped IPv6 literal (::ffff:a.b.c.d)."""
    host = addr.strip("[]")
    socket.inet_pton(socket.AF_INET, host)  # validate
    return f"::ffff:{host}"


def _ipv6_socket_ok() -> bool:
    """True if the host can create an IPv6 socket (needed for ::ffff: mapped OTA)."""
    try:
        s = socket.socket(socket.AF_INET6, socket.SOCK_DGRAM)
        s.close()
        return True
    except OSError:
        return False


def _lan_ip() -> str:
    override = os.environ.get("OTA_HOST_IP")
    if override:
        return override
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("8.8.8.8", 80))
        return s.getsockname()[0]
    except OSError:
        pass
    finally:
        s.close()
    for _, _, _, _, sockaddr in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET, socket.SOCK_DGRAM):
        candidate = sockaddr[0]
        if candidate and not candidate.startswith("127."):
            return candidate
    return ""


def _lan_ipv6() -> str:
    """Pick a global host IPv6 address suitable for ArduinoOTA reverse-connect."""
    override = os.environ.get("OTA_HOST_IPV6")
    if override:
        return override

    # Prefer a global address learned via UDP connect (OS picks the right source)
    try:
        s = socket.socket(socket.AF_INET6, socket.SOCK_DGRAM)
    except OSError:
        s = None
    if s is not None:
        try:
            s.connect(("2001:4860:4860::8888", 80))
            addr = s.getsockname()[0]
            if addr and not addr.startswith("fe80:") and addr != "::1":
                return addr
        except OSError:
            pass
        finally:
            s.close()

    # Fallback: scan getaddrinfo results for a global unicast address
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET6, socket.SOCK_DGRAM):
            candidate = info[4][0]
            if candidate and not candidate.startswith("fe80:") and not candidate.startswith("::1"):
                return candidate
    except (socket.gaierror, OSError) as e:
        LOGGER.debug("getaddrinfo IPv6 fallback failed (%s); no host global IPv6", e)
    return ""


def _build_dir_from_config(config) -> Path | None:
    for getter in (
        lambda: config.getoption("build_dir", default=None),
        lambda: config.getoption("--build-dir", default=None),
    ):
        try:
            v = getter()
            if v:
                return Path(v)
        except Exception:
            pass
    for a in sys.argv:
        if a.startswith("--build-dir="):
            return Path(a.split("=", 1)[1])
    for i, a in enumerate(sys.argv):
        if a == "--build-dir" and i + 1 < len(sys.argv):
            return Path(sys.argv[i + 1])
    return None


def _find_firmware(request) -> Path:
    bd = _build_dir_from_config(request.config)
    if bd is None:
        pytest.fail("Missing --build-dir (run via tests_run.sh).")
    firmware = bd / "ota.ino.bin"
    if not firmware.is_file():
        pytest.fail(f"Firmware binary not found in {bd}")
    return firmware


def _run_espota(
    dut_ip: str,
    dut_port: int,
    host_ip: str,
    firmware: Path,
    password: str | None,
    expect_ok: bool = True,
) -> None:
    if not ESPOTA.is_file():
        pytest.fail(f"espota.py not found at {ESPOTA}")

    cmd = [
        sys.executable,
        str(ESPOTA),
        "-i",
        dut_ip,
        "-I",
        host_ip,
        "-p",
        str(dut_port),
        "-f",
        str(firmware),
        "-t",
        "30",
    ]
    if password:
        cmd.extend(["-a", password])

    LOGGER.info("Running espota: %s", " ".join(cmd))
    # espota -t is 30s per socket op; full upload needs headroom beyond that.
    try:
        result = subprocess.run(cmd, capture_output=True, text=True, cwd=str(ESP32_ROOT), timeout=120)
    except subprocess.TimeoutExpired as e:
        if e.stdout:
            LOGGER.info("espota stdout (timed out):\n%s", e.stdout)
        if e.stderr:
            LOGGER.info("espota stderr (timed out):\n%s", e.stderr)
        pytest.fail(f"espota timed out after 120s for {dut_ip}:{dut_port}")
    if result.stdout:
        LOGGER.info("espota stdout:\n%s", result.stdout)
    if result.stderr:
        LOGGER.info("espota stderr:\n%s", result.stderr)
    if expect_ok and result.returncode != 0:
        pytest.fail(f"espota failed (exit {result.returncode}) for {dut_ip}:{dut_port}")
    if not expect_ok and result.returncode == 0:
        pytest.fail(f"espota unexpectedly succeeded for wrong-auth upload to {dut_ip}:{dut_port}")


class _RedactedWifiCreds:
    """Wi-Fi credentials whose repr and str never show the SSID or password.

    pytest prints fixture values with repr() in failure tracebacks, also with
    --showlocals, so tests receive this wrapper instead of the plain strings.
    """

    __slots__ = ("ssid", "password")

    def __init__(self, ssid, password) -> None:
        self.ssid = ssid
        self.password = password

    def __repr__(self) -> str:
        return "<WifiCreds redacted>"

    __str__ = __repr__


@pytest.fixture
def _ota_wifi_creds(wifi_ssid, wifi_pass) -> _RedactedWifiCreds:
    """Wrap the wifi_ssid and wifi_pass fixtures so tracebacks never print them."""
    __tracebackhide__ = True
    return _RedactedWifiCreds(wifi_ssid, wifi_pass)


def _send_online_config(selector_dut, creds: _RedactedWifiCreds, host_ipv6: str, ipv6_socket_ok: bool) -> None:
    """Send the six configuration lines of an online case, then wait for CONFIG_OK and Wi-Fi.

    ArduinoOTA uploads do not use the HTTP server, so URL and URL6 are sent empty.
    Hidden from tracebacks so a failure while writing cannot expose the credentials.
    """
    __tracebackhide__ = True
    if not creds.ssid:
        pytest.fail("WiFi SSID is required but not provided. Use --wifi-ssid argument.")
    selector_dut.write(f"SSID={creds.ssid}\n")
    selector_dut.write(f"PASS={creds.password or ''}\n")
    selector_dut.write("URL=\n")
    selector_dut.write("URL6=\n")
    selector_dut.write(f"HOST_IPV6={host_ipv6}\n")
    selector_dut.write(f"HOST_IPV6_SOCK={1 if ipv6_socket_ok else 0}\n")


def _expect_online_ready(selector_dut) -> None:
    selector_dut.expect_exact("CONFIG_OK", timeout=15)
    wifi = selector_dut.expect(r"(WiFi connected|WiFi connection timeout)", timeout=120)
    assert b"WiFi connected" in wifi.group(0), f"DUT did not connect to WiFi: {wifi.group(0)!r}"


def _expect_unity_case_done(match) -> None:
    """Fail when a UNITY_CASE_DONE match reports Unity failures."""
    failures = int(match.group(1))
    ignores = int(match.group(2))
    assert failures == 0, f"DUT reported {failures} Unity failure(s) and {ignores} ignore(s)"


def _serve_arduino_ota_uploads(
    selector_dut, firmware: Path, host_ip: str, host_ipv6: str, timeout: float = 120
) -> None:
    """Serve ArduinoOTA uploads requested by the DUT until it prints UNITY_CASE_DONE."""
    deadline = time.time() + timeout

    while True:
        remaining = max(1.0, deadline - time.time())
        match = selector_dut.expect(
            [ARDUINO_OTA_BEGIN_MAPPED_RE, ARDUINO_OTA_BEGIN_BADAUTH_RE, ARDUINO_OTA_BEGIN_RE, UNITY_CASE_DONE_RE],
            timeout=remaining,
        )
        matched = match.group(0)
        if isinstance(matched, str):
            matched = matched.encode()

        mapped = ARDUINO_OTA_BEGIN_MAPPED_RE.search(matched)
        badauth = ARDUINO_OTA_BEGIN_BADAUTH_RE.search(matched)
        begin = ARDUINO_OTA_BEGIN_RE.search(matched)
        if mapped or badauth or begin:
            m = mapped or badauth or begin
            dut_ip = m.group(1).decode()
            dut_port = int(m.group(2).decode())
            auth = m.group(3).decode()
            if badauth:
                password = "definitely-wrong-password"
            else:
                password = None if auth == "NONE" else auth

            if mapped:
                # Dual-stack edge case: talk to the DUT IPv4 via IPv4-mapped IPv6 literals.
                dut_ip = _ipv4_mapped(dut_ip)
                bind_ip = _ipv4_mapped(host_ip)
            elif _is_ipv6(dut_ip):
                if not host_ipv6:
                    pytest.fail(
                        f"DUT requested IPv6 OTA ({dut_ip}) but host reported no global IPv6 "
                        "(DUT should have ignored this case)"
                    )
                bind_ip = host_ipv6
            else:
                bind_ip = host_ip

            LOGGER.info("ArduinoOTA requested: ip=%s port=%s auth=%s host=%s", dut_ip, dut_port, auth, bind_ip)
            # Give the DUT a moment to enter ArduinoOTA.handle() wait loop
            time.sleep(0.5)
            _run_espota(dut_ip, dut_port, bind_ip, firmware, password, expect_ok=not badauth)
            continue

        done = UNITY_CASE_DONE_RE.search(matched)
        assert done is not None, f"unexpected ArduinoOTA output: {matched!r}"
        _expect_unity_case_done(done)
        return


def _run_arduino_ota_upload_case(selector_dut, creds: _RedactedWifiCreds, request) -> None:
    """Configure the DUT for an online ArduinoOTA case and serve its upload requests."""
    firmware = _find_firmware(request)
    host_ip = _lan_ip()
    if not host_ip:
        pytest.fail("Could not determine host LAN IP")
    host_ipv6 = _lan_ipv6()
    _send_online_config(selector_dut, creds, host_ipv6, _ipv6_socket_ok())
    _expect_online_ready(selector_dut)
    _serve_arduino_ota_uploads(selector_dut, firmware, host_ip, host_ipv6)


def test_arduino_ota_begin_end(selector_dut, _ota_wifi_creds) -> None:
    """ArduinoOTA.begin, getHostname, and end after the DUT joined Wi-Fi."""
    host_ipv6 = _lan_ipv6()
    _send_online_config(selector_dut, _ota_wifi_creds, host_ipv6, _ipv6_socket_ok())
    _expect_online_ready(selector_dut)
    match = selector_dut.expect(UNITY_CASE_DONE_RE, timeout=120)
    _expect_unity_case_done(match)


def test_arduino_ota_upload_no_auth(selector_dut, _ota_wifi_creds, request) -> None:
    """Full espota.py upload without password over IPv4."""
    _run_arduino_ota_upload_case(selector_dut, _ota_wifi_creds, request)


def test_arduino_ota_ipv4_with_ipv6_enabled(selector_dut, _ota_wifi_creds, request) -> None:
    """IPv4 upload after STA IPv6 is enabled (dual-stack bind)."""
    _run_arduino_ota_upload_case(selector_dut, _ota_wifi_creds, request)


def test_arduino_ota_upload_ipv6(selector_dut, _ota_wifi_creds, request) -> None:
    """Full espota.py upload over global IPv6, skipped when host or DUT lack it."""
    _run_arduino_ota_upload_case(selector_dut, _ota_wifi_creds, request)


def test_arduino_ota_ipv4_after_ipv6(selector_dut, _ota_wifi_creds, request) -> None:
    """IPv6 upload followed by an IPv4 upload on a fresh begin()."""
    _run_arduino_ota_upload_case(selector_dut, _ota_wifi_creds, request)


def test_arduino_ota_ipv4_mapped(selector_dut, _ota_wifi_creds, request) -> None:
    """Host uses ::ffff:a.b.c.d literals against the dual-stack DUT."""
    _run_arduino_ota_upload_case(selector_dut, _ota_wifi_creds, request)


def test_arduino_ota_prepare_not_called_on_auth_fail(selector_dut, _ota_wifi_creds, request) -> None:
    """A wrong password is rejected before the OTA prepare callback runs."""
    _run_arduino_ota_upload_case(selector_dut, _ota_wifi_creds, request)


def test_arduino_ota_ipv6_with_auth(selector_dut, _ota_wifi_creds, request) -> None:
    """IPv6 upload with PBKDF2-HMAC-SHA256 auth, skipped when host or DUT lack IPv6."""
    _run_arduino_ota_upload_case(selector_dut, _ota_wifi_creds, request)


def test_arduino_ota_upload_with_auth(selector_dut, _ota_wifi_creds, request) -> None:
    """IPv4 upload with PBKDF2-HMAC-SHA256 auth."""
    _run_arduino_ota_upload_case(selector_dut, _ota_wifi_creds, request)
