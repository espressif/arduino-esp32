"""
BT Classic lifecycle validation: begin / end / reinit, BLE and Classic sharing
the Bluedroid host, and end(releaseMemory=true).

Each test runs one firmware case on both DUTs through the server and client
fixtures in tests/conftest.py, so it can run alone, in any order, or repeatedly.
"""


def test_basic_lifecycle(server, client):
    server.expect(r"\[SERVER\] ExtHost ble=1 bleKeep=1 spp=1 sppKeep=1", timeout=30)
    server.expect(r"\[SERVER\] Init OK, addr: [0-9a-fA-F:]+", timeout=30)
    server.expect_exact("[SERVER] Deinit OK", timeout=10)
    server.expect_exact("[SERVER] Reinit OK", timeout=30)

    client.expect(r"\[CLIENT\] Init OK, addr: [0-9a-fA-F:]+", timeout=30)
    client.expect_exact("[CLIENT] Deinit OK", timeout=10)
    client.expect_exact("[CLIENT] Reinit OK", timeout=30)


def test_ble_classic_coex_end_release(server, client):
    server.expect_exact("[SERVER] Waiting for client...", timeout=10)
    client.expect_exact("[CLIENT] Connecting...", timeout=10)
    client.expect_exact("[CLIENT] Connected", timeout=60)
    server.expect_exact("[SERVER] Client connected", timeout=60)

    # BLE and Classic up at the same time: BLE must adopt the Bluedroid host that
    # BluetoothSerial started, and BLE.end() must not tear it down for the SPP
    # owner (the SPP link has to survive the BLE teardown below).
    client.expect(r"\[CLIENT\] Coex ble=1 spp=1", timeout=60)
    server.expect(r"\[SERVER\] Coex ble=1 adv=1 connected=1 spp=1", timeout=60)
    server.expect_exact("[SERVER] Coex teardown spp=1", timeout=20)
    client.expect_exact("[CLIENT] Coex teardown spp=1", timeout=20)
    server.expect(r"\[SERVER\] Coex adopt ble=1 spp=1", timeout=20)
    client.expect(r"\[CLIENT\] Coex adopt ble=1 spp=1", timeout=20)
    server.expect_exact("[SERVER] Coex adopt teardown spp=1", timeout=20)
    client.expect_exact("[CLIENT] Coex adopt teardown spp=1", timeout=20)
    # end(true) while Classic still owns the host: the shared host must stay up
    # and the BLE library must be terminally released.
    server.expect(r"\[SERVER\] Coex endtrue begin=1 keep=1 again=0", timeout=20)
    client.expect(r"\[CLIENT\] Coex endtrue begin=1 keep=1 again=0", timeout=20)

    # Release the server, which keeps the SPP link up until the client's coex checks are done.
    server.write("COEX_DONE\n")


def test_memory_release(server, client):
    server.expect_exact("[SERVER] Memory released", timeout=15)
    client.expect_exact("[CLIENT] Memory released", timeout=15)
