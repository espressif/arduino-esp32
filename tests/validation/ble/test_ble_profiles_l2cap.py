"""
BLE validation: profiles and L2CAP group (4 of the 39 independent tests).

Covers the HID smoke test and L2CAP connection-oriented channels, including bulk transfer with reconnect and full-MTU transfers.
Each test runs one firmware case on both DUTs through the server and client
fixtures in tests/conftest.py, so it can run alone, in any order, or repeatedly.

BLE5 and L2CAP cases self-skip on targets or builds without support.
"""

import pytest


def test_hid_smoke(server, client):
    """Case 25: HID-over-GATT spec compliance.

    Verifies all HoGP/HIDS additions:
      * Multiple Report characteristics (input + output) with distinct handles.
      * Boot Keyboard Input/Output caching (same handle on repeated calls).
      * Battery Service discoverable alongside HID Service.
      * Boot Input: Read + Notify properties.
      * Boot Output: Read + Write + WriteNR properties.
      * External Report Reference descriptor on Report Map.
    """
    server.expect_exact("[SERVER] hid_smoke teardown shells=1", timeout=30)
    server.expect_exact("[SERVER] hid_smoke services after begin: 0", timeout=30)
    server.expect_exact("[SERVER] hid_smoke removal shells=1 detachedFactoriesRejected=1", timeout=10)
    server.expect_exact("[SERVER] hid_smoke preRegRejected=4/4", timeout=10)
    server.expect(r"\[SERVER\] hid_smoke hidChars=\d+", timeout=10)

    m_mr = server.expect(r"\[SERVER\] hid_smoke multiReport=([01])", timeout=10)
    assert int(m_mr.group(1)) == 1, "inputReport + outputReport must produce distinct characteristics"

    m_cache = server.expect(r"\[SERVER\] hid_smoke bootCached=([01])", timeout=10)
    assert int(m_cache.group(1)) == 1, "bootInput() must return the same handle on repeated calls"

    server.expect(r"\[SERVER\] hid_smoke bootOut=[01]", timeout=10)
    m_dyn = server.expect(r"\[SERVER\] hid_smoke dynSvcStarted=([01]) handle=(\d+)\r?\n", timeout=10)
    assert int(m_dyn.group(1)) == 1, "dynamic service addition after server.start() failed"
    server.expect(r"\[SERVER\] hid_smoke HID adv ok=[01]", timeout=10)
    server.expect_exact("[SERVER] hid_smoke HID ready", timeout=10)

    client.expect_exact("[CLIENT] hid_smoke HID found", timeout=30)

    m_svcs = client.expect(
        r"\[CLIENT\] hid_smoke services=(\d+) haveHid=([01]) haveBat=([01])",
        timeout=20,
    )
    assert int(m_svcs.group(2)) == 1, "HID Service (0x1812) must be discoverable"
    assert int(m_svcs.group(3)) == 1, "Battery Service (0x180F) must be discoverable"

    m_ch = client.expect(r"\[CLIENT\] hid_smoke hidChars=(\d+)\r?\n", timeout=10)
    assert int(m_ch.group(1)) >= 5, (
        "HID service must expose at least 5 characteristics "
        "(report map, protocol mode, hid info, input report, output report)"
    )

    # These lines come from a single loop over characteristics, so their
    # order follows the GATT table: Report Map (extRefDesc) is registered
    # before Boot Input / Boot Output.
    m_ext = client.expect(r"\[CLIENT\] hid_smoke extRefDesc=([01])", timeout=10)
    assert int(m_ext.group(1)) == 1, "Report Map must have an External Report Reference descriptor (0x2907)"

    client.expect(r"\[CLIENT\] hid_smoke bootIn canRead=[01] canNotify=[01]", timeout=10)
    client.expect(r"\[CLIENT\] hid_smoke bootOut canRead=[01] canWrite=[01] canWriteNR=[01]", timeout=10)

    m_rpt = client.expect(r"\[CLIENT\] hid_smoke reportCount=(\d+)\r?\n", timeout=10)
    assert int(m_rpt.group(1)) >= 2, "Must have at least 2 Report characteristics (input + output)"

    m_boot = client.expect(
        r"\[CLIENT\] hid_smoke bootInOk=([01]) bootOutOk=([01])",
        timeout=10,
    )
    assert int(m_boot.group(1)) == 1, "Boot Keyboard Input must have Read + Notify properties"
    assert int(m_boot.group(2)) == 1, "Boot Keyboard Output must have Read + Write + WriteNR properties"

    client.expect_exact("[CLIENT] hid_smoke dynSvcRead=dyn_svc_ok", timeout=10)
    client.expect_exact("[CLIENT] hid_smoke done", timeout=30)
    server.expect_exact("[SERVER] hid_smoke done", timeout=30)


