"""
BLE validation: connection group (7 of the 39 independent tests).

Covers PHY and data length updates, reconnect cycles, connection info and parameters, address types, advanced BLE5 features, connection parameter rejection, and BLEStream.
Each test runs one firmware case on both DUTs through the server and client
fixtures in tests/conftest.py, so it can run alone, in any order, or repeatedly.

BLE5 and L2CAP cases self-skip on targets or builds without support.
"""

import pytest


@pytest.mark.case(skip_reason="BLE5 not supported")
def test_ble5_phy_dle(server, client, case):
    """Returns True if BLE5 PHY/DLE ran, False if skipped."""
    m = client.expect(
        r"\[CLIENT\] (PHY update OK|BLE5 PHY/DLE not supported, skipping)",
        timeout=60,
    )
    if b"PHY update OK" in m.group(0):
        client.expect_exact("[CLIENT] DLE set OK", timeout=10)
        return
    case.skipped = True


def test_reconnect(server, client):
    client.expect_exact("[CLIENT] Disconnected for reconnect test", timeout=60)
    server.expect_exact("[SERVER] Client disconnected", timeout=10)

    for i in range(3):
        client.expect_exact(f"[CLIENT] Connect cycle {i + 1}", timeout=30)
        client.expect_exact("[CLIENT] Connected", timeout=20)
        client.expect_exact("[CLIENT] Disconnected", timeout=10)

    client.expect_exact("[CLIENT] All cycles complete", timeout=10)
    # Server callbacks can race relative to client log order. Require both events
    # at least once instead of per-cycle strict alternation.
    server.expect_exact("[SERVER] Client connected", timeout=10)
    server.expect_exact("[SERVER] Client disconnected", timeout=10)

    # App ID boundary stress test (Bluedroid-only)
    m = client.expect(
        r"\[CLIENT\] AppId stress (PASSED|SKIPPED \(NimBLE\)|FAILED.*)",
        timeout=120,
    )
    if b"FAILED" in m.group(0):
        raise RuntimeError(f"App ID stress test failed: {m.group(0).decode()}")
    m_ref = client.expect(
        r"\[CLIENT\] reconnect nimbleRef race supported=([01]) clean=([01]) "
        r"emptyOnConnect=([01]) resetWhileConnected=([01]) reconnect=([01]) connected=([01])",
        timeout=30,
    )
    assert int(m_ref.group(2)) == 1, "NimBLE client keepalive was reset across reconnect"
    m_dfs = client.expect(
        r"\[CLIENT\] reconnect disconnectFailSlot firstFail=([01]) busyDuring=([01]) retryOk=([01]) disconnected=([01])",
        timeout=20,
    )
    assert (
        int(m_dfs.group(1)) == 1 and int(m_dfs.group(2)) == 1 and int(m_dfs.group(3)) == 1 and int(m_dfs.group(4)) == 1
    ), f"disconnect fail wait-slot ordering broken: {m_dfs.group(0).decode().strip()}"


