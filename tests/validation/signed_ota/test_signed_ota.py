"""
Hardware validation for signed OTA (tools/bin_signing.py + Update library).

All keys are generated at test runtime, no pre-generated keys are stored in the repo.
Each of the 17 cases is an independent pytest test that runs one firmware case on
the DUT through the selector_dut fixture in tests/conftest.py. The firmware case
name is the test name without the "test_" prefix. tests/conftest.py sends
"RUN <case>" before the test body, sends CASE_DONE after it, and checks
"RESULT <case> PASS|FAIL".

The module-scoped _signed_ota_server fixture generates the 5 key pairs, signs and
prepares the 17 fw_caseN.bin files, and serves them over HTTP once for the whole
module. The DUT is flashed once for the first test and reused by the later tests.

Per-test protocol after BEGIN:
  host: SSID=<ssid>, PASS=<password>, URL=<base url>/<fw_caseN.bin>
  host: public key PEM lines, then KEY_END
  DUT:  GOT_KEY len=<n>, then WiFi connected
  DUT:  OTA update completed successfully! for a valid image, or
        RSA/ECDSA signature verification failed for a rejected image

Requires WiFi (--wifi-ssid) and LAN access between host and DUT.
"""

from __future__ import annotations

import logging
import os
import re
import shutil
import socket
import subprocess
import sys
import threading
import time
from dataclasses import dataclass
from http.server import SimpleHTTPRequestHandler
from pathlib import Path
from socketserver import ThreadingTCPServer
from typing import Iterator, Optional

import pytest

LOGGER = logging.getLogger(__name__)

ESP32_ROOT = Path(__file__).resolve().parents[3]
BIN_SIGNING = ESP32_ROOT / "tools" / "bin_signing.py"

KEY_TYPES = [
    ("rsa2048", "rsa-2048"),
    ("rsa3072", "rsa-3072"),
    ("rsa4096", "rsa-4096"),
    ("ecdsa256", "ecdsa-p256"),
    ("ecdsa384", "ecdsa-p384"),
]

# (num, sign_key, verify_key, sign_hash, verify_hash, is_rsa, expect_pass, special)
CASE_DEFS = [
    (1, "rsa2048", "rsa2048", "sha256", "sha256", True, True, None),
    (2, "rsa3072", "rsa3072", "sha256", "sha256", True, True, None),
    (3, "rsa4096", "rsa4096", "sha256", "sha256", True, True, None),
    (4, "rsa2048", "rsa2048", "sha384", "sha384", True, True, None),
    (5, "rsa2048", "rsa2048", "sha512", "sha512", True, True, None),
    (6, "ecdsa256", "ecdsa256", "sha256", "sha256", False, True, None),
    (7, "ecdsa384", "ecdsa384", "sha256", "sha256", False, True, None),
    (8, "ecdsa256", "ecdsa256", "sha384", "sha384", False, True, None),
    (9, "ecdsa256", "ecdsa256", "sha512", "sha512", False, True, None),
    (10, "ecdsa384", "ecdsa384", "sha384", "sha384", False, True, None),
    (11, "ecdsa384", "ecdsa384", "sha512", "sha512", False, True, None),
    (12, "rsa2048", "rsa3072", "sha256", "sha256", True, False, None),
    (13, "ecdsa256", "ecdsa384", "sha256", "sha256", False, False, None),
    (14, "rsa2048", "rsa2048", "sha256", "sha384", True, False, None),
    (15, "ecdsa256", "ecdsa256", "sha256", "sha384", False, False, None),
    (16, "rsa2048", "rsa2048", "sha256", "sha256", True, False, "corrupt_fw"),
    (17, "ecdsa256", "ecdsa256", "sha256", "sha256", False, False, "corrupt_sig"),
]


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------


def _lan_ip() -> str:
    override = os.environ.get("SIGNED_OTA_HOST_IP")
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
    raise RuntimeError("Unable to determine host LAN IP. Set SIGNED_OTA_HOST_IP env var.")


def _build_dir_from_config(config) -> Optional[Path]:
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


def _run_bin_signing(args: list[str]) -> None:
    cmd = [sys.executable, str(BIN_SIGNING)] + args
    LOGGER.info("Running: %s", " ".join(cmd))
    subprocess.run(cmd, check=True, cwd=str(ESP32_ROOT))


def _find_payload_bin(build_dir: Path) -> Path:
    for name in ("signed_ota.ino.bin",):
        p = build_dir / name
        if p.is_file():
            return p
    raise FileNotFoundError(f"No signed_ota firmware in {build_dir}")


def _generate_keys(key_dir: Path) -> None:
    key_dir.mkdir(parents=True, exist_ok=True)
    for name, ktype in KEY_TYPES:
        priv = key_dir / f"{name}.pem"
        pub = key_dir / f"{name}_pub.pem"
        _run_bin_signing(["--generate-key", ktype, "--out", str(priv)])
        _run_bin_signing(["--extract-pubkey", str(priv), "--out", str(pub)])