@pytest.mark.case(skip_reason="L2CAP not supported")
def test_l2cap_coc(server, client, case):
    """Returns True if L2CAP CoC ran, False if skipped."""
    m_server = server.expect(r"\[SERVER\] (L2CAP init OK|L2CAP not supported, skipping)", timeout=20)
    m_client = client.expect(r"\[CLIENT\] (L2CAP init OK|L2CAP not supported, skipping)", timeout=20)
    if b"L2CAP init OK" in m_server.group(0) and b"L2CAP init OK" in m_client.group(0):
        server.expect_exact("[SERVER] L2CAP channel accepted", timeout=15)
        client.expect_exact("[CLIENT] L2CAP channel connected", timeout=15)
        client.expect_exact("[CLIENT] L2CAP sent", timeout=10)
        server.expect_exact("[SERVER] L2CAP received: L2CAP_PING", timeout=15)
        server.expect_exact("[SERVER] L2CAP reply sent", timeout=10)
        m_host_busy = server.expect(r"\[SERVER\] L2CAP hostWriteBusy=([01])", timeout=10)
        assert int(m_host_busy.group(1)) == 1, (
            "host-callback L2CAP write larger than one SDU must return Busy before sending"
        )
        client.expect_exact("[CLIENT] L2CAP received: L2CAP_OK", timeout=15)
        client.expect_exact("[CLIENT] Status: l2cap done", timeout=10)
        return
    case.skipped = True


