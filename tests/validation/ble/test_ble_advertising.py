"""
BLE validation: advertising and scanning group (6 of the 39 independent tests).

Covers extended and periodic advertising, advertisement data and scan parsing, beacons, legacy advertising over extended sets, and the periodic advertising lifecycle.
Each test runs one firmware case on both DUTs through the server and client
fixtures in tests/conftest.py, so it can run alone, in any order, or repeatedly.

BLE5 and L2CAP cases self-skip on targets or builds without support.
"""

import pytest


def _assert_clear_and_reset(server, timeout):
    m_busy = server.expect(
        r"\[SERVER\] ble5_ext_periodic_adv clearWhileLive ok=([01]) stillAdv=([01])",
        timeout=timeout,
    )
    assert int(m_busy.group(1)) == 0 and int(m_busy.group(2)) == 1, (
        "clearExtended() while advertising must Fail and leave isAdvertising true"
    )
    m_clr = server.expect(
        r"\[SERVER\] ble5_ext_periodic_adv clearThenRestart clear=([01]) idle=([01]) restart=([01])",
        timeout=timeout,
    )
    assert int(m_clr.group(1)) == 1 and int(m_clr.group(2)) == 1 and int(m_clr.group(3)) == 1, (
        "clearExtended() then startExtended() did not leave idle then restart"
    )
    m_reset = server.expect(
        r"\[SERVER\] ble5_ext_periodic_adv resetWhileExt idle=([01]) restart=([01])",
        timeout=timeout,
    )
    assert int(m_reset.group(1)) == 1 and int(m_reset.group(2)) == 1, (
        "reset() while extended+periodic advertising did not leave idle then restart"
    )
    m_stale = server.expect(
        r"\[SERVER\] ble5_ext_periodic_adv staleStopFlag start=([01]) stillAdv=([01]) stop=([01]) "
        r"idle=([01]) clear=([01]) skip=([01])",
        timeout=timeout,
    )
    if int(m_stale.group(6)) == 0:
        assert (
            int(m_stale.group(1)) == 1
            and int(m_stale.group(2)) == 1
            and int(m_stale.group(3)) == 1
            and int(m_stale.group(4)) == 1
            and int(m_stale.group(5)) == 1
        ), (
            "leftover EXT_ADV_STOP_COMPLETE after start() must not clear isAdvertising "
            "(stop() would no-op while the radio is up)"
        )
    m_per = server.expect(
        r"\[SERVER\] ble5_ext_periodic_adv stalePeriodicStop start=([01]) stillPer=([01]) skip=([01])",
        timeout=timeout,
    )
    if int(m_per.group(3)) == 0:
        assert int(m_per.group(1)) == 1 and int(m_per.group(2)) == 1, (
            "leftover PERIODIC_ADV_STOP_COMPLETE after startPeriodicAdv() must not clear periodicAdvRunning"
        )


def _expect_relaying(client, server, pattern, timeout, tokens):
    """expect() on the client, forwarding any Case 20 handshake token it prints.

    Both DUTs talk on their own UART, so a token one prints must be written to
    the other by the host. Filtering by the assertion pattern would consume or
    skip those tokens, so they are matched first and passed through here.
    """
    while True:
        m = client.expect(
            [r"[^\r\n]*ADV_(?:REFRESH_GO|REFRESH_AGAIN|REFRESH_DONE|OSZ_GO|OSZ_READY)\r?\n", pattern],
            timeout=timeout,
        )
        text = m.group(0)
        token = text.decode().strip() if b"ADV_" in text else None
        if token is None:
            return m
        tokens.append(token)
        if token == "ADV_OSZ_GO":
            server.write("ADV_OSZ_GO\n")
            server.expect_exact("[SERVER] adv_data_and_scan malformedAdv ok=1 isAdv=1", timeout=50)
            client.write("ADV_OSZ_START\n")
        elif token == "ADV_OSZ_READY":
            server.write("ADV_OSZ_READY\n")
        elif token != "ADV_REFRESH_DONE":
            server.write(f"{token}\n")


