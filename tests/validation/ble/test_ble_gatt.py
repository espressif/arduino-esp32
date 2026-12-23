"""
BLE validation: GATT group (11 of the 39 independent tests).

Covers GATT setup and connection, reads and writes, notifications and indications, large ATT writes, descriptors, write without response, server disconnect, introspection and permissions, error paths, indication busy retry, and pending send edge cases.
Each test runs one firmware case on both DUTs through the server and client
fixtures in tests/conftest.py, so it can run alone, in any order, or repeatedly.

BLE5 and L2CAP cases self-skip on targets or builds without support.
"""

import logging

LOGGER = logging.getLogger(__name__)


def _expect_long_reads(client, label, generations):
    for index, gen in enumerate(generations, start=1):
        m = client.expect(rf"\[CLIENT\] {label} {index}: len=(\d+) gen=(\S) uniform=([01])", timeout=15)
        assert int(m.group(1)) == 512, f"{label} {index} returned {int(m.group(1))} of 512 bytes"
        assert int(m.group(3)) == 1, f"{label} {index} mixed values from several onRead calls"
        got = m.group(2).decode()
        assert got == gen, f"{label} {index} came from onRead call '{got}', expected '{gen}'"


def test_gatt_setup_connect(server, client):
    server.expect(r"\[SERVER\] Heap before init: \d+", timeout=30)
    server.expect_exact("[SERVER] GATT init OK", timeout=30)
    server.expect(r"\[SERVER\] Heap after init: \d+", timeout=10)
    server.expect_exact("[SERVER] Security configured", timeout=10)
    server.expect_exact("[SERVER] Services after begin: 0", timeout=10)
    server.expect_exact("[SERVER] Const lookups ok=1", timeout=10)
    server.expect_exact("[SERVER] Const lookup handle writable=1", timeout=10)
    server.expect(r"\[SERVER\] Heap after server: \d+", timeout=10)
    server.expect_exact("[SERVER] Server started", timeout=10)
    # Nobody can be connected before advertising starts.
    server.expect_exact("[SERVER] No-client notify status=ERROR_NO_CLIENT onNotify=0", timeout=10)
    server.expect_exact("[SERVER] No-client indicate status=ERROR_NO_CLIENT onNotify=0", timeout=10)
    server.expect_exact("[SERVER] Advertising started", timeout=10)

    client.expect(r"\[CLIENT\] Heap before init: \d+", timeout=30)
    client.expect_exact("[CLIENT] GATT init OK", timeout=30)
    client.expect(r"\[CLIENT\] Heap after init: \d+", timeout=10)
    client.expect(r"\[CLIENT\] Scanning \(attempt \d+\)\.\.\.", timeout=10)
    client.expect_exact("[CLIENT] Found target server!", timeout=60)
    client.expect_exact("[CLIENT] Connected", timeout=20)
    m_cache = client.expect(r"\[CLIENT\] ScanCacheInCallback ok=([01])", timeout=10)
    assert int(m_cache.group(1)) == 1, "scan results were not cached before onResult ran"
    m_order = client.expect(r"\[CLIENT\] ConnectCallbackBeforeReturn ok=([01])", timeout=10)
    assert int(m_order.group(1)) == 1, "onConnect had not fired when blocking connect() returned"
    server.expect_exact("[SERVER] Client connected", timeout=10)

    client.expect(r"\[CLIENT\] Connect time: \d+ ms", timeout=10)
    client.expect(r"\[CLIENT\] Negotiated MTU: \d+", timeout=10)
    client.expect(r"\[CLIENT\] Heap after connect: \d+", timeout=10)
    client.expect_exact("[CLIENT] Found service", timeout=10)


def test_gatt_read_write(server, client):
    client.expect_exact("[CLIENT] Found characteristic", timeout=60)

    client.expect_exact("[CLIENT] Read value: Hello from server!", timeout=10)
    client.expect(r"\[CLIENT\] Read latency: \d+ us", timeout=10)
    client.expect_exact("[CLIENT] Write OK", timeout=10)
    server.expect_exact("[SERVER] Received write: Hello from client!", timeout=10)
    client.expect_exact("[CLIENT] Read-back: Hello from client!", timeout=10)

    # The server's onRead handler calls setValue() on the handle it receives, so
    # each read must return the value produced for that read.
    client.expect_exact("[CLIENT] Dynamic read 1: dyn_chr_1", timeout=10)
    client.expect_exact("[CLIENT] Dynamic read 2: dyn_chr_2", timeout=10)
    client.expect_exact("[CLIENT] Dynamic cached: dyn_chr_2", timeout=10)

    # 512 bytes do not fit one read response, so the client follows up with Read
    # Blob. onRead must run once per read: a value stitched from several onRead
    # calls is not uniform, and an extra call shifts the second read past 'B'.
    _expect_long_reads(client, "Long read", "AB")
    m_bnd = client.expect(
        r"\[CLIENT\] Long read boundary: len=(\d+) expected=(\d+) gen=(\S) uniform=([01])",
        timeout=15,
    )
    assert int(m_bnd.group(1)) == int(m_bnd.group(2)), (
        f"Exact (MTU-1) long read returned {int(m_bnd.group(1))} bytes, expected {int(m_bnd.group(2))}"
    )
    assert m_bnd.group(3).decode() == "C", f"Exact (MTU-1) long read gen={m_bnd.group(3).decode()}, expected 'C'"
    assert int(m_bnd.group(4)) == 1, "Exact (MTU-1) long read was corrupted by concurrent setValue()"

    # The server rewrites this value every few ms, so without a per-connection
    # copy the Read Blob would return the tail of a newer value.
    for index in range(1, 11):
        m = client.expect(rf"\[CLIENT\] Snapshot read {index}: len=(\d+) gen=\S uniform=([01])", timeout=15)
        assert int(m.group(1)) == 512, f"Snapshot read {index} returned {int(m.group(1))} of 512 bytes"
        assert int(m.group(2)) == 1, f"Snapshot read {index} mixed two values set during one long read"

    client.expect_exact("[CLIENT] Const lookup read: set_via_const_lookup", timeout=10)
    client.expect_exact("[CLIENT] Concurrent GATT reads=1 writes=1 commands=1", timeout=120)

    # A long read dropped by disconnect must fail cleanly. The reconnect
    # re-read must be a uniform 512-byte snapshot. Two BLEClient instances on
    # one board share a single ACL with this peripheral, so overlapping
    # cross-client snapshots need a third DUT.
    m_ab = client.expect(r"\[CLIENT\] Snapshot abandon empty=([01])", timeout=15)
    assert int(m_ab.group(1)) == 1, "abandoned long read returned a value instead of failing"
    m_rec = client.expect(r"\[CLIENT\] Snapshot abandon reconnect uniform=([01])", timeout=20)
    assert int(m_rec.group(1)) == 1, "re-read after abandoned snapshot was not a uniform 512-byte value"


