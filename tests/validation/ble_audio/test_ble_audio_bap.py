"""
LE Audio validation: BAP group (4 of the 19 independent tests).

Covers BAP unicast and broadcast, the LC3 loopback and the CAP handover. Each
test runs one firmware case on both DUTs through the server and client
fixtures in tests/conftest.py, so it can run alone, in any order, or repeatedly.

Every case self-skips when the relevant feature is not compiled in, so the
suite runs unchanged on non-audio silicon. On esp32s31 a skip is a failure.
"""

import pytest
import logging

LOGGER = logging.getLogger(__name__)


@pytest.mark.case(skip_reason="LE Audio engine not supported (needs dual esp32s31)")
def test_bap_unicast(server, client, case):
    """BAP unicast transport integrity (server = Unicast Server, client = Unicast Client).

    The client runs the full BAP setup and streams transparent SDUs to the
    server's sink ASE over a CIS. Sets case.skipped (SKIP) when the LE Audio engine
    is not compiled into either build (only a dual-audio esp32s31 pair runs it).
    """
    ms = server.expect(r"\[SERVER\] BapUnicast (not supported|ready)", timeout=120)
    if b"not supported" in ms.group(0):
        client.expect(
            r"\[CLIENT\] BapUnicast (not supported|result streaming=(\d+) sent=(\d+) presets=(\d+))", timeout=120
        )
        server.expect_exact("[SERVER] bap_unicast done", timeout=40)
        client.expect_exact("[CLIENT] bap_unicast done", timeout=40)
        case.skipped = True
        return

    # The server's unicast advertising is up. Only now let the client scan and
    # connect, so it cannot latch the previous case's advertising.
    client.write("BAP_UNICAST_GO\n")

    m_disc = client.expect(r"\[CLIENT\] BapUnicast disconnect ok=([01]) down=([01])", timeout=20)
    assert int(m_disc.group(1)) == 1, "BLEAudio::disconnect() failed for a live audio link"
    assert int(m_disc.group(2)) == 1, "BLEAudio::disconnect() did not deliver onDisconnected()"
    m_cycles = client.expect(r"\[CLIENT\] BapUnicast disconnectCycles=(\d+)", timeout=40)
    assert int(m_cycles.group(1)) == 2, "repeated audio connect/disconnect cycles failed or leaked"
    client.expect(r"\[CLIENT\] BapUnicast peripheralDisconnect armed h=\d+", timeout=30)
    server.write("SRV_DISC_GO\n")
    m_pdisc_s = server.expect(r"\[SERVER\] BapUnicast peripheralDisconnect ok=([01]) down=([01])", timeout=30)
    assert int(m_pdisc_s.group(1)) == 1 and int(m_pdisc_s.group(2)) == 1, "server peripheral-link disconnect failed"
    m_pdisc_c = client.expect(r"\[CLIENT\] BapUnicast peripheralDisconnect down=([01])", timeout=20)
    assert int(m_pdisc_c.group(1)) == 1, "client did not observe the server-initiated disconnect"
    ms2 = server.expect(r"\[SERVER\] BapUnicast result received=(\d+)", timeout=120)
    mc = client.expect(
        r"\[CLIENT\] BapUnicast (not supported|result streaming=(\d+) sent=(\d+) presets=(\d+) "
        r"restarted=(\d+) resent=(\d+) target=(\d+) other=(\d+))",
        timeout=120,
    )
    server.expect_exact("[SERVER] bap_unicast done", timeout=40)
    client.expect_exact("[CLIENT] bap_unicast done", timeout=40)

    if b"not supported" in mc.group(0):
        case.skipped = True
        return

    received = int(ms2.group(1))
    streaming, sent, presets, restarted, resent, target_accept, other_reject = (int(mc.group(i)) for i in range(2, 9))
    assert presets == 1, "Unicast Client did not find LC3_16_2_1 in the server's sink PACS"
    assert streaming == 1, "unicast stream never reached Streaming on the client"
    assert sent > 0, "Unicast Client sent no SDUs"
    assert received > 0, f"Unicast Server received no SDUs (Client sent {sent})"
    assert restarted == 1 and resent > 0, (
        f"a second unicast session on the same peer failed (restarted={restarted}, resent={resent})"
    )
    assert target_accept == 1 and other_reject == 1, (
        f"target-aware connect mismatch (target={target_accept}, other_reject={other_reject})"
    )


