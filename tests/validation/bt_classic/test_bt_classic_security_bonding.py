"""
BT Classic bonding and SSP validation: bond listing and deletion, Passkey Entry
with the passkey round-trip, Numeric Comparison, and a rejected passkey.

Each test runs one firmware case on both DUTs through the server and client
fixtures in tests/conftest.py, so it can run alone, in any order, or repeatedly.
"""

import time


def test_bond_management(server, client):
    server.expect(r"\[SERVER\] Bonds: [1-9]\d*", timeout=45)
    server.expect_exact("[SERVER] DeleteAllBonds: OK", timeout=10)
    server.expect_exact("[SERVER] Bonds after delete: 0", timeout=10)

    client.expect(r"\[CLIENT\] Bonds: [1-9]\d*", timeout=45)
    client.expect_exact("[CLIENT] DeleteAllBonds: OK", timeout=10)
    client.expect_exact("[CLIENT] Bonds after delete: 0", timeout=10)


def test_ssp_passkey_entry(server, client):
    server.expect_exact("[SERVER] Passkey begin=1", timeout=20)
    client.expect_exact("[CLIENT] Passkey begin=1", timeout=20)
    client.expect_exact("[CLIENT] Connecting (passkey)...", timeout=10)

    # The server is DisplayOnly: the stack generates the code and prints it.
    m = server.expect(r"\[SERVER\] Passkey=(\d{6}) peer=", timeout=60)
    passkey = int(m.group(1))
    client.expect(r"\[CLIENT\] Passkey requested by .* reject=0", timeout=60)

    # The server's code is the only valid value, so feed it to the KeyboardOnly side.
    client.write(f"PASSKEY={passkey:06d}\n")
    client.expect_exact(f"[CLIENT] Passkey={passkey:06d}", timeout=10)
    client.expect_exact("[CLIENT] Passkey connect=OK", timeout=30)
    server.expect_exact("[SERVER] Passkey connected=1", timeout=30)

    server.expect_exact("[SERVER] Passkey probe=1", timeout=30)
    client.expect_exact("[CLIENT] Received: PASSKEY_ACK", timeout=30)

    client.expect_exact("[CLIENT] Passkey done connected=0 auth=1", timeout=30)
    server.expect_exact("[SERVER] Passkey done connected=0 auth=1", timeout=30)


def test_ssp_numeric_comparison(server, client):
    server.expect_exact("[SERVER] Numeric begin=1", timeout=20)
    client.expect_exact("[CLIENT] Numeric begin=1", timeout=20)
    client.expect_exact("[CLIENT] Connecting (numeric)...", timeout=10)

    server.expect(r"\[SERVER\] Confirm=\d{6} accept=1", timeout=60)
    client.expect(r"\[CLIENT\] Confirm=\d{6} accept=1", timeout=60)

    client.expect_exact("[CLIENT] Numeric connect=OK", timeout=30)
    server.expect_exact("[SERVER] Numeric connected=1", timeout=30)
    server.expect_exact("[SERVER] Numeric probe=1", timeout=30)
    client.expect_exact("[CLIENT] Received: NUMERIC_ACK", timeout=30)

    client.expect_exact("[CLIENT] Numeric done connected=0 auth=1", timeout=30)
    server.expect_exact("[SERVER] Numeric done connected=0 auth=1", timeout=30)


def test_ssp_passkey_reject(server, client):
    server.expect_exact("[SERVER] Reject begin=1", timeout=20)
    client.expect_exact("[CLIENT] Reject begin=1", timeout=20)
    client.expect_exact("[CLIENT] Connecting (reject)...", timeout=10)

    client.expect(r"\[CLIENT\] Passkey requested by .* reject=1", timeout=60)
    # The rejection is answered as soon as the request arrives. It must not wait
    # for the ~30 s authentication timeout, so authentication failure has to be
    # reported almost immediately.
    reject_start = time.monotonic()
    client.expect_exact("[CLIENT] Passkey rejected", timeout=10)
    server.expect_exact("[SERVER] Reject authFail=1 connected=0", timeout=10)
    reject_elapsed = time.monotonic() - reject_start
    assert reject_elapsed < 5.0, f"rejected passkey took {reject_elapsed:.1f}s to fail authentication"

    m = client.expect(r"\[CLIENT\] Reject connect=(\S+) elapsed=(\d+)", timeout=30)
    assert m.group(1).decode() != "OK", "connect() succeeded although the passkey was rejected"