def test_conninfo_and_params(server, client):
    """Case 16: BLEConnInfo matrix + MTU/conn-params callbacks.

    Verifies both sides fire onMtuChanged/onConnParamsUpdate and that
    BLEConnInfo reports sane values (non-zero handle, interval within the
    controller range, encryption flags consistent with the existing bond).
    """
    client.expect_exact("[CLIENT] conninfo_and_params connected", timeout=30)
    client.expect(r"\[CLIENT\] ConnInfo handle=\d+ mtu=\d+ clientMtu=\d+", timeout=10)
    client.expect(r"\[CLIENT\] ConnInfo peerAddr=\S+ handle=\d+", timeout=10)
    client.expect(r"\[CLIENT\] ConnInfo sec enc=[01] auth=[01] bond=[01] keySize=\d+", timeout=10)
    client.expect(r"\[CLIENT\] ConnInfo role central=[01] peripheral=[01]", timeout=10)
    client.expect(r"\[CLIENT\] ConnInfo params interval=\d+ latency=\d+ timeout=\d+", timeout=10)
    client.expect(r"\[CLIENT\] ConnInfo phy tx=\d+ rx=\d+", timeout=10)
    client.expect(r"\[CLIENT\] ConnInfo rssi=-?\d+", timeout=10)
    client.expect(r"\[CLIENT\] UpdateConnParams ok=[01]", timeout=10)
    # The client calls setMTU(247) before connecting and the server setMTU(512),
    # so an ATT MTU exchange MUST happen on every connection and the client's
    # onMtuChanged MUST fire with a negotiated MTU above the 23-byte default.
    # (Regression guard: on Bluedroid the request used to be issued from a GATTC
    # event callback and silently never delivered CFG_MTU_EVT.)
    m_mtu = client.expect(r"\[CLIENT\] MtuChanged seen=([01]) last=(\d+)\r?\n", timeout=10)
    assert int(m_mtu.group(1)) == 1, "client onMtuChanged never fired — MTU exchange did not complete"
    assert int(m_mtu.group(2)) == 247, f"client negotiated MTU {m_mtu.group(2)} != 247 (setMTU(247) ignored?)"
    # Ordering contract (impl/CONTRACT.md "Client MTU exchange"): onMtuChanged
    # must fire after onConnect on both backends.
    m_order = client.expect(r"\[CLIENT\] MtuOrder afterConnect=([01]) mtuSeen=([01])", timeout=10)
    assert int(m_order.group(2)) == 1, "client onMtuChanged never fired — MTU exchange did not complete"
    assert int(m_order.group(1)) == 1, "onMtuChanged fired before onConnect — MTU exchange ordering contract violated"
    m_past = client.expect(
        r"\[CLIENT\] conninfo_and_params past supported=([01])(?: arm=([01]) bogus=([01]) cancel=([01]))?\r?\n",
        timeout=10,
    )
    client_past_supported = int(m_past.group(1))
    if client_past_supported == 1:
        assert int(m_past.group(2)) == 1, "client PAST receive failed for a live connection handle"
        assert int(m_past.group(3)) == 0, "client PAST receive accepted an unknown connection handle"
        assert int(m_past.group(4)) == 1, "client PAST receive cancellation failed"
    m_lookup = client.expect(
        r"\[CLIENT\] conninfo_and_params lookup byAddr=([01]) handles=(\d+) info=([01]) "
        r"volatile=([01]) conns=(\d+) connsOk=([01]) bogus=([01])",
        timeout=10,
    )
    assert int(m_lookup.group(1)) == 1, "client getConnHandle(address) did not return the live client handle"
    assert int(m_lookup.group(2)) >= 1, "client getConnHandles(address) returned no handles"
    assert int(m_lookup.group(3)) == 1, "client getConnInfo(address) did not match the live connection"
    assert int(m_lookup.group(4)) == 1, "client address lookup did not normalize PHY/RSSI"
    assert int(m_lookup.group(5)) >= 1, "client getConnections(address) returned no connection descriptors"
    assert int(m_lookup.group(6)) == 1, "client getConnections(address) did not preserve the central role"
    assert int(m_lookup.group(7)) == 1, "client lookup accepted an unknown peer address"
    if client_past_supported == 1:
        m_past_info = client.expect(r"\[CLIENT\] conninfo_and_params pastInfo arm=([01]) stop=([01])", timeout=10)
        assert int(m_past_info.group(1)) == 1 and int(m_past_info.group(2)) == 1, (
            "client role-aware PAST overload failed"
        )
    else:
        client.expect_exact("[CLIENT] conninfo_and_params pastInfo supported=0", timeout=10)
    m_stale = client.expect(r"\[CLIENT\] conninfo_and_params lookup staleGone=([01])", timeout=10)
    assert int(m_stale.group(1)) == 1, "client lookup retained a stale connection after disconnect"
    # Peer-initiated MTU exchange before CONNECT (issue #13104): the peer can
    # finish the ATT exchange before NimBLE delivers CONNECT. connect() must
    # succeed (BLE_HS_EALREADY is not fatal) and onMtuChanged must not be lost.
    # On Bluedroid the request cannot win that race the same way, so the hook
    # forces the connect-time MTU request to fail instead: connect() must still
    # succeed (no onMtuChanged follows because no exchange is started).
    m_pmtu = client.expect(
        r"\[CLIENT\] conninfo_and_params peerMtuFirst mode=(\S+) connect=([01]) service=([01]) mtu=(\d+) seen=([01]) order=([01])",
        timeout=15,
    )
    pm_mode = m_pmtu.group(1).decode()
    assert pm_mode in ("nimble", "bluedroid-mtu-fail"), f"unexpected peer-first MTU mode: {pm_mode}"
    assert int(m_pmtu.group(2)) == 1, "peer-initiated MTU before CONNECT broke client connect()"
    assert int(m_pmtu.group(3)) == 1, "service discovery failed after a peer-initiated MTU exchange"
    if pm_mode == "nimble":
        assert int(m_pmtu.group(4)) == 247, f"peer-initiated MTU negotiated {m_pmtu.group(4)} != 247"
        assert int(m_pmtu.group(5)) == 1, "onMtuChanged was lost for a peer-initiated MTU completed before CONNECT"
        assert int(m_pmtu.group(6)) == 1, "onMtuChanged fired before onConnect for a peer-initiated MTU"
    else:
        assert int(m_pmtu.group(5)) == 0, "forced connect-time MTU send failure must not produce onMtuChanged"
    client.expect_exact("[CLIENT] conninfo_and_params done", timeout=10)

    server.expect_exact("[SERVER] conninfo_and_params waiting for peer", timeout=15)
    server.expect(r"\[SERVER\] ConnInfo handle=\d+ mtu=\d+", timeout=30)
    server.expect(r"\[SERVER\] ConnInfo peerMtu=\d+", timeout=10)
    server.expect(r"\[SERVER\] ConnInfo sec enc=[01] auth=[01] bond=[01] keySize=\d+", timeout=10)
    server.expect(r"\[SERVER\] ConnInfo role central=[01] peripheral=[01]", timeout=10)
    server.expect(r"\[SERVER\] ConnInfo params interval=\d+ latency=\d+ timeout=\d+", timeout=10)
    server.expect(r"\[SERVER\] ConnInfo addr ota=\S+ id=\S+", timeout=10)
    m_smtu = server.expect(r"\[SERVER\] MtuChanged seen=([01]) last=(\d+)\r?\n", timeout=15)
    assert int(m_smtu.group(1)) == 1, "server onMtuChanged never fired — MTU exchange did not complete"
    assert int(m_smtu.group(2)) == 247, f"server negotiated MTU {m_smtu.group(2)} != 247 (setMTU(247) ignored?)"
    server.expect(r"\[SERVER\] ConnParamsUpdate seen=[01] interval=\d+ latency=\d+ timeout=\d+", timeout=10)
    # getConnInfo(handle) must return a fresh snapshot reflecting the post-exchange
    # MTU/conn-params, reject a bogus handle, and behave the same on both stacks.
    m_gci = server.expect(
        r"\[SERVER\] conninfo_and_params getConnInfo valid=([01]) mtu=(\d+) timeout=(\d+) bogusValid=([01]) "
        r"refreshedMtu=([01]) refreshedParams=([01])",
        timeout=10,
    )
    assert int(m_gci.group(1)) == 1, "getConnInfo(handle) returned an invalid snapshot for a live connection"
    assert int(m_gci.group(4)) == 0, "getConnInfo(bogus handle) unexpectedly returned a valid snapshot"
    assert int(m_gci.group(5)) == 1, "getConnInfo did not reflect the refreshed (post-exchange) MTU"
    assert int(m_gci.group(6)) == 1, "getConnInfo did not reflect the refreshed connection parameters"
    m_past_s = server.expect(
        r"\[SERVER\] conninfo_and_params past supported=([01])(?: arm=([01]) bogus=([01]) cancel=([01]))?\r?\n",
        timeout=10,
    )
    server_past_supported = int(m_past_s.group(1))
    if server_past_supported == 1:
        assert int(m_past_s.group(2)) == 1, "server PAST receive failed for a live connection handle"
        assert int(m_past_s.group(3)) == 0, "server PAST receive accepted an unknown connection handle"
        assert int(m_past_s.group(4)) == 1, "server PAST receive cancellation failed"
    m_lookup_s = server.expect(
        r"\[SERVER\] conninfo_and_params lookup byAddr=([01]) handles=(\d+) hasSelf=([01]) info=([01]) "
        r"volatile=([01]) conns=(\d+) connsOk=([01]) bogus=([01])",
        timeout=10,
    )
    assert int(m_lookup_s.group(1)) == 1, "server getConnHandle(address) did not return the live server handle"
    assert int(m_lookup_s.group(2)) >= 1, "server getConnHandles(address) returned no handles"
    assert int(m_lookup_s.group(3)) == 1, "server getConnHandles(address) omitted the server handle"
    assert int(m_lookup_s.group(4)) == 1, "server getConnInfo(address) did not match the live connection"
    assert int(m_lookup_s.group(5)) == 1, "server address lookup did not normalize PHY/RSSI"
    assert int(m_lookup_s.group(6)) >= 1, "server getConnections(address) returned no connection descriptors"
    assert int(m_lookup_s.group(7)) == 1, "server getConnections(address) did not preserve the peripheral role"
    assert int(m_lookup_s.group(8)) == 1, "server lookup accepted an unknown peer address"
    if server_past_supported == 1:
        m_past_info_s = server.expect(r"\[SERVER\] conninfo_and_params pastInfo arm=([01]) stop=([01])", timeout=10)
        assert int(m_past_info_s.group(1)) == 1 and int(m_past_info_s.group(2)) == 1, (
            "server role-aware PAST overload failed"
        )
    else:
        server.expect_exact("[SERVER] conninfo_and_params pastInfo supported=0", timeout=10)
    server.expect_exact("[SERVER] conninfo_and_params done", timeout=10)