def test_notifications_indications(server, client):
    client.expect_exact("[CLIENT] Subscribed to notifications", timeout=60)
    client.expect_exact("[CLIENT] Notification received: notify_test_1", timeout=30)
    client.expect_exact("[CLIENT] Malformed CCCD rejected: 1", timeout=10)
    client.expect_exact("[CLIENT] Subscribed to indications", timeout=10)
    client.expect_exact("[CLIENT] Indication received: indicate_test_1", timeout=30)
    # Sent back to back: ATT allows one unconfirmed indication per client, so
    # the server must queue them and deliver all of them, in order.
    m = client.expect(r"\[CLIENT\] Indication burst: (\S*)\r?\n", timeout=20)
    burst = m.group(1).decode()
    assert burst == "burst_1,burst_2,burst_3,burst_4", f"indication burst delivered '{burst}'"
    # One characteristic with both kinds enabled. The server interleaves them,
    # each notification sent while an indication is still unconfirmed.
    m = client.expect(r"\[CLIENT\] Dual indications: (\S*)\r?\n", timeout=20)
    dual_ind = m.group(1).decode()
    m = client.expect(r"\[CLIENT\] Dual notifications: (\S*)\r?\n", timeout=5)
    dual_notif = m.group(1).decode()
    assert dual_ind == "di_1,di_2,di_3,di_4", f"dual characteristic delivered indications '{dual_ind}'"
    assert dual_notif == "dn_1,dn_2,dn_3,dn_4", f"dual characteristic delivered notifications '{dual_notif}'"
    client.expect_exact("[CLIENT] Unsubscribed ok=1", timeout=15)

    # "Subscriber count: 1" may appear before case expectations due to callback timing.
    # Keep the case robust by validating sent events and final unsubscribe state.
    server.expect_exact("[SERVER] Notification sent", timeout=10)
    # The client received "notify_test_1" (set by onNotify) rather than the
    # "notify_stale" value set before notify(), so onNotify ran before the send.
    server.expect_exact("[SERVER] Notify status=SUCCESS_NOTIFY code=0 onNotify=1", timeout=10)
    server.expect_exact("[SERVER] Indication sent", timeout=10)
    server.expect_exact("[SERVER] Indicate status=SUCCESS_INDICATE code=0 onNotify=1", timeout=10)
    server.expect_exact("[SERVER] Indicate burst accepted=4", timeout=10)
    server.expect_exact("[SERVER] Indicate burst confirmed=4 failed=0", timeout=15)
    m_ov = server.expect(
        r"\[SERVER\] Indicate overflow accepted=(\d+) busy=(\d+) confirmed=(\d+) failed=(\d+)\r?\n",
        timeout=20,
    )
    ov_accepted, ov_busy = int(m_ov.group(1)), int(m_ov.group(2))
    ov_confirmed, ov_failed = int(m_ov.group(3)), int(m_ov.group(4))
    assert ov_accepted >= 8, f"indication overflow accepted {ov_accepted}, queue holds 8 behind the in-flight one"
    assert ov_busy >= 1, "indication overflow never returned Busy (queue-full untested)"
    assert ov_confirmed == ov_accepted, f"queued overflow indications confirmed={ov_confirmed} accepted={ov_accepted}"
    assert ov_failed == ov_busy, f"overflow Busy count {ov_busy} did not match failed statuses {ov_failed}"
    # Notifications and indications on one characteristic complete through the
    # same Bluedroid event. Each status must be reported as the right kind.
    server.expect_exact("[SERVER] Dual confirmed ind=4 notif=4 failed=0", timeout=15)
    server.expect_exact("[SERVER] Subscriber count: 0", timeout=10)


def test_large_att_write(server, client):
    server.expect_exact("[SERVER] No-subscriber notify status=ERROR_NO_SUBSCRIBER onNotify=0 subEvents=2", timeout=60)
    client.expect_exact("[CLIENT] Large write OK", timeout=30)
    server.expect_exact("[SERVER] Received 512 bytes", timeout=10)
    client.expect_exact("[CLIENT] Large read (512 bytes)", timeout=30)
    client.expect_exact("[CLIENT] Large data integrity OK", timeout=10)
    client.expect_exact("[CLIENT] Shorter long write OK", timeout=30)
    server.expect_exact("[SERVER] Received 510 bytes", timeout=10)
    client.expect_exact("[CLIENT] Shorter long read (510 bytes)", timeout=30)
    client.expect_exact("[CLIENT] Shorter long data integrity OK", timeout=10)


