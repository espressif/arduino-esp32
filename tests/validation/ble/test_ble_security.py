"""
BLE validation: security group (9 of the 39 independent tests).

Covers pairing and MITM handling, authorization, encrypted permissions, bonds and the whitelist, deleteBond, numeric comparison reject, passkey entry, directed advertising and OOB, and bonded CCCD persistence.
Each test runs one firmware case on both DUTs through the server and client
fixtures in tests/conftest.py, so it can run alone, in any order, or repeatedly.

BLE5 and L2CAP cases self-skip on targets or builds without support.
"""

import logging

LOGGER = logging.getLogger(__name__)


def _assert_oob_reject(match, label):
    found, connected, read_ok, enc, bond, auth_fired, auth_success = (int(match.group(i)) for i in range(1, 8))
    assert found == 1 and connected == 1, f"{label}: client did not find and connect to the server"
    assert read_ok == 0 and enc == 0 and bond == 0, (
        f"{label}: OOB pairing must not encrypt, bond, or complete a secure read"
    )
    assert auth_fired == 1 and auth_success == 0, (
        f"{label}: library must report authentication failure, not hang or succeed"
    )


def test_security(server, client):
    m_server = server.expect(r"\[SERVER\] Passkey: (\d+)\r?\n", timeout=30)
    server_pin = m_server.group(1).decode()
    m_client = client.expect(r"\[CLIENT\] Passkey: (\d+)\r?\n", timeout=30)
    client_pin = m_client.group(1).decode()
    assert server_pin == client_pin, f"PIN mismatch: {server_pin} vs {client_pin}"

    server.expect_exact("[SERVER] Authentication complete", timeout=30)
    client.expect_exact("[CLIENT] Authentication complete", timeout=30)
    client.expect_exact("[CLIENT] Secure read: Secure Data!", timeout=10)
    m_sec = client.expect(r"\[CLIENT\] security startSecurity live=([01]) enc=([01]) bogus=([01])", timeout=10)
    assert int(m_sec.group(1)) == 1, "startSecurity(handle) failed on a live connection"
    assert int(m_sec.group(2)) == 1, "startSecurity(handle) did not encrypt the live connection"
    assert int(m_sec.group(3)) == 1, "startSecurity(unknown handle) did not return NotConnected"
    # onIdentity dedupe: the peer identity is surfaced exactly once per
    # connection on both backends. NimBLE receives identity from both
    # IDENTITY_RESOLVED and ENC_CHANGE and dedupes it in the library. Bluedroid
    # fires it once from AUTH_CMPL. A count != 1 means the dedupe regressed.
    m_id = client.expect(r"\[CLIENT\] security onIdentity count=(\d+)\r?\n", timeout=10)
    assert int(m_id.group(1)) == 1, f"onIdentity fired {m_id.group(1)} times, expected exactly 1 (dedupe regressed)"

    # Cross-stack event-order parity: the client lifecycle callbacks for a fresh
    # pairing connection must fire in the SAME order on NimBLE (esp32s3) and
    # Bluedroid (esp32). The golden order per impl/CONTRACT.md is
    # onConnect -> onMtuChanged -> onIdentity. Asserting the identical sequence on
    # both backends is what proves parity (the same test runs on both targets).
    #
    # Use expect_exact on the full golden string: not a greedy ([A-Z,]+) capture.
    # Serial arrives in arbitrary chunks. A prefix-matching regex can succeed on
    # "CONNE" before "CT,MTU,IDENTITY" arrives. An exact full-line payload cannot.
    client.expect_exact("[CLIENT] security ORDER=CONNECT,MTU,IDENTITY", timeout=10)

    # No-MITM regression for startSecurity (Bluedroid forced ENCRYPT_MITM):
    # with mitm=false on both peers, the re-paired link must be encrypted but
    # NOT MITM-authenticated. A forced-MITM stack pairs authenticated here
    # (numeric comparison auto-confirms) and fails the auth==0 assertion.
    # S31 split-controller Bluedroid ignores the runtime authreq update, so it
    # reports strict=0 and takes a documented skip until the stack is fixed.
    server.write("SEC_MITM_GO\n")
    server.expect_exact("[SERVER] security mitm off", timeout=20)
    client.write("SEC_MITM_CLIENT_GO\n")
    m_mitm = client.expect(r"\[CLIENT\] security noMitm enc=([01]) auth=([01]) strict=([01])\r?\n", timeout=90)
    assert int(m_mitm.group(1)) == 1, "no-MITM re-pairing did not encrypt the link"
    if int(m_mitm.group(3)) == 1:
        assert int(m_mitm.group(2)) == 0, "no-MITM link is MITM-authenticated: startSecurity forced MITM"
    else:
        LOGGER.warning("SKIP no-MITM MITM-absence check on S31 Bluedroid (stack ignores runtime authreq updates)")


