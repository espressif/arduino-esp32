import logging
from conftest import REGEX_IPV4, is_valid_ipv4, rand_str4


def test_wifi_multi_hidden(dut, ci_job_id):
    LOGGER = logging.getLogger(__name__)

    ap = dut[0]
    client = dut[1]

    run_id = ci_job_id if ci_job_id else rand_str4()
    ssid = "HIDDEN_AP_" + run_id
    password = "HIDDEN_PW_" + run_id

    # Longer timeout, the test can start on one device while the other one is still being flashed
    LOGGER.info("Waiting for devices to be ready...")
    ap.expect_exact("[AP] Device ready for WiFi credentials", timeout=120)
    client.expect_exact("[CLIENT] Device ready for WiFi credentials", timeout=120)

    LOGGER.info(f"Starting hidden AP: SSID={ssid}")
    ap.expect_exact("[AP] Send SSID:")
    ap.write(f"{ssid}\n")
    ap.expect_exact("[AP] Send Password:")
    ap.write(f"{password}\n")
    ap.expect_exact(f"[AP] Started hidden SSID={ssid}", timeout=20)

    client.expect_exact("[CLIENT] Send SSID:")
    client.write(f"{ssid}\n")
    client.expect_exact("[CLIENT] Send Password:")
    client.write(f"{password}\n")

    # WiFiMulti tries its APs on every hidden network in range, so one call can take a while
    LOGGER.info("Waiting for the first connection, which the client rejects")
    client.expect_exact("[CLIENT] Connection test 1: rejected", timeout=120)

    LOGGER.info("Waiting for the client to try the same AP again")
    client.expect_exact("[CLIENT] Connection test 2: accepted", timeout=120)
    m = client.expect(rf"\[CLIENT\] Connected! IP={REGEX_IPV4}", timeout=20)
    assert is_valid_ipv4(m.group(1).decode())

    LOGGER.info("WiFiMulti hidden network test passed")