@pytest.mark.case(skip_reason="BLE5 not supported")
def test_ble5_ext_periodic_adv(server, client, case):
    """Returns (ble5_server, ble5_client) booleans."""
    m_server = server.expect(r"\[SERVER\] (BLE5 init OK|BLE5 not supported, skipping)", timeout=30)
    ble5_server = b"BLE5 init OK" in m_server.group(0)

    m_client = client.expect(r"\[CLIENT\] (BLE5 init OK|BLE5 not supported, skipping)", timeout=30)
    ble5_client = b"BLE5 init OK" in m_client.group(0)

    if ble5_server and ble5_client:
        server.expect_exact("[SERVER] Extended adv configured", timeout=10)
        m_dur = server.expect(r"\[SERVER\] ble5_ext_periodic_adv durationInvalid=([01])", timeout=10)
        assert int(m_dur.group(1)) == 1, (
            "startExtended() duration that overflows 16-bit 10 ms units must be InvalidParam"
        )
        server.expect_exact("[SERVER] Extended adv started", timeout=10)
        server.expect_exact("[SERVER] Periodic adv started", timeout=10)

        client.expect_exact("[CLIENT] Scanning for periodic adv...", timeout=10)
        client.expect_exact("[CLIENT] Found target via ext scan!", timeout=60)
        client.expect_exact("[CLIENT] Synced to periodic adv!", timeout=60)
        client.expect_exact("[CLIENT] Periodic data received", timeout=30)
        client.expect_exact("[CLIENT] Periodic test complete", timeout=10)

        _assert_clear_and_reset(server, timeout=30)
        server.expect_exact("[SERVER] BLE5 adv done", timeout=30)
        client.expect_exact("[CLIENT] BLE5 scan done", timeout=10)
    else:
        # Mixed-capability pair, e.g. a BLE5-capable P4 against an ESP32. The
        # capable side still runs its full advertising or scanning window while
        # the other returns at once. Wait for it here: the case barrier below
        # would otherwise release gatt_setup_connect while that side is still advertising,
        # and the peer would scan for a server that cannot answer yet.
        if ble5_server:
            _assert_clear_and_reset(server, timeout=60)
            server.expect_exact("[SERVER] BLE5 adv done", timeout=30)
        if ble5_client:
            client.expect_exact("[CLIENT] BLE5 scan done", timeout=60)

    if not (ble5_server and ble5_client):
        case.skipped = True