def test_authorization(server, client):
    """Case 18: application-level authorization callbacks approve/deny writes."""
    server.expect_exact("[SERVER] authorization authz ready", timeout=10)
    client.expect_exact("[CLIENT] authorization connected", timeout=30)
    client.expect(r"\[CLIENT\] Authz read: \S+", timeout=10)
    client.expect(r"\[CLIENT\] Authz write OK status: [01]", timeout=10)
    client.expect(r"\[CLIENT\] Authz write NO status: [01]", timeout=10)
    client.expect(r"\[CLIENT\] Authz readback: \S+", timeout=10)
    client.expect_exact("[CLIENT] authorization done", timeout=10)

    m = server.expect(
        r"\[SERVER\] Authz counters reads=(\d+) writesOK=(\d+) writesDeny=(\d+)\r?\n",
        timeout=30,
    )
    reads = int(m.group(1))
    writes_ok = int(m.group(2))
    writes_deny = int(m.group(3))
    assert reads >= 1, f"expected at least 1 authorized read, got {reads}"
    assert writes_ok >= 1, f"expected at least 1 authorized write, got {writes_ok}"
    assert writes_deny >= 1, f"expected at least 1 denied write, got {writes_deny}"
    server.expect(r"\[SERVER\] Authz lastAttrHandle=\d+", timeout=5)
    server.expect_exact("[SERVER] authorization done", timeout=10)


def test_encrypted_perm_enforcement(server, client):
    """Case 19: encrypted characteristic reads/writes succeed over paired link."""
    client.expect_exact("[CLIENT] encrypted_perm_enforcement connected", timeout=30)
    client.expect(r"\[CLIENT\] Enc read: \S+", timeout=10)
    client.expect_exact("[CLIENT] Enc write ok=1", timeout=10)
    # Post-pairing positive control: the link must be encrypted, authenticated
    # and bonded on both sides. Anything less means encryption/bonding regressed.
    client.expect_exact("[CLIENT] encrypted_perm_enforcement sec enc=1 auth=1 bond=1", timeout=10)
    client.expect_exact("[CLIENT] encrypted_perm_enforcement done", timeout=10)

    server.expect_exact("[SERVER] encrypted_perm_enforcement encSec enc=1 auth=1 bond=1", timeout=15)
    server.expect_exact("[SERVER] encrypted_perm_enforcement done", timeout=10)


def test_bond_and_whitelist(server, client):
    """Case 22: bond enumeration + whitelist + IRK retrieval + IRK cross-check.

    Both sides export their local IRK (distributed during SMP pairing) and the
    peer's IRK (received from the other side). A correct SMP exchange must
    satisfy local(server) == peer(client) AND local(client) == peer(server),
    which confirms the identity-resolving keys round-tripped the air.
    """
    irks = {}  # {(side, kind): hex_str}
    for tag, dut in [("SERVER", server), ("CLIENT", client)]:
        dut.expect(rf"\[{tag}\] Bond count: \d+", timeout=15)
        dut.expect(rf"\[{tag}\] Whitelist add=[01] isOn=[01] remove=[01] after=[01]", timeout=10)
        m_local = dut.expect(rf"\[{tag}\] LocalIRK present=([01]) hex=([0-9a-fA-F]*)\r?\n", timeout=10)
        m_peer = dut.expect(rf"\[{tag}\] PeerIRK present=([01]) hex=([0-9a-fA-F]*)\r?\n", timeout=10)
        irks[(tag, "local")] = (int(m_local.group(1)), m_local.group(2).decode().lower())
        irks[(tag, "peer")] = (int(m_peer.group(1)), m_peer.group(2).decode().lower())
    server.expect_exact("[SERVER] bond_and_whitelist done", timeout=10)
    client.expect_exact("[CLIENT] bond_and_whitelist done", timeout=10)

    # Cross-check: IRK distribution must be symmetric across the pair.
    for (tag, kind), (present, hexstr) in irks.items():
        assert present == 1, f"{tag} {kind} IRK missing — key distribution not negotiated"
        assert len(hexstr) == 32, f"{tag} {kind} IRK malformed: {hexstr}"
    assert irks[("SERVER", "local")][1] == irks[("CLIENT", "peer")][1], (
        f"server local IRK {irks[('SERVER', 'local')][1]} != client peer IRK {irks[('CLIENT', 'peer')][1]}"
    )
    assert irks[("CLIENT", "local")][1] == irks[("SERVER", "peer")][1], (
        f"client local IRK {irks[('CLIENT', 'local')][1]} != server peer IRK {irks[('SERVER', 'peer')][1]}"
    )