def test_address_types(server, client):
    """Case 17: BTAddress::Type API surface + connection roundtrip per type.

    Verifies every BTAddress::Type enum value is accepted by
    BLE.setOwnAddressType and that the server can advertise + accept a
    connection using at least one of Public/Random. PublicID/RandomID are
    exercised for API surface only (they require LL privacy which is not
    guaranteed on every target).
    """
    for tag, dut in [("SERVER", server), ("CLIENT", client)]:
        dut.expect(rf"\[{tag}\] OwnAddress addr=\S+ type=\d+", timeout=15)
        dut.expect(rf"\[{tag}\] setOwnAddressType\(Public\) ok=[01]", timeout=5)
        dut.expect(rf"\[{tag}\] setOwnAddressType\(Random\) ok=[01]", timeout=5)
        dut.expect(rf"\[{tag}\] setOwnAddressType\(PublicID\) ok=[01]", timeout=5)
        dut.expect(rf"\[{tag}\] setOwnAddressType\(RandomID\) ok=[01]", timeout=5)

    client_success = 0
    for type_name in ("Public", "Random"):
        server.expect(rf"\[SERVER\] address_types set type={type_name} ok=[01]", timeout=10)
        server.expect(rf"\[SERVER\] address_types adv type={type_name} ok=[01]", timeout=10)

        m_scan = client.expect(
            rf"\[CLIENT\] address_types scan type={type_name} hit=([01]) advType=\d+",
            timeout=30,
        )
        hit = int(m_scan.group(1))
        if hit:
            m_conn = client.expect(
                rf"\[CLIENT\] address_types connect type={type_name} ok=([01])",
                timeout=20,
            )
            if int(m_conn.group(1)):
                client.expect(
                    rf"\[CLIENT\] address_types peer type={type_name} addr=\S+ connType=\d+",
                    timeout=10,
                )
                client_success += 1
        server.expect(
            rf"\[SERVER\] address_types type={type_name} connObserved=([01]) " rf"discObserved=[01] handle=\d+",
            timeout=25,
        )

    assert client_success == 2, f"expected both Public and Random connect roundtrips to succeed, got {client_success}"
    server.expect_exact("[SERVER] address_types done", timeout=15)
    client.expect_exact("[CLIENT] address_types done", timeout=15)


