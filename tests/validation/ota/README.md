# OTA (Unsigned) Validation Test

Validates the `Update` API, `HTTPUpdate` library, and `ArduinoOTA` for unsigned OTA workflows (IPv4 and IPv6).

## Test Files

The suite has 4 pytest files. `test_ota_espota_host.py` holds 13 host-only tests for `tools/espota.py` that do not need a DUT. The other 3 files hold 29 on-DUT tests that together cover all 53 Unity checks of `ota.ino`.

| File | Tests | Needs |
|---|---|---|
| `test_ota_espota_host.py` | 13 host-only `espota.py` password prompt tests (19 collected items) | Nothing on the DUT |
| `test_ota_update_api.py` | 7 offline `Update` API tests, one per Unity check | DUT only |
| `test_ota_arduino_ota.py` | 9 `ArduinoOTA` tests, one per Unity check | Wi-Fi and LAN access |
| `test_ota_httpupdate.py` | 13 `HTTPUpdate` tests covering the 37 `HTTPUpdate` Unity checks | Wi-Fi, LAN access, host HTTP server |

Each on-DUT test is independent. The firmware case name is the test name without the `test_` prefix.

### Update API (`test_ota_update_api.py`)

| Test | Description |
|---|---|
| `test_update_begin_abort` | `Update.begin` + `abort` (local flash) |
| `test_update_error_no_begin` | `Update.write` without `begin` returns 0 |
| `test_update_md5_check` | `setMD5` on an active update session |
| `test_update_sha256_format` | `setSHA256` accepts a 64-character hex digest and rejects non-hex input |
| `test_update_sha256_roundtrip` | Local `begin`/`write`/`end` round trip with correct and wrong SHA-256 digests |
| `test_update_sha512_format` | `setSHA512` accepts a 128-character hex digest and rejects non-hex input |
| `test_update_sha512_roundtrip` | Local round trip for SHA-512 |

### ArduinoOTA (`test_ota_arduino_ota.py`)

| Test | Description |
|---|---|
| `test_arduino_ota_begin_end` | `ArduinoOTA.begin` / `getHostname` / `end` after joining Wi-Fi |
| `test_arduino_ota_upload_no_auth` | Full `espota.py` upload without password (IPv4) |
| `test_arduino_ota_ipv4_with_ipv6_enabled` | IPv4 upload after STA IPv6 is enabled (dual-stack bind) |
| `test_arduino_ota_upload_ipv6` | Full `espota.py` upload over global IPv6 |
| `test_arduino_ota_ipv4_after_ipv6` | IPv6 upload then IPv4 upload on a fresh `begin()` |
| `test_arduino_ota_ipv4_mapped` | Host uses `::ffff:a.b.c.d` literals against dual-stack DUT |
| `test_arduino_ota_prepare_not_called_on_auth_fail` | Wrong password rejected before the prepare callback |
| `test_arduino_ota_ipv6_with_auth` | IPv6 upload with PBKDF2-HMAC-SHA256 auth |
| `test_arduino_ota_upload_with_auth` | IPv4 upload with PBKDF2-HMAC-SHA256 auth |

### HTTPUpdate (`test_ota_httpupdate.py`)

| Test | Unity checks covered |
|---|---|
| `test_httpupdate_invalid_url` | `test_httpupdate_invalid_url` |
| `test_httpupdate_invalid_url_ipv6` | `test_httpupdate_invalid_url_ipv6` |
| `test_httpupdate_checksum_errors` | `invalid_checksums_abort`, `wrong_sha256_has_no_digest`, `wrong_sha512_has_no_digest` |
| `test_httpupdate_sidecar_sha256_errors` | `sidecar_missing`, `sidecar_invalid`, `sidecar_wrong_sha256` |
| `test_httpupdate_sidecar_sha512_errors` | `sidecar_sha512_missing`, `sidecar_sha512_invalid`, `sidecar_wrong_sha512` |
| `test_httpupdate_sidecar_md5_errors` | `sidecar_md5_missing`, `sidecar_wrong_md5` |
| `test_httpupdate_precedence_overrides` | `header_overrides_sidecar`, `header_overrides_sidecar_sha512`, `setter_overrides_sidecar`, `setter_overrides_sidecar_sha512` |
| `test_httpupdate_sidecar_happy_paths` | `sidecar_sha256`, `sidecar_sha512`, `sidecar_md5`, `both_sidecars`, `sidecar_uppercase` |
| `test_httpupdate_sidecar_transport_edges` | `sidecar_slow_fragmented`, `sidecar_unknown_length`, `sidecar_chunked`, `sidecar_large_body`, `sidecar_scan_boundary`, `sidecar_body_timeout` |
| `test_httpupdate_sidecar_overloads_and_isolation` | `sidecar_httpclient_overload`, `sidecar_httpclient_compatible_overload`, `sidecar_copy_is_independent`, `sidecar_does_not_receive_firmware_credentials` |
| `test_httpupdate_sidecar_redirects_and_status` | `sidecar_redirect`, `sidecar_redirect_limit`, `sidecar_failure_does_not_mask_not_modified` |
| `test_httpupdate_download` | `test_httpupdate_download` |
| `test_httpupdate_download_ipv6` | `test_httpupdate_download_ipv6` |