def test_descriptor_read_write(server, client):
    client.expect_exact("[CLIENT] Found descriptor char", timeout=60)
    client.expect_exact("[CLIENT] Descriptor count: 6", timeout=10)
    client.expect_exact("[CLIENT] User description: Test Characteristic", timeout=10)
    client.expect_exact("[CLIENT] Presentation format: 25 exp=-2 unit=0x2700 ns=1 desc=0x0042", timeout=10)
    client.expect_exact("[CLIENT] Format matches UTF8", timeout=10)
    client.expect_exact("[CLIENT] Dynamic descriptor read 1: dyn_desc_1", timeout=10)
    client.expect_exact("[CLIENT] Dynamic descriptor read 2: dyn_desc_2", timeout=10)
    _expect_long_reads(client, "Long descriptor read", "ab")
    server.expect_exact("[SERVER] Descriptor write count=1 len=13", timeout=10)
    client.expect_exact("[CLIENT] Writable descriptor short write ok=1 readback=desc_short_ok", timeout=10)
    server.expect_exact("[SERVER] Descriptor write count=2 len=510", timeout=20)
    client.expect_exact("[CLIENT] Writable descriptor long write ok=1 len=510 uniform=1", timeout=20)
    client.expect_exact("[CLIENT] Writable descriptor oversize rejected=1 rollbackLen=510 rollbackOk=1", timeout=20)


def test_write_no_response(server, client):
    client.expect_exact("[CLIENT] Found WriteNR char", timeout=60)
    client.expect_exact("[CLIENT] WriteNR sent", timeout=10)
    server.expect_exact("[SERVER] WriteNR received: WriteNR_OK", timeout=10)
    # Use [^\r\n]+ not .+: on CRLF, "." matches \r and greedy .+ can swallow the next line.
    client.expect(r"\[CLIENT\] WriteNR readback: [^\r\n]+", timeout=10)

    # Burst of three queued Write-Without-Response packets. A value buffer shared
    # across queued packets makes every onWrite() read the newest payload, so the
    # server would report CCCCCC three times instead of AA/BB/CC.
    m_sent = client.expect(r"\[CLIENT\] write_no_response burst sent=([01])", timeout=15)
    assert int(m_sent.group(1)) == 1, "client failed to send the Write-NR burst"
    for index, payload in enumerate(("AAAAAA", "BBBBBB", "CCCCCC"), start=1):
        m = server.expect(rf"\[SERVER\] write_no_response burst {index} bytes=([0-9A-F]{{6}}) ok=([01])", timeout=15)
        got = m.group(1).decode()
        assert got == payload, f"Write-NR packet {index} arrived as {got}, expected {payload}"
        assert int(m.group(2)) == 1, f"server rejected Write-NR packet {index}"
    m_done = server.expect(r"\[SERVER\] write_no_response burst done seen=(\d+) ok=([01])", timeout=15)
    assert int(m_done.group(1)) == 3, f"server saw {int(m_done.group(1))} of 3 Write-NR burst packets"
    assert int(m_done.group(2)) == 1, "Write-NR burst payloads were not preserved"

    client.expect_exact("[CLIENT] Status: write_no_response done", timeout=10)


def test_server_disconnect(server, client):
    client.expect_exact("[CLIENT] Waiting for server disconnect...", timeout=60)
    # The client is connected and discovered, so let the server drop the link now.
    server.write("SERVER_DISCONNECT_GO\n")
    server.expect_exact("[SERVER] Client disconnected", timeout=10)
    server.expect_exact("[SERVER] Server-initiated disconnect OK", timeout=10)
    client.expect_exact("[CLIENT] Server disconnected us", timeout=15)
    m_td = client.expect(r"\[CLIENT\] DisconnectTornDownInCallback ok=([01])", timeout=10)
    assert int(m_td.group(1)) == 1, "connection state was not torn down before onDisconnect ran"
    client.expect_exact("[CLIENT] Reconnected after server disconnect", timeout=30)
    server.expect_exact("[SERVER] Client connected", timeout=10)
    # Case 10 disconnects this link. Wait for Case 9 to finish using it.
    result = client.expect(
        rb"\[CLIENT\] (Services rediscovered|Service not found) after reconnect\r?\n",
        timeout=15,
    )
    assert result.group(1) == b"Services rediscovered", "service discovery failed on the reconnected link"


