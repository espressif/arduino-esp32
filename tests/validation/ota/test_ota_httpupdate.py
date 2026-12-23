"""
HTTPUpdate validation for tests/validation/ota.

The 13 tests in this file cover the 37 HTTPUpdate Unity checks of ota.ino. Each
test runs one firmware case on the DUT through the selector_dut fixture in
tests/conftest.py. The firmware case name is the test name without the "test_"
prefix. tests/conftest.py sends "RUN <case>" before the test body, sends
CASE_DONE after it, and checks "RESULT <case> PASS|FAIL|SKIP".

The IPv6 checks test_httpupdate_invalid_url_ipv6 and
test_httpupdate_download_ipv6 are separate tests, so an IPv6 skip is reported as
a skip of that test only and never hides an IPv4 result.

The module-scoped _ota_http_server fixture starts the HTTP server and writes the
sidecar checksum files once for the whole module, and removes them at module
end. After BEGIN each test sends six configuration lines (SSID, PASS, URL, URL6,
HOST_IPV6, HOST_IPV6_SOCK), waits for CONFIG_OK and "WiFi connected", and then
waits for "UNITY_CASE_DONE failures=<n> ignores=<n>". The test fails when any
Unity check of the case failed. The Wi-Fi credentials are wrapped so pytest
tracebacks never print them.

Requires Wi-Fi (--wifi-ssid) and LAN access between host and DUT.
"""

from __future__ import annotations

import hashlib
import logging
import os
import re
import socket
import sys
import threading
import time
from dataclasses import dataclass
from http.server import SimpleHTTPRequestHandler
from pathlib import Path
from socketserver import ThreadingTCPServer
from typing import Iterator

import pytest

LOGGER = logging.getLogger(__name__)

UNITY_CASE_DONE_RE = re.compile(rb"UNITY_CASE_DONE failures=(\d+) ignores=(\d+)")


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


def _lan_ipv6(v4_hint: str | None = None) -> str:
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


SIDECAR_ARTIFACTS = (
    "ota.ino.bin.sha256",
    "ota.ino.bin.sha512",
    "ota.ino.bin.md5",
    "upper.sha256",
    "bad.sha256",
    "wrong.sha256",
    "bad.sha512",
    "wrong.sha512",
    "wrong.md5",
)


def _remove_sidecar_artifacts(serve_dir: Path) -> None:
    for artifact in SIDECAR_ARTIFACTS:
        (serve_dir / artifact).unlink(missing_ok=True)


class DualStackHTTPServer(ThreadingTCPServer):
    """HTTP server reachable over IPv4 and IPv6."""

    address_family = socket.AF_INET6
    allow_reuse_address = True
    daemon_threads = True

    def server_bind(self):
        # Prefer dual-stack; if the sockopt is unsupported, still bind IPv6.
        try:
            self.socket.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
        except (AttributeError, OSError) as e:
            LOGGER.debug("IPV6_V6ONLY=0 not applied (%s); continuing with IPv6 bind", e)
        super().server_bind()


