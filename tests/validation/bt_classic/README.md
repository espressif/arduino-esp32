# BT Classic (BluetoothSerial) Validation Test

Two-DUT hardware validation for the `BluetoothSerial` SPP library.

## Layout

Python, three test files grouped by area. The shared fixtures live in
[`../../conftest.py`](../../conftest.py):

| File | Tests |
| --- | --- |
| `test_bt_classic_lifecycle.py` | `test_basic_lifecycle`, `test_ble_classic_coex_end_release`, `test_memory_release` |
| `test_bt_classic_spp_discovery.py` | `test_spp_connect_and_data`, `test_inquiry_discovery` |
| `test_bt_classic_security_bonding.py` | `test_bond_management`, `test_ssp_passkey_entry`, `test_ssp_numeric_comparison`, `test_ssp_passkey_reject` |
| [`../../conftest.py`](../../conftest.py) | Flash-once fixtures, `dut_pair`, `server`, and `client` |

Firmware, one self-contained sketch per DUT organized by section (shared state
and teardown helpers, lifecycle cases, SPP and discovery cases, security and
bonding cases, dispatch table, `setup()` and `loop()`):

- `server/server.ino`
- `client/client.ino`

## Test cases

Each pytest test selects one firmware case on both DUTs through the serial
protocol in `tests/validation/common/test_selector.h`, and each case sets up and
tears down its own Bluetooth state. Any test can therefore run alone, in any
order, or repeatedly. At the start of every test both DUTs clear their stored
bonds. A case finishes when the host sends `CASE_DONE`, then each DUT reports
`RESULT <case> PASS`, `FAIL` or `SKIP`.

| Pytest test | Firmware case | Covers |
| --- | --- | --- |
| `test_basic_lifecycle` | `basic_lifecycle` | External Bluedroid host adoption, begin / end / reinit |
| `test_ble_classic_coex_end_release` | `ble_classic_coex_end_release` | BLE and Classic sharing the host, `end()` and `end(true)` of the BLE non-owner |
| `test_memory_release` | `memory_release` | `end(releaseMemory=true)` on both devices |
| `test_spp_connect_and_data` | `spp_connect_and_data` | SPP connect, peer APIs, `writeTo()`, bidirectional data, server disconnect |
| `test_inquiry_discovery` | `inquiry_discovery` | `discover()`, `discoverAsync()` and `discoverStop()` |
| `test_bond_management` | `bond_management` | List bonds, delete all, verify empty |
| `test_ssp_passkey_entry` | `ssp_passkey_entry` | SSP Passkey Entry with the passkey round-trip |
| `test_ssp_numeric_comparison` | `ssp_numeric_comparison` | SSP Numeric Comparison accepted on both sides |
| `test_ssp_passkey_reject` | `ssp_passkey_reject` | A rejected passkey fails authentication promptly |

## Running

`.github/scripts/tests_run.sh` runs every `test_bt_classic_*.py` file of the
suite in one pytest run. Select a subset with `-k` or with a file or node:

```bash
.github/scripts/tests_run.sh -s bt_classic -t esp32
.github/scripts/tests_run.sh -s bt_classic -t esp32 --pytest-args -k test_inquiry_discovery
.github/scripts/tests_run.sh -s bt_classic -t esp32 --test-file test_bt_classic_lifecycle.py::test_memory_release
pytest -c tests/pytest.ini tests/validation/bt_classic -k ssp
```

## Fixtures and case lifecycle

Each test takes the `server` and `client` fixtures from
[`../../conftest.py`](../../conftest.py) as normal arguments. `server` is the
server DUT (`dut[0]`) and `client` is the client DUT (`dut[1]`). Both are
already booted, named, and reset by the shared `dut_pair` fixture when the test
starts. The firmware case is the test name without the `test_` prefix.

The fixtures are lazy. Requesting `server` or `client` prepares the case, and
the `pytest_runtest_call` hook then runs it around the test body:

