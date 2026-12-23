"""
LE Audio validation: profiles group (6 of the 19 independent tests).

Covers the control profiles, TMAP/GMAP identity, the Hearing Access Service,
the Broadcast Assistant, CAP broadcast interleave and MICS mute disabled. Each
test runs one firmware case on both DUTs through the server and client
fixtures in tests/conftest.py, so it can run alone, in any order, or repeatedly.

Every case self-skips when the relevant feature is not compiled in, so the
suite runs unchanged on non-audio silicon. On esp32s31 a skip is a failure.
"""

import pytest
import logging

LOGGER = logging.getLogger(__name__)


@pytest.mark.case(skip_reason="LE Audio engine not supported (needs dual esp32s31)")
def test_control_profiles(server, client, case):
    """LE Audio control profiles over one ACL: CAP + VCP + MICP + MCP + CCP.

    The server exposes a full headset-like control surface (CAS+CSIS, VCS,
    MICS, MCS backed by the reference media player, GTBS). The client connects
    once and drives every profile end-to-end. Both client and server outcomes
    are strictly asserted for all five profiles.
    """
    ma = client.expect(
        r"\[CLIENT\] (AsyncError result vcpQ=(\d+) micQ=(\d+) vcpTerms=(\d+) vcpNotConn=(\d+) "
        r"micTerms=(\d+) micNotConn=(\d+) quiet=(\d)(\d+)|ControlProfiles not supported)",
        timeout=120,
    )
    if b"not supported" in ma.group(0):
        mc = ma
    else:
        mc = client.expect(
            r"\[CLIENT\] ControlProfiles (not supported|result cap=(\d+) vcp=(\d+) mic=(\d+) media=(\d+) call=(\d+))",
            timeout=60,
        )
    server.write("SERVER_RELEASE\n")
    ms = server.expect(
        r"\[SERVER\] ControlProfiles (not supported|result volwrites=(\d+) micmutes=(\d+) media=(\d+) calls=(\d+))",
        timeout=120,
    )
    server.expect_exact("[SERVER] control_profiles done", timeout=40)
    client.expect_exact("[CLIENT] control_profiles done", timeout=40)

    if b"not supported" in ms.group(0) or b"not supported" in mc.group(0):
        case.skipped = True
        return

    vol_writes = int(ms.group(2))
    mic_mutes = int(ms.group(3))
    media_cmds = int(ms.group(4))
    call_reqs = int(ms.group(5))
    cap_disc = int(mc.group(2))
    vcp_ok = int(mc.group(3))
    mic_ok = int(mc.group(4))
    media_ok = int(mc.group(5))
    call_ok = int(mc.group(6))
    LOGGER.info(
        "control_profiles: cap=%d vcp=%d/%d mic=%d/%d media=%d/%d call=%d/%d",
        cap_disc,
        vcp_ok,
        vol_writes,
        mic_ok,
        mic_mutes,
        media_ok,
        media_cmds,
        call_ok,
        call_reqs,
    )

    assert cap_disc == 1, "CAP initiator did not discover the acceptor's CAS"
    assert vcp_ok == 1 and vol_writes >= 1, f"VCP round-trip failed (client={vcp_ok}, server_writes={vol_writes})"
    assert mic_ok == 1 and mic_mutes >= 1, f"MICP mute round-trip failed (client={mic_ok}, server_mutes={mic_mutes})"
    assert media_ok == 1 and media_cmds >= 1, (
        f"MCP Play round-trip failed (client={media_ok}, server_cmds={media_cmds})"
    )
    assert call_ok == 1 and call_reqs >= 1, (
        f"CCP Originate round-trip failed (client={call_ok}, server_calls={call_reqs})"
    )
    vcp_q, mic_q = int(ma.group(2)), int(ma.group(3))
    vcp_terms, mic_terms = int(ma.group(4)), int(ma.group(6))
    vcp_quiet, mic_quiet = int(ma.group(8)), int(ma.group(9))
    LOGGER.info(
        "async_error: vcpQ=%d micQ=%d vcpTerms=%d(vcpNotConn=%s) micTerms=%d(micNotConn=%s) quiet=%d%d",
        vcp_q,
        mic_q,
        vcp_terms,
        ma.group(5).decode(),
        mic_terms,
        ma.group(7).decode(),
        vcp_quiet,
        mic_quiet,
    )
    assert vcp_q == 1 and mic_q == 1, "async-error injection did not queue both control writes"
    assert vcp_terms == 1 and mic_terms == 1, "queued control write did not terminate exactly once after disconnect"
    assert vcp_quiet == 1 and mic_quiet == 1, "duplicate terminal arrived after quiescence; exactly-once violated"