def test_adv_data_and_scan(server, client):
    """Case 20: full BLEAdvertisementData payload + scan tuning parsers."""
    server.expect(r"\[SERVER\] adv_data_and_scan advReady ok=[01] isAdv=[01]", timeout=30)
    # The server only swaps in the refreshed payload after the client asks for
    # it from its live scan callback, so both versions land in one scan window.
    tokens = []

    def expect(pattern, timeout=30):
        return _expect_relaying(client, server, pattern, timeout, tokens)

    # Issue #12801: the ADV_ scan response ends with an AD whose length byte claims
    # 20 octets when only 2 follow. Rejecting it must leave the fields before it
    # intact: a parser missing the bounds check reads it as a 19-octet
    # manufacturer field and overwrites the genuine manufacturer data with
    # out-of-bounds bytes. The server also updates the primary manufacturer
    # field while retaining the same scan response. The final value must be
    # 0x02E5 + "NEW" ("e5024e4557"), not the cached "ESP" primary.
    # The client prints this before prefInterval.
    m_mfg = expect(r"\[CLIENT\] adv_data_and_scan mfgCompany=0x([0-9A-Fa-f]{4}) mfgLen=\d+ mfgHex=([0-9a-f]*)\r?\n")
    assert int(m_mfg.group(1), 16) == 0x02E5, f"manufacturer company id corrupted: got 0x{m_mfg.group(1)}"
    mfg_hex = m_mfg.group(2).decode()
    assert mfg_hex == "e5024e4557", f"fresh primary manufacturer data was lost or corrupted: got {mfg_hex}"
    # Slave Connection Interval Range AD (0x12): encoding guard on the server
    # (setPreferredParams / setMinPreferred / setMaxPreferred) plus the
    # over-the-air round trip parsed back by the client. The client emits the
    # prefInterval line *before* sawAdv, so match it first (a later expect would
    # consume past it and never find it).
    m_cpref = expect(
        r"\[CLIENT\] adv_data_and_scan prefInterval have=([01]) min=0x([0-9A-Fa-f]+) max=0x([0-9A-Fa-f]+)\r?\n"
    )
    assert int(m_cpref.group(1)) == 1, "client did not receive the Slave Connection Interval Range AD (0x12)"
    assert int(m_cpref.group(2), 16) == 0x0006, f"preferred min interval mismatch: got 0x{m_cpref.group(2)}"
    assert int(m_cpref.group(3), 16) == 0x0012, f"preferred max interval mismatch: got 0x{m_cpref.group(3)}"
    assert "ADV_REFRESH_GO" in tokens, "client never requested the refreshed advertisement"
    server.expect_exact("[SERVER] adv_data_and_scan primaryRefresh ok=1", timeout=20)
    # A second radiated window is allowed only when the first scan got no fresh
    # scan response. It is never used to excuse a missing primary refresh.
    m_refresh = expect(r"\[CLIENT\] adv_data_and_scan primaryRefresh initial=([01]) refreshed=([01])", timeout=10)
    assert int(m_refresh.group(1)) == 1, "client did not observe the initial primary advertisement"
    assert int(m_refresh.group(2)) == 1, "cached scan response suppressed the refreshed primary advertisement"
    m_scan_rsp = expect(r"\[CLIENT\] adv_data_and_scan scanRspRefresh initial=([01]) refreshed=([01])", timeout=10)
    assert int(m_scan_rsp.group(1)) == 1, "client did not observe the initial scan response"
    assert int(m_scan_rsp.group(2)) == 1, "cached scan response replaced a fresh scan response"
    m_dup_clear = expect(r"\[CLIENT\] adv_data_and_scan duplicateCacheClear redispatched=([01])", timeout=10)
    assert int(m_dup_clear.group(1)) == 1, "clearDuplicateCache did not make an identical report observable again"
    m = expect(r"\[CLIENT\] adv_data_and_scan sawAdv=([01])", timeout=30)
    assert int(m.group(1)) == 1, "client did not see the ADV_<name> payload"
    # Parser regression: after the ADV_ window the server advertises OSZ_<name>,
    # whose scan response is built entirely out of malformed AD structures :
    # 16/32/128-bit UUID lists that are each one octet group short, then a
    # zero-length terminator hiding a well-formed manufacturer AD. None of them
    # may reach the parsed fields. Only one halting probe can be proven per
    # window, because the client parses the advertisement and the scan response
    # as one concatenated buffer and whatever halts parsing hides the rest.
    # The client requests this window, so the server switches payloads before
    # the scan starts instead of racing a fixed delay.
    m_osz = expect(
        r"\[CLIENT\] adv_data_and_scan terminatorHidMfg=(-1|[01]) malformedUuidsRejected=(-1|[01])",
        timeout=50,
    )
    assert int(m_osz.group(1)) == 1, "client parsed a manufacturer AD hidden behind a zero-length AD terminator"
    assert int(m_osz.group(2)) == 1, "client parsed a UUID out of a malformed or terminated AD structure"
    m_manual = server.expect(r"\[SERVER\] adv_data_and_scan manualAdvCompletions=(\d+)", timeout=25)
    assert int(m_manual.group(1)) == 0, "manual advertising stop/restart incorrectly dispatched onComplete"
    m_timed = server.expect(
        r"\[SERVER\] adv_data_and_scan timedAdv start=([01]) completions=(\d+) isAdv=([01]) elapsed=(\d+)",
        timeout=10,
    )
    assert int(m_timed.group(1)) == 1, "timed advertising failed to start"
    assert int(m_timed.group(2)) == 1, "timed advertising did not dispatch onComplete exactly once"
    assert int(m_timed.group(3)) == 0, "timed advertising remained active after duration expiry"
    elapsed_ms = int(m_timed.group(4))
    assert 200 <= elapsed_ms <= 2500, f"300 ms advertising duration completed after {elapsed_ms} ms"
    m_cancel = server.expect(
        r"\[SERVER\] adv_data_and_scan cancelledAdv timedStart=([01]) stop=([01]) replacement=([01]) "
        r"completions=(\d+) isAdv=([01])",
        timeout=10,
    )
    assert all(int(m_cancel.group(i)) == 1 for i in range(1, 4)), (
        "timed advertising cancellation/restart operation failed"
    )
    assert int(m_cancel.group(4)) == 0, "canceled advertising duration dispatched onComplete"
    assert int(m_cancel.group(5)) == 1, "a canceled duration stopped the replacement advertising session"
    server.expect_exact("[SERVER] adv_data_and_scan boundaryRestarts=12/12", timeout=30)
    # AD payload-limit regression: legacy 31-octet cap must be enforced (name
    # degrades to a Shortened Local Name, an oversized field is dropped whole),
    # while an extended payload accepts the full name.
    m_cap = server.expect(
        r"\[SERVER\] adv_data_and_scan adCap nameFit=([01]) oversizeRejected=([01]) extFullName=([01])",
        timeout=25,
    )
    assert int(m_cap.group(1)) == 1, "legacy AD overflowed the 31-octet cap on a too-long name"
    assert int(m_cap.group(2)) == 1, "an oversized AD field was not rejected whole (legacy cap)"
    assert int(m_cap.group(3)) == 1, "extended AD payload did not accept the full name"
    m_bname = server.expect(
        r"\[SERVER\] adv_data_and_scan bcastName boundary=([01]) straddle=([01]) pad=([01])",
        timeout=10,
    )
    assert int(m_bname.group(1)) == 1 and int(m_bname.group(2)) == 1 and int(m_bname.group(3)) == 1, (
        "setBroadcastName corrupted UTF-8 boundary truncation or 4-octet padding"
    )
    m_pref = server.expect(r"\[SERVER\] adv_data_and_scan prefIntervalAD ok=([01])", timeout=10)
    assert int(m_pref.group(1)) == 1, (
        "setPreferredParams did not emit a correct Slave Connection Interval Range AD (0x12)"
    )
    m_reset = server.expect(r"\[SERVER\] adv_data_and_scan resetWhileLive idle=([01]) restart=([01])", timeout=15)
    assert int(m_reset.group(1)) == 1, "reset() while advertising did not leave isAdvertising false"
    assert int(m_reset.group(2)) == 1, "start() after reset() while advertising failed"
    m_scan_off = server.expect(r"\[SERVER\] adv_data_and_scan scanRespOff ok=([01]) isAdv=([01])", timeout=15)
    assert int(m_scan_off.group(1)) == 1 and int(m_scan_off.group(2)) == 1, (
        "start() with setScanResponse(false) failed (null/zero scan-rsp raw config)"
    )
    m_dur = server.expect(
        r"\[SERVER\] adv_data_and_scan durationInvalid wrap=([01]) scanWrap=([01]) highDuty=([01]) noPeer=([01])",
        timeout=10,
    )
    assert (
        int(m_dur.group(1)) == 1 and int(m_dur.group(2)) == 1 and int(m_dur.group(3)) == 1 and int(m_dur.group(4)) == 1
    ), "duration overflow / high-duty directed forever / directed without peer must be InvalidParam"
    m_stop = server.expect(
        r"\[SERVER\] adv_data_and_scan failedStop fail=([01]) stuck=([01]) retry=([01]) idle=([01])",
        timeout=15,
    )
    assert (
        int(m_stop.group(1)) == 1
        and int(m_stop.group(2)) == 1
        and int(m_stop.group(3)) == 1
        and int(m_stop.group(4)) == 1
    ), "failed native advertising stop must leave isAdvertising set so a later stop() retries"
    m_restart = server.expect(r"\[SERVER\] adv_data_and_scan onCompleteRestart ok=([01])", timeout=15)
    assert int(m_restart.group(1)) == 1, "onComplete handler must be able to call start() without deadlocking"
    m_rebuild = server.expect(
        r"\[SERVER\] adv_data_and_scan rebuildFail rm=([01]) retry=([01]) skip=([01])", timeout=15
    )
    if int(m_rebuild.group(3)) == 0:
        assert int(m_rebuild.group(1)) == 1 and int(m_rebuild.group(2)) == 1, (
            "failed NimBLE GATT rebuild must clear started so start() retries"
        )
    m_legacy_stale = server.expect(
        r"\[SERVER\] adv_data_and_scan staleLegacyStop start=([01]) stillAdv=([01]) stop=([01]) idle=([01]) skip=([01])",
        timeout=15,
    )
    if int(m_legacy_stale.group(5)) == 0:
        assert (
            int(m_legacy_stale.group(1)) == 1
            and int(m_legacy_stale.group(2)) == 1
            and int(m_legacy_stale.group(3)) == 1
            and int(m_legacy_stale.group(4)) == 1
        ), (
            "leftover ADV_STOP_COMPLETE after start() must not clear isAdvertising "
            "(stop() would no-op while the radio is up)"
        )
    client.expect_exact("[CLIENT] adv_data_and_scan done", timeout=15)
    server.expect_exact("[SERVER] adv_data_and_scan done", timeout=20)