def test_introspection_and_permissions(server, client):
    """Case 15: exercises broader client API surface and verifies the new
    properties/permissions validation system for both characteristics and
    descriptors.

    Specifically asserts:
      * Services/characteristics can be enumerated from the client.
      * getRSSI() returns a value (connected link).
      * can*() introspection reflects the peer's declared properties on each
        known characteristic (including post-fail-closed masking).
      * A characteristic declared as Read|Write with only Read permission
        is advertised without the Write property and rejects writes at ATT.
      * The CCCD (0x2902) is present on a Notify characteristic, on both
        NimBLE (auto-created by the host) and Bluedroid (explicit).
      * bleValidateDescProps rejects malformed descriptor specs at
        construction time (None perms, reserved-UUID access-profile
        violations, authorization without a base direction) and accepts
        valid ones.
      * A read-only descriptor is readable and its write is rejected at ATT
        by both backends: regression guard for the historical Bluedroid
        bug where descriptor permissions were hardcoded to READ|WRITE.
    """
    # Both DUTs run in parallel. Consume the client's early reconnect marker
    # first so its subsequent introspection burst cannot push that marker out
    # of pytest-embedded's bounded expect window while server checks are read.
    client.expect_exact("[CLIENT] Reconnected for introspection", timeout=30)

    # Server-side construction-time validator checks.
    server.expect_exact("[SERVER] DescPerm validation start", timeout=15)
    server.expect_exact("[SERVER] DescPerm None rejected: 1", timeout=10)
    server.expect_exact("[SERVER] DescPerm 0x2904+Write rejected: 1", timeout=10)
    server.expect_exact("[SERVER] DescPerm 0x2900+Write rejected: 1", timeout=10)
    server.expect_exact("[SERVER] DescPerm 0x2902 read-only rejected: 1", timeout=10)
    server.expect_exact("[SERVER] DescPerm 0x2901 no-read rejected: 1", timeout=10)
    server.expect_exact("[SERVER] DescPerm WriteAuthorized-no-write rejected: 1", timeout=10)
    server.expect_exact("[SERVER] DescPerm valid accepted: 1", timeout=10)
    server.expect_exact("[SERVER] CharProp validation rejected=4/4 validAccepted=1", timeout=10)
    server.expect_exact("[SERVER] IncludedService removeBusy=1 removeOrderOk=1 removeInvalidOk=1", timeout=10)
    server.expect_exact("[SERVER] DescriptorHelpers ok=1", timeout=10)
    server.expect_exact("[SERVER] DescPerm validation done", timeout=10)

    m_rssi = client.expect(r"\[CLIENT\] RSSI: (-?\d+)\r?\n", timeout=10)
    rssi = int(m_rssi.group(1))
    # -128 is the sentinel getRSSI() returns when the read never completes, so
    # matching any integer here let a broken read pass as a success. Both DUTs
    # sit on the same bench, well inside this range.
    assert -110 <= rssi <= 20, f"getRSSI() returned {rssi}; -128 means the read failed or timed out"
    m_svc = client.expect(r"\[CLIENT\] Service count: (\d+)\r?\n", timeout=10)
    assert int(m_svc.group(1)) >= 1, "Expected at least 1 service on server"
    m_ch = client.expect(r"\[CLIENT\] Characteristic count: (\d+)\r?\n", timeout=10)
    # 6 original + 1 new fail-closed char. Allow >= to be backend-tolerant.
    assert int(m_ch.group(1)) >= 6, "Expected at least 6 characteristics on service"

    # Property introspection: exact flags match server-declared properties
    # (the RW char has only Read|Write, no Notify/Indicate, etc.).
    client.expect_exact("[CLIENT] RW: canRead=1 canWrite=1 canNotify=0 canIndicate=0", timeout=10)
    client.expect_exact("[CLIENT] Notify: canNotify=1 canIndicate=0 canRead=1", timeout=10)
    client.expect_exact("[CLIENT] Indicate: canIndicate=1 canNotify=0 canRead=1", timeout=10)
    client.expect_exact("[CLIENT] WriteNR: canWriteNoResponse=1 canWrite=0", timeout=10)

    # CCCD auto-created (NimBLE) or explicit (Bluedroid): must be discoverable
    # from the client either way, and descriptor discovery must stay strictly
    # within each characteristic's handle range.
    client.expect_exact("[CLIENT] RW descriptor count: 0 noCccdNotFound=1", timeout=10)
    client.expect_exact("[CLIENT] Notify descriptor count: 1", timeout=10)
    client.expect_exact("[CLIENT] Notify CCCD found: 1", timeout=10)
    client.expect_exact("[CLIENT] Dual descriptor count: 2 userDesc=Dual Characteristic", timeout=10)

    # Fail-closed permission masking: Write property must be stripped, reads
    # must succeed, writes must be rejected at the ATT layer.
    client.expect_exact("[CLIENT] FailClosed: canRead=1 canWrite=0", timeout=10)
    client.expect_exact("[CLIENT] FailClosed read: ro_data", timeout=10)
    client.expect(r"\[CLIENT\] FailClosed write rejected: [^\r\n]+", timeout=10)

    # Runtime enforcement of read-only descriptor permissions. A write here
    # succeeding would mean the Bluedroid descPerm translation regressed
    # back to the hardcoded READ|WRITE behavior.
    client.expect_exact("[CLIENT] DescPerm RO descriptor found", timeout=10)
    client.expect_exact("[CLIENT] DescPerm RO read: ro_desc_val", timeout=10)
    client.expect(r"\[CLIENT\] DescPerm RO write rejected: [^\r\n]+", timeout=10)

    client.expect_exact("[CLIENT] Introspection done", timeout=15)