@pytest.mark.case(skip_reason="L2CAP not supported")
def test_l2cap_bulk_reconnect(server, client, case):
    """Case 28: L2CAP CoC bulk transfer across the credit-stall boundary +
    channel reconnect. Self-skips when L2CAP is unavailable.

    Returns True if the case ran, False if skipped.
    """
    m_s = server.expect(
        r"\[SERVER\] l2cap_bulk_reconnect (L2CAP init OK|L2CAP not supported, skipping)",
        timeout=40,
    )
    if b"not supported" in m_s.group(0):
        server.expect_exact("[SERVER] l2cap_bulk_reconnect done", timeout=15)
        client.expect_exact("[CLIENT] l2cap_bulk_reconnect done", timeout=40)
        case.skipped = True
        return
    server.expect_exact("[SERVER] l2cap_bulk_reconnect oversized MTU rejected=1 heap=1", timeout=15)
    server.expect_exact("[SERVER] l2cap_bulk_reconnect duplicate PSM rejected=1 heap=1", timeout=15)

    m_c = client.expect(
        r"\[CLIENT\] l2cap_bulk_reconnect (L2CAP not supported, skipping|rescan found=[01])",
        timeout=40,
    )
    if b"not supported" in m_c.group(0):
        client.expect_exact("[CLIENT] l2cap_bulk_reconnect done", timeout=15)
        server.expect_exact("[SERVER] l2cap_bulk_reconnect done", timeout=40)
        case.skipped = True
        return

    server.expect_exact("[SERVER] l2cap_bulk_reconnect dropped server handle", timeout=15)
    client.expect_exact("[CLIENT] l2cap_bulk_reconnect stall armed write=1", timeout=15)
    server.expect_exact("[SERVER] l2cap_bulk_reconnect delayed L2CAP accept entered", timeout=15)
    client.write("L2CAP_STALL_GO\n")
    m_timeout = client.expect(
        r"\[CLIENT\] l2cap_bulk_reconnect timeout returned empty=([01]) elapsed=(\d+)", timeout=10
    )
    assert int(m_timeout.group(1)) == 1, "connectL2CAP did not return an empty handle after its timeout"
    server.expect_exact("[SERVER] l2cap_bulk_reconnect delayed L2CAP accept released", timeout=10)
    server.expect_exact("[SERVER] l2cap_bulk_reconnect L2CAP channel accepted count=1", timeout=10)
    server.expect_exact("[SERVER] l2cap_bulk_reconnect L2CAP channel disconnected count=1", timeout=10)
    client.write("L2CAP_CLEANUP_GO\n")
    m_abandoned = client.expect(
        r"\[CLIENT\] l2cap_bulk_reconnect abandoned clean=([01]) elapsed=(\d+) write=([01])", timeout=10
    )
    assert int(m_abandoned.group(1)) == 1, (
        "late L2CAP connect cleanup corrupted state or returned outside the timeout window"
    )
    assert int(m_abandoned.group(3)) == 1, "failed to arm the delayed-peer L2CAP timeout scenario"
    client.expect_exact("[CLIENT] l2cap_bulk_reconnect L2CAP channel connected", timeout=30)
    # Bulk SDU must arrive intact (server echoes the accumulated byte count once
    # it reaches the target, proving credit replenishment mid transfer worked).
    m_ack = client.expect(r"\[CLIENT\] l2cap_bulk_reconnect bulkAck ok=([01]) total=(\d+)", timeout=60)
    assert int(m_ack.group(1)) == 1, f"L2CAP bulk transfer size mismatch (server acked {m_ack.group(2).decode()} bytes)"
    server.expect(r"\[SERVER\] l2cap_bulk_reconnect bulk got=\d+", timeout=30)
    server.expect_exact("[SERVER] l2cap_bulk_reconnect single-SDU stall entered", timeout=20)
    client.write("L2CAP_STLD_GO\n")
    server.expect_exact("[SERVER] l2cap_bulk_reconnect single-SDU stall released", timeout=10)
    m_stld = client.expect(
        r"\[CLIENT\] l2cap_bulk_reconnect stalledWrite st1=([01]) st2Ok=([01]) mtu=(\d+) "
        r"st3Timeout=([01]) st3RetryOk=([01]) rxCount=(\d+) seenMask=(\d+) dupMask=(\d+)",
        timeout=20,
    )
    stld_errs = []
    if int(m_stld.group(1)) != 1:
        stld_errs.append("credit-draining SDU before stall failed")
    if int(m_stld.group(2)) != 1:
        stld_errs.append("stalled single-SDU write timed out after NimBLE already accepted the SDU")
    if int(m_stld.group(3)) != 256:
        stld_errs.append(f"getMTU() failed while L2CAP channel was txStalled (got {m_stld.group(3).decode()})")
    if int(m_stld.group(4)) != 1:
        stld_errs.append("subsequent write while txStalled did not block before NimBLE's single TX slot")
    if int(m_stld.group(5)) != 1:
        stld_errs.append("retrying unaccepted SDU after TX_UNSTALLED failed")
    if (int(m_stld.group(6)), int(m_stld.group(7)), int(m_stld.group(8))) != (3, 14, 0):
        stld_errs.append(
            "stalled write retry corrupted/duplicated SDU stream "
            f"(rxCount={m_stld.group(6).decode()} "
            f"seenMask={m_stld.group(7).decode()} dupMask={m_stld.group(8).decode()})"
        )
    assert not stld_errs, "; ".join(stld_errs)
    m_peer = server.expect(r"\[SERVER\] l2cap_bulk_reconnect peer race disconnect=(-?\d+)", timeout=30)
    assert int(m_peer.group(1)) in (0, -12), "host-callback peer disconnect returned an unexpected status"
    m_race = client.expect(
        r"\[CLIENT\] l2cap_bulk_reconnect race clean=([01]) write=(-?\d+) mtu=(\d+) disconnect=(-?\d+)",
        timeout=40,
    )
    assert int(m_race.group(1)) == 1, "L2CAP peer-disconnect race returned a dirty status or corrupted the heap"
    m_churn = client.expect(r"\[CLIENT\] l2cap_bulk_reconnect event churn clean=([01]) count=(\d+)", timeout=90)
    assert int(m_churn.group(1)) == 1 and int(m_churn.group(2)) == 64, (
        "per-channel operation events exhausted or leaked the NPL pool"
    )
    server.expect_exact("[SERVER] l2cap_bulk_reconnect shutdown stall entered", timeout=30)
    client.write("L2CAP_END_GO\n")
    m_end = client.expect(
        r"\[CLIENT\] l2cap_bulk_reconnect end in-flight=([01]) released=([01]) status=(-?\d+)", timeout=15
    )
    assert int(m_end.group(1)) == 1, "BLE.end() was not invoked while the L2CAP write was genuinely in flight"
    assert int(m_end.group(2)) == 1 and int(m_end.group(3)) == -7, (
        "BLE.end() did not release the stalled writer with NotConnected"
    )
    server.expect_exact("[SERVER] l2cap_bulk_reconnect shutdown stall released", timeout=10)
    m_drop = client.expect(r"\[CLIENT\] l2cap_bulk_reconnect final handle drop clean=([01])", timeout=30)
    assert int(m_drop.group(1)) == 1, (
        "dropping the final detached handle raced its queued host callback or corrupted the heap"
    )
    m_shell = client.expect(
        r"\[CLIENT\] l2cap_bulk_reconnect retained clean=([01]) end=(-?\d+)/(\d+)/(-?\d+) rebegin=([01]) "
        r"after=(-?\d+)/(\d+)/(-?\d+)",
        timeout=30,
    )
    assert int(m_shell.group(1)) == 1, "retained L2CAP shell or operation event was unsafe across end/rebegin"
    assert int(m_shell.group(5)) == 1, "BLE rebegin failed after queued L2CAP operation cleanup"
    assert (int(m_shell.group(2)), int(m_shell.group(3)), int(m_shell.group(4))) == (
        -7,
        0,
        -7,
    ), "detached shell status after end was not NotConnected"
    assert (int(m_shell.group(6)), int(m_shell.group(7)), int(m_shell.group(8))) == (
        -7,
        0,
        -7,
    ), "detached shell status after rebegin was not NotConnected"
    # Fresh channel after teardown must ping/pong: the accept path recovered.
    m_re = client.expect(r"\[CLIENT\] l2cap_bulk_reconnect reconnect ok=([01])", timeout=40)
    assert int(m_re.group(1)) == 1, "L2CAP channel reconnect ping/pong failed"
    m_ops = client.expect(r"\[CLIENT\] l2cap_bulk_reconnect operation race ok=([01]) lifecycle=([01])", timeout=10)
    assert int(m_ops.group(1)) == 1 and int(m_ops.group(2)) == 1, "L2CAP operation race/lifecycle regression failed"

    client.expect_exact("[CLIENT] l2cap_bulk_reconnect done", timeout=15)
    server.expect_exact("[SERVER] l2cap_bulk_reconnect done", timeout=130)