@pytest.mark.case(skip_reason="TMAP/GMAP not supported (needs dual esp32s31)")
def test_top_profiles(server, client, case):
    """Top-level profile identity: TMAP and GMAP round-trips.

    The server publishes TMAS (CallTerminal|UnicastMediaReceiver) and GMAS
    (UnicastGameTerminal with the UGT Sink feature). The client discovers both
    and asserts the role and feature bitmasks. When the client build has the
    CSIP coordinator, CAP commander and VCP controller, it also locks and
    releases the server's coordinated set and sets its volume through the
    commander. The server reports the lock changes and the volume it received.
    Sets case.skipped (SKIP) when TMAP/GMAP are not compiled into either build.

    A second round then re-runs the whole cycle after audio.end() -> re-create ->
    audio.begin() on both sides without a BLE restart: the server must
    re-register every role and the client must rediscover GMAP (plus
    CSIP/commander when compiled in) through freshly re-linked callbacks.
    """
    mc = client.expect(
        r"\[CLIENT\] TopProfiles (not supported|result tmap=(-?\d+) gmap=(-?\d+) ugt=(-?\d+))", timeout=120
    )
    if b"not supported" in mc.group(0):
        # Neither side runs a reinit round without the roles. The server
        # never waits in this path, so release and collect its lines as usual.
        server.write("SERVER_RELEASE\n")
        ms = server.expect(
            r"\[SERVER\] TopProfiles (not supported|result done locks=(\d+) volume=(\d+) reinit=(\d+))", timeout=120
        )
        server.expect_exact("[SERVER] top_profiles done", timeout=40)
        case.skipped = True
        return
    # The round-1 set-control line (guard-dependent) is printed before the
    # client tears down. The quiescence barrier below it gates release #1 so
    # the server never re-begins into a busy GAP. Every client wait loop is
    # bounded, so a missing re-registration fails the reinit expects instead
    # of hanging.
    msc = client.expect(
        r"\[CLIENT\] (SetControl result csip=(-?\d+) locked=(\d+) commander=(\d+)|TopProfiles round1 down=([01]))",
        timeout=60,
    )
    if b"SetControl result" in msc.group(0):
        csip_size, locked, commander = int(msc.group(2)), int(msc.group(3)), int(msc.group(4))
        md = client.expect(r"\[CLIENT\] TopProfiles round1 down=([01])", timeout=60)
        LOGGER.info("top_profiles round1 down=%s", md.group(1).decode())
    server.write("SERVER_RELEASE\n")
    msr = server.expect(r"\[SERVER\] TopProfiles reinit ready registered=([01])", timeout=60)
    mc2 = client.expect(r"\[CLIENT\] TopProfiles reinit gmap=(-?\d+) ugt=(-?\d+)", timeout=180)
    gmap_roles2, gmap_ugt2 = int(mc2.group(1)), int(mc2.group(2))
    if b"SetControl result" in msc.group(0):
        msc2 = client.expect(r"\[CLIENT\] TopProfiles reinit csip=(-?\d+)", timeout=40)
        csip_size2 = int(msc2.group(1))
        mcmd2 = client.expect(r"\[CLIENT\] SetControl reinit commander=(\d+)", timeout=40)
        commander2 = int(mcmd2.group(1))
    else:
        csip_size2, commander2 = -1, -1
    client.expect_exact("[CLIENT] top_profiles done", timeout=40)
    server.write("SERVER_RELEASE\n")
    ms = server.expect(r"\[SERVER\] TopProfiles result done locks=(\d+) volume=(\d+) reinit=(\d+)", timeout=120)
    server.expect_exact("[SERVER] top_profiles done", timeout=40)

    if b"SetControl result" in msc.group(0):
        locks, volume = int(ms.group(1)), int(ms.group(2))
        LOGGER.info(
            "set_control: csip=%d locked=%d commander=%d locks=%d volume=%d",
            csip_size,
            locked,
            commander,
            locks,
            volume,
        )
        assert csip_size == 1, f"CSIP coordinator read set size {csip_size}, expected 1"
        assert locked == 1, "CSIP coordinator failed to lock the set"
        assert locks >= 2, f"server saw {locks} lock changes, expected lock + release"
        assert commander == 1, "CAP commander volume procedure failed"
        assert volume == 77, f"server volume is {volume} after the commander set 77"

    tmap_roles = int(mc.group(2))
    gmap_roles = int(mc.group(3))
    gmap_ugt = int(mc.group(4))
    # TMAP CallTerminal=0x02, UnicastMediaReceiver=0x08.
    assert tmap_roles >= 0, "TMAP discovery failed on the client"
    assert (tmap_roles & 0x02) and (tmap_roles & 0x08), f"peer TMAP roles 0x{tmap_roles:02x} missing CT|UMR"
    # GMAP UnicastGameTerminal=0x02. UGT Sink feature=0x04.
    assert gmap_roles >= 0, "GMAP discovery failed on the client"
    assert gmap_roles & 0x02, f"peer GMAP roles 0x{gmap_roles:02x} missing UGT"
    assert gmap_ugt & 0x04, f"peer UGT features 0x{gmap_ugt:02x} missing Sink"
    LOGGER.info("top_profiles: tmap=0x%02x gmap=0x%02x ugt=0x%02x", tmap_roles, gmap_roles, gmap_ugt)
    # Round-2 (reinit) assertions: every callback re-registered after the
    # same-host deinit must work, or discovery observes nothing here.
    assert int(msr.group(1)) == 1, "server failed to re-register roles after audio.end -> audio.begin"
    assert gmap_roles2 >= 0, "GMAP rediscovery failed after client reinit (stale callback link?)"
    assert gmap_roles2 & 0x02, f"peer GMAP roles 0x{gmap_roles2:02x} missing UGT after reinit"
    assert gmap_ugt2 & 0x04, f"peer UGT features 0x{gmap_ugt2:02x} missing Sink after reinit"
    assert int(ms.group(3)) == 1, "server reinit round did not complete"
    if b"SetControl result" in msc.group(0):
        assert csip_size2 == 1, f"CSIP coordinator re-read set size {csip_size2}, expected 1"
        assert commander2 == 1, "CAP commander volume failed after reinit"
    LOGGER.info("top_profiles reinit: gmap=0x%02x ugt=0x%02x", gmap_roles2, gmap_ugt2)