@pytest.mark.case(skip_reason="BLE5 not supported")
def test_ble5_advanced(server, client, case):
    """Case 24: BLE5 default PHY, coded PHY scan, per-connection PHY + DLE.

    Self-skips when either side prints '... not supported, skipping'.
    Returns True if the case executed meaningfully on both sides.
    """
    m_s = server.expect(
        r"\[SERVER\] (ble5_advanced BLE5 not supported, skipping|ble5_advanced getDefaultPhy ok=[01] tx=\d+ rx=\d+)",
        timeout=20,
    )
    server_ok = b"getDefaultPhy" in m_s.group(0)

    # Read the client's capability before asserting the server's per-connection
    # results: the dedicated BLE5 connection those depend on only exists when
    # both sides speak BLE5. The two DUTs buffer independently, so reading the
    # client's line first here does not depend on the order they actually print.
    m_c = client.expect(
        r"\[CLIENT\] (ble5_advanced BLE5 not supported, skipping|ble5_advanced getDefaultPhy ok=[01] tx=\d+ rx=\d+)",
        timeout=20,
    )
    client_ok = b"getDefaultPhy" in m_c.group(0)
    both = server_ok and client_ok

    if server_ok:
        server.expect(r"\[SERVER\] ble5_advanced setDefaultPhy ok=1", timeout=5)
        if both:
            # The client holds a dedicated connection for this case, so the
            # per-connection PHY/DLE path must run and succeed every run.
            server.expect_exact("[SERVER] ble5_advanced setPhy(2M) ok=1", timeout=15)
            server.expect(r"\[SERVER\] ble5_advanced getPhy ok=1 tx=\d+ rx=\d+", timeout=5)
            server.expect_exact("[SERVER] ble5_advanced setDataLen ok=1", timeout=5)
    server.expect_exact("[SERVER] ble5_advanced done", timeout=15)

    if client_ok:
        client.expect(r"\[CLIENT\] ble5_advanced setDefaultPhy ok=1", timeout=5)
        client.expect(r"\[CLIENT\] ble5_advanced startExtendedCoded ok=1", timeout=10)
        if both:
            client.expect_exact("[CLIENT] ble5_advanced phyConn ok=1", timeout=20)
    client.expect_exact("[CLIENT] ble5_advanced done", timeout=15)

    if not both:
        case.skipped = True


