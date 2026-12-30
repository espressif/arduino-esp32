"""
BT Classic SPP and inquiry validation: SPP connect, peer APIs, bidirectional
data and server disconnect, plus discover(), discoverAsync() and discoverStop().

Each test runs one firmware case on both DUTs through the server and client
fixtures in tests/conftest.py, so it can run alone, in any order, or repeatedly.
"""


def test_spp_connect_and_data(server, client):
    server.expect_exact("[SERVER] Waiting for client...", timeout=10)
    client.expect_exact("[CLIENT] Connecting...", timeout=10)

    # BT inquiry + SPP connect may take up to ~30 s
    client.expect_exact("[CLIENT] Connected", timeout=60)
    # onConnect fires from callback as soon as the link is up (may precede Client connected)
    server.expect_exact("[SERVER] onConnect:", timeout=60)
    server.expect_exact("[SERVER] Client connected", timeout=10)
    server.expect_exact("[SERVER] peerCount=1", timeout=10)
    server.expect_exact("[SERVER] peers=1", timeout=10)
    server.expect(r"\[SERVER\] peerAddr=[0-9a-fA-F:]+", timeout=10)

    client.expect_exact("[CLIENT] peerCount=1", timeout=10)
    client.expect_exact("[CLIENT] peers=1", timeout=10)
    client.expect(r"\[CLIENT\] peerAddr=[0-9a-fA-F:]+", timeout=10)

    client.expect_exact("[CLIENT] Sent: SPP_WRITE_TO_PROBE", timeout=10)
    server.expect_exact("[SERVER] onPeerData:", timeout=15)
    server.expect_exact("[SERVER] writeTo ack sent", timeout=10)
    client.expect_exact("[CLIENT] Received: SPP_WRITE_TO_ACK", timeout=15)

    client.expect_exact("[CLIENT] Sent: HELLO_FROM_CLIENT", timeout=10)
    server.expect_exact("[SERVER] Received: HELLO_FROM_CLIENT", timeout=15)
    server.expect_exact("[SERVER] Sent: HELLO_FROM_SERVER", timeout=10)
    client.expect_exact("[CLIENT] Received: HELLO_FROM_SERVER", timeout=15)

    client.expect_exact("[CLIENT] Sent: DISCONNECT_ME", timeout=10)
    # The callback may run before or after disconnect(addr) returns, so the server
    # prints one summary line once both are observable.
    server.expect(r"\[SERVER\] disconnect done peerCount=0 callback=1", timeout=20)
    client.expect_exact("[CLIENT] Disconnected by server", timeout=15)
    server.expect_exact("[SERVER] Client disconnected", timeout=10)


def test_inquiry_discovery(server, client):
    # The server prints its BT MAC once discoverable. Relay it to the client,
    # which matches discovered devices against it.
    m = server.expect(r"\[SERVER\] Discovery ready addr=([0-9a-fA-F:]{17})", timeout=10)
    addr = m.group(1).decode()
    try:
        client.write(f"TARGET_ADDR={addr}\n")
        client.expect_exact("[CLIENT] Discovering...", timeout=10)

        m = client.expect(r"\[CLIENT\] Discover found=(\d+) count=(\d+) attempts=\d+", timeout=40)
        assert int(m.group(1)) == 1, "blocking discover() did not find the server"
        assert int(m.group(2)) >= 1, "blocking discover() returned no devices"

        client.expect(r"\[CLIENT\] DiscoverAsync started=1 seen=1 attempts=\d+ results=\d+", timeout=60)
        client.expect_exact("[CLIENT] DiscoverStop=OK", timeout=10)
    finally:
        # Release the server, which stays discoverable until told the scans are done.
        server.write("DISCOVERY_DONE\n")