def _prepare_artifacts(payload: Path, key_dir: Path, http_dir: Path, cases: list) -> None:
    http_dir.mkdir(parents=True, exist_ok=True)
    signed_cache: dict[tuple[str, str], Path] = {}

    pairs = {(c[1], c[3]) for c in cases}
    for sign_key, sign_hash in pairs:
        out = http_dir / f"_base_{sign_key}_{sign_hash}.bin"
        priv = key_dir / f"{sign_key}.pem"
        _run_bin_signing(["--bin", str(payload), "--key", str(priv), "--out", str(out), "--hash", sign_hash])
        signed_cache[(sign_key, sign_hash)] = out

    for case_def in cases:
        num, sign_key, _, sign_hash, _, _, _, special = case_def
        base = signed_cache[(sign_key, sign_hash)]
        dest = http_dir / f"fw_case{num}.bin"

        if special == "corrupt_fw":
            data = bytearray(base.read_bytes())
            data[100] ^= 0xFF
            dest.write_bytes(bytes(data))
        elif special == "corrupt_sig":
            data = bytearray(base.read_bytes())
            sig_start = len(data) - 512
            data[sig_start + 12] ^= 0xFF
            dest.write_bytes(bytes(data))
        else:
            shutil.copyfile(base, dest)


def _http_handler_class(directory: Path):
    d = str(directory)

    class QuietHandler(SimpleHTTPRequestHandler):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, directory=d, **kwargs)

        def copyfile(self, source, outputfile):
            try:
                super().copyfile(source, outputfile)
            except (BrokenPipeError, ConnectionResetError):
                pass

    return QuietHandler


def _send_pem(dut, pem_path: Path) -> None:
    """Send a public key PEM line by line, ending with KEY_END. Each PEM line fits the selector line buffer."""
    pem_text = pem_path.read_text().strip()
    for line in pem_text.splitlines():
        dut.write(f"{line}\n")
        time.sleep(0.02)
    dut.write("KEY_END\n")


@dataclass
class SignedOtaEnv:
    """Host HTTP server location and key directory shared by all signed_ota tests."""

    base_url: str
    key_dir: Path


@pytest.fixture(scope="module")
def _signed_ota_server(request, tmp_path_factory) -> Iterator[SignedOtaEnv]:
    """Generate keys and signed images once, and serve them over HTTP for the whole module."""
    bd = _build_dir_from_config(request.config)
    if bd is None:
        pytest.fail("Missing --build-dir (run via tests_run.sh).")
    if not BIN_SIGNING.is_file():
        pytest.fail(f"bin_signing.py not found at {BIN_SIGNING}")

    work_dir = tmp_path_factory.mktemp("signed_ota")
    key_dir = work_dir / "keys"
    http_dir = work_dir / "http"

    LOGGER.info("Generating keys...")
    _generate_keys(key_dir)

    LOGGER.info("Preparing signed artifacts...")
    _prepare_artifacts(_find_payload_bin(bd), key_dir, http_dir, list(CASE_DEFS))

    host = _lan_ip()
    port = 8765

    class ReusableTCPServer(ThreadingTCPServer):
        allow_reuse_address = True
        daemon_threads = True

    server = None
    for _ in range(10):
        try:
            server = ReusableTCPServer(("0.0.0.0", port), _http_handler_class(http_dir))
            break
        except OSError:
            port += 1
    if server is None:
        pytest.fail("Could not bind HTTP server port")

    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    base_url = f"http://{host}:{port}"
    LOGGER.info("HTTP server at %s serving %s", base_url, http_dir)

    try:
        yield SignedOtaEnv(base_url=base_url, key_dir=key_dir)
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)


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
def _signed_ota_wifi_creds(wifi_ssid, wifi_pass) -> _RedactedWifiCreds:
    """Wrap the wifi_ssid and wifi_pass fixtures so tracebacks never print them."""
    __tracebackhide__ = True
    return _RedactedWifiCreds(wifi_ssid, wifi_pass)


def _send_case_inputs(selector_dut, creds: _RedactedWifiCreds, url: str, pem_path: Path) -> None:
    """Check the SSID, then send SSID, password, URL, and the verification public key.

    Hidden from tracebacks so a failure while writing cannot expose the credentials.
    """
    __tracebackhide__ = True
    if not creds.ssid:
        pytest.fail("WiFi SSID is required. Pass --wifi-ssid.")
    selector_dut.write(f"SSID={creds.ssid}\n")
    selector_dut.write(f"PASS={creds.password or ''}\n")
    selector_dut.write(f"URL={url}\n")
    _send_pem(selector_dut, pem_path)