@pytest.mark.case(skip_reason="conn-params pre-accept hook not supported (Bluedroid)")
def test_conn_params_reject(server, client, case):
    """Case 29: the central rejects the peripheral's connection-parameter
    update from its pre-accept hook. NimBLE-only: Bluedroid negotiates conn
    params inside L2CAP with no pre-accept surface, so the client self-skips.

    Returns True if the case ran (hook fired), False if skipped (Bluedroid).
    """
    # If the client never (re)discovered the server there is nothing to
    # exercise: treat it as a skip rather than a hard failure.
    m_f = client.expect(r"\[CLIENT\] conn_params_reject rescan found=([01]) nimble=([01])", timeout=45)
    is_nimble = int(m_f.group(2)) == 1
    if int(m_f.group(1)) == 0:
        client.expect_exact("[CLIENT] conn_params_reject done", timeout=15)
        server.expect(
            r"\[SERVER\] conn_params_reject (requestSent ok=[01]|no peer connected|rebuild FAILED)", timeout=30
        )
        server.expect_exact("[SERVER] conn_params_reject done", timeout=20)
        assert not is_nimble, "conn_params_reject: NimBLE client failed to rescan the server (not a skip)"
        case.skipped = True
        return

    server.expect(r"\[SERVER\] conn_params_reject (requestSent ok=[01]|no peer connected)", timeout=30)
    m_c = client.expect(
        r"\[CLIENT\] conn_params_reject hookFired=([01]) beforeInterval=(\d+) afterInterval=(\d+) held=([01])",
        timeout=40,
    )
    client.expect_exact("[CLIENT] conn_params_reject done", timeout=10)
    server.expect_exact("[SERVER] conn_params_reject done", timeout=20)

    if int(m_c.group(1)) == 0:
        assert not is_nimble, "conn_params_reject: conn-params pre-accept hook did not fire on NimBLE"
        # No pre-accept hook on this backend (Bluedroid): nothing to assert.
        case.skipped = True
        return
    assert int(m_c.group(4)) == 1, (
        f"a rejected conn-param update still changed the live interval "
        f"({m_c.group(2).decode()} -> {m_c.group(3).decode()})"
    )