@pytest.mark.case(skip_reason="HAS server/client not supported (needs dual esp32s31)")
def test_hearing_aid(server, client, case):
    """Hearing Access Service round-trip (server publishes a preset list, client
    discovers it, reads the presets, and switches the active one).

    The server registers a binaural hearing aid with three presets and counts
    select requests. The client discovers the HAS, reads the records, and sets
    the active preset to index 2. Sets case.skipped (SKIP) when the HAS server or
    client is not compiled into a build (only a dual-audio esp32s31 pair with
    HAS + HAS client runs it).

    A second round then re-runs discovery after audio.end() -> re-create ->
    audio.begin() on the client without a BLE restart: the controller callback must be
    re-linked on re-registration, or the preset re-read observes nothing.
    """
    mc = client.expect(
        r"\[CLIENT\] HearingAid (not supported|result disc=(\d+) read=(\d+) switched=(\d+))", timeout=120
    )
    if b"not supported" in mc.group(0):
        server.write("SERVER_RELEASE\n")
        ms = server.expect(
            r"\[SERVER\] HearingAid (not supported|result presets=3 selects=(\d+) active=(\d+))", timeout=90
        )
        server.expect_exact("[SERVER] hearing_aid done", timeout=40)
        client.expect_exact("[CLIENT] hearing_aid done", timeout=40)
        case.skipped = True
        return
    # Quiescence barrier like top_profiles: release only after the previous link
    # is fully down.
    md = client.expect(r"\[CLIENT\] HearingAid round1 down=([01])", timeout=60)
    LOGGER.info("hearing_aid round1 down=%s", md.group(1).decode())
    server.write("SERVER_RELEASE\n")
    mc2 = client.expect(r"\[CLIENT\] HearingAid reinit disc=(\d+) read=(\d+)", timeout=120)
    server.write("SERVER_RELEASE\n")
    ms = server.expect(r"\[SERVER\] HearingAid (not supported|result presets=3 selects=(\d+) active=(\d+))", timeout=90)
    server.expect_exact("[SERVER] hearing_aid done", timeout=40)
    client.expect_exact("[CLIENT] hearing_aid done", timeout=40)

    if b"not supported" in ms.group(0) or b"not supported" in mc.group(0):
        case.skipped = True
        return

    disc = int(mc.group(2))
    read = int(mc.group(3))
    switched = int(mc.group(4))
    selects = int(ms.group(2))
    active = int(ms.group(3))
    assert disc == 1, "client failed to discover the peer HAS"
    assert read >= 3, f"expected >= 3 preset records read, got {read}"
    assert switched == 1, "client preset switch was not accepted"
    assert selects >= 1, "server observed no preset select request"
    assert active == 2, f"server active preset should be 2 after the switch, got {active}"
    disc2, read2 = int(mc2.group(1)), int(mc2.group(2))
    assert disc2 == 1, "client failed to rediscover the peer HAS after reinit"
    assert read2 >= 3, f"expected >= 3 preset records re-read after reinit, got {read2}"
    LOGGER.info("hearing_aid reinit: disc=%d read=%d", disc2, read2)


