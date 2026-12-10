# Ethernet Validation Test

Validates Ethernet connectivity on boards with a physical PHY (RMII or SPI). Tests cover link detection, DHCP IP acquisition, MAC address format, link speed, gateway/subnet/DNS validation, DNS resolution, TCP connectivity, and static IP configuration.

## Test Cases

| Test Function | Description |
|---|---|
| `test_eth_link_up` | Initialize the PHY and wait for DHCP within 30 s |
| `test_eth_ip_valid` | Verify assigned IP is non-zero |
| `test_eth_mac_address` | Verify MAC address format (17 chars, 5 colons) |
| `test_eth_link_speed` | Verify 10 or 100 Mbps, or 1000 Mbps on gigabit-capable SoCs |
| `test_eth_gateway` | Verify gateway IP is non-zero |
| `test_eth_subnet` | Verify subnet mask is valid (first octet 255) |
| `test_eth_dns_server` | Verify DNS server IP is assigned |
| `test_eth_dns_resolution` | Resolve `pool.ntp.org` via DNS |
| `test_eth_tcp_gateway` | TCP connect to gateway:80 or DNS:53 |
| `test_eth_static_ip` | Configure static IP, verify, then restore DHCP |

## Requirements

- **Hardware**: A DUT with a supported Ethernet PHY on a wired LAN with DHCP and DNS. For a local run on other boards, select a board variant that defines its PHY and pinout.
- **LAN**: DNS must resolve `pool.ntp.org`, and either the DHCP gateway must accept TCP on port 80 or the DNS server must accept TCP on port 53.
- **Wokwi/QEMU**: Not supported
- **CI runners**: ESP32 uses `eth_ip101` with the [Ethernet-Kit v1.2 pinout](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32/esp32-ethernet-kit/user_guide.html#gpio-allocation). ESP32-P4 uses `eth_ip101` and requires `eco_default`: the default P4 binary needs silicon v3.00 or newer. ESP32-S31 uses `eth_yt8531` with the Arduino default S31 pinout. Any runner with the matching tags and fixture can be used.

## Notes

- Uses event-driven link detection (`ARDUINO_EVENT_ETH_CONNECTED` / `ARDUINO_EVENT_ETH_GOT_IP`).
- TCP connectivity test uses gateway or DNS server (no external service dependency).
- Static IP test uses `192.168.200.250` then restores DHCP.