@pytest.mark.case(skip_reason="L2CAP not supported")
def test_l2cap_full_mtu(server, client, case):
    """Case 37: concurrent full-MTU writers on one L2CAP CoC channel.

    Packaged NimBLE builds set CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM=1, so two
    CoC channels cannot be open at once. Two writer tasks on the one channel
    still regress the server SDU pool (a 512-byte SDU must fit in one block)
    and TX mbuf ownership on the echo path. Self-skips without L2CAP.

    Returns True if the case ran, False if skipped.
    """
    m_s = server.expect(
        r"\[SERVER\] l2cap_full_mtu (L2CAP init OK|L2CAP not supported, skipping)",
        timeout=40,
    )
    if b"not supported" in m_s.group(0):
        server.expect_exact("[SERVER] l2cap_full_mtu done", timeout=15)
        client.expect_exact("[CLIENT] l2cap_full_mtu done", timeout=40)
        case.skipped = True
        return
    server.expect_exact("[SERVER] l2cap_full_mtu ready", timeout=15)

    m_c = client.expect(
        r"\[CLIENT\] l2cap_full_mtu (?:L2CAP not supported, skipping|rescan found=([01]))",
        timeout=40,
    )
    if b"not supported" in m_c.group(0):
        client.expect_exact("[CLIENT] l2cap_full_mtu done", timeout=15)
        server.expect_exact("[SERVER] l2cap_full_mtu done", timeout=40)
        case.skipped = True
        return
    assert int(m_c.group(1)) == 1, "client did not rediscover the full-MTU L2CAP server"

    client.expect_exact("[CLIENT] l2cap_full_mtu L2CAP channel connected", timeout=30)
    m_client = client.expect(
        r"\[CLIENT\] l2cap_full_mtu result ch=(\d+) sent=(\d+) writeOk=(\d+) echoOk=(\d+) heap=([01])",
        timeout=40,
    )
    assert int(m_client.group(1)) == 1, "expected 1 L2CAP channel (COC_MAX_NUM=1)"
    assert int(m_client.group(2)) == 16, f"expected 16 full-MTU SDUs sent, got {int(m_client.group(2))}"
    assert int(m_client.group(3)) == 16, f"{16 - int(m_client.group(3))} concurrent full-MTU writes failed"
    assert int(m_client.group(4)) == 16, f"only {int(m_client.group(4))} echoed SDUs matched the pattern"
    assert int(m_client.group(5)) == 1, "heap corrupted after concurrent full-MTU L2CAP traffic"

    m_server = server.expect(
        r"\[SERVER\] l2cap_full_mtu result accepts=(\d+) rx=(\d+) rxOk=(\d+) echoOk=(\d+) heap=([01])",
        timeout=20,
    )
    assert int(m_server.group(1)) == 1, f"server accepted {int(m_server.group(1))} channels, expected 1"
    assert int(m_server.group(2)) == 16, f"server received {int(m_server.group(2))} SDUs, expected 16"
    assert int(m_server.group(3)) == 16, "server rejected patterned full-MTU SDUs"
    assert int(m_server.group(4)) == 16, "server failed to echo some full-MTU SDUs"
    assert int(m_server.group(5)) == 1, "server heap corrupted after concurrent full-MTU L2CAP traffic"

    server.expect_exact("[SERVER] l2cap_full_mtu done", timeout=20)
    client.expect_exact("[CLIENT] l2cap_full_mtu done", timeout=15)