def test_error_paths_and_misc(server, client):
    """Case 23: unknown UUIDs, typed reads, UUID algebra, implicit str UUID conv."""
    # Server-side local API tests (run immediately, before client connects).
    server.expect(r"\[SERVER\] Services: \d+", timeout=15)
    server.expect(r"\[SERVER\] GetService known ok=[01] started=[01]", timeout=5)
    m_unk = server.expect(r"\[SERVER\] GetService unknown ok=([01])", timeout=5)
    assert int(m_unk.group(1)) == 0, "unknown service must NOT resolve"
    server.expect(r"\[SERVER\] Characteristics: \d+", timeout=5)
    server.expect(r"\[SERVER\] GetCharacteristic known ok=[01]", timeout=5)
    m_unkc = server.expect(r"\[SERVER\] GetCharacteristic unknown ok=([01])", timeout=5)
    assert int(m_unkc.group(1)) == 0, "unknown characteristic must NOT resolve"
    server.expect(r"\[SERVER\] Characteristic handle=\d+", timeout=5)
    server.expect(r"\[SERVER\] UUID bitSize16=16 bitSize128=128 to16=0x180D eq=\d+", timeout=5)
    server.expect(r"\[SERVER\] UUID bitSize32=32 to32=0x[0-9A-F]+", timeout=5)
    m_str = server.expect(r"\[SERVER\] StrConv pass=(\d+) fail=(\d+)\r?\n", timeout=5)
    assert int(m_str.group(1)) > 0, "server StrConv: expected at least one passing check"
    assert int(m_str.group(2)) == 0, "server StrConv: implicit const char* UUID conversion failed"

    # Client connects while server waits (server polls for up to 20 s).
    client.expect_exact("[CLIENT] error_paths_and_misc connected", timeout=30)
    m_us = client.expect(r"\[CLIENT\] error_paths_and_misc getService unknown ok=([01])", timeout=10)
    assert int(m_us.group(1)) == 0, "client: unknown service must NOT resolve"
    m_uc = client.expect(r"\[CLIENT\] error_paths_and_misc getChar unknown ok=([01])", timeout=10)
    assert int(m_uc.group(1)) == 0, "client: unknown char must NOT resolve"
    m_sv = client.expect(r"\[CLIENT\] error_paths_and_misc setValue clientOk=([01]) svcOk=([01])", timeout=10)
    assert int(m_sv.group(1)) == 1, "BLEClient::setValue round-trip failed"
    assert int(m_sv.group(2)) == 1, "BLERemoteService::setValue round-trip failed"
    client.expect(r"\[CLIENT\] error_paths_and_misc typed u8=\d+ u16=\d+ u32=\d+ f32=-?\d+", timeout=10)
    client.expect(r"\[CLIENT\] error_paths_and_misc readBuf len=\d+", timeout=10)
    client.expect(r"\[CLIENT\] error_paths_and_misc readRaw len=\d+ nonNull=[01]", timeout=10)
    client.expect(r"\[CLIENT\] error_paths_and_misc UUID eq=1 ne=1 lt=1", timeout=10)
    client.expect(r"\[CLIENT\] error_paths_and_misc UUID bitSize16=16 128=128 toUint16=0x180D", timeout=10)
    client.expect(r"\[CLIENT\] error_paths_and_misc UUID valid=1 defaultBool=0", timeout=10)
    m_cache = client.expect(
        r"\[CLIENT\] error_paths_and_misc remote cache race clean=([01]) iterations=(\d+)", timeout=20
    )
    assert int(m_cache.group(1)) == 1 and int(m_cache.group(2)) > 0, "remote cache/parent getters raced tree teardown"
    client.expect(r"\[CLIENT\] error_paths_and_misc postDisc isConnected=[01]", timeout=15)
    m_wa = client.expect(r"\[CLIENT\] error_paths_and_misc writeAfterDisc ok=([01])", timeout=10)
    assert int(m_wa.group(1)) == 0, "write-after-disconnect must fail"
    m_discovery = client.expect(
        r"\[CLIENT\] error_paths_and_misc lazy discovery race clean=([01]) serviceResults=(\d+) descriptorResults=(\d+)",
        timeout=40,
    )
    assert int(m_discovery.group(1)) == 1, "lazy aggregate/targeted discovery raced cache invalidation"
    m_gen = client.expect(
        r"\[CLIENT\] error_paths_and_misc reconnect generation isolated=([01]) stale=InvalidState fresh=([01])",
        timeout=25,
    )
    assert int(m_gen.group(1)) == 1 and int(m_gen.group(2)) == 1, (
        "a retained remote handle crossed a disconnect/reconnect generation"
    )
    client.expect(r"\[CLIENT\] error_paths_and_misc connectAsync ok=[01]", timeout=10)
    client.expect(r"\[CLIENT\] error_paths_and_misc cancelConnect ok=[01]", timeout=10)
    m_cstr = client.expect(r"\[CLIENT\] StrConv pass=(\d+) fail=(\d+)\r?\n", timeout=10)
    assert int(m_cstr.group(1)) > 0, "client StrConv: expected at least one passing check"
    assert int(m_cstr.group(2)) == 0, "client StrConv: implicit const char* UUID conversion failed"
    client.expect_exact("[CLIENT] error_paths_and_misc reAdvRace idle", timeout=10)

    # Targeted sends honor the client's CCCD (GATT §3.3.3.3): the client is
    # connected but not subscribed, and a handle with no link has no client.
    server.expect_exact("[SERVER] NotifyHandle ok=0 ret=InvalidState status=ERROR_NOTIFY_DISABLED", timeout=25)
    server.expect_exact("[SERVER] IndicateHandle ok=0 ret=InvalidState status=ERROR_INDICATE_DISABLED", timeout=5)
    server.expect_exact("[SERVER] NotifyBadHandle ok=0 ret=NotConnected status=ERROR_NO_CLIENT", timeout=5)
    server.expect_exact("[SERVER] IsSubscribed handle", timeout=5)
    m_adv_stop = server.expect(
        r"\[SERVER\] error_paths_and_misc advPreemptStop supported=([01]) stopped=([01])",
        timeout=15,
    )
    assert int(m_adv_stop.group(2)) == 1, "stop() during advertising preemption-resume did not cancel the resume"
    m_adv_rem = server.expect(
        r"\[SERVER\] error_paths_and_misc advRemaining supported=([01]) resumeMs=(\d+)",
        timeout=15,
    )
    if int(m_adv_rem.group(1)) == 1:
        resume_ms = int(m_adv_rem.group(2))
        assert 1500 <= resume_ms <= 2500, f"preempted 3-second advertising restarted its full duration ({resume_ms} ms)"
    else:
        assert int(m_adv_rem.group(2)) == 0
    server.expect_exact("[SERVER] error_paths_and_misc reAdvRaceReady", timeout=15)
    client.write("ERR_READV_GO\n")
    m_race_conn = client.expect(r"\[CLIENT\] error_paths_and_misc reAdvRace connected=([01])", timeout=20)
    server.expect_exact("[SERVER] error_paths_and_misc reAdvRaceHolding", timeout=15)
    client.write("ERR_READV_DISC\n")
    client.expect_exact("[CLIENT] error_paths_and_misc reAdvRace disconnected", timeout=15)
    m_race = server.expect(
        r"\[SERVER\] error_paths_and_misc advReAdvRace supported=([01]) hadPeer=([01]) resumeEntered=([01]) "
        r"queued=([01]) restarted=([01])",
        timeout=20,
    )
    assert int(m_race.group(5)) == 1, "advertiseOnDisconnect restart was dropped by a preemption resume"
    if int(m_race.group(1)) == 1:
        assert int(m_race_conn.group(1)) == 1, "reAdvRace client failed to connect"
        assert int(m_race.group(2)) == 1, "server did not see the reAdvRace peer"
        assert int(m_race.group(3)) == 1, "preemption resume did not enter"
        assert int(m_race.group(4)) == 1, "advertiseOnDisconnect restart was not queued"
    client.expect_exact("[CLIENT] error_paths_and_misc done", timeout=15)
    server.expect_exact("[SERVER] error_paths_and_misc done", timeout=25)


