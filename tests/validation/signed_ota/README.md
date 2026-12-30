# Signed OTA Validation Test

Validates signed OTA firmware updates using the `Update` library with RSA-PSS and ECDSA-DER signature verification across multiple key sizes, hash algorithms, and failure scenarios. All keys are generated at test runtime, nothing is hardcoded.

## Test Cases

Each row is one independent pytest test in `test_signed_ota.py`. The firmware case name is the test name without the `test_` prefix. For cases 12 to 17 the test passes only when the DUT rejects the image with the signature verification failure of its algorithm.

| Test | Description | Expected result |
|---|---|---|
| `test_rsa2048_sha256` | RSA-2048 + SHA-256 | Update succeeds |
| `test_rsa3072_sha256` | RSA-3072 + SHA-256 | Update succeeds |
| `test_rsa4096_sha256` | RSA-4096 + SHA-256 | Update succeeds |
| `test_rsa2048_sha384` | RSA-2048 + SHA-384 | Update succeeds |
| `test_rsa2048_sha512` | RSA-2048 + SHA-512 | Update succeeds |
| `test_ecdsa256_sha256` | ECDSA-P256 + SHA-256 | Update succeeds |
| `test_ecdsa384_sha256` | ECDSA-P384 + SHA-256 | Update succeeds |
| `test_ecdsa256_sha384` | ECDSA-P256 + SHA-384 | Update succeeds |
| `test_ecdsa256_sha512` | ECDSA-P256 + SHA-512 | Update succeeds |
| `test_ecdsa384_sha384` | ECDSA-P384 + SHA-384 | Update succeeds |
| `test_ecdsa384_sha512` | ECDSA-P384 + SHA-512 | Update succeeds |
| `test_wrong_rsa_key` | Wrong RSA key (sign with 2048, verify with 3072) | Rejected |
| `test_wrong_ecdsa_key` | Wrong ECDSA key (sign with P256, verify with P384) | Rejected |
| `test_hash_mismatch_rsa` | Hash mismatch RSA (sign SHA-256, verify SHA-384) | Rejected |
| `test_hash_mismatch_ecdsa` | Hash mismatch ECDSA (sign SHA-256, verify SHA-384) | Rejected |
| `test_corrupt_firmware` | Corrupted firmware (byte flipped in firmware body) | Rejected |
| `test_corrupt_signature` | Corrupted signature (byte flipped in signature block) | Rejected |

## Requirements

- **Hardware**: One board with Wi-Fi support (e.g. ESP32, ESP32-S3)
- **Wokwi/QEMU**: Not supported
- **CI Runner**: `wifi_router` (requires LAN access between host and DUT)
- **SoC Config**: `CONFIG_SOC_WIFI_SUPPORTED=y`
- **Build Option**: `-DUPDATE_SIGN` (via `build_opt.h`)
- **Host Tools**: `tools/bin_signing.py` (for key generation and firmware signing)
- **Wi-Fi**: `--wifi-ssid` and `--wifi-password`, filled from `WIFI_SSID` and `WIFI_PASSWORD` by `tests_run.sh`

## Selector Lifecycle

The sketch uses `tests/validation/common/test_selector.h`. Each test requests the `selector_dut` fixture from `tests/conftest.py`, which drives this lifecycle:

1. The DUT prints `BOOT_READY`. No `NAME` is sent because this is a 1-DUT suite.
2. The host sends `RESET` and the DUT answers `OK RESET`.
3. The host sends `RUN <case>` and the DUT answers `BEGIN <case>`.
4. The test body sends `SSID=<ssid>`, `PASS=<password>`, and `URL=<base url>/fw_caseN.bin`, then the public key PEM line by line followed by `KEY_END`.
5. The DUT prints `GOT_KEY len=<n>`, connects to Wi-Fi, downloads the image, and prints the OTA outcome.
6. After the test body, the host always sends `CASE_DONE`. The DUT then prints `RESULT <case> PASS|FAIL`, which must be `PASS`.

## Flash Once

Because the tests request `selector_dut`, the DUT is flashed only for the first test of the run. Later tests reuse the flashed firmware and rely on the reset between tests. A test marked `@pytest.mark.always_flash` is flashed again.

## Running a Subset

Use `-k` to select tests, for example:

```bash
WIFI_SSID=... WIFI_PASSWORD=... .github/scripts/tests_run.sh -s signed_ota -t esp32 --pytest-args -k "rsa2048 or corrupt"
```

The key generation and HTTP server setup run once per module even when only a subset is selected.

## Notes

- The pytest harness generates all RSA and ECDSA key pairs at runtime using `tools/bin_signing.py`.
- A temporary HTTP server is started on the host to serve the signed firmware binaries to all tests of the module.
- The DUT does not actually reboot after OTA. It verifies signature validity and reports the result.