class IPv4HTTPServer(ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def _http_handler(serve_dir: Path, firmware_sha256: str, firmware_sha512: str):
    class Handler(SimpleHTTPRequestHandler):
        def __init__(self, *args, **kwargs):
            self._omit_digest_header = False
            super().__init__(*args, directory=str(serve_dir), **kwargs)

        def do_GET(self):
            path = self.path.split("?", 1)[0]
            if path == "/redirect-sha256":
                self.send_response(302)
                self.send_header("Location", "/ota.ino.bin.sha256")
                self.end_headers()
                return
            if path == "/slow.sha256":
                body = f"{firmware_sha256}  ota.ino.bin\n".encode()
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                for byte in body:
                    self.wfile.write(bytes((byte,)))
                    self.wfile.flush()
                    time.sleep(0.002)
                return
            if path == "/unknown-length.sha256":
                body = f"{firmware_sha256}\n".encode()
                self.send_response(200)
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(body)
                self.close_connection = True
                return
            if path == "/chunked.sha256":
                body = f"{firmware_sha256}  ota.ino.bin\n".encode()
                chunks = (body[:17], body[17:49], body[49:])
                self.send_response(200)
                self.send_header("Transfer-Encoding", "chunked")
                self.end_headers()
                for chunk in chunks:
                    self.wfile.write(f"{len(chunk):X}\r\n".encode())
                    self.wfile.write(chunk + b"\r\n")
                self.wfile.write(b"0\r\n\r\n")
                self.wfile.flush()
                return
            if path == "/large.sha256":
                body = f"{firmware_sha256}\n".encode() + b"x" * 600
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if path == "/boundary.sha256":
                body = b"g" * (512 - len(firmware_sha256)) + firmware_sha256.encode() + b"\n"
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if path == "/stalled.sha256":
                body = f"{firmware_sha256}\n".encode()
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.flush()
                time.sleep(1)
                try:
                    self.wfile.write(body)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                return
            if path == "/no-firmware-credentials.sha256":
                if self.headers.get("Authorization") or self.headers.get("X-Firmware-Only"):
                    self.send_response(400)
                    self.end_headers()
                    return
                body = f"{firmware_sha256}\n".encode()
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if path == "/not-modified.bin":
                self.send_response(304)
                self.end_headers()
                return
            if path == "/firmware-noheader.bin":
                # Same binary as ota.ino.bin, but without digest headers (sidecar-only path).
                self.path = "/ota.ino.bin"
                self._omit_digest_header = True
                try:
                    return SimpleHTTPRequestHandler.do_GET(self)
                finally:
                    self._omit_digest_header = False
            self._omit_digest_header = False
            return SimpleHTTPRequestHandler.do_GET(self)

        def end_headers(self):
            path = self.path.split("?", 1)[0]
            if path.endswith("/ota.ino.bin") or path == "/ota.ino.bin":
                if not self._omit_digest_header:
                    self.send_header("x-SHA256", firmware_sha256)
                    self.send_header("x-SHA512", firmware_sha512)
            super().end_headers()

        def log_message(self, format, *args):
            LOGGER.debug("HTTP %s - %s", self.address_string(), format % args)

    return Handler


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


@dataclass
class OtaHttpEnv:
    """HTTP server URLs and host IPv6 capability shared by all HTTPUpdate tests."""

    base_url: str
    base_url6: str
    host_ipv6: str
    ipv6_socket_ok: bool


@pytest.fixture(scope="module")
def _ota_http_server(request) -> Iterator[OtaHttpEnv]:
    """Serve the built ota.ino.bin and the sidecar checksum files for the whole module."""
    bd = _build_dir_from_config(request.config)
    if bd is None:
        pytest.fail("Missing --build-dir (run via tests_run.sh).")
    firmware = bd / "ota.ino.bin"
    if not firmware.is_file():
        pytest.fail(f"Firmware binary not found in {bd}")

    host_ip = _lan_ip()
    if not host_ip:
        pytest.fail("Could not determine host LAN IP")
    host_ipv6 = _lan_ipv6()
    ipv6_socket_ok = _ipv6_socket_ok()

    serve_dir = firmware.parent
    firmware_bytes = firmware.read_bytes()
    firmware_sha256 = hashlib.sha256(firmware_bytes).hexdigest()
    firmware_sha512 = hashlib.sha512(firmware_bytes).hexdigest()
    firmware_md5 = hashlib.md5(firmware_bytes).hexdigest()

    # Sidecar artifacts for HTTPUpdate checksum URL tests (#12826)
    request.addfinalizer(lambda: _remove_sidecar_artifacts(serve_dir))
    (serve_dir / "ota.ino.bin.sha256").write_text(f"{firmware_sha256}  ota.ino.bin\n", encoding="ascii")
    (serve_dir / "ota.ino.bin.sha512").write_text(f"{firmware_sha512}  ota.ino.bin\n", encoding="ascii")
    (serve_dir / "ota.ino.bin.md5").write_text(f"{firmware_md5}  ota.ino.bin\n", encoding="ascii")
    (serve_dir / "upper.sha256").write_text(f"{firmware_sha256.upper()}\n", encoding="ascii")
    (serve_dir / "bad.sha256").write_text("not-a-valid-digest\n", encoding="ascii")
    (serve_dir / "wrong.sha256").write_text("0" * 64 + "\n", encoding="ascii")
    (serve_dir / "bad.sha512").write_text("not-a-valid-digest\n", encoding="ascii")
    (serve_dir / "wrong.sha512").write_text("0" * 128 + "\n", encoding="ascii")
    (serve_dir / "wrong.md5").write_text("0" * 32 + "\n", encoding="ascii")
    handler = _http_handler(serve_dir, firmware_sha256, firmware_sha512)

    port = 8766
    server = None
    dual_stack = False
    if ipv6_socket_ok:
        for _ in range(10):
            try:
                server = DualStackHTTPServer(("::", port), handler)
                dual_stack = True
                break
            except OSError:
                port += 1
    if server is None:
        port = 8766
        for _ in range(10):
            try:
                server = IPv4HTTPServer(("0.0.0.0", port), handler)
                break
            except OSError:
                port += 1
    if server is None:
        pytest.fail("Could not bind HTTP server port")

    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    base_url = f"http://{host_ip}:{port}"
    # Bracketed RFC 3986 IPv6 URL, only when the host has a global IPv6 and the server is dual-stack.
    base_url6 = f"http://[{host_ipv6}]:{port}" if host_ipv6 and dual_stack else ""
    LOGGER.info(
        "HTTP server at %s (%s) serving %s",
        base_url,
        f"dual-stack :::{port}" if dual_stack else f"IPv4 0.0.0.0:{port}",
        serve_dir,
    )

    try:
        yield OtaHttpEnv(base_url=base_url, base_url6=base_url6, host_ipv6=host_ipv6, ipv6_socket_ok=ipv6_socket_ok)
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)
        _remove_sidecar_artifacts(serve_dir)


