"""
BLE validation: lifecycle group (2 of the 39 independent tests).

Covers BLE stack bring-up and teardown, and releasing the controller memory.
Each test runs one firmware case on both DUTs through the server and client
fixtures in tests/conftest.py, so it can run alone, in any order, or repeatedly.

BLE5 and L2CAP cases self-skip on targets or builds without support.
"""


def test_basic_lifecycle(server, client):
    for dut, tag in ((server, "SERVER"), (client, "CLIENT")):
        m_cold = dut.expect(rf"\[{tag}\] basic_lifecycle coldStart=([01])", timeout=30)
        assert int(m_cold.group(1)) == 1, f"{tag} BLE was already initialized before basic_lifecycle started"
        m = dut.expect(rf"\[{tag}\] basic_lifecycle heapIntegrity before=([01]) after=([01])", timeout=30)
        assert int(m.group(1)) == 1, f"{tag} heap was already corrupt before BLE.begin()"
        assert int(m.group(2)) == 1, f"{tag} BLE.begin() corrupted the heap"

    server.expect_exact("[SERVER] Init OK", timeout=30)
    server.expect_exact("[SERVER] Bare lifecycle OK", timeout=30)
    m_s_end = server.expect(
        r"\[SERVER\] basic_lifecycle deferredEnd during=([01]) failSpawn=([01]) idleTrue=([01]) afterIdle=([01]) heap=([01])",
        timeout=30,
    )
    assert int(m_s_end.group(1)) == 1, "callback-context BLE.end() allowed begin() before teardown"
    assert int(m_s_end.group(2)) == 1, "failed ble-end worker left begin() able to revive the stack"
    assert int(m_s_end.group(3)) == 1, "idle end(true) after end(false) blocked re-begin"
    assert int(m_s_end.group(4)) == 1, "idle end(true) latched into a later end(false) and released controller memory"
    assert int(m_s_end.group(5)) == 1, "SERVER heap corrupted around deferred BLE.end()"
    m_s_races = server.expect(
        r"\[SERVER\] basic_lifecycle endRaces abortRetry=([01]) epochGuard=([01]) workerToken=([01]) heap=([01])",
        timeout=30,
    )
    assert int(m_s_races.group(1)) == 1, "waiting BLE.end() skipped teardown after pre-end abort"
    assert int(m_s_races.group(2)) == 1, "woken BLE.end() waiter tore down a newer sessionEpoch"
    assert int(m_s_races.group(3)) == 1, "outraced ble-end worker tore down a newer BLE.begin() session"
    assert int(m_s_races.group(4)) == 1, "SERVER heap corrupted around BLE.end() race checks"
    server.expect_exact("[SERVER] Deinit OK", timeout=10)
    server.expect_exact("[SERVER] Reinit OK", timeout=30)
    server.expect_exact("[SERVER] Final deinit OK", timeout=10)

    client.expect_exact("[CLIENT] Init OK", timeout=30)
    client.expect_exact("[CLIENT] Bare lifecycle OK", timeout=30)
    m_c_end = client.expect(
        r"\[CLIENT\] basic_lifecycle deferredEnd during=([01]) failSpawn=([01]) idleTrue=([01]) afterIdle=([01]) heap=([01])",
        timeout=30,
    )
    assert int(m_c_end.group(1)) == 1, "callback-context BLE.end() allowed begin() before teardown"
    assert int(m_c_end.group(2)) == 1, "failed ble-end worker left begin() able to revive the stack"
    assert int(m_c_end.group(3)) == 1, "idle end(true) after end(false) blocked re-begin"
    assert int(m_c_end.group(4)) == 1, "idle end(true) latched into a later end(false) and released controller memory"
    assert int(m_c_end.group(5)) == 1, "CLIENT heap corrupted around deferred BLE.end()"
    client.expect_exact(
        "[CLIENT] Blocking scan shutdown task=1 active=1 released=1 cancelFallback=1 admission=1 heap=1",
        timeout=15,
    )
    client.expect_exact("[CLIENT] Deinit OK", timeout=10)
    client.expect_exact("[CLIENT] Reinit OK", timeout=30)
    client.expect_exact("[CLIENT] Final deinit OK", timeout=10)


def test_memory_release(server, client):
    MIN_FREED = 10240

    for tag, dut in [("SERVER", server), ("CLIENT", client)]:
        dut.expect(rf"\[{tag}\] Heap before release: \d+", timeout=30)
        dut.expect(rf"\[{tag}\] Heap after release: \d+", timeout=10)
        m = dut.expect(rf"\[{tag}\] Memory freed: (-?\d+) bytes", timeout=10)
        freed = int(m.group(1))
        assert freed >= MIN_FREED, f"{tag}: expected >= {MIN_FREED} bytes freed, got {freed}"
        dut.expect_exact(f"[{tag}] Memory release OK", timeout=10)
        dut.expect_exact(f"[{tag}] Reinit blocked OK", timeout=10)
        dut.expect_exact(f"[{tag}] memory_release done", timeout=10)