def test_deletebond_roundtrip(server, client):
    """Case 30: deleteBond fully round-trips: an existing bond is deleted on
    both ends, the store is confirmed empty, then reading the authenticated
    characteristic forces a fresh pairing that re-establishes the bond.
    """
    server.expect_exact("[SERVER] Services after begin: 0", timeout=45)
    server.expect(r"\[SERVER\] deletebond_roundtrip bondsBefore=\d+", timeout=20)
    m_sdel = server.expect(r"\[SERVER\] deletebond_roundtrip deleteOk=([01])", timeout=15)
    assert int(m_sdel.group(1)) == 1, "server deleteBond() failed"
    server.expect(r"\[SERVER\] deletebond_roundtrip bondsAfterDelete=\d+", timeout=15)
    m_adv = server.expect(r"\[SERVER\] deletebond_roundtrip isAdvAfterDelete=([01])", timeout=15)
    assert int(m_adv.group(1)) == 1, "advertising did not survive deleteBond() (stack preempt was not resumed)"

    m_cb = client.expect(r"\[CLIENT\] deletebond_roundtrip bondsBefore=(\d+)\r?\n", timeout=45)
    m_scan = client.expect(
        r"\[CLIENT\] deletebond_roundtrip preemptScan start=([01]) complete=([01]) elapsed=(\d+)", timeout=15
    )
    assert int(m_scan.group(1)) == 1, "finite scan did not start before deleteBond"
    assert int(m_scan.group(2)) == 1, "preempted finite scan did not complete"
    assert int(m_scan.group(3)) >= 3500, f"preempted 4-second scan completed prematurely ({int(m_scan.group(3))} ms)"
    assert int(m_scan.group(3)) <= 5500, (
        f"preempted 4-second scan restarted its full duration ({int(m_scan.group(3))} ms)"
    )
    m_replace = client.expect(
        r"\[CLIENT\] deletebond_roundtrip sessionReplace first=([01]) replacement=([01]) completions=(\d+) "
        r"elapsed=(\d+) stopped=([01])",
        timeout=10,
    )
    assert int(m_replace.group(1)) == 1 and int(m_replace.group(2)) == 1, "scan session replacement failed to start"
    assert int(m_replace.group(3)) == 1, "superseded scan completion leaked into the replacement session"
    assert 500 <= int(m_replace.group(4)) <= 2000, "replacement scan completed at the wrong session deadline"
    assert int(m_replace.group(5)) == 1, "replacement scan remained active after completion"
    m_preempt_stop = client.expect(
        r"\[CLIENT\] deletebond_roundtrip preemptStop clean=([01]) retained=([01])", timeout=10
    )
    assert int(m_preempt_stop.group(1)) == 1, (
        "stop during native scan preemption leaked or freed its callback context early"
    )
    m_churn = client.expect(r"\[CLIENT\] deletebond_roundtrip scanChurn clean=([01]) heapDelta=(-?\d+)", timeout=15)
    assert int(m_churn.group(1)) == 1, (
        f"repeated scan start/stop leaked or corrupted heap ({int(m_churn.group(2))} bytes)"
    )
    m_host_churn = client.expect(
        r"\[CLIENT\] deletebond_roundtrip hostScanChurn clean=([01]) cycles=(0|48)", timeout=15
    )
    assert int(m_host_churn.group(1)) == 1, "callback-context scan churn failed or exhausted NimBLE events"
    m_cdel = client.expect(r"\[CLIENT\] deletebond_roundtrip deleteOk=([01])", timeout=15)
    assert int(m_cdel.group(1)) == 1, "client deleteBond() failed"
    m_cd = client.expect(r"\[CLIENT\] deletebond_roundtrip bondsAfterDelete=(\d+)\r?\n", timeout=15)
    assert int(m_cb.group(1)) >= 1, "client had no bond to delete (security pairing missing?)"
    assert int(m_cd.group(1)) == 0, "client bond store not empty after deleteBond"

    m_cr = client.expect(
        r"\[CLIENT\] deletebond_roundtrip reEnc=([01]) reBond=([01]) bondsAfterRepair=(\d+)\r?\n",
        timeout=45,
    )
    assert int(m_cr.group(1)) == 1, "link not encrypted after deleteBond re-pair"
    assert int(m_cr.group(2)) == 1, "link not bonded after deleteBond re-pair"
    assert int(m_cr.group(3)) >= 1, "bond store still empty after re-pair (deleteBond round-trip failed)"

    m_sr = server.expect(
        r"\[SERVER\] deletebond_roundtrip rebonded=([01]) bondsAfterRepair=(\d+) identityCount=(\d+)\r?\n",
        timeout=45,
    )
    assert int(m_sr.group(1)) == 1, "server did not observe a bonded re-pair"
    assert int(m_sr.group(3)) == 1, f"server onIdentity fired {int(m_sr.group(3))} times on re-pair, expected 1"

    client.expect_exact("[CLIENT] deletebond_roundtrip done", timeout=15)
    server.expect_exact("[SERVER] deletebond_roundtrip done", timeout=15)