def test_indication_busy_retry(server, client):
    """Case 33: indications queued right behind one the stack sent itself.
    On Bluedroid, deleting a started service makes the stack indicate Service
    Changed. The server's next indications are refused with ESP_GATT_BUSY until
    the client confirms it. The library must retry them, so all three are
    confirmed. On NimBLE they simply go out (serviceChanged=n/a)."""
    m_re = client.expect(
        r"\[CLIENT\] indication_busy_retry stack=(NimBLE|Bluedroid) staleRejected=([01]) rediscovered=([01]) resubscribed=([01]) "
        r"payload4=([01]) fullRange=([01])",
        timeout=60,
    )
    assert int(m_re.group(2)) == 1, (
        "indication_busy_retry: backend retained a stale remote handle after Service Changed"
    )
    assert int(m_re.group(3)) == 1 and int(m_re.group(4)) == 1, (
        "indication_busy_retry: client did not rediscover and restore subscriptions after Service Changed"
    )
    assert int(m_re.group(5)) == 1, (
        "indication_busy_retry: Service Changed callback payload was not the required 4-byte handle range"
    )
    if m_re.group(1) == b"Bluedroid":
        assert int(m_re.group(6)) == 1, (
            "indication_busy_retry: Bluedroid did not report its documented conservative full range"
        )
    server.write("INDICATE_RETRY_CONTINUE\n")
    m = server.expect(
        r"\[SERVER\] indication_busy_retry (no subscriber|serviceChanged=(0|1|n/a) confirmed=(\d+) failed=(\d+))\r?\n",
        timeout=60,
    )
    m_rx = client.expect(
        r"\[CLIENT\] indication_busy_retry svcChangedRx=(\d+) svcSubOk=([01]) busyPayloads=(\S*)\r?\n", timeout=60
    )
    client.expect_exact("[CLIENT] indication_busy_retry found=1 subscribed=1", timeout=60)
    assert m.group(1) != b"no subscriber", "indication_busy_retry: client never subscribed"
    service_changed = m.group(2).decode()
    confirmed = int(m.group(3))
    failed = int(m.group(4))
    svc_rx = int(m_rx.group(1))
    busy_payloads = m_rx.group(3).decode()
    LOGGER.info(
        f"indication_busy_retry: serviceChanged={service_changed} svcChangedRx={svc_rx} "
        f"confirmed={confirmed} failed={failed} busyPayloads={busy_payloads}"
    )
    # The server line only proves removeService() succeeded. The client line
    # proves a Service Changed indication was actually received over the air.
    assert int(m_rx.group(2)) == 1, "indication_busy_retry: client failed to subscribe to Service Changed (0x2A05)"
    assert svc_rx >= 1, "indication_busy_retry: client never received a Service Changed indication"
    assert confirmed == 3 and failed == 0, (
        f"indication_busy_retry: expected 3 confirmed indications, got confirmed={confirmed} failed={failed}"
    )
    assert busy_payloads == "busy_1,busy_2,busy_3", (
        f"indication_busy_retry: client received '{busy_payloads}', expected 'busy_1,busy_2,busy_3'"
    )
    server.expect_exact("[SERVER] indication_busy_retry done", timeout=20)
    client.expect_exact("[CLIENT] indication_busy_retry done", timeout=20)


