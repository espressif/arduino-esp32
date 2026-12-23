# TLS / HTTP Client Validation Test

Validates `NetworkClientSecure` TLS connections (CA cert, insecure mode, send/receive) and `HTTPClient` operations (GET, POST, custom headers, timeout, HTTPS via an explicit CA, `begin("https://")` refused without a trust anchor, `useBuiltinCACertBundle()`, and `setInsecure()`) against postman-echo.com.

## TLS 1.3 validation

The stock SDK runs the TLS 1.2 and HTTP tests. To validate TLS 1.3, use an SDK
rebuilt with TLS 1.3 and session tickets enabled. The regular HTTPS tests check
negotiation and keep-alive against `postman-echo.com`. The optional ticket I/O
tests stub mbedTLS return values for one client to check that buffered reads
continue after ticket processing and writes retry a pending ticket. An empty
TLS record leaves the connection open. After transport EOF, `connected()`
stays true while a peeked byte can still be read, but writes fail and a
reconnect discards the old byte.

From the core root, build the full suite for ESP32 with the SDK root (the
directory containing `esp32/`):

```sh
sdk_dir=/path/to/esp32-arduino-libs
build_dir=/tmp/tls-http-tls13

python3 tools/arduino_cmake.py compile \
  --fqbn espressif:esp32:esp32:PartitionScheme=huge_app \
  --sketch tests/validation/tls_http \
  --build-path "$build_dir" \
  --build-property "tools.esp32-arduino-libs.path=$sdk_dir" \
  --build-property compiler.cpp.extra_flags=-DARDUINO_TEST_TLS13_TICKET_IO \
  --build-property compiler.c.elf.extra_flags=-Wl,--wrap=mbedtls_ssl_read,--wrap=mbedtls_ssl_write,--wrap=mbedtls_ssl_get_bytes_avail
```

The define and linker flags enable the ticket and EOF mocks for this build only.
Flash the resulting firmware and run the test with your Wi-Fi settings:

```sh
port=/dev/ttyUSB0
image="$build_dir/tls_http.ino"

esptool --chip esp32 --port "$port" write-flash \
  0x1000 "$image.bootloader.bin" \
  0x8000 "$image.partitions.bin" \
  0xe000 "$build_dir/boot_app0.bin" \
  0x10000 "$image.bin"

ARDUINO_REQUIRE_TLS13=1 python3 -m pytest \
  --embedded-services esp --target esp32 --port "$port" \
  --wifi-ssid "$WIFI_SSID" --wifi-password "${WIFI_PASSWORD:-}" \
  tests/validation/tls_http/test_tls_http.py
```

`ARDUINO_REQUIRE_TLS13=1` makes the test fail if the image lacks TLS 1.3 or
the wrappers. The existing CI job still uses the stock SDK.

## Test Cases

| Test Function | Description |
|---|---|
| `test_tls_with_ca` | TLS handshake with CA certificate to postman-echo.com:443 |
| `test_tls_insecure` | TLS connect with `setInsecure()` (skip cert verification) |
| `test_tls_send_receive` | Send raw HTTP GET over TLS, verify 200 response |
| `test_http_streams_partial_body` | Forward each available body fragment before reading the next one |
| `test_http_get` | `HTTPClient` HTTPS GET via CA cert, verify 200 and body content |
| `test_http_post` | `HTTPClient` HTTPS POST with JSON payload, verify echoed body |
| `test_http_custom_header` | `HTTPClient` HTTPS GET with `X-Custom-Test` header, verify echoed |
| `test_https_get` | `HTTPClient` HTTPS GET via `NetworkClientSecure` with CA cert (status only) |
| `test_http_timeout` | `HTTPClient` to unreachable IP (192.0.2.1), verify timeout error |
| `test_https_begin_url_no_trust_fails` | `HTTPClient::begin("https://...")` with no trust anchor, verify the connection is refused |
| `test_https_begin_url_uses_bundle` | `HTTPClient::useBuiltinCACertBundle()` then `begin("https://...")`, verify 200 and body |
| `test_https_set_insecure` | `HTTPClient::setInsecure()` then `begin("https://...")`, verify 200 |

## Requirements

- **Hardware**: Any ESP32 variant with Wi-Fi support (except ESP32-C6 — runtime heap OOM during TLS)
- **Wokwi/QEMU**: QEMU not supported
- **CI Runner**: `wifi_router`
- **SoC Config**: `CONFIG_SOC_WIFI_SUPPORTED=y`

## Serial Protocol

1. DUT prints `TLS_HTTP_READY`
2. DUT prints `Send SSID:` → host sends SSID
3. DUT prints `Send Password:` → host sends password
4. DUT prints `SEND_CA_CERT` → host sends PEM lines followed by `CERT_END`
5. DUT prints `GOT_CERT len=<n>`
6. Unity test suite runs

## Notes

- The pytest script fetches the root CA certificate for postman-echo.com at test time and sends it line-by-line over serial.
- The serial RX buffer is set to 4096 bytes to accommodate the CA certificate transfer.
- Internet access is required during the test for connections to postman-echo.com.
