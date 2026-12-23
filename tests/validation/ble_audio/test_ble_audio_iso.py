"""
LE Audio validation: ISO group (4 of the 19 independent tests).

Covers the BLEIso CIS and BIS transports, stereo broadcast and the broadcast
start/stop race. Each test runs one firmware case on both DUTs through the
server and client fixtures in tests/conftest.py, so it can run alone, in any
order, or repeatedly.

Every case self-skips when the relevant feature is not compiled in, so the
suite runs unchanged on non-audio silicon. On esp32s31 a skip is a failure.
"""

import pytest
import logging

LOGGER = logging.getLogger(__name__)


@pytest.mark.case(skip_reason="host ISO not supported (needs dual esp32s31)")
def test_iso_cis(server, client, case):
    """BLEIso CIS transport integrity (server = Peripheral, client = Central).

    The CIS is bidirectional: the Central streams to the Peripheral and the
    Peripheral streams back. The client then repeats the transport on the ISO
    host the LE Audio engine owns, releases that host with the CIG still
    allocated, and brings up one more CIS on the host it re-claims. Sets
    case.skipped (SKIP) when host ISO is not compiled into either build (the only rig
    that truly runs this is a dual-ISO esp32s31<->esp32s31 pair).
    """
    msh = client.expect(
        r"\[CLIENT\] IsoCis (not supported|sharedhost=(\d+) sharedcis=(\d+) sharedsdu=(\d+) "
        r"groupdrop=(\d+) hostbusy=(\d+) rehandover=(\d+))",
        timeout=120,
    )
    client_iso = b"not supported" not in msh.group(0)
    mc = None
    if client_iso:
        mc = client.expect(
            r"\[CLIENT\] IsoCis result connected=(\d+) sent=(\d+) received=(\d+) lifecycle=(\d+)",
            timeout=30,
        )
    server.write("SERVER_RELEASE\n")
    ms = server.expect(
        r"\[SERVER\] IsoCis (not supported|result connected=(\d+) received=(\d+) returned=(\d+) "
        r"lifecycle=(\d+) connects=(\d+))",
        timeout=60,
    )
    server.expect_exact("[SERVER] iso_cis done", timeout=60)
    client.expect_exact("[CLIENT] iso_cis done", timeout=60)

    if b"not supported" in ms.group(0) or not client_iso:
        case.skipped = True
        return

    received = int(ms.group(3))
    returned = int(ms.group(4))
    sent = int(mc.group(2))
    returned_rx = int(mc.group(3))
    assert int(ms.group(5)) == 1, "server BLE.end() did not release standalone ISO ownership"
    assert int(mc.group(4)) == 1, "client BLE.end() did not release standalone ISO ownership"
    assert sent > 0, "CIS Central sent no SDUs"
    assert received > 0, f"CIS Peripheral received no SDUs (Central sent {sent})"
    assert returned > 0, "CIS Peripheral sent no SDUs back"
    assert returned_rx > 0, f"CIS Central received no SDUs back (Peripheral sent {returned})"

    # Shared-host handover: raw CIS on the ISO host the LE Audio engine owns,
    # then the engine releases that host while the CIG is still allocated.
    assert int(msh.group(2)) == 1, "LE Audio engine did not claim the ISO host for the shared-host stage"
    assert int(msh.group(3)) == 1, "CIS did not come up on the audio-owned ISO host"
    assert int(msh.group(4)) > 0, "no SDUs were sent on the audio-owned ISO host"
    assert int(msh.group(5)) == 1, "iso.end() did not drop the CIG created on the shared host"
    # hostbusy is informational: this IDF refuses to release the shared host
    # while a CIG slot is allocated (bt_le_iso_report_busy() counts them).
    assert int(msh.group(7)) == 1, (
        "connectCis() came back empty after the audio engine released the shared ISO host: "
        "a CIG handle survived the release and was terminated on freed state"
    )
    assert int(ms.group(6)) >= 3, f"server accepted {int(ms.group(6))} CISes; expected one per client handover stage"