def test_pending_send_edges(server, client):
    """Case 35: CCCD notify-vs-indicate bit routing on one ACL, in-flight
    removeService Busy, short-timeout read then destroy/re-read, and a notify
    flood. Per-peer CCCD, EATT, and withheld Handle Value Confirmation need a
    third DUT or a public EATT API / a non-confirming peer.
    """
    m_rb_ready = client.expect(r"\[CLIENT\] pending_send_edges rollbackReady fail=([01])", timeout=45)
    assert int(m_rb_ready.group(1)) == 1, "CCCD write failure must fail subscribe before the notify overlap window"
    server.write("PENDING_CCCD_GO\n")
    m_sub_rb = client.expect(r"\[CLIENT\] pending_send_edges subscribeRollback fail=([01]) resub=([01])", timeout=45)
    assert int(m_sub_rb.group(1)) == 1 and int(m_sub_rb.group(2)) == 1, (
        "CCCD write failure must roll back the notify callback and allow a later subscribe"
    )
    m_cmd = client.expect(
        r"\[CLIENT\] pending_send_edges callback commands clean=([01]) overlap=([01]) state=([01]) "
        r"accepted=(\d+) busy=(\d+) other=(\d+)",
        timeout=30,
    )
    assert int(m_cmd.group(1)) == 1 and int(m_cmd.group(2)) == 1 and int(m_cmd.group(3)) == 1
    bluedroid_commands = int(m_cmd.group(5)) == 1
    assert int(m_cmd.group(4)) + int(m_cmd.group(5)) + int(m_cmd.group(6)) == (10 if bluedroid_commands else 9)
    m_cccd = server.expect(r"\[SERVER\] pending_send_edges autoCCCD supported=([01]) owner=([01])", timeout=30)
    assert int(m_cccd.group(1)) == int(bluedroid_commands) and int(m_cccd.group(2)) == 1
    m_cmd_rx = server.expect(r"\[SERVER\] pending_send_edges callback command rx=(\d+)", timeout=30)
    assert int(m_cmd_rx.group(1)) >= 8
    m_c = client.expect(
        r"\[CLIENT\] pending_send_edges found=1 connected=1 notify=(\d+) indicate=(\d+)\r?\n",
        timeout=45,
    )
    assert int(m_c.group(1)) >= 1, "notify-only CCCD received no notification"
    assert int(m_c.group(2)) >= 1, "indicate-only CCCD received no indication"

    m_s_peer = server.expect(
        r"\[SERVER\] pending_send_edges cccd notifyOk=(\d+) indicateDisabled=(\d+) indicateOk=(\d+) notifyDisabled=(\d+)\r?\n",
        timeout=45,
    )
    assert int(m_s_peer.group(1)) >= 1, "notify() did not complete while CCCD notify was enabled"
    assert int(m_s_peer.group(2)) >= 1, "indicate() while CCCD was notify-only was not ERROR_INDICATE_DISABLED"
    assert int(m_s_peer.group(3)) >= 1, "indicate() did not complete after CCCD switched to indicate"
    assert int(m_s_peer.group(4)) >= 1, "notify() while CCCD was indicate-only was not ERROR_NOTIFY_DISABLED"

    client.expect_exact("[CLIENT] pending_send_edges mixedCccd armed=1", timeout=15)
    m_mixed = server.expect(
        r"\[SERVER\] pending_send_edges mixedSend first=(\S+) second=(\S+) steal=([01])",
        timeout=20,
    )
    assert m_mixed.group(1) == b"SUCCESS_INDICATE", (
        f"indication confirmation was demuxed as {m_mixed.group(1).decode()} while a notify was only reserved"
    )
    assert m_mixed.group(2) == b"SUCCESS_NOTIFY", (
        f"held notification completed as {m_mixed.group(2).decode()} after the indication"
    )
    assert int(m_mixed.group(3)) == 0, "pending notify reservation stole the indication confirmation"

    m_mixed_sub = server.expect(
        r"\[SERVER\] pending_send_edges mixedSendSubmitted first=(\S+) second=(\S+) steal=([01])",
        timeout=20,
    )
    mixed_sub_statuses = {m_mixed_sub.group(1), m_mixed_sub.group(2)}
    assert mixed_sub_statuses == {b"SUCCESS_INDICATE", b"SUCCESS_NOTIFY"}, (
        "indicate() then notify() must complete as one SUCCESS_INDICATE and one SUCCESS_NOTIFY, "
        f"got first={m_mixed_sub.group(1).decode()} second={m_mixed_sub.group(2).decode()}"
    )

    m_cf = client.expect(r"\[CLIENT\] pending_send_edges flood=(\d+)\r?\n", timeout=20)
    assert int(m_cf.group(1)) >= 1, "client received no flooded notifications"
    m_qrx = client.expect(r"\[CLIENT\] pending_send_edges queueRx=(\d+)\r?\n", timeout=20)
    assert int(m_qrx.group(1)) >= 8, "client did not receive queued indications"
    server.expect_exact("[SERVER] pending_send_edges localReadRemove ready", timeout=20)
    client.write("PENDING_READ_REMOVE_GO\n")
    client.expect_exact("[CLIENT] pending_send_edges localReadRemove armed=1", timeout=20)
    m_rm = server.expect(
        r"\[SERVER\] pending_send_edges removeBusy=([01]) accepted=(\d+) busy=(\d+) readEntered=([01]) "
        r"removeStarted=([01]) removeDone=([01]) removeIdle=([01])",
        timeout=20,
    )
    assert int(m_rm.group(1)) == 1, "removeService of a service with in-flight indications did not return Busy"
    assert int(m_rm.group(2)) >= 8, "in-flight removeService did not fill the indication queue"
    assert all(int(m_rm.group(i)) == 1 for i in range(4, 7)), "local GATT read/remove barrier did not overlap"
    remove_idle = int(m_rm.group(7))
    LOGGER.info("pending_send_edges removeIdle=%d", remove_idle)
    assert remove_idle == 1, "removeService of an idle service after queue drained failed"

    m_fl = server.expect(
        r"\[SERVER\] pending_send_edges flood sent=(\d+) confirmed=(\d+) failed=(\d+)\r?\n",
        timeout=25,
    )
    sent, confirmed, failed = (int(m_fl.group(i)) for i in range(1, 4))
    LOGGER.info(f"pending_send_edges flood sent={sent} confirmed={confirmed} failed={failed}")
    assert sent == 32, f"notify flood sent {sent} of 32"
    assert confirmed == sent and failed == 0, f"notify flood did not complete: confirmed={confirmed} failed={failed}"
    m_read_remove = client.expect(
        r"\[CLIENT\] pending_send_edges localReadRemove clean=([01]) attempts=(\d+)", timeout=20
    )
    assert int(m_read_remove.group(1)) == 1, "local GATT read/remove race did not finish cleanly"
    assert int(m_read_remove.group(2)) > 0, "local GATT read/remove race attempted no reads"

    m_to = client.expect(
        r"\[CLIENT\] pending_send_edges timeoutEmpty=([01]) overlapRejected=([01]) reread=([01]) "
        r"commandLateIsolated=([01]) writeLateIsolated=([01])",
        timeout=30,
    )
    assert int(m_to.group(1)) == 1, "short readValue timeout did not fail (handle destroy/re-read untested)"
    assert int(m_to.group(2)) == 1, "overlapping read reused a completion slot abandoned by timeout"
    assert int(m_to.group(3)) == 1, "read after timeout + destroy did not return the characteristic value"
    assert int(m_to.group(4)) == 1, "late write-command completion was attributed to a newer command"
    assert int(m_to.group(5)) == 1, "late confirmed-write completion was attributed to a newer write"
    client.expect_exact("[CLIENT] pending_send_edges notifyTeardown trigger=1", timeout=15)
    server.expect_exact("[SERVER] pending_send_edges notifyTeardown burst entered", timeout=15)
    client.write("PENDING_DISCONNECT_GO\n")
    if bluedroid_commands:
        server.expect_exact("[SERVER] pending_send_edges owner drop received", timeout=15)
        client.expect_exact("[CLIENT] pending_send_edges owner handles dropped=1", timeout=15)
        server.write("PENDING_OWNER_DROP_GO\n")
    client.expect_exact("[CLIENT] pending_send_edges notifyTeardown armed=1 pendingOwner=1 disconnected=1", timeout=15)
    m_re_adv = server.expect(
        r"\[SERVER\] pending_send_edges reAdvStop entered=([01]) stop=([01]) idle=([01])",
        timeout=20,
    )
    assert int(m_re_adv.group(1)) == 1 and int(m_re_adv.group(2)) == 1 and int(m_re_adv.group(3)) == 1, (
        "in-flight advertiseOnDisconnect restart must be waited out by stop() so advertising is idle"
    )
    m_td = server.expect(
        r"\[SERVER\] pending_send_edges notifyTeardown stack=(NimBLE|Bluedroid) attempted=(\d+) "
        r"accepted=(\d+) atDisconnect=(\d+) final=(\d+) success=(\d+) noClient=(\d+) "
        r"other=(\d+) late=(\d+)",
        timeout=20,
    )
    attempted, accepted, at_disconnect, final, success, no_client, other, late = (
        int(m_td.group(i)) for i in range(2, 10)
    )
    assert accepted > 0, "notification teardown scenario accepted no sends"
    assert at_disconnect == attempted and final == attempted, (
        "notification attempts did not receive exactly one terminal status before onDisconnect"
    )
    assert late == 0, "notification status arrived after onDisconnect"
    if m_td.group(1) == b"Bluedroid":
        assert success + no_client == attempted and other == 0, (
            "Bluedroid notification attempt did not receive success or link-loss status"
        )
        assert no_client > 0, "Bluedroid teardown left no pending notification to exercise ERROR_NO_CLIENT"
    else:
        assert success + no_client == accepted, (
            "NimBLE accepted notification did not receive success or link-loss status"
        )
        assert other == attempted - accepted, "NimBLE synchronous rejection did not receive exactly one error status"
    client.expect_exact(
        f"[CLIENT] pending_send_edges terminalShutdown supported={int(bluedroid_commands)} clean=1",
        timeout=30,
    )
    server.expect_exact("[SERVER] pending_send_edges BLEStream final release waiting", timeout=20)
    server.write("PENDING_STREAM_GO\n")
    server.expect_exact("[SERVER] pending_send_edges BLEStream final release ready=1", timeout=20)
    client.expect_exact("[CLIENT] pending_send_edges BLEStream final release connected=1", timeout=60)
    server.write("PENDING_STREAM_CONNECTED\n")
    server.expect_exact("[SERVER] pending_send_edges BLEStream final release connected=1", timeout=10)
    client.write("PENDING_STREAM_RELEASE_GO\n")
    client.expect_exact("[CLIENT] pending_send_edges BLEStream final release clean=1", timeout=30)
    server.expect_exact("[SERVER] pending_send_edges BLEStream final release done=1", timeout=20)
    server.expect_exact("[SERVER] pending_send_edges done", timeout=20)
    client.expect_exact("[CLIENT] pending_send_edges done", timeout=20)