@pytest.mark.case(skip_reason="LE Audio engine not supported (needs dual esp32s31)")
def test_bap_broadcast(server, client, case):
    """BAP broadcast transport integrity (server = Broadcast Source, client = Broadcast Sink).

    The server announces an Auracast broadcast (ext + periodic adv + BASE) and
    streams transparent SDUs over a BIG. The client scans, PA-syncs, syncs the
    BIG, and counts SDUs received. Sets case.skipped (SKIP) when the LE Audio engine
    is not compiled into either build (only a dual-audio esp32s31 pair runs it).
    """
    mc = client.expect(
        r"\[CLIENT\] BapBroadcast (not supported|result received=(\d+) base=(\d+) lifecycle=(\d+))", timeout=120
    )
    server.write("SERVER_RELEASE\n")
    ms = server.expect(r"\[SERVER\] BapBroadcast (not supported|result sent=(\d+) lifecycle=(\d+))", timeout=90)
    server.expect_exact("[SERVER] bap_broadcast done", timeout=40)
    client.expect_exact("[CLIENT] bap_broadcast done", timeout=40)

    if b"not supported" in ms.group(0) or b"not supported" in mc.group(0):
        case.skipped = True
        return

    sent = int(ms.group(2))
    received = int(mc.group(2))
    base = int(mc.group(3))
    assert int(ms.group(3)) == 1, "server BLE.end() did not release audio over a live BIG"
    assert int(mc.group(4)) == 1, "client BLE.end() did not release audio over a live BIG"
    assert sent > 0, "Broadcast Source streamed no SDUs"
    assert base == 1, "Broadcast Sink never reported the source's BASE (onBaseReceived)"
    assert received > 0, f"Broadcast Sink received no SDUs (Source sent {sent})"


@pytest.mark.case(skip_reason="LC3 codec not supported (needs esp_audio_codec on dual esp32s31)")
def test_lc3_loopback(server, client, case):
    """End-to-end LC3 audio path (client Recorder -> CIS -> server Player).

    Round 0 streams LC3_16_2_1 for ~4 s. Round 1 soaks LC3_441_2_1 for ~15 s
    (framed SDUs, 10884 us interval). The client also injects a TX stall in
    round 0 (blocked controller releases must resync via txStalls and resume)
    and checks per-round PACS preset coverage via onDiscovered. The server
    runs a Goertzel tone detector over the decoded PCM (the client sends a
    sine at exactly fs/16): most of the energy must sit in the tone bin,
    proving the received audio is the transmitted waveform and not just
    loud noise.

    Sets case.skipped (SKIP) when the LC3 codec (esp_audio_codec) is not compiled
    into either build. Only a dual-audio esp32s31 pair with the codec runs it.
    """
    mprobe = client.expect(
        r"\[CLIENT\] (LC3Loopback not supported|LC3Stall result stalled=(\d+) resumed=(\d+))", timeout=120
    )
    if b"not supported" in mprobe.group(0):
        server.write("SERVER_RELEASE\n")
        ms = server.expect(r"\[SERVER\] LC3Loopback not supported", timeout=60)
        server.expect_exact("[SERVER] lc3_loopback done", timeout=40)
        client.expect_exact("[CLIENT] lc3_loopback done", timeout=40)
        case.skipped = True
        return
    mstall = mprobe
    mpre0 = client.expect(r"\[CLIENT\] LC3Preset round=0 ok=(\d+)", timeout=30)
    mc0 = client.expect(r"\[CLIENT\] LC3Loopback result streaming=(\d+) sent=(\d+) errors=(\d+)", timeout=60)
    server.write("SERVER_RELEASE\n")
    ms0 = server.expect(
        r"\[SERVER\] LC3Loopback result samples=(\d+) meanamp=(\d+) plc=(\d+) underruns=(\d+) tone=(\d+)",
        timeout=120,
    )
    mpre1 = client.expect(r"\[CLIENT\] LC3Preset round=1 ok=(\d+)", timeout=120)
    mc1 = client.expect(r"\[CLIENT\] LC3Loopback44 result streaming=(\d+) sent=(\d+) errors=(\d+)", timeout=120)
    server.write("SERVER_RELEASE\n")
    ms1 = server.expect(
        r"\[SERVER\] LC3Loopback44 result samples=(\d+) meanamp=(\d+) plc=(\d+) underruns=(\d+) tone=(\d+)",
        timeout=120,
    )
    server.expect_exact("[SERVER] lc3_loopback done", timeout=40)
    client.expect_exact("[CLIENT] lc3_loopback done", timeout=40)

    stalled, resumed = int(mstall.group(2)), int(mstall.group(3))
    assert stalled == 1, "TX-stall injection did not resync (txStalls did not advance)"
    assert resumed == 1, "TX stream did not resume after the stall"
    assert int(mpre0.group(1)) == 1, "round-0 PACS preset not published by the server"
    assert int(mpre1.group(1)) == 1, "round-1 (44.1 kHz) PACS preset not published by the server"
    for label, mc, ms in (("16k", mc0, ms0), ("44k", mc1, ms1)):
        samples = int(ms.group(1))
        meanamp = int(ms.group(2))
        underruns = int(ms.group(4))
        tone = int(ms.group(5))
        streaming = int(mc.group(1))
        encoded = int(mc.group(2))
        errors = int(mc.group(3))
        LOGGER.info(
            "lc3_loopback %s: sent=%d errors=%d samples=%d meanamp=%d plc=%d underruns=%d tone=%d/1000",
            label,
            encoded,
            errors,
            samples,
            meanamp,
            int(ms.group(3)),
            underruns,
            tone,
        )
        assert streaming == 1, f"unicast stream never reached Streaming on the client ({label})"
        assert encoded > 0, f"Recorder sent no LC3 SDUs ({label}, {errors} send errors)"
        assert samples > 0, f"Player decoded no PCM samples ({label})"
        assert underruns == 0, f"Player underran {underruns} times ({label}); the PCM sink is not paced to the stream"
        assert meanamp > 500, f"decoded audio too quiet (meanamp={meanamp}, {label}); tone did not survive LC3"
        assert tone >= 700, (
            f"decoded audio is not the transmitted tone (tone-bin share {tone}/1000, {label}); waveform corrupted"
        )