def _send_online_config(selector_dut, creds: _RedactedWifiCreds, env: OtaHttpEnv) -> None:
    """Send the six configuration lines of an online case.
    Hidden from tracebacks so a failure while writing cannot expose the credentials.
    """
    __tracebackhide__ = True
    if not creds.ssid:
        pytest.fail("WiFi SSID is required but not provided. Use --wifi-ssid argument.")
    selector_dut.write(f"SSID={creds.ssid}\n")
    selector_dut.write(f"PASS={creds.password or ''}\n")
    selector_dut.write(f"URL={env.base_url}\n")
    selector_dut.write(f"URL6={env.base_url6}\n")
    selector_dut.write(f"HOST_IPV6={env.host_ipv6}\n")
    selector_dut.write(f"HOST_IPV6_SOCK={1 if env.ipv6_socket_ok else 0}\n")


def _run_httpupdate_case(selector_dut, env: OtaHttpEnv, creds: _RedactedWifiCreds) -> None:
    """Configure the DUT, wait for Wi-Fi, and check the Unity result of the case."""
    _send_online_config(selector_dut, creds, env)
    selector_dut.expect_exact("CONFIG_OK", timeout=15)
    wifi = selector_dut.expect(r"(WiFi connected|WiFi connection timeout)", timeout=120)
    assert b"WiFi connected" in wifi.group(0), f"DUT did not connect to WiFi: {wifi.group(0)!r}"
    match = selector_dut.expect(UNITY_CASE_DONE_RE, timeout=120)
    failures = int(match.group(1))
    ignores = int(match.group(2))
    assert failures == 0, f"DUT reported {failures} Unity failure(s) and {ignores} ignore(s)"