def test_nc_reject(server, client):
    """Case 31: an explicit Numeric-Comparison reject must abort pairing: the
    client returns false from its confirm handler, so the authenticated read
    fails and neither end ends up encrypted or bonded. Runs on both stacks.
    """
    m_c = client.expect(
        r"\[CLIENT\] nc_reject ncReject readOk=([01]) enc=([01]) bond=([01]) bonds=(\d+) "
        r"authFired=([01]) authSuccess=([01]) identityCount=(\d+)",
        timeout=60,
    )
    assert int(m_c.group(1)) == 0, "secure read succeeded despite the numeric-comparison reject"
    assert int(m_c.group(2)) == 0, "link encrypted despite the numeric-comparison reject"
    assert int(m_c.group(3)) == 0, "link bonded despite the numeric-comparison reject"
    assert int(m_c.group(4)) == 0, "a bond persisted despite the numeric-comparison reject"
    assert int(m_c.group(5)) == 1, "auth-complete did not fire on the rejecting central"
    assert int(m_c.group(6)) == 0, "auth-complete reported success despite the reject"
    assert int(m_c.group(7)) == 0, f"client onIdentity fired {int(m_c.group(7))} times despite failed pairing"

    m_s = server.expect(
        r"\[SERVER\] nc_reject ncReject sawPeer=([01]) bonds=(\d+) identityCount=(\d+)\r?\n", timeout=60
    )
    assert int(m_s.group(2)) == 0, "server retained a bond despite the numeric-comparison reject"
    assert int(m_s.group(3)) == 0, f"server onIdentity fired {int(m_s.group(3))} times despite failed pairing"

    client.expect_exact("[CLIENT] nc_reject done", timeout=15)
    server.expect_exact("[SERVER] nc_reject done", timeout=15)


def test_passkey_entry(server, client):
    """Case 32: passkey-entry pairing: the peripheral is DisplayOnly with a
    fixed static passkey and the central is KeyboardOnly and supplies the same
    value, forcing the SMP Passkey Entry method. The authenticated read must
    succeed and both ends must end up encrypted + bonded.
    """
    m_c = client.expect(
        r"\[CLIENT\] passkey_entry passkeyEntry enc=([01]) bond=([01]) bonds=(\d+) authFired=([01]) authSuccess=([01])",
        timeout=75,
    )
    assert int(m_c.group(1)) == 1, "passkey-entry pairing did not encrypt the link"
    assert int(m_c.group(2)) == 1, "passkey-entry pairing did not bond"
    assert int(m_c.group(3)) >= 1, "no bond stored after passkey-entry pairing"

    m_s = server.expect(r"\[SERVER\] passkey_entry passkeyEntry rebonded=([01]) bonds=(\d+)\r?\n", timeout=75)
    assert int(m_s.group(1)) == 1, "server did not observe a bonded passkey-entry pairing"
    assert int(m_s.group(2)) >= 1, "server stored no bond after passkey-entry pairing"

    client.expect_exact("[CLIENT] passkey_entry done", timeout=15)
    server.expect_exact("[SERVER] passkey_entry done", timeout=15)


def test_directed_adv_and_oob(server, client):
    m_addr = client.expect(r"\[CLIENT\] directed_adv_and_oob addr=([0-9A-Fa-f:]{17})", timeout=20)
    addr = m_addr.group(1).decode()
    server.write(f"DIRECTED_PEER {addr}\n")
    m_dir = server.expect(
        r"\[SERVER\] directed_adv_and_oob directed noPeer=([01]) start=([01]) status=(\S+) rc=(-?\d+)", timeout=15
    )
    assert int(m_dir.group(1)) == 1, "directed start without setDirectedAddress must be InvalidParam"
    assert int(m_dir.group(2)) == 1, "directed high-duty start with the client address failed"
    client.write("DIRECTED_CONNECT_GO\n")
    m_cc = client.expect(r"\[CLIENT\] directed_adv_and_oob directed connected=([01])", timeout=10)
    assert int(m_cc.group(1)) == 1, "client did not connect to high-duty directed advertising"
    m_sc = server.expect(r"\[SERVER\] directed_adv_and_oob directed connected=([01])", timeout=10)
    assert int(m_sc.group(1)) == 1, "server did not observe the directed-advertising connection"
    server.expect_exact("[SERVER] directed_adv_and_oob oobLegacyReady", timeout=15)
    client.write("DIRECTED_OOB_GO\n")
    m_cl = client.expect(
        r"\[CLIENT\] directed_adv_and_oob oobLegacy found=([01]) connected=([01]) readOk=([01]) enc=([01]) "
        r"bond=([01]) authFired=([01]) authSuccess=([01])",
        timeout=40,
    )
    _assert_oob_reject(m_cl, "legacy OOB")
    m_sl = server.expect(
        r"\[SERVER\] directed_adv_and_oob oobLegacy sawPeer=([01]) bonds=(\d+) authFired=([01]) authSuccess=([01])",
        timeout=40,
    )
    assert int(m_sl.group(1)) == 1 and int(m_sl.group(2)) == 0, "legacy OOB must connect and must not store a bond"
    assert int(m_sl.group(3)) == 1 and int(m_sl.group(4)) == 0, (
        "legacy OOB must report authentication failure on the server"
    )
    server.expect_exact("[SERVER] directed_adv_and_oob oobScReady", timeout=15)
    client.write("DIRECTED_OOB_SC_GO\n")
    m_csc = client.expect(
        r"\[CLIENT\] directed_adv_and_oob oobSc found=([01]) connected=([01]) readOk=([01]) enc=([01]) "
        r"bond=([01]) authFired=([01]) authSuccess=([01])",
        timeout=40,
    )
    _assert_oob_reject(m_csc, "OOB-SC")
    m_ssc = server.expect(
        r"\[SERVER\] directed_adv_and_oob oobSc sawPeer=([01]) bonds=(\d+) authFired=([01]) authSuccess=([01])",
        timeout=40,
    )
    assert int(m_ssc.group(1)) == 1 and int(m_ssc.group(2)) == 0, "OOB-SC must connect and must not store a bond"
    assert int(m_ssc.group(3)) == 1 and int(m_ssc.group(4)) == 0, (
        "OOB-SC must report authentication failure on the server"
    )
    client.expect_exact("[CLIENT] directed_adv_and_oob done", timeout=15)
    server.expect_exact("[SERVER] directed_adv_and_oob done", timeout=15)