@pytest.mark.case(skip_reason="host ISO not supported (needs dual esp32s31)")
def test_iso_bis(server, client, case):
    """BLEIso BIS transport integrity (server = Broadcaster, client = Receiver).

    Sets case.skipped (SKIP) when host ISO or BLE5 is not compiled into either build.
    """
    mc = client.expect(
        r"\[CLIENT\] IsoBis (not supported|result synced=(\d+) received=(\d+) lifecycle=(\d+))", timeout=90
    )
    server.write("SERVER_RELEASE\n")
    ms = server.expect(
        r"\[SERVER\] IsoBis (not supported|result connected=(\d+) sent=(\d+) lifecycle=(\d+))", timeout=60
    )
    server.expect_exact("[SERVER] iso_bis done", timeout=40)
    client.expect_exact("[CLIENT] iso_bis done", timeout=40)

    if b"not supported" in ms.group(0) or b"not supported" in mc.group(0):
        case.skipped = True
        return

    sent = int(ms.group(3))
    received = int(mc.group(3))
    assert int(ms.group(4)) == 1, "server BLE.end() did not release standalone ISO over a live BIG"
    assert int(mc.group(4)) == 1, "client BLE.end() did not release standalone ISO over a live BIG"
    assert sent > 0, "BIS Broadcaster streamed no SDUs"
    assert received > 0, f"BIS Receiver received no SDUs (Broadcaster sent {sent})"


@pytest.mark.case(skip_reason="broadcast source/sink not supported (needs dual esp32s31)")
def test_stereo_broadcast(server, client, case):
    """Stereo Auracast: 2 BIS (front left + front right) from source to sink.

    The server streams 0x11-filled SDUs on the left BIS and 0x22 on the right.
    the client syncs both BISes and counts SDUs per channel, checking the
    pattern so swapped or merged channels fail. Sets case.skipped (SKIP) when the
    broadcast source or sink is not compiled into a build.
    """
    ms = server.expect(r"\[SERVER\] Stereo (not supported|result bis=(\d+) sent=(\d+) ms=(\d+) rate=(\d+))", timeout=90)
    mc = client.expect(
        r"\[CLIENT\] Stereo (not supported|result left=(\d+) right=(\d+) mismatched=(\d+) cb=(\d+) cleared=(\d+))",
        timeout=120,
    )
    server.expect_exact("[SERVER] stereo_broadcast done", timeout=40)
    client.expect_exact("[CLIENT] stereo_broadcast done", timeout=40)

    if b"not supported" in ms.group(0) or b"not supported" in mc.group(0):
        case.skipped = True
        return

    bis, sent, elapsed, rate = int(ms.group(2)), int(ms.group(3)), int(ms.group(4)), int(ms.group(5))
    left, right, mismatched, cb_hits, cleared = (int(mc.group(i)) for i in range(2, 7))
    LOGGER.info(
        "stereo_broadcast: bis=%d sent=%d ms=%d rate=%d/s left=%d right=%d mismatched=%d cb=%d cleared=%d",
        bis,
        sent,
        elapsed,
        rate,
        left,
        right,
        mismatched,
        cb_hits,
        cleared,
    )
    assert bis == 2, f"source created {bis} BIS instead of 2"
    assert left > 0 and right > 0, f"sink did not receive both channels (left={left}, right={right})"
    assert mismatched == 0, f"{mismatched} SDUs arrived on the wrong channel"
    assert elapsed > 0 and rate >= 150, f"broadcast throughput too low: {rate} SDUs/s over {elapsed} ms"
    assert cb_hits > 0, "the churned BIS stream callback was never invoked"
    assert cleared == 1, "clearing callbacks from inside onStarted did not run"


@pytest.mark.case(skip_reason="broadcast source not supported (needs dual esp32s31)")
def test_broadcast_stop_race(server, client, case):
    """BroadcastSource start()/stop() race (regression).

    The server stops a broadcast source immediately after every start(), five
    times, without waiting for the BIG to come up: stop() must wait out the
    asynchronous start, return OK each round, fire onStopped for every
    terminated BIG, and leave the role able to run one clean streaming session
    afterward (which also proves the advertising instance was released).
    Server-side stress. The client only observes.
    """
    ms = server.expect(
        r"\[SERVER\] StopRace (not supported|result races=(\d+) startOk=(\d+) stopOk=(\d+) "
        r"stoppedEv=(\d+) clean=([01]))",
        timeout=90,
    )
    server.expect_exact("[SERVER] broadcast_stop_race done", timeout=30)
    client.expect_exact("[CLIENT] broadcast_stop_race done", timeout=30)
    if b"not supported" in ms.group(0):
        case.skipped = True
        return
    races, ok_start, ok_stop = int(ms.group(2)), int(ms.group(3)), int(ms.group(4))
    stopped_ev, clean = int(ms.group(5)), int(ms.group(6))
    assert races == 5, f"expected 5 start/stop rounds, got {races}"
    assert ok_start == races, f"{races - ok_start} start() calls failed during the race"
    assert ok_stop == races, f"{races - ok_stop} stop() calls failed during the race"
    assert stopped_ev >= races, f"only {stopped_ev} onStopped events for {races} terminated BIGs"
    assert clean == 1, "the source could not run a clean streaming session after the race"
