#!/usr/bin/env python3
"""Exercise bin_signing.py through its command-line interface."""

import os
import subprocess
import sys
from base64 import b64decode
from pathlib import Path

import pytest
from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric import ec, rsa

SCRIPT = Path(__file__).resolve().parents[3] / "tools" / "bin_signing.py"
FIRMWARE = b"firmware"

# Fixed SHA-256 signatures of FIRMWARE ending in zero, with their public keys.
# P-521 also exercises the long-form DER length.
VECTORS = {
    "RSA": (
        b"""-----BEGIN PUBLIC KEY-----
MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEApoFym71sVT8l6O2hmP4X
MCJdEHImYcmFlGYqCaukyzDCeY70JW4kHC/+MaOqHMuBmayyypPXXycsovBTsSl2
x0RxF08TT946pqFldvWCr99UhaJsXElCKPcZBRubVM0Jya74mmz4tGuIEEE+/H7L
O+SKvyiYvmTt1BVYF/YDwk674j9I0V+Yy/iLjmG/HUz4JU0/fIikUE5YCSq96ikw
vdRPS6nn4TUizUOOL/cXdafNx2vXakoS6jtXZ+4FY0hzV0jo1DX1kd9cWAryD935
WWkaYr0NuSk5JU0jpY/LxfUfiNlpGTWsG7OkZQtcdpLxAoRNhbH5IDlEGKKRW++7
5QIDAQAB
-----END PUBLIC KEY-----
""",
        b64decode(
            "K6afUDHcQNTwy7y2VA26OvgsxfOg8b5PtrbnmaefjftE2d5QBfyGTt8A9zyxX3etUzHU8FbpOYnXrg+zu9hGgIsa9jArPIiu"
            "ZlngYVLvVhh/+mqT+Ahbxz9fEygz3syWgHu/rXU0l8CMjgJjJUKS5w8roNlcKEI63kq+D0SeJhXsfY62Rzaf69c0EiZbkvkJ"
            "GaR+M/B/HkSdcPQq9NU1o9i2u7IwSktkmrSbNK1+EsjS9aW+zyCYRTYf+N+MIcaG9R++MWWjRbdWjtO0M1+n6Hkppbv9gsOI"
            "f8neVAZpvfZoIDDDSb5jQDSlnGeI1ogK5PayWCPeUPmJlCjEg5R7AA=="
        ),
    ),
    "P-256": (
        b"""-----BEGIN PUBLIC KEY-----
MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEGHIqwJqXu8R+umvjpeA4jO9W+2vD
xyaoaPCuJRX0PTeYKDJF9xue3zCl/+R8XgFO0UlEbLIVx+zqXE4xCoCAWQ==
-----END PUBLIC KEY-----
""",
        b64decode("MEUCIAouVH+ToG3EIOHByKE1ZazroizR3u3fDYod8QX0DHorAiEA5hmwQUhd/UPTdVUFCUEHAtxHLz0Hsgeez3mIBFjQtAA="),
    ),
    "P-521": (
        b"""-----BEGIN PUBLIC KEY-----
MIGbMBAGByqGSM49AgEGBSuBBAAjA4GGAAQBop8/p2511EqPADeLKNzEOUG3ebnY
wKyRO7ypPZ651Fr8WA0WUKX2HSHXmk6XQ5fT/dtMXhehDg63SRyZK95JuTIBdTiL
RnSpONIqA2aTyi26lujUhKCR+7uAX3ajFeiyCSlEgULOq/GsVrIuyIjeI1vbaCto
alePPQjoJ0Z5lMsKzIM=
-----END PUBLIC KEY-----
""",
        b64decode(
            "MIGHAkIBzeeRUTvGwECteKBjST6SRtYvlyciifrQWQrERibC+l0Kz5qFzYIa9qtcN0Fz/B89oRgwwcYMLNgrzD1WxulPIw8C"
            "QWtPqn4qOxVDPJNUDNpxnpfDZ6k1ElU02/WAJHrsyGYHVEMQNkmssWmlHrEe0eITjMvge1pgTLpDPURVB4tD7e0A"
        ),
    ),
}


def run_cli(*args, encoding="utf-8"):
    return subprocess.run(
        [sys.executable, SCRIPT, *args],
        capture_output=True,
        env=dict(os.environ, PYTHONIOENCODING=encoding),
        timeout=60,
    )


def check_verify(binary, public_key, valid, encoding="utf-8"):
    result = run_cli("--verify", binary, "--pubkey", public_key, encoding=encoding)
    assert result.returncode == (0 if valid else 1), result
    assert (b"SUCCESSFUL" if valid else b"FAILED") in result.stdout, result
    assert b"Traceback" not in result.stderr, result


@pytest.fixture(params=["RSA", "P-256"])
def signed_firmware(tmp_path, request):
    if request.param == "RSA":
        key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    else:
        key = ec.generate_private_key(ec.SECP256R1())

    private = tmp_path / "private.pem"
    public = tmp_path / "public.pem"
    firmware = tmp_path / "firmware.bin"
    signed = tmp_path / "signed.bin"
    private.write_bytes(
        key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption())
    )
    public.write_bytes(
        key.public_key().public_bytes(serialization.Encoding.PEM, serialization.PublicFormat.SubjectPublicKeyInfo)
    )
    firmware.write_bytes(FIRMWARE)
    result = run_cli("--bin", firmware, "--key", private, "--out", signed)
    assert result.returncode == 0, result
    return signed, public, request.param


def test_valid(signed_firmware):
    signed, public, _ = signed_firmware
    check_verify(signed, public, True)


def test_tampered_firmware(signed_firmware):
    signed, public, _ = signed_firmware
    signed.write_bytes(b"X" + signed.read_bytes()[1:])
    check_verify(signed, public, False)


def test_wrong_key(signed_firmware):
    signed, public, algorithm = signed_firmware
    public.write_bytes(VECTORS[algorithm][0])
    check_verify(signed, public, False)


def test_legacy_stdout_encoding(signed_firmware):
    signed, public, _ = signed_firmware
    signed = signed.rename(signed.with_name("s\u0131gned.bin"))
    check_verify(signed, public, True, encoding="cp1252")


@pytest.mark.parametrize("algorithm", VECTORS)
def test_trailing_zero(tmp_path, algorithm):
    pem, signature = VECTORS[algorithm]
    assert signature.endswith(b"\x00")
    public = tmp_path / "public.pem"
    signed = tmp_path / "signed.bin"
    public.write_bytes(pem)
    signed.write_bytes(FIRMWARE + signature.ljust(512, b"\x00"))
    check_verify(signed, public, True)


@pytest.mark.parametrize("header", [b"\x30", b"\x30\x82\x01", b"\x31\x01", b"\x30\x80", b"\x30\x82\x02"])
def test_invalid_ecdsa_header(tmp_path, header):
    public = tmp_path / "public.pem"
    signed = tmp_path / "signed.bin"
    public.write_bytes(VECTORS["P-256"][0])
    signed.write_bytes(FIRMWARE + header.ljust(512, b"\x00"))
    check_verify(signed, public, False)


if __name__ == "__main__":
    sys.exit(pytest.main([__file__]))