def test_beacon_and_eddystone(server, client):
    """Case 21: iBeacon / Eddystone URL / Eddystone TLM frame round-trip."""
    server.expect(r"\[SERVER\] beacon_and_eddystone iBeacon adv ok=[01]", timeout=30)
    server.expect(r"\[SERVER\] beacon_and_eddystone EddystoneURL ok=[01]", timeout=30)
    server.expect(r"\[SERVER\] beacon_and_eddystone EddystoneEncryptedTLM ok=[01]", timeout=30)
    server.expect(r"\[SERVER\] beacon_and_eddystone EddystoneUnknown01 ok=[01]", timeout=30)
    server.expect(r"\[SERVER\] beacon_and_eddystone EddystoneTLM ok=[01]", timeout=30)

    m = client.expect(
        r"\[CLIENT\] beacon_and_eddystone sawIBeacon=([01]) sawEddyURL=([01]) sawEddyTLM=([01]) "
        r"rejectedEncryptedTLM=([01]) eddy01Frame=(-?\d+)",
        timeout=50,
    )
    ib = int(m.group(1))
    ur = int(m.group(2))
    tl = int(m.group(3))
    assert ib == 1 and ur == 1 and tl == 1, f"expected all 3 beacon frames, got iBeacon={ib} url={ur} tlm={tl}"
    assert int(m.group(4)) == 1, "encrypted eTLM was decoded as plaintext telemetry"
    assert int(m.group(5)) == 0, "FEAA service-data starting with 0x01 must not classify as Eddystone TLM"
    server.expect_exact("[SERVER] beacon_and_eddystone done", timeout=10)
    client.expect_exact("[CLIENT] beacon_and_eddystone done", timeout=10)