def _run_signed_ota_case(
    selector_dut,
    signed_ota_env: SignedOtaEnv,
    wifi_creds: _RedactedWifiCreds,
    filename: str,
    verify_key: str,
    *,
    is_rsa: bool,
    expect_pass: bool,
) -> None:
    """Send the case inputs to the DUT and assert the expected OTA outcome.

    A valid case must print "OTA update completed successfully!". A negative case
    must print the signature verification failure of its algorithm, so a
    transport, Wi-Fi, or setup error never counts as an expected rejection.
    """
    _send_case_inputs(
        selector_dut,
        wifi_creds,
        f"{signed_ota_env.base_url}/{filename}",
        signed_ota_env.key_dir / f"{verify_key}_pub.pem",
    )

    selector_dut.expect(r"GOT_KEY len=\d+", timeout=15)
    wifi = selector_dut.expect(r"(WiFi connected|WiFi connection timeout)", timeout=120)
    assert b"WiFi connected" in wifi.group(0), f"DUT did not connect to WiFi: {wifi.group(0)!r}"

    if expect_pass:
        outcome = (
            r"(OTA update completed successfully!|HTTP begin failed|HTTP GET failed[^\r\n]*|Content too small"
            r"|Incomplete download:[^\r\n]*|Update\.(?:begin|write|end) failed[^\r\n]*"
            r"|Failed to install signature verification)"
        )
        m = selector_dut.expect(outcome, timeout=300)
        assert b"OTA update completed successfully!" in m.group(0), f"OTA update did not succeed: {m.group(0)!r}"
    else:
        expected_msg = "RSA signature verification failed" if is_rsa else "ECDSA signature verification failed"
        outcome = (
            rf"({re.escape(expected_msg)}|OTA update completed successfully!|Unexpected OTA success[^\r\n]*"
            r"|HTTP begin failed|HTTP GET failed[^\r\n]*|Content too small|Incomplete download:[^\r\n]*"
            r"|Update\.(?:begin|write) failed[^\r\n]*|Failed to install signature verification"
            # A signature rejection prints "Update.end failed: Signature Verification Failed"
            # before the verification failure line, so only other end errors match here.
            # The line end is required so a partial line cannot defeat the lookahead.
            r"|Update\.end failed: (?!Signature Verification Failed)[^\r\n]+[\r\n])"
        )
        m = selector_dut.expect(outcome, timeout=300)
        assert expected_msg.encode() in m.group(0), f"expected '{expected_msg}', got {m.group(0)!r}"


# ---------------------------------------------------------------------------
# Valid signatures (cases 1 to 11)
# ---------------------------------------------------------------------------


def test_rsa2048_sha256(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case1.bin",
        "rsa2048",
        is_rsa=True,
        expect_pass=True,
    )


def test_rsa3072_sha256(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case2.bin",
        "rsa3072",
        is_rsa=True,
        expect_pass=True,
    )


def test_rsa4096_sha256(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case3.bin",
        "rsa4096",
        is_rsa=True,
        expect_pass=True,
    )


def test_rsa2048_sha384(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case4.bin",
        "rsa2048",
        is_rsa=True,
        expect_pass=True,
    )


def test_rsa2048_sha512(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case5.bin",
        "rsa2048",
        is_rsa=True,
        expect_pass=True,
    )


def test_ecdsa256_sha256(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case6.bin",
        "ecdsa256",
        is_rsa=False,
        expect_pass=True,
    )


def test_ecdsa384_sha256(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case7.bin",
        "ecdsa384",
        is_rsa=False,
        expect_pass=True,
    )


def test_ecdsa256_sha384(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case8.bin",
        "ecdsa256",
        is_rsa=False,
        expect_pass=True,
    )


def test_ecdsa256_sha512(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case9.bin",
        "ecdsa256",
        is_rsa=False,
        expect_pass=True,
    )


def test_ecdsa384_sha384(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case10.bin",
        "ecdsa384",
        is_rsa=False,
        expect_pass=True,
    )


def test_ecdsa384_sha512(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case11.bin",
        "ecdsa384",
        is_rsa=False,
        expect_pass=True,
    )


# ---------------------------------------------------------------------------
# Rejected signatures (cases 12 to 17). Each passes only when the DUT reports
# the signature verification failure of its algorithm.
# ---------------------------------------------------------------------------


def test_wrong_rsa_key(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    """Signed with RSA-2048, verified with the RSA-3072 public key."""
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case12.bin",
        "rsa3072",
        is_rsa=True,
        expect_pass=False,
    )


def test_wrong_ecdsa_key(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    """Signed with ECDSA-P256, verified with the ECDSA-P384 public key."""
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case13.bin",
        "ecdsa384",
        is_rsa=False,
        expect_pass=False,
    )


def test_hash_mismatch_rsa(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    """RSA image signed with SHA-256, verified as SHA-384."""
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case14.bin",
        "rsa2048",
        is_rsa=True,
        expect_pass=False,
    )


def test_hash_mismatch_ecdsa(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    """ECDSA image signed with SHA-256, verified as SHA-384."""
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case15.bin",
        "ecdsa256",
        is_rsa=False,
        expect_pass=False,
    )


def test_corrupt_firmware(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    """RSA image with one byte flipped in the firmware body."""
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case16.bin",
        "rsa2048",
        is_rsa=True,
        expect_pass=False,
    )


def test_corrupt_signature(selector_dut, _signed_ota_server, _signed_ota_wifi_creds) -> None:
    """ECDSA image with one byte flipped in the signature block."""
    _run_signed_ota_case(
        selector_dut,
        _signed_ota_server,
        _signed_ota_wifi_creds,
        "fw_case17.bin",
        "ecdsa256",
        is_rsa=False,
        expect_pass=False,
    )
