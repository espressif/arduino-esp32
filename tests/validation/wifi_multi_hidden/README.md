# WiFiMulti Hidden Network Validation Test

Validates that `WiFiMulti` keeps trying a hidden network after a failed connection. This is a **multi-DUT** test: device0 creates a hidden softAP and device1 connects to it with `WiFiMulti::run(5000, true)`.

## Test Cases

| Step | Description |
|---|---|
| Hidden AP | Start a softAP that does not broadcast its SSID |
| First connection | The client finds the AP and connects, its connection test callback returns `false`, `WiFiMulti` marks the AP as failed |
| Retry | The client connects to the same AP again within five calls of `run()` and gets a valid IP address |

## Requirements

- **Hardware**: Two boards with Wi-Fi support (e.g. ESP32, ESP32-S3, ESP32-C6)
- **Wokwi/QEMU**: Not supported (multi-device test)
- **CI Runner**: `two_duts`
- **SoC Config**: `CONFIG_SOC_WIFI_SUPPORTED=y`

## Serial Protocol

1. Both devices print `Device ready for WiFi credentials`
2. pytest generates a unique SSID and password and sends them to the AP
3. The AP prints `Started hidden SSID=...`
4. pytest sends the same SSID and password to the client
5. The client prints `Connection test 1: rejected`, then `Connection test 2: accepted` and its IP address

## Notes

- `WiFiMulti` tries its known APs on every hidden network in range. Other hidden networks near the boards make the test slower.