@pytest.mark.case(skip_reason="BLE5 not supported")
def test_ble5_legacy_over_ext(server, client, case):
    """Case 26: the public legacy advertising API stays discoverable and is
    surfaced as a *legacy*, connectable advertisement on a BLE5 ext-adv
    controller, where it is routed over the extended engine (DECISIONS.md D26).

    Returns True if the case ran, False if BLE5 is unavailable (skip).
    """
    m_s = server.expect(
        r"\[SERVER\] (ble5_legacy_over_ext BLE5 not supported, skipping|ble5_legacy_over_ext legacyAdv ok=([01]) isAdv=([01]))",
        timeout=30,
    )
    if b"not supported" in m_s.group(0):
        server.expect_exact("[SERVER] ble5_legacy_over_ext done", timeout=10)
        client.expect_exact("[CLIENT] ble5_legacy_over_ext done", timeout=30)
        case.skipped = True
        return
    assert int(m_s.group(2)) == 1, "server legacy-over-ext advertising failed to start"

    m_c = client.expect(
        r"\[CLIENT\] (ble5_legacy_over_ext BLE5 not supported, skipping|ble5_legacy_over_ext sawLegacy=([01]) legacy=([01]) connectable=([01]))",
        timeout=30,
    )
    if b"not supported" in m_c.group(0):
        # Scanner cannot see an extended-engine advertisement, so there is
        # nothing to assert against even though the server advertised fine.
        server.expect_exact("[SERVER] ble5_legacy_over_ext done", timeout=20)
        client.expect_exact("[CLIENT] ble5_legacy_over_ext done", timeout=10)
        case.skipped = True
        return
    assert int(m_c.group(2)) == 1, "client did not discover the legacy-over-ext advertisement"
    assert int(m_c.group(3)) == 1, "legacy-over-ext adv was not flagged as a legacy advertisement"
    assert int(m_c.group(4)) == 1, "legacy-over-ext adv was not flagged connectable"
    server.expect_exact("[SERVER] ble5_legacy_over_ext done", timeout=20)
    client.expect_exact("[CLIENT] ble5_legacy_over_ext done", timeout=10)