@pytest.mark.case(skip_reason="scan delegator / broadcast assistant not supported (needs dual esp32s31)")
def test_broadcast_assistant(server, client, case):
    """BAP Broadcast Assistant control path (server = Broadcast Sink + Scan
    Delegator, client = assistant).

    The client discovers the server's BASS, runs Remote Scan Started/Stopped,
    adds a source description (no PA/BIS sync requested, so no third device is
    needed), waits for the receive state that reports it, then removes it and
    waits for the removal notification. Sets case.skipped (SKIP) when the scan
    delegator or the assistant is not compiled into a build.
    """
    mc = client.expect(
        r"\[CLIENT\] BroadcastAssistant (not supported|result disc=(\d+) states=(\d+) scan=(\d+) "
        r"added=(\d+) state=(\d+) removed=(\d+) gone=(\d+) stops=(\d+) stopfail=(\d+) again=(\d+))",
        timeout=120,
    )
    server.write("SERVER_RELEASE\n")
    ms = server.expect(r"\[SERVER\] BroadcastAssistant (not supported|result delegator=(\d+))", timeout=120)
    server.expect_exact("[SERVER] broadcast_assistant done", timeout=40)
    client.expect_exact("[CLIENT] broadcast_assistant done", timeout=40)

    if b"not supported" in ms.group(0) or b"not supported" in mc.group(0):
        case.skipped = True
        return

    delegator = int(ms.group(2))
    disc, states, scan, added, state, removed, gone, stops, stopfail, again = (int(mc.group(i)) for i in range(2, 12))
    assert delegator == 1, "server failed to bring up the Broadcast Sink with BASS"
    assert disc == 1, "assistant failed to discover the sink's BASS"
    assert states >= 1, "sink exposes no Broadcast Receive State characteristic"
    assert scan == 1, "Remote Scan Started/Stopped writes were not accepted"
    assert added == 1, "Add Source write was not accepted"
    assert state == 1, "no receive state reported the added source"
    assert removed == 1, "Remove Source write was not accepted"
    assert gone == 1, "the sink did not report the source as removed"
    assert stops == 1 and stopfail == 0, f"stopRemoteScan() was not idempotent (results={stops}, failures={stopfail})"
    assert again == 1, "a repeated stopRemoteScan() did not report success"


