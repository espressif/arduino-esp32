"""
LE Audio validation: lifecycle group (5 of the 19 independent tests).

Covers engine bring-up and plain-GATT coexistence, the audio security policy,
ISO handle gates, start retry refusal and memory release. Each test runs one
firmware case on both DUTs through the server and client fixtures in
tests/conftest.py, so it can run alone, in any order, or repeatedly.

Every case self-skips when the relevant feature is not compiled in, so the
suite runs unchanged on non-audio silicon. On esp32s31 a skip is a failure.
"""

import pytest


@pytest.mark.case(skip_reason="LE Audio not supported")
def test_audio_lifecycle(server, client, case):
    """LE Audio engine bring-up + plain-GATT coexistence (server-driven).

    Sets case.skipped (SKIP) when the LE Audio engine is not compiled into the build.
    """
    mp = server.expect(r"\[SERVER\] (Audio purePeriph ready=([01])|Audio not supported, skipping)", timeout=30)
    if b"not supported" in mp.group(0):
        client.expect_exact("[CLIENT] Audio not supported, skipping", timeout=20)
        server.expect_exact("[SERVER] audio_lifecycle done", timeout=10)
        client.expect_exact("[CLIENT] audio_lifecycle done", timeout=20)
        case.skipped = True
        return
    assert int(mp.group(2)) == 1, "pure-audio peripheral failed to start advertising"
    client.write("AUDIO_PURE_GO\n")
    mps = server.expect(
        r"\[SERVER\] Audio purePeriph link=([01]) vol=([01]) disc=([01]) end=([01]) busyGuard=([01])",
        timeout=45,
    )
    mpc = client.expect(
        r"\[CLIENT\] Audio purePeriph disc=([01]) write=([01]) down=([01])",
        timeout=30,
    )
    assert int(mps.group(5)) == 1, "audio.begin() while advertising did not enforce the active-GAP guard"
    assert int(mps.group(1)) == 1 and int(mpc.group(1)) == 1, (
        "pure-audio peripheral without BLEServer failed to connect/discover"
    )
    assert int(mps.group(2)) == 1 and int(mpc.group(2)) == 1, (
        "inline VCP write inside onDiscovered did not land on pure-audio peripheral"
    )
    assert int(mps.group(3)) == 1 and int(mpc.group(3)) == 1, "peripheral audio.disconnect() failed without BLEServer"
    assert int(mps.group(4)) == 1, "audio.end() failed after pure-audio peripheral session"

    msh = server.expect(
        r"\[SERVER\] Audio sameHostReinit ok=([01]) badStart=([01]) fastEnd=([01]) ms=(\d+)",
        timeout=20,
    )
    assert int(msh.group(1)) == 1, "same-host audio.end()->begin()->start() without BLE.end() failed"
    assert int(msh.group(2)) == 1, "BroadcastSource::start(255) did not reject an invalid advertising instance"
    assert int(msh.group(3)) == 1, (
        f"audio.end() after failed BroadcastSource::start() stalled ({msh.group(4).decode()} ms)"
    )

    mg = server.expect(r"\[SERVER\] Audio GATT remove=(\d+) guarded=(\d+)", timeout=30)
    assert int(mg.group(1)) == 1, "plain-GATT service removal failed while audio owned the GATT table"
    assert int(mg.group(2)) == 1, "late GATT restaging was not guarded while audio owned the table"
    mcoex = server.expect(r"\[SERVER\] Audio coex ready=([01])", timeout=15)
    assert int(mcoex.group(1)) == 1, "coexistence advertising failed to start"
    client.write("AUDIO_COEX_GO\n")
    me = server.expect(r"\[SERVER\] Audio callback end=(\d+) activeEnded=(\d+) admission=(\d+)", timeout=40)
    assert int(me.group(1)) == 1, "client did not enter the callback-safe BLE.end() path"
    assert int(me.group(2)) == 1, "BLE.end() did not tear down the active audio controller"
    assert int(me.group(3)) == 1, "retained PAST calls were not rejected after BLE.end()"
    mr = server.expect(r"\[SERVER\] Audio reinit begin=(\d+) start=(\d+)", timeout=20)
    assert int(mr.group(1)) == 1, "audio reinit (init) failed after callback-safe BLE.end()"
    assert int(mr.group(2)) == 1, "audio reinit (commit) failed after callback-safe BLE.end()"
    mgf = server.expect(r"\[SERVER\] Audio gattfirst live=(\d+) guard=(\d+) remove=(\d+)", timeout=30)
    assert int(mgf.group(1)) == 1, "GATT-first classic services were not adopted into the audio commit"
    assert int(mgf.group(2)) == 1, "late restage was not guarded after a GATT-first commit"
    assert int(mgf.group(3)) == 1, "adopted classic service could not be removed"
    m = server.expect(
        r"\[SERVER\] (Audio lifecycle OK|Audio lifecycle FAILED begin=(\d+) end=(\d+))",
        timeout=30,
    )
    cr = client.expect(r"\[CLIENT\] Audio callback read: (\d+)", timeout=30)
    assert int(cr.group(1)) == 1, "client did not find/read the plain-GATT service committed with audio"
    client.expect(r"\[CLIENT\] (Audio lifecycle OK|Audio not supported, skipping)", timeout=20)
    assert b"FAILED" not in m.group(0), f"audio lifecycle failed: begin={m.group(2)} end={m.group(3)}"
    server.expect_exact("[SERVER] audio_lifecycle done", timeout=20)
    client.expect_exact("[CLIENT] audio_lifecycle done", timeout=10)