@pytest.mark.case(skip_reason="BLE5 not supported")
def test_ble5_legacy_plus_ext(server, client, case):
    """Case 27: a legacy set (reserved top instance) and a user extended set
    (instance 0) advertise concurrently. The server must start BOTH, and the
    client must observe BOTH the legacy name (LEG_<name>, carried in the legacy
    scan response) and the extended-set name (EXT_<name>, only present in the
    extended PDU): proving the reserved-instance concurrency of the unified
    engine (DECISIONS.md D26).

    Both sets share the peripheral's identity address, so on the scanner they
    collapse into a single address-keyed result whose per-report flags reflect
    whichever report arrived last. The LEG_/EXT_ names are therefore the
    reliable discriminator here. PDU-type flags are covered separately by
    ble5_legacy_over_ext (legacy) and ble5_ext_periodic_adv (extended).

    Returns True if the case ran, False if BLE5 is unavailable (skip).
    """
    m_s = server.expect(
        r"\[SERVER\] (ble5_legacy_plus_ext BLE5 not supported, skipping|ble5_legacy_plus_ext legacyAdv ok=([01]))",
        timeout=30,
    )
    if b"not supported" in m_s.group(0):
        server.expect_exact("[SERVER] ble5_legacy_plus_ext done", timeout=10)
        client.expect_exact("[CLIENT] ble5_legacy_plus_ext done", timeout=30)
        case.skipped = True
        return
    assert int(m_s.group(2)) == 1, "server legacy set failed to start"
    m_ext = server.expect(r"\[SERVER\] ble5_legacy_plus_ext extAdv ok=([01]) data=([01])", timeout=15)
    assert int(m_ext.group(2)) == 1, "server failed to set extended adv data"
    assert int(m_ext.group(1)) == 1, (
        "server failed to start the concurrent extended set (reserved-instance concurrency broken)"
    )

    m_c = client.expect(
        r"\[CLIENT\] (ble5_legacy_plus_ext BLE5 not supported, skipping"
        r"|ble5_legacy_plus_ext sawLegacy=([01]) sawExt=([01]) legacyIsLegacy=([01]) extIsLegacy=([01]))",
        timeout=30,
    )
    if b"not supported" in m_c.group(0):
        # The EXT_ set is only visible to an extended scanner, so a legacy-only
        # client cannot confirm the concurrency the server just demonstrated.
        server.expect_exact("[SERVER] ble5_legacy_plus_ext done", timeout=20)
        client.expect_exact("[CLIENT] ble5_legacy_plus_ext done", timeout=10)
        case.skipped = True
        return
    assert int(m_c.group(2)) == 1, "client did not see the concurrent legacy set (LEG_ name)"
    assert int(m_c.group(3)) == 1, "client did not see the concurrent extended set (EXT_ name)"
    server.expect_exact("[SERVER] ble5_legacy_plus_ext done", timeout=20)
    client.expect_exact("[CLIENT] ble5_legacy_plus_ext done", timeout=10)