@pytest.mark.case(skip_reason="CAP handover not supported (needs CONFIG_BT_CAP_HANDOVER on dual esp32s31)")
def test_cap_handover(server, client, case):
    """CAP unicast -> broadcast handover (server = CAP acceptor with a unicast
    server and a delegator broadcast sink, client = CAP initiator).

    The client starts a unicast stream, sends raw SDUs, then hands the session
    over to a broadcast and keeps sending on the same stream handle. The server
    counts SDUs on its unicast and broadcast sink streams separately, so audio
    must arrive on both sides of the handover. Sets case.skipped (SKIP) when CAP
    handover (client) or the acceptor roles (server) are not compiled in.
    """
    mc = client.expect(
        r"\[CLIENT\] CapHandover (not supported|result disc=(\d+) unicast=(\d+) handover=(\d+) "
        r"ucsent=(\d+) bcsent=(\d+) badho=(\d+) badafter=(\d+) ucstopped=(\d+) ucrc=(-?\d+) bcrc=(-?\d+) "
        r"hofail=(\d+) horestart=(\d+))",
        timeout=150,
    )
    server.write("SERVER_RELEASE\n")
    ms = server.expect(
        r"\[SERVER\] CapHandover (not supported|result unicast=(\d+) joined=(\d+) broadcast=(\d+) pba=(\d+))",
        timeout=150,
    )
    server.expect_exact("[SERVER] cap_handover done", timeout=40)
    client.expect_exact("[CLIENT] cap_handover done", timeout=40)

    if b"not supported" in ms.group(0) or b"not supported" in mc.group(0):
        case.skipped = True
        return

    uc_rx, joined, bc_rx, pba = int(ms.group(2)), int(ms.group(3)), int(ms.group(4)), int(ms.group(5))
    disc, unicast, handover, uc_sent, bc_sent, badho, badafter, uc_stopped, uc_rc, bc_rc, ho_fail, ho_restart = (
        int(mc.group(i)) for i in range(2, 14)
    )
    LOGGER.info("cap_handover: ucsent=%d ucrx=%d bcsent=%d bcrx=%d joined=%d", uc_sent, uc_rx, bc_sent, bc_rx, joined)
    assert disc == 1, "CAP initiator did not discover the acceptor (or it has no sink ASE)"
    assert unicast == 1, "CAP unicast start failed"
    assert uc_rx > 0, f"acceptor received no unicast SDUs (initiator sent {uc_sent})"
    assert handover == 1, "handover to broadcast did not complete"
    assert joined == 1, "acceptor never joined the handed-over BIG"
    assert bc_rx > 0, f"acceptor received no broadcast SDUs after the handover (initiator sent {bc_sent})"
    assert pba == 1, "Public Broadcast Announcement build/parse round-trip failed"
    assert badho == 1, "handoverToBroadcast() accepted an invalid advertising instance"
    assert badafter == 1, "a locally failed handover stopped the running unicast session"
    LOGGER.info(
        "cap_handover: ucstop=%d rc=%d bcstop_rc=%d hofail=%d horestart=%d",
        uc_stopped,
        uc_rc,
        bc_rc,
        ho_fail,
        ho_restart,
    )
    assert bc_rc == 0, (
        f"stopBroadcast() after the handover failed (rc={bc_rc}) - source left live instead of Fail-with-retry"
    )
    assert ho_fail == 1, "the forced asynchronous handover failure did not report"
    assert ho_restart == 1, "the initiator could not rebuild unicast after the forced handover failure"