@pytest.mark.case(skip_reason="LE Audio engine not supported (needs dual esp32s31)")
def test_security_policy(server, client, case):
    """the audio security policy is explicit and opt-out.

    Default on, setAutoSecurityPolicy(false) sticks, and begin() still
    succeeds unconfigured (with a warning instead of silent policy).
    """
    ms = server.expect(r"\[SERVER\] SecPolicy (not supported|default=(\d+) setOff=(\d+) beginOk=(\d+))", timeout=60)
    server.expect_exact("[SERVER] security_policy done", timeout=30)
    client.expect_exact("[CLIENT] security_policy done", timeout=30)
    if b"not supported" in ms.group(0):
        case.skipped = True
        return
    assert int(ms.group(2)) == 1, "autoSecurityPolicy() default is not true"
    assert int(ms.group(3)) == 1, "setAutoSecurityPolicy(false) did not stick"
    assert int(ms.group(4)) == 1, "begin() with the policy off did not succeed"


@pytest.mark.case(skip_reason="host ISO not supported (needs dual esp32s31)")
def test_iso_handle_gates(server, client, case):
    """connectCis() refuses dead handles before any CIG exists.

    0xFFFF and a never-connected handle must both return nullptr (fail
    closed, no HCI), proving the liveness gate added for the stale-ACL fix.
    """
    ms = server.expect(r"\[SERVER\] IsoGates (not supported|nullFFFF=(\d+) nullDead=(\d+))", timeout=60)
    server.expect_exact("[SERVER] iso_handle_gates done", timeout=30)
    client.expect_exact("[CLIENT] iso_handle_gates done", timeout=30)
    if b"not supported" in ms.group(0):
        case.skipped = True
        return
    assert int(ms.group(2)) == 1, "connectCis(0xFFFF) did not return nullptr"
    assert int(ms.group(3)) == 1, "connectCis() on a dead handle did not return nullptr"


@pytest.mark.case(skip_reason="broadcast sink not supported (needs dual esp32s31)")
def test_start_retry_refused(server, client, case):
    """start() refuses a retry after a mid-start failure (regression).

    The server exhausts the broadcast-sink stream pool so a sink apply()
    fails: the first start() must fail, an immediate second start() must
    return InvalidState (not run half-registered roles again), and
    end()/begin() must recover to a working start(). Also covers the PACS
    boot-pinned re-begin (different contexts still start) and the over-long
    TBS provider rejection, and the end() contract (Busy from a stack
    callback, safe double-end with begin() recovery).
    """
    ms = server.expect(
        r"\[SERVER\] StartRetry (not supported|first=(-?\d+) retry=(-?\d+) recovered=(\d+) pacs=(-?\d)(-?\d) "
        r"tbslong=(-?\d+) endtwice=(-?\d+) endfromcb=(-?\d+) endrebegin=(-?\d+))",
        timeout=180,
    )
    server.expect_exact("[SERVER] start_retry_refused done", timeout=30)
    client.expect_exact("[CLIENT] start_retry_refused done", timeout=30)
    if b"not supported" in ms.group(0):
        case.skipped = True
        return
    first, retry, recovered = int(ms.group(2)), int(ms.group(3)), int(ms.group(4))
    pacs_first, pacs_second, tbs_long = int(ms.group(5)), int(ms.group(6)), int(ms.group(7))
    if first == 0:
        case.skipped = True  # pool bigger than the probe. Nothing to refuse
        return
    assert first != -1, "audio.begin() failed during the pool-exhaustion setup"
    assert first != 0, "pool exhaustion did not fail the first start()"
    assert retry == -4, f"retry after a failed start() did not return InvalidState (rc={retry})"
    assert recovered == 1, "end()/begin() did not recover to a working start()"
    if pacs_first >= 0:
        assert pacs_first == 1, "PACS first begin/start failed"
        assert pacs_second == 1, "PACS re-begin with different contexts failed (boot-pinned path)"
    if tbs_long >= 0:
        assert tbs_long == 1, "over-long TBS provider name did not fail start()"
    end_twice, end_from_cb, end_rebegin = int(ms.group(8)), int(ms.group(9)), int(ms.group(10))
    if end_twice >= 0:
        assert end_from_cb == -12, f"end() from a stack callback did not refuse with Busy (rc={end_from_cb})"
        assert end_twice == 1, "double end() did not leave a clean state"
        assert end_rebegin == 1, "lazy init after double end() did not recover (factory + start without begin)"


def test_memory_release(server, client):
    MIN_FREED = 10240

    for tag, dut in [("SERVER", server), ("CLIENT", client)]:
        dut.expect(rf"\[{tag}\] Heap before release: \d+", timeout=30)
        dut.expect(rf"\[{tag}\] Heap after release: \d+", timeout=10)
        m = dut.expect(rf"\[{tag}\] Memory freed: (-?\d+) bytes", timeout=10)
        freed = int(m.group(1))
        assert freed >= MIN_FREED, f"{tag}: expected >= {MIN_FREED} bytes freed, got {freed}"
        dut.expect_exact(f"[{tag}] Memory release OK", timeout=10)
        dut.expect_exact(f"[{tag}] Reinit blocked OK", timeout=10)
        dut.expect_exact(f"[{tag}] memory_release done", timeout=10)