@pytest.mark.case(skip_reason="BLE5 not supported")
def test_periodic_adv_lifecycle(server, client, case):
    """Case 34: periodic-advertising teardown transitions the happy path never
    reached: an explicit terminatePeriodicSync and an onPeriodicLost after the
    server stops the train, and verify the periodic-sync callback preserves the
    advertiser address across backend byte orders. Self-skips without BLE5.

    Returns True if the case ran, False if skipped.
    """
    m_s = server.expect(
        r"\[SERVER\] periodic_adv_lifecycle (periodic started|BLE5 not supported, skipping)",
        timeout=30,
    )
    if b"not supported" in m_s.group(0):
        server.expect_exact("[SERVER] periodic_adv_lifecycle done", timeout=15)
        client.expect_exact("[CLIENT] periodic_adv_lifecycle done", timeout=40)
        case.skipped = True
        return

    m_pre = client.expect(
        r"\[CLIENT\] periodic_adv_lifecycle (precheck invalid=([01]) cancel=([01]) spurious=(\d+)|BLE5 not supported, skipping)",
        timeout=20,
    )
    if b"not supported" in m_pre.group(0):
        client.expect_exact("[CLIENT] periodic_adv_lifecycle done", timeout=15)
        server.expect_exact("[SERVER] periodic_adv_lifecycle done", timeout=45)
        case.skipped = True
        return
    assert int(m_pre.group(2)) == 1, (
        "createPeriodicSync did not reject out-of-range sid/skip/timeoutMs with InvalidParam"
    )
    assert int(m_pre.group(3)) == 1, "createPeriodicSync + cancelPeriodicSyncCreate failed"
    assert int(m_pre.group(4)) == 0, "canceled createPeriodicSync erroneously fired onPeriodicSync"

    m_c = client.expect(
        r"\[CLIENT\] periodic_adv_lifecycle (synced=([01]) dataRx=([01]) addrMatch=([01])|BLE5 not supported, skipping)",
        timeout=45,
    )
    if b"not supported" in m_c.group(0):
        client.expect_exact("[CLIENT] periodic_adv_lifecycle done", timeout=15)
        server.expect_exact("[SERVER] periodic_adv_lifecycle done", timeout=45)
        case.skipped = True
        return
    assert int(m_c.group(2)) == 1, "periodic sync not established"
    assert int(m_c.group(3)) == 1, "periodic report not received"
    assert int(m_c.group(4)) == 1, "periodic sync callback returned the wrong advertiser address"

    # At least one teardown transition must be observed: an explicit terminate
    # (deterministic) or a supervision-timeout sync-lost (timing dependent).
    m_t = client.expect(r"\[CLIENT\] periodic_adv_lifecycle lost=([01]) terminateOk=([01])", timeout=45)
    assert (int(m_t.group(1)) == 1) or (int(m_t.group(2)) == 1), (
        "neither sync-lost nor explicit terminate observed (periodic teardown uncovered)"
    )

    server.expect_exact("[SERVER] periodic_adv_lifecycle periodic stopped", timeout=45)
    client.expect_exact("[CLIENT] periodic_adv_lifecycle done", timeout=20)
    server.expect_exact("[SERVER] periodic_adv_lifecycle done", timeout=20)