1. Setup: `dut_pair` waits for `BOOT_READY` on both DUTs, sends a unique
   `NAME BT_<id>`, and sends `RESET`.
2. Start: the hook sends `RUN <case>` to both DUTs and waits for
   `BEGIN <case>`.
3. Body: pytest runs the test body, which talks to `server` and `client`.
   In `test_inquiry_discovery`, the server prints
   `[SERVER] Discovery ready addr=<mac>` and the test forwards the MAC to the
   client as `TARGET_ADDR=<mac>`, so the client can match the discovered
   device by address. The test always sends `DISCOVERY_DONE` to the server
   afterwards, even when a client check fails.
4. Done: the hook always sends `CASE_DONE` to both DUTs, also when the body
   failed.
5. Verify: when the body passed, the hook reads `RESULT <case>` from both DUTs
   and records `PASS`, `FAIL`, or `SKIP` as a JUnit property. A firmware `FAIL`
   fails the test.

`@pytest.mark.case(...)` also accepts `name`, `skip_reason`, and
`result_timeout` when a test needs them. Tests that request none of `server`,
`client`, and `case` never start a case, so single-DUT suites and other
multi-DUT suites are unaffected.

## Flashing

[`../../conftest.py`](../../conftest.py) flashes both DUTs only for the first
test of the suite in a pytest run, across all three test files. Later tests
with the same binaries skip flashing and rely on the reset between tests. The
flash state is keyed by the suite directory, `app_path` and `build_dir`, so it
is shared by the three files and a different suite is still flashed. An
explicit `--skip-autoflash y` is always honoured, which lets a rerun reuse
firmware that is already on the boards. `@pytest.mark.always_flash` makes one
test flash again.

## Coverage gaps (HITL-deferred)

Multi-client SPP scenarios (two simultaneous centrals to one acceptor, per-peer
`writeTo()` / `onPeerData()` routing, broadcast to N peers) require a **third
DUT** or two external phones. This suite uses one server + one client only.

Legacy PIN pairing (`setPin()` + `CONFIG_BT_SSP_ENABLED=n`) is not covered: the
prebuilt Arduino libraries enable SSP, so a modern peer never falls back to
legacy pairing. Testing it needs a custom IDF-component build.

What *is* covered with two DUTs:

- `peerCount()`, `peers()`, `onConnect` / `onDisconnect`, `onPeerData`, `writeTo()`,
  and `disconnect(addr)` (`test_spp_connect_and_data`)
- Shared Bluedroid host ownership: an externally enabled host is adopted and
  left up by BLE and BluetoothSerial (`test_basic_lifecycle`). BLE-first
  coexistence, `end()` of the non-owner, and `end(true)` of a non-owner while
  the other library keeps the host up (`test_ble_classic_coex_end_release`)
- `discover()` (blocking), `discoverAsync()` and `discoverStop()` (`test_inquiry_discovery`)
- SSP Passkey Entry in both directions of the callback API: `onPassKeyDisplay()`
  on the DisplayOnly side and `onPassKeyRequest()` on the KeyboardOnly side,
  including the passkey round-trip over the serial test channel (`test_ssp_passkey_entry`)
- SSP Numeric Comparison with `onConfirmRequest()` accepting the value (`test_ssp_numeric_comparison`)
- A rejected passkey (`onPassKeyRequest` returning >999999) failing
  authentication promptly instead of waiting for the ~30 s auth timeout (`test_ssp_passkey_reject`)
- Existing bidirectional data, bond management, and lifecycle cases


**Future BTDM reclaim:** when the S31 controller can select a single half at
runtime and `esp_bt_mem_release()` is implemented, this suite should also boot
with the unused half released, verify the controller narrows, and check that
SPP/BLE still run. The coordinated controller/core/test change list is in
`libraries/BLE/DESIGN.md`, "To reclaim the unused half in a BTDM build".

See `libraries/BluetoothSerial/examples/MultiClientSerial` for manual multi-client
testing.
