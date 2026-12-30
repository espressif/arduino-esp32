"""
Offline Update API validation for tests/validation/ota.

Each of the 7 tests runs one firmware case on the DUT through the selector_dut
fixture in tests/conftest.py. The firmware case name is the test name without the
"test_" prefix, so test_update_begin_abort runs the case update_begin_abort.
tests/conftest.py sends "RUN <case>" before the test body, sends CASE_DONE after
it, and checks "RESULT <case> PASS|FAIL|SKIP".

These cases only touch the local flash, so the host sends no Wi-Fi or HTTP
configuration. After BEGIN the DUT runs the Unity checks of the case and prints
"UNITY_CASE_DONE failures=<n> ignores=<n>". The test fails when any Unity check
failed. The DUT is flashed once for the first test and reused by later tests.
"""

from __future__ import annotations

import re

UNITY_CASE_DONE_RE = re.compile(rb"UNITY_CASE_DONE failures=(\d+) ignores=(\d+)")


def _expect_unity_case_done(selector_dut, timeout: float) -> None:
    """Wait for UNITY_CASE_DONE and fail when the DUT reports Unity failures."""
    match = selector_dut.expect(UNITY_CASE_DONE_RE, timeout=timeout)
    failures = int(match.group(1))
    ignores = int(match.group(2))
    assert failures == 0, f"DUT reported {failures} Unity failure(s) and {ignores} ignore(s)"


def test_update_begin_abort(selector_dut) -> None:
    """Update.begin followed by Update.abort on the local flash."""
    _expect_unity_case_done(selector_dut, timeout=30)


def test_update_error_no_begin(selector_dut) -> None:
    """Update.write without Update.begin returns 0."""
    _expect_unity_case_done(selector_dut, timeout=30)


def test_update_md5_check(selector_dut) -> None:
    """Update.setMD5 on an active update session."""
    _expect_unity_case_done(selector_dut, timeout=30)


def test_update_sha256_format(selector_dut) -> None:
    """Update.setSHA256 accepts a 64-character hex digest and rejects non-hex input."""
    _expect_unity_case_done(selector_dut, timeout=30)


def test_update_sha256_roundtrip(selector_dut) -> None:
    """Local begin/write/end round trip with correct and wrong SHA-256 digests."""
    _expect_unity_case_done(selector_dut, timeout=30)


def test_update_sha512_format(selector_dut) -> None:
    """Update.setSHA512 accepts a 128-character hex digest and rejects non-hex input."""
    _expect_unity_case_done(selector_dut, timeout=30)


def test_update_sha512_roundtrip(selector_dut) -> None:
    """Local begin/write/end round trip with correct and wrong SHA-512 digests."""
    _expect_unity_case_done(selector_dut, timeout=30)