def test_blestream(server, client):
    server.expect_exact("[SERVER] BLEStream malformed NUS ready=1", timeout=20)
    server.expect_exact("[SERVER] BLEStream existing NUS rejected=1", timeout=15)
    client.expect_exact("[CLIENT] BLEStream malformed begin armed", timeout=15)
    client.write("STREAM_MALFORMED_GO\n")
    m = client.expect(
        r"\[CLIENT\] BLEStream failed begin events connect=(\d+) disconnect=(\d+) status=([^\r\n]+)\r?\n",
        timeout=35,
    )
    assert m.group(1, 2, 3) == (b"1", b"1", b"NotFound"), m.group(0).decode().strip()
    client.expect_exact("[CLIENT] BLEStream failed begin cleanup=1", timeout=20)
    server.write("STREAM_CONTINUE\n")
    server.expect_exact("[SERVER] BLEStream malformed NUS removed=1", timeout=15)
    server.expect_exact("[SERVER] BLEStream init OK", timeout=20)
    client.expect_exact("[CLIENT] BLEStream init OK", timeout=30)
    server.expect_exact("[SERVER] BLEStream onConnect fired", timeout=15)
    server.expect_exact("[SERVER] BLEStream callback mutation safe=1", timeout=15)
    server.expect_exact("[SERVER] BLEStream connected OK", timeout=10)
    server.expect_exact("[SERVER] BLEStream peerCount=1", timeout=10)
    server.expect_exact("[SERVER] BLEStream peers=1", timeout=10)
    server.expect(r"\[SERVER\] BLEStream peerAddr=[0-9a-fA-F:]+", timeout=10)
    client.expect_exact("[CLIENT] BLEStream connected OK", timeout=10)
    client.expect_exact("[CLIENT] BLEStream peers=1", timeout=10)
    client.expect(r"\[CLIENT\] BLEStream peerAddr=[0-9a-fA-F:]+", timeout=10)

    # writeTo + onData round-trip
    client.expect_exact("[CLIENT] BLEStream writeTo probe sent", timeout=10)
    server.expect_exact("[SERVER] BLEStream onPeerData:", timeout=15)
    server.expect_exact("[SERVER] BLEStream writeTo ack sent", timeout=10)
    client.expect_exact("[CLIENT] BLEStream onPeerData:", timeout=15)
    client.expect_exact("[CLIENT] BLEStream writeTo ack OK", timeout=15)

    # Basic ping/pong (client → server → client)
    client.expect_exact("[CLIENT] BLEStream sent", timeout=10)
    server.expect_exact("[SERVER] BLEStream received: stream_ping", timeout=15)
    server.expect_exact("[SERVER] BLEStream reply sent", timeout=10)
    client.expect_exact("[CLIENT] BLEStream received: STREAM_PONG", timeout=15)

    # peek() test: server peeks first byte ('p' = 112) then reads the line
    client.expect_exact("[CLIENT] BLEStream peek_test sent", timeout=10)
    server.expect_exact("[SERVER] BLEStream peek: 112", timeout=15)
    server.expect_exact("[SERVER] BLEStream peek read: peek_test", timeout=10)

    # Bulk write: 200-byte A-Z pattern (multi-MTU chunking + integrity)
    client.expect_exact("[CLIENT] BLEStream bulk sent: 200 bytes returned=202", timeout=10)
    server.expect_exact("[SERVER] BLEStream bulk received: 200 bytes", timeout=15)
    server.expect_exact("[SERVER] BLEStream bulk integrity OK", timeout=10)

    # Server-initiated write (server → client direction)
    server.expect_exact("[SERVER] BLEStream server msg sent", timeout=10)
    client.expect_exact("[CLIENT] BLEStream server msg: server_says_hi", timeout=15)

    # Server end() owns the active teardown: callback fires before return,
    # advertising remains stopped, and the client observes the disconnect.
    server.expect_exact("[SERVER] BLEStream onDisconnect fired=1", timeout=15)
    server.expect_exact("[SERVER] BLEStream end advertisingStopped=1", timeout=15)
    server.expect_exact("[SERVER] BLEStream rebegin ok=1", timeout=15)
    server.expect_exact("[SERVER] BLEStream reentrant end=1 concurrentWriteRejected=1 heap=1", timeout=15)
    client.expect_exact("[CLIENT] BLEStream server end disconnected=1", timeout=15)
    m_handle = client.expect(
        r"\[CLIENT\] BLEStream handle reset race clean=([01]) sawCleared=([01]) entered=([01])",
        timeout=15,
    )
    assert int(m_handle.group(1)) == 1 and int(m_handle.group(2)) == 0 and int(m_handle.group(3)) == 1, (
        "BLEStream writeChunks observed a handle cleared by concurrent end()"
    )
    client.expect_exact("[CLIENT] BLEStream callback end cycle connected=1 disconnects=1", timeout=30)
    server.expect_exact("[SERVER] BLEStream callback end returned=1 rebegin=1 heap=1", timeout=15)
    server.expect_exact("[SERVER] BLEStream final owner ready=1", timeout=15)
    m_final_client = client.expect(
        r"\[CLIENT\] BLEStream final owner callback clean=([01]) connects=(\d+) disconnects=(\d+)",
        timeout=30,
    )
    assert int(m_final_client.group(1)) == 1
    assert int(m_final_client.group(2)) > 0 and int(m_final_client.group(3)) > 0
    server.expect_exact(
        "[SERVER] BLEStream final owner dropped=1 recoveryBlocked=1 workerFails=0 teardownFails=0 rebegin=1 heap=1",
        timeout=20,
    )
    server.expect_exact("[SERVER] BLEStream partial start failed=1 recovery=1 removeFails=0 heap=1", timeout=20)
    client.expect_exact("[CLIENT] Status: blestream done", timeout=10)