def test_httpupdate_invalid_url(selector_dut, _ota_http_server, _ota_wifi_creds) -> None:
    """HTTPUpdate to an unreachable IPv4 URL."""
    _run_httpupdate_case(selector_dut, _ota_http_server, _ota_wifi_creds)


def test_httpupdate_invalid_url_ipv6(selector_dut, _ota_http_server, _ota_wifi_creds) -> None:
    """HTTPUpdate to an unreachable bracketed IPv6 URL. Separate so an IPv6 skip stays visible."""
    _run_httpupdate_case(selector_dut, _ota_http_server, _ota_wifi_creds)


def test_httpupdate_checksum_errors(selector_dut, _ota_http_server, _ota_wifi_creds) -> None:
    """Invalid checksum values abort, and digest mismatches fail without exposing a digest."""
    _run_httpupdate_case(selector_dut, _ota_http_server, _ota_wifi_creds)


def test_httpupdate_sidecar_sha256_errors(selector_dut, _ota_http_server, _ota_wifi_creds) -> None:
    """Missing, invalid, and wrong SHA-256 sidecar files fail the update."""
    _run_httpupdate_case(selector_dut, _ota_http_server, _ota_wifi_creds)


def test_httpupdate_sidecar_sha512_errors(selector_dut, _ota_http_server, _ota_wifi_creds) -> None:
    """Missing, invalid, and wrong SHA-512 sidecar files fail the update."""
    _run_httpupdate_case(selector_dut, _ota_http_server, _ota_wifi_creds)


def test_httpupdate_sidecar_md5_errors(selector_dut, _ota_http_server, _ota_wifi_creds) -> None:
    """Missing and wrong MD5 sidecar files fail the update."""
    _run_httpupdate_case(selector_dut, _ota_http_server, _ota_wifi_creds)


def test_httpupdate_precedence_overrides(selector_dut, _ota_http_server, _ota_wifi_creds) -> None:
    """Response headers and explicit setters win over a wrong sidecar URL."""
    _run_httpupdate_case(selector_dut, _ota_http_server, _ota_wifi_creds)


def test_httpupdate_sidecar_happy_paths(selector_dut, _ota_http_server, _ota_wifi_creds) -> None:
    """SHA-256, SHA-512, MD5, combined, and uppercase sidecar files verify the firmware."""
    _run_httpupdate_case(selector_dut, _ota_http_server, _ota_wifi_creds)


def test_httpupdate_sidecar_transport_edges(selector_dut, _ota_http_server, _ota_wifi_creds) -> None:
    """Slow, unknown-length, chunked, large, boundary, and stalled sidecar responses."""
    _run_httpupdate_case(selector_dut, _ota_http_server, _ota_wifi_creds)


def test_httpupdate_sidecar_overloads_and_isolation(selector_dut, _ota_http_server, _ota_wifi_creds) -> None:
    """HTTPClient overloads, independent copies, and sidecar requests without firmware credentials."""
    _run_httpupdate_case(selector_dut, _ota_http_server, _ota_wifi_creds)


def test_httpupdate_sidecar_redirects_and_status(selector_dut, _ota_http_server, _ota_wifi_creds) -> None:
    """Sidecar redirects, the redirect limit, and a failed prefetch that must not mask HTTP 304."""
    _run_httpupdate_case(selector_dut, _ota_http_server, _ota_wifi_creds)


def test_httpupdate_download(selector_dut, _ota_http_server, _ota_wifi_creds) -> None:
    """HTTPUpdate download and SHA-256/SHA-512 verification over IPv4."""
    _run_httpupdate_case(selector_dut, _ota_http_server, _ota_wifi_creds)


def test_httpupdate_download_ipv6(selector_dut, _ota_http_server, _ota_wifi_creds) -> None:
    """HTTPUpdate download over a bracketed IPv6 URL. Separate so an IPv6 skip stays visible."""
    _run_httpupdate_case(selector_dut, _ota_http_server, _ota_wifi_creds)