def test_bonded_cccd_persistence(server, client):
    """Case 38: Bonded CCCD persistence and restoration (Core Spec Vol 3, Part G, §3.3.3.3)."""
    server.expect_exact("[SERVER] bonded_cccd_persistence step1 ready", timeout=25)
    client.write("BOND_CCCD_STEP_1\n")
    m_unb = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence unbonded found=([01]) enc1=([01]) bond1=([01]) "
        r"preOk=([01]) preVal=(\d+) postOk=([01]) postVal=(\d+)\r?\n",
        timeout=45,
    )
    assert int(m_unb.group(1)) == 1, "client did not find bonded_cccd_persistence server"
    assert int(m_unb.group(2)) == 1 and int(m_unb.group(3)) == 0, "unbonded pairing must encrypt without bonding"
    assert int(m_unb.group(4)) == 1 and int(m_unb.group(5)) == 0, "unbonded CCCD must read 0 before encryption"
    assert int(m_unb.group(6)) == 1 and int(m_unb.group(7)) == 0, "unbonded CCCD must not persist across reconnect"

    server.write("BOND_CCCD_STEP_2\n")
    server.expect_exact("[SERVER] bonded_cccd_persistence step2 ready", timeout=15)
    client.write("BOND_CCCD_STEP_3\n")
    m_pair = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence paired bond=([01]) subN=([01]) subB=([01])\r?\n",
        timeout=30,
    )
    assert int(m_pair.group(1)) == 1 and int(m_pair.group(2)) == 1 and int(m_pair.group(3)) == 1, (
        "bonded session did not complete pre-bond + post-bond subscriptions"
    )

    server.write("BOND_CCCD_STEP_4\n")
    server.expect_exact("[SERVER] bonded_cccd_persistence reconn armed", timeout=15)
    client.write("BOND_CCCD_STEP_5\n")
    m_pre_c = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence preEnc okN=([01]) valN=(\d+) okB=([01]) valB=(\d+)\r?\n",
        timeout=25,
    )
    assert (
        int(m_pre_c.group(1)) == 1
        and int(m_pre_c.group(2)) == 0
        and int(m_pre_c.group(3)) == 1
        and int(m_pre_c.group(4)) == 0
    ), "persisted CCCDs must not be active on an unencrypted reconnect"

    server.write("BOND_CCCD_STEP_6\n")
    m_pre_s = server.expect(
        r"\[SERVER\] bonded_cccd_persistence preEnc subCountN=(\d+) subCountB=(\d+)\r?\n", timeout=10
    )
    assert int(m_pre_s.group(1)) == 0 and int(m_pre_s.group(2)) == 0, (
        "server reported active subscribers on an unencrypted reconnect before bond restoration"
    )

    client.write("BOND_CCCD_STEP_7\n")
    m_post_c = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence postEnc enc=([01]) bond=([01]) okN=([01]) valN=(\d+) okB=([01]) valB=(\d+)\r?\n",
        timeout=25,
    )
    assert int(m_post_c.group(1)) == 1 and int(m_post_c.group(2)) == 1, "bonded reconnect did not re-encrypt with bond"
    assert int(m_post_c.group(3)) == 1 and int(m_post_c.group(4)) == 1, (
        f"pre-bond Notify CCCD (0x0001) was not restored on bonded re-encryption (got {int(m_post_c.group(4))})"
    )
    assert int(m_post_c.group(5)) == 1 and int(m_post_c.group(6)) == 3, (
        f"post-bond CCCD (0x0003) was not restored on bonded re-encryption (got {int(m_post_c.group(6))})"
    )

    server.write("BOND_CCCD_STEP_8\n")
    m_rest = server.expect(
        r"\[SERVER\] bonded_cccd_persistence restored subN=(\d+) valN=(\d+) subB=(\d+) valB=(\d+) "
        r"cbEnc=([01]) cbBond=([01]) isSubN=([01]) isSubB=([01]) "
        r"notifyOk=(\d+) indOk=(\d+) ORDER=(\S+)\r?\n",
        timeout=20,
    )
    assert int(m_rest.group(1)) == 1 and int(m_rest.group(2)) == 1, (
        "server did not fire onSubscribe(0x0001) for notifyChr"
    )
    assert int(m_rest.group(3)) == 1 and int(m_rest.group(4)) == 3, (
        "server did not fire onSubscribe(0x0003) for bothChr"
    )
    assert int(m_rest.group(5)) == 1 and int(m_rest.group(6)) == 1, (
        "onSubscribe ConnInfo did not reflect encrypted+bonded link"
    )
    assert int(m_rest.group(7)) == 1 and int(m_rest.group(8)) == 1, "isSubscribed(conn) false after CCCD restoration"
    assert int(m_rest.group(9)) == 1 and int(m_rest.group(10)) == 1, (
        "restored notify/indicate did not succeed over the air"
    )
    order_str = m_rest.group(11).decode()
    assert order_str in (
        "IDENT,AUTH,SUB_N,SUB_B",
        "IDENT,AUTH,SUB_B,SUB_N",
    ), f"unexpected bonded CCCD restore callback order: {order_str}"

    client.write("BOND_CCCD_STEP_9\n")
    m_upd = client.expect(r"\[CLIENT\] bonded_cccd_persistence updated unsubN=([01]) indOnlyB=([01])\r?\n", timeout=20)
    assert int(m_upd.group(1)) == 1 and int(m_upd.group(2)) == 1, "client failed to update CCCDs while bonded"

    server.write("BOND_CCCD_STEP_10\n")
    m_rst = server.expect(r"\[SERVER\] bonded_cccd_persistence restarted ready=([01])\r?\n", timeout=25)
    assert int(m_rst.group(1)) == 1, "server failed to restart stack for NVS persistence check"

    client.write("BOND_CCCD_STEP_11\n")
    m_ar_c = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence afterRestart enc=([01]) bond=([01]) okN=([01]) valN=(\d+) okB=([01]) valB=(\d+)\r?\n",
        timeout=40,
    )
    assert int(m_ar_c.group(1)) == 1 and int(m_ar_c.group(2)) == 1, (
        "reconnect after server restart did not encrypt+bond"
    )
    assert int(m_ar_c.group(3)) == 1 and int(m_ar_c.group(4)) == 0, (
        "unsubscribed CCCD was still non-zero after server restart"
    )
    assert int(m_ar_c.group(5)) == 1 and int(m_ar_c.group(6)) == 2, (
        f"Indicate-only CCCD (0x0002) did not survive server BLE.end()/begin() in NVS (got {int(m_ar_c.group(6))})"
    )

    server.write("BOND_CCCD_STEP_12\n")
    m_ar_s = server.expect(
        r"\[SERVER\] bonded_cccd_persistence afterRestart subCountN=(\d+) subCountB=(\d+) "
        r"subN=(\d+) subB=(\d+) valB=(\d+) notifyRej=([01]) indOk=(\d+)\r?\n",
        timeout=20,
    )
    assert int(m_ar_s.group(1)) == 0 and int(m_ar_s.group(2)) == 1, "subscriber counts wrong after NVS restart restore"
    assert int(m_ar_s.group(3)) == 0 and int(m_ar_s.group(4)) == 1 and int(m_ar_s.group(5)) == 2, (
        "onSubscribe events after server restart did not match persisted 0x0002"
    )
    assert int(m_ar_s.group(6)) == 1 and int(m_ar_s.group(7)) == 1, (
        "restored Indicate-only CCCD did not reject notify(conn) or confirm indicate()"
    )

    client.write("BOND_CCCD_STEP_13\n")
    m_d5 = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence disc5 enc2=([01]) bond2=([01]) okB2=([01]) valB2=(\d+)\r?\n",
        timeout=25,
    )
    assert int(m_d5.group(1)) == 1 and int(m_d5.group(2)) == 1, (
        "second consecutive bonded reconnect without stack restart failed to re-encrypt with bond"
    )
    assert int(m_d5.group(3)) == 1 and int(m_d5.group(4)) == 2, (
        f"second consecutive bonded reconnect lost Indicate-only CCCD (got {int(m_d5.group(4))})"
    )

    server.write("BOND_CCCD_STEP_14\n")
    m_db = server.expect(r"\[SERVER\] bonded_cccd_persistence delBond ok=([01]) bondsAfter=(\d+)\r?\n", timeout=15)
    assert int(m_db.group(1)) == 1 and int(m_db.group(2)) == 0, "server deleteBond() failed"

    client.write("BOND_CCCD_STEP_15\n")
    m_adb = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence afterDelBond bond=([01]) okB=([01]) valB=(\d+) resubN=([01])\r?\n",
        timeout=30,
    )
    assert int(m_adb.group(1)) == 1 and int(m_adb.group(4)) == 1, "re-pair after deleteBond() failed"
    assert int(m_adb.group(2)) == 1 and int(m_adb.group(3)) == 0, (
        f"deleteBond() left stale CCCD in NVS (valB={int(m_adb.group(3))})"
    )

    server.write("BOND_CCCD_STEP_16\n")
    m_da = server.expect(
        r"\[SERVER\] bonded_cccd_persistence delAll subBOnRepair=(\d+) bondsAfter=(\d+)\r?\n", timeout=15
    )
    assert int(m_da.group(1)) == 0, "server fired stale onSubscribe during fresh re-pair after deleteBond()"
    assert int(m_da.group(2)) == 0, "server deleteAllBonds() left bonds behind"

    client.write("BOND_CCCD_STEP_17\n")
    m_ada_c = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence afterDelAll bond=([01]) okN=([01]) valN=(\d+) heap=([01])\r?\n",
        timeout=30,
    )
    assert int(m_ada_c.group(1)) == 1, "re-pair after deleteAllBonds() failed"
    assert int(m_ada_c.group(2)) == 1 and int(m_ada_c.group(3)) == 0, (
        f"deleteAllBonds() left stale CCCD in NVS (valN={int(m_ada_c.group(3))})"
    )
    assert int(m_ada_c.group(4)) == 1, "client heap corrupted in bonded_cccd_persistence"

    server.write("BOND_CCCD_STEP_18\n")
    m_ada_s = server.expect(
        r"\[SERVER\] bonded_cccd_persistence afterDelAll subNOnRepair=(\d+) heap=([01])\r?\n", timeout=15
    )
    assert int(m_ada_s.group(1)) == 0, "server fired stale onSubscribe during fresh re-pair after deleteAllBonds()"
    assert int(m_ada_s.group(2)) == 1, "server heap corrupted in bonded_cccd_persistence"

    # Bond-store query failure and uninitialized-handle guards: none of these
    # error paths may wipe valid persisted CCCDs from NVS.
    server.write("BOND_CCCD_STEP_19\n")
    server.expect_exact("[SERVER] bonded_cccd_persistence armListFail ok=1", timeout=15)

    client.write("BOND_CCCD_STEP_20\n")
    m_plf = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence pruneListFail sub=([01]) bond=([01]) enc2=([01]) okN=([01]) valN=(\d+)\r?\n",
        timeout=45,
    )

    server.write("BOND_CCCD_STEP_21\n")
    m_anf = server.expect(r"\[SERVER\] bonded_cccd_persistence armNumFail listHook=([01])\r?\n", timeout=15)

    client.write("BOND_CCCD_STEP_22\n")
    m_pnf = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence pruneNumFail sub=([01]) bond=([01]) enc2=([01]) okN=([01]) valN=(\d+)\r?\n",
        timeout=45,
    )

    server.write("BOND_CCCD_STEP_23\n")
    m_dnf = server.expect(
        r"\[SERVER\] bonded_cccd_persistence delNumFail numPruneHook=([01]) delNumRej=([01])\r?\n", timeout=15
    )

    client.write("BOND_CCCD_STEP_24\n")
    m_adnf = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence afterDelNumFail enc=([01]) okN=([01]) valN=(\d+)\r?\n", timeout=30
    )

    server.write("BOND_CCCD_STEP_25\n")
    m_edg = server.expect(
        r"\[SERVER\] bonded_cccd_persistence endDelGuard delAllInv=([01]) delOneInv=([01]) bondsEmpty=([01]) restart=([01])\r?\n",
        timeout=20,
    )

    client.write("BOND_CCCD_STEP_26\n")
    m_aed = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence afterEndDel enc=([01]) okN=([01]) valN=(\d+) heap=([01])\r?\n",
        timeout=30,
    )

    server.write("BOND_CCCD_STEP_27\n")
    server.expect_exact("[SERVER] bonded_cccd_persistence armRpaDisc ok=1", timeout=15)

    client.write("BOND_CCCD_STEP_28\n")
    m_rpa = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence rpaPidDisc enc=([01]) okN=([01]) valN=(\d+)\r?\n", timeout=45
    )

    server.write("BOND_CCCD_STEP_29\n")
    m_aua = server.expect(r"\[SERVER\] bonded_cccd_persistence armUnmatchedAuth rpaHook=([01])\r?\n", timeout=15)

    client.write("BOND_CCCD_STEP_30\n")
    m_uac = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence unmatchedAuth enc=([01]) okN=([01]) valN=(\d+)\r?\n", timeout=45
    )

    server.write("BOND_CCCD_STEP_31\n")
    m_auk = server.expect(r"\[SERVER\] bonded_cccd_persistence armUnmatchedKey unmAuthHook=([01])\r?\n", timeout=15)

    client.write("BOND_CCCD_STEP_32\n")
    m_ukc = client.expect(
        r"\[CLIENT\] bonded_cccd_persistence unmatchedKey enc=([01]) okN=([01]) valN=(\d+) heap=([01])\r?\n",
        timeout=45,
    )
    client.expect_exact("[CLIENT] bonded_cccd_persistence done", timeout=10)

    server.write("BOND_CCCD_STEP_33\n")
    m_pd = server.expect(r"\[SERVER\] bonded_cccd_persistence pruneDone unmKeyHook=([01]) heap=([01])\r?\n", timeout=15)
    server.expect_exact("[SERVER] bonded_cccd_persistence done", timeout=10)

    prune_failures = []
    if not (
        int(m_plf.group(1)) == 1 and int(m_plf.group(2)) == 1 and int(m_plf.group(3)) == 1 and int(m_plf.group(4)) == 1
    ):
        prune_failures.append(f"pruneListFail setup failed: {m_plf.group(0).strip()}")
    if int(m_plf.group(5)) != 1:
        prune_failures.append(
            f"bond-list failure in pruneOrphanedBondedCccds() wiped persisted CCCD (valN={int(m_plf.group(5))})"
        )
    if int(m_anf.group(1)) != 1:
        prune_failures.append("bondListQueryFailures hook was not consumed")
    if not (
        int(m_pnf.group(1)) == 1 and int(m_pnf.group(2)) == 1 and int(m_pnf.group(3)) == 1 and int(m_pnf.group(4)) == 1
    ):
        prune_failures.append(f"pruneNumFail setup failed: {m_pnf.group(0).strip()}")
    if int(m_pnf.group(5)) != 1:
        prune_failures.append(
            f"bond-num failure in pruneOrphanedBondedCccds() wiped persisted CCCD (valN={int(m_pnf.group(5))})"
        )
    if int(m_dnf.group(1)) != 1:
        prune_failures.append("bondNumQueryFailures prune hook was not consumed")
    if int(m_dnf.group(2)) != 1:
        prune_failures.append("deleteAllBonds() succeeded despite esp_ble_get_bond_device_num() < 0")
    if not (int(m_adnf.group(1)) == 1 and int(m_adnf.group(2)) == 1 and int(m_adnf.group(3)) == 1):
        prune_failures.append(f"failed deleteAllBonds() wiped persisted CCCD (valN={int(m_adnf.group(3))})")
    if not (
        int(m_edg.group(1)) == 1 and int(m_edg.group(2)) == 1 and int(m_edg.group(3)) == 1 and int(m_edg.group(4)) == 1
    ):
        prune_failures.append(f"retained BLESecurity guard after BLE.end(false) failed: {m_edg.group(0).strip()}")
    if not (int(m_aed.group(1)) == 1 and int(m_aed.group(2)) == 1 and int(m_aed.group(3)) == 1):
        prune_failures.append(
            f"retained deleteAllBonds() after BLE.end(false) wiped persisted CCCD (valN={int(m_aed.group(3))})"
        )
    if int(m_aua.group(1)) != 1:
        prune_failures.append("injectRpaKeyBeforeDisconnect hook was not consumed")
    if not (int(m_rpa.group(1)) == 1 and int(m_rpa.group(2)) == 1 and int(m_rpa.group(3)) == 1):
        prune_failures.append(
            f"leftover RPA static_addr after disconnect wiped/blocked CCCD restore (valN={int(m_rpa.group(3))})"
        )
    if int(m_auk.group(1)) != 1:
        prune_failures.append("injectUnmatchedAuthCmplOnDisconnect hook was not consumed")
    if not (int(m_uac.group(1)) == 1 and int(m_uac.group(2)) == 1 and int(m_uac.group(3)) == 1):
        prune_failures.append(f"AUTH_CMPL with no GATTS connection wiped persisted CCCD (valN={int(m_uac.group(3))})")
    if int(m_pd.group(1)) != 1:
        prune_failures.append("injectUnmatchedKeyOnDisconnect hook was not consumed")
    if not (int(m_ukc.group(1)) == 1 and int(m_ukc.group(2)) == 1 and int(m_ukc.group(3)) == 1):
        prune_failures.append(
            f"client-role KEY_EVT with no GATTS connection wiped/blocked CCCD restore (valN={int(m_ukc.group(3))})"
        )
    if int(m_aed.group(4)) != 1 or int(m_ukc.group(4)) != 1 or int(m_pd.group(2)) != 1:
        prune_failures.append("heap corrupted during bonded_cccd_persistence prune guards")
    assert not prune_failures, "; ".join(prune_failures)