The two IPv6 `HTTPUpdate` tests are separate from the IPv4 tests. When the firmware ignores an IPv6 check, only that IPv6 test is reported as skipped, and the IPv4 results stay visible.

## Requirements

- **Hardware**: Any ESP32 variant with Wi-Fi support
- **Wokwi/QEMU**: Not supported
- **CI Runner**: `wifi_router` (requires LAN access between host and DUT)
- **SoC Config**: `CONFIG_SOC_WIFI_SUPPORTED=y`
- **Wi-Fi**: `--wifi-ssid` and `--wifi-password`, filled from `WIFI_SSID` and `WIFI_PASSWORD` by `tests_run.sh`
- **IPv6**: Native IPv6 cases need global IPv6 on DUT and host. Mapped and dual-stack cases need host AF_INET6. Otherwise those cases are ignored by the firmware and reported as skipped.

## Selector Lifecycle

The sketch uses `tests/validation/common/test_selector.h`. Each on-DUT test requests the `selector_dut` fixture from `tests/conftest.py`, which drives this lifecycle:

1. The DUT prints `BOOT_READY`. No `NAME` is sent because this is a 1-DUT suite.
2. The host sends `RESET` and the DUT answers `OK RESET`.
3. The host sends `RUN <case>` and the DUT answers `BEGIN <case>`.
4. Online cases only: the host sends six lines, `SSID=<ssid>`, `PASS=<password>`, `URL=<ipv4 base url>`, `URL6=<ipv6 base url>`, `HOST_IPV6=<host ipv6>`, and `HOST_IPV6_SOCK=<0|1>`. Empty values are allowed. The DUT answers `CONFIG_OK` and then prints `WiFi connected`.
5. `ArduinoOTA` upload cases print `ARDUINO_OTA_BEGIN <ip> <port> <NONE|password>`, `ARDUINO_OTA_BEGIN_MAPPED <ipv4> <port> NONE`, or `ARDUINO_OTA_BEGIN_BADAUTH <ip> <port> <password>`. The host runs `tools/espota.py` for each request.
6. The DUT runs the Unity checks of the case and prints `UNITY_CASE_DONE failures=<n> ignores=<n>`. The test fails when `failures` is not 0.
7. After the test body, the host always sends `CASE_DONE`. The DUT then prints `RESULT <case> PASS|FAIL|SKIP [reason]`. `FAIL` fails the test and `SKIP` skips it.

The offline `Update` API tests skip step 4 and step 5.

## Flash Once

Because the on-DUT tests request `selector_dut`, the DUT is flashed only for the first test of the run. Later tests reuse the flashed firmware and rely on the reset between tests. The host-only `espota.py` tests never touch the DUT. Use `--skip-autoflash` to run against firmware that is already on the board:

```bash
.github/scripts/tests_run.sh -s ota -t esp32 --skip-autoflash
```

## Offline and Online Runs

The 7 `Update` API tests are offline and do not need Wi-Fi. To run only those tests:

```bash
.github/scripts/tests_run.sh -s ota -t esp32 --pytest-args -k "update_"
```

The `ArduinoOTA` and `HTTPUpdate` tests are online and need working 2.4 GHz Wi-Fi credentials and LAN access from the DUT to the host.

The host-only `espota.py` tests can run without hardware:

```bash
.venv/bin/pytest tests/validation/ota/test_ota_espota_host.py
```

## Running a Subset

Use `-k` to select tests, for example:

```bash
WIFI_SSID=... WIFI_PASSWORD=... .github/scripts/tests_run.sh -s ota -t esp32 --pytest-args -k "httpupdate_download or arduino_ota_upload_no_auth"
```

The HTTP server and sidecar files of `test_ota_httpupdate.py` are set up once per module, even when only a subset is selected.

## Notes

- The HTTP server serves `ota.ino.bin` with its SHA-256 and SHA-512 digests in `x-SHA256` / `x-SHA512` response headers, prefers dual-stack (`::` with `IPV6_V6ONLY=0`), and falls back to IPv4-only if IPv6 bind fails.
- Sidecar checksum tests use `/firmware-noheader.bin` (same bytes, no digest header), static checksum artifacts, delayed, unknown-length, and chunked responses, and `/redirect-sha256` (302).
- Digest precedence in `HTTPUpdate` is: explicit setter > response header > sidecar URL.
- Host bind address overrides: `OTA_HOST_IP` (IPv4), `OTA_HOST_IPV6` (IPv6).
- `ArduinoOTA.setRebootOnSuccess(false)` and `httpUpdate.rebootOnUpdate(false)` keep the DUT from rebooting between cases.
- Signed OTA verification is covered by the separate `signed_ota/` test suite.