@pytest.mark.case(skip_reason="CAP initiator not supported (needs dual esp32s31)")
def test_cap_broadcast_interleave(server, client, case):
    """CAP startBroadcast()/stopBroadcast() vs concurrent stream() (regression).

    The server interleaves five start/stop rounds of a CAP initiator broadcast
    while a separate task hammers streamCount()/stream(). Regression for the
    by-value streams() snapshot and the atomic slot fields: no torn handle,
    no stuck state, and one clean broadcast still runs afterward.
    Server-side stress. The client only observes.
    """
    ms = server.expect(
        r"\[SERVER\] CapBC (not supported|result rounds=(\d+) startOk=(\d+) stopOk=(\d+) "
        r"stoppedEv=(\d+) reads=(\d+) clean=([01]))",
        timeout=90,
    )
    server.expect_exact("[SERVER] cap_broadcast_interleave done", timeout=30)
    client.expect_exact("[CLIENT] cap_broadcast_interleave done", timeout=30)
    if b"not supported" in ms.group(0):
        case.skipped = True
        return
    rounds, ok_start, ok_stop = int(ms.group(2)), int(ms.group(3)), int(ms.group(4))
    stopped_ev, reads, clean = int(ms.group(5)), int(ms.group(6)), int(ms.group(7))
    assert rounds == 5, f"expected 5 start/stop rounds, got {rounds}"
    assert ok_start == rounds, f"{rounds - ok_start} startBroadcast() calls failed during the interleave"
    assert ok_stop == rounds, f"{rounds - ok_stop} stopBroadcast() calls failed during the interleave"
    assert stopped_ev >= rounds, f"only {stopped_ev} onBroadcastStopped events for {rounds} stopped broadcasts"
    assert reads > 0, "the concurrent snapshot reader never ran"
    assert clean == 1, "the initiator could not run a clean broadcast after the interleave"


@pytest.mark.case(skip_reason="MICP device/controller not supported (needs dual esp32s31)")
def test_mic_mute_disabled(server, client, case):
    """MICS mute tri-state and fast unmute refusal.

    The client mutes, the server disables mute, and the client must observe
    unmuted + disabled (not a mute change), have unmute() fail fast with
    InvalidState, and see no asynchronous onResult for the refused write.
    """
    mc = client.expect(
        r"\[CLIENT\] MicDisable (not supported|disabled=(\d+) unmuteRc=(-?\d+) noresult=(\d+))",
        timeout=120,
    )
    ms = server.expect(r"\[SERVER\] MicDisable (not supported|disabled=(\d+))", timeout=60)
    server.expect_exact("[SERVER] mic_mute_disabled done", timeout=30)
    client.expect_exact("[CLIENT] mic_mute_disabled done", timeout=30)
    if b"not supported" in mc.group(0) or b"not supported" in ms.group(0):
        case.skipped = True
        return
    assert int(ms.group(2)) == 1, "server did not report mute disabled"
    assert int(mc.group(2)) == 1, "client did not observe mute disabled on discovery"
    assert int(mc.group(3)) == -4, f"unmute() while disabled did not fail fast with InvalidState (rc={mc.group(3)})"
    assert int(mc.group(4)) == 1, "a refused unmute fired onResult"
