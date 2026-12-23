# BLE Validation Test

Validates BLE secure connection between a server and client using Numeric Comparison pairing, characteristic read/write operations, and IRK (Identity Resolving Key) retrieval. This is a **multi-DUT** test supporting both Bluedroid and NimBLE stacks.

## Architecture

```
 ┌──────────────┐          BLE              ┌──────────────┐
 │    Server    │◄──── advertising ─────────│    Client    │
 │  (device0)   │     scan/connect          │  (device1)   │
 └──────┬───────┘                           └──────┬───────┘
        │ serial                                   │ serial
        ▼                                          ▼
 ┌─────────────────────────────────────────────────────────┐
 │          pytest (six test_ble_*.py files)               │
 └─────────────────────────────────────────────────────────┘
```

## Test Cases

The suite has 39 independent pytest tests, one per firmware case, grouped
into six files:

| File | Tests |
|---|---|
| `test_ble_lifecycle.py` (2) | `test_basic_lifecycle`, `test_memory_release` |
| `test_ble_gatt.py` (11) | `test_gatt_setup_connect`, `test_gatt_read_write`, `test_notifications_indications`, `test_large_att_write`, `test_descriptor_read_write`, `test_write_no_response`, `test_server_disconnect`, `test_introspection_and_permissions`, `test_error_paths_and_misc`, `test_indication_busy_retry`, `test_pending_send_edges` |
| `test_ble_connection.py` (7) | `test_ble5_phy_dle`, `test_reconnect`, `test_conninfo_and_params`, `test_address_types`, `test_ble5_advanced`, `test_conn_params_reject`, `test_blestream` |
| `test_ble_advertising.py` (6) | `test_ble5_ext_periodic_adv`, `test_adv_data_and_scan`, `test_beacon_and_eddystone`, `test_ble5_legacy_over_ext`, `test_ble5_legacy_plus_ext`, `test_periodic_adv_lifecycle` |
| `test_ble_security.py` (9) | `test_security`, `test_authorization`, `test_encrypted_perm_enforcement`, `test_bond_and_whitelist`, `test_deletebond_roundtrip`, `test_nc_reject`, `test_passkey_entry`, `test_directed_adv_and_oob`, `test_bonded_cccd_persistence` |
| `test_ble_profiles_l2cap.py` (4) | `test_hid_smoke`, `test_l2cap_coc`, `test_l2cap_bulk_reconnect`, `test_l2cap_full_mtu` |

Each test sends `RUN <case>` to both DUTs through the selector in
[`../common/test_selector.h`](../common/test_selector.h), so any test can run
alone, in any order, or repeatedly. Each case sets up the GATT server,
connection, or bond it needs, and `RESET` clears BLE state and bonds before
every test. BLE5- and L2CAP-dependent cases self-skip on targets or builds
without support.

### Firmware layout

`server/server.ino` and `client/client.ino` are single self-contained sketches.
Each lists its 39 cases in `kTestCases[]`, one entry per pytest test, using the
same case names as the tests without the `test_` prefix.

### Running the suite

By default `tests_run.sh` runs every top-level `test_*.py` file in this
directory, in sorted order and in one pytest run:

```bash
.github/scripts/tests_run.sh -s ble -t esp32
```

Select tests with `-k` after `--pytest-args`, one file with
`--test-file <file>.py`, or one test with `--test-file <file>.py::<test>`:

```bash
.github/scripts/tests_run.sh -s ble -t esp32 --pytest-args -k test_gatt_read_write
.github/scripts/tests_run.sh -s ble -t esp32 --test-file test_ble_gatt.py
.github/scripts/tests_run.sh -s ble -t esp32 --test-file test_ble_gatt.py::test_gatt_read_write
```

Name the file with the node, for example
`--test-file test_ble_gatt.py::test_gatt_read_write`.

[`../../conftest.py`](../../conftest.py) flashes the two DUTs automatically
only once per suite when pytest runs with `--count 2`. In one `tests_run.sh`
invocation the two DUTs are flashed only for the first test of the first file,
and later tests in all six files rely on the reset between tests. An explicit
`--skip-autoflash y` is always honored. Runs with `--count 1` keep the stock
pytest-embedded flashing behavior.

The `dut_pair` fixture waits for `BOOT_READY` on both DUTs, sends a unique
`NAME BLE_<id>`, and sends `RESET`. Each test takes the `server`, `client`,
and, when it may skip, `case` fixtures from
[`../../conftest.py`](../../conftest.py) as normal arguments:

- `server` is the server DUT (`dut[0]`), already booted, named, and reset.
- `client` is the client DUT (`dut[1]`), already booted, named, and reset.
- `case` is the `CaseOutcome` of the running case. A test that finds a feature
  unsupported sets `case.skipped = True`.

The firmware case is the test name without the `test_` prefix. BLE5 and L2CAP
tests are marked `@pytest.mark.case(skip_reason="...")`, which gives the reason
recorded when the test sets `case.skipped = True`. The marker also accepts
`name` and `result_timeout`.

The fixtures are lazy. Requesting one of them prepares the case, and the
`pytest_runtest_call` hook then runs it around the test body:

1. Setup: `dut_pair` boots, names, and resets both DUTs.
2. Start: the hook sends `RUN <case>` to both DUTs and waits for
   `BEGIN <case>`.
3. Body: pytest runs the test body, which talks to `server` and `client` and
   may set `case.skipped = True`.
4. Done: the hook always sends `CASE_DONE` to both DUTs, also when the body
   failed.
5. Verify: when the body passed, the hook reads `RESULT <case>` from both DUTs,
   scans both log files for the library stack errors listed in
   `FALSE_ERROR_PATTERNS`, and records `PASS`, `FAIL`, or `SKIP` as a JUnit
   property. A firmware `FAIL` or a stack error log fails the test, and a skip
   skips the test.

Tests that request none of `server`, `client`, and `case` never start a case,
so single-DUT suites and other multi-DUT suites are unaffected.

| Case | What it covers |
|---|---|
| `basic_lifecycle` | init / deinit / reinit / final deinit + **heap canary integrity around the first `begin()`** + **callback-context `BLE.end()` rejects same-callback `begin()` and recovers after a failed `ble-end` worker** + **idle `end(true)` after `end(false)` must not latch into a later `end(false)`** + release of an unlimited `startBlocking(0)` scan by concurrent host shutdown |
| `ble5_ext_periodic_adv` | extended + periodic advertising and sync (BLE5) + **clearExtended() while live must Fail and leave advertising on** + **clearExtended() then startExtended() restart** + **reset() while extended+periodic then restart** + **leftover EXT_ADV_STOP_COMPLETE / PERIODIC_ADV_STOP_COMPLETE after start must not clear flags** (Bluedroid BLE5. Skip on NimBLE / classic) |
| `gatt_setup_connect` | server start, scan, connect, service discovery, heap tracking + broadcast notify/indicate before anyone connects reports `ERROR_NO_CLIENT` + GATT tree empty after `begin()` |
| `gatt_read_write` | characteristic read / write / read-back + value supplied per read by `onRead` via `setValue()` (short and 512-byte long reads, one `onRead` per read) + long reads of a value rewritten every few ms stay uniform (per-connection snapshot) + concurrent same-client blocking reads/writes keep distinct completion ownership + a long read abandoned by disconnect then a uniform re-read + write through a handle from a const lookup |
| `notifications_indications` | CCCD subscribe/malformed-write rejection, notify, indicate, unsubscribe, subscriber count + `onNotify` supplying the payload and `onStatus` delivery results + 4 back-to-back indications queued and delivered in order + 12 further indications filling the 8-deep queue (`BTStatus::Busy`) + notifications interleaved with indications on one characteristic, each status reported as the right kind (`ERROR_NO_SUBSCRIBER` checked at the start of `large_att_write`) |
| `large_att_write` | 512-byte write + read integrity |
| `descriptor_read_write` | user description + presentation format descriptors + descriptor value supplied per read by `onRead` (short and 512-byte long reads) |
| `write_no_response` | write-without-response path + **queued burst payload integrity** |
| `server_disconnect` | server-initiated disconnect + client reconnect |
| `security` | Numeric Comparison pairing, matching passkey, secure read |
| `ble5_phy_dle` | PHY update + data-length extension (BLE5) |
| `reconnect` | repeated connect/disconnect + Bluedroid app-id boundary stress + NimBLE `nimbleRef` keepalive vs `disconnectSync.give()` (Bluedroid reports `supported=0`) |
| `blestream` | NUS ownership rejection, failed-client-begin paired connect/disconnect callbacks, writeTo/onData/peers, ping/pong, peek, bulk, full `end()` cleanup + re-begin, disconnect-race terminal handling, callback-context `end()` vs in-flight `writeChunks` handle reset, callback-context `end()` deferral/restart, final-public-owner destruction from a stack callback, deterministic worker/teardown failure recovery with admission held closed, and partial-start cleanup ownership/recovery |
| `l2cap_coc` | L2CAP CoC connect + echo |
| `introspection_and_permissions` | client introspection, fail-closed masking, descriptor perms |
| `conninfo_and_params` | `BLEConnInfo` matrix + MTU / conn-params callbacks + ordering + **peer-initiated MTU before CONNECT must not break `connect()` or lose `onMtuChanged` (NimBLE). A connect-time MTU send failure must not break `connect()` (Bluedroid)** |
| `address_types` | every `BTAddress::Type` + Public/Random connect roundtrip |
| `authorization` | app-level authorization approve/deny of writes |
| `encrypted_perm_enforcement` | encrypted characteristic read/write over paired link |
| `adv_data_and_scan` | full `BLEAdvertisementData` payload + fresh-primary/cached-scan-response merge + **31-octet cap enforcement** + Slave Connection Interval Range AD (0x12) round trip + **malformed AD parser rejection** (issue #12801, truncated UUID lists, zero-length AD terminator) + **reset() while advertising then restart** + **start() with setScanResponse(false)** + **duration overflow / high-duty directed forever / directed without peer is InvalidParam** + **failed native stop leaves isAdvertising set** + **onComplete may call start()** + **NimBLE rebuild-fail then start() retry** + **leftover ADV_STOP_COMPLETE after start must not clear isAdvertising** (classic Bluedroid. Skip on BLE5) |
| `beacon_and_eddystone` | iBeacon / Eddystone URL / plaintext Eddystone TLM frames + encrypted eTLM rejection. FEAA service-data starting with `0x01` is not classified as TLM (eTLM is frame `0x20` / version `0x01`) |
| `bond_and_whitelist` | bond enumeration, whitelist, IRK cross-check |
| `error_paths_and_misc` | unknown UUIDs, typed reads, UUID algebra, cached-value/parent getter teardown race, concurrent lazy aggregate/targeted characteristic and descriptor discovery against disconnect invalidation, immediate recursive remote-tree detachment with retained parents, stale-handle rejection after reconnecting the same client generation, write-after-disconnect + `notify(conn)` / `indicate(conn)` refused for an unsubscribed client (`*_DISABLED`) or unconnected handle (`ERROR_NO_CLIENT`) + NimBLE advertising `stop()` during preemption-resume, remaining-duration resume, and `advertiseOnDisconnect` surviving a preemption resume that does not restart (Bluedroid reports `supported=0`) |
| `ble5_advanced` | default PHY, coded-PHY scan, per-connection PHY + DLE (BLE5) |
| `hid_smoke` | HID-over-GATT compliance + detached attribute shells/factory rejection after removal and an empty GATT tree after `end()`/`begin()` |
| `ble5_legacy_over_ext` | legacy advertising routed over the extended engine (BLE5) |
| `ble5_legacy_plus_ext` | concurrent legacy + user extended set on the reserved instance |
| `l2cap_bulk_reconnect` | L2CAP CoC late-connect cleanup + bulk/credit-stall reconnect + peer-disconnect operation race + 64 retained-shell event-pool churn/final-handle drops + `end()` during a stalled write and exact `NotConnected` shell status after rebegin |

| `conn_params_reject` | central rejects the peripheral's conn-param update from its pre-accept hook (NimBLE) |
| `deletebond_roundtrip` | `deleteBond` during a finite scan (completion stays near the original deadline, neither early nor fully restarted), superseded-session completion isolation → verify empty → re-pair round trip + GATT tree empty after `end()`/`begin()` |
| `nc_reject` | central rejects Numeric Comparison. Pairing aborts, link stays unencrypted/unbonded |
| `passkey_entry` | Passkey-entry pairing (peripheral DisplayOnly + static passkey, central KeyboardOnly) |
| `indication_busy_retry` | Service Changed invalidates stale remote handles, client rediscovery restores subscriptions, and indications sent behind the stack indication are retried in order |
| `periodic_adv_lifecycle` | periodic-adv parameter validation (`InvalidParam`), cancelled-create `onPeriodicSync` suppression, terminate + supervision-timeout sync-lost transitions (BLE5) |
| `pending_send_edges` | CCCD notify-vs-indicate bit routing on one ACL, indication confirmation not stolen by a reserved-but-unsubmitted notification, `removeService` of a service with in-flight indications returns `Busy`, concurrent long-read/service-removal parent retention, late completion isolation after read/confirmed-write/write-command timeouts, notify flood + disconnect terminal-status ordering, BlueDroid terminal-close final-owner release serialized before host deinit (including worker-start failure), and BLEStream client-role final-owner release serialized against concurrent `BLE.end()` |
| `directed_adv_and_oob` | directed high-duty advertising with a non-zero InitA (`setDirectedAddress`) connects within 1.28 s. Directed `start()` without a peer is `InvalidParam`. Legacy OOB (`BLE_SM_IOACT_OOB`) and OOB-SC pairing are rejected (no encryption, no bond) |
| `l2cap_full_mtu` | one L2CAP CoC channel at MTU 512 with two concurrent writer tasks exchanging patterned full-MTU SDUs while server-channel callbacks are concurrently re-bound (regression for server SDU pool sizing, TX mbuf ownership, and `chan->mtx` callback locking. Packaged NimBLE `COC_MAX_NUM=1` cannot open two channels) |
| `bonded_cccd_persistence` | bonded CCCD persistence and restoration (Core Spec Vol 3, Part G, §3.3.3.3): unbonded CCCDs do not persist across reconnect. Pre-bond and post-bond CCCD writes persist, read `0x0000` on unencrypted reconnect, and restore on LTK re-encryption with `onIdentity` → `onAuthenticationComplete` → `onSubscribe` ordering and live notify/indicate delivery without re-subscribing. Unsubscribe + Indicate-only updates survive `BLE.end(false)`/`BLE.begin()` from NVS and back-to-back bonded reconnects without stack restart. `deleteBond()` and `deleteAllBonds()` purge persisted CCCDs, while bond-store query failures and post-`BLE.end(false)` calls preserve them |
| `memory_release` | heap reclaimed on release. Reinit blocked while released |

`adv_data_and_scan` also runs a single-device regression guard for the advertisement-data
payload limits: a too-long complete name must degrade to a Shortened Local Name
(0x08), an oversized AD field must be dropped whole rather than corrupt the
payload (legacy 31-octet cap), and an extended-capacity payload must accept the
full name. It additionally guards the Slave Connection Interval Range AD (0x12):
`setPreferredParams` (the field `setMinPreferred` / `setMaxPreferred` feed) must
encode `[04 12 min_lo min_hi max_lo max_hi]` in little-endian 1.25 ms units, and
the client parses the same field back out of the received payload to confirm the
min/max survived the over-the-air round trip.

Two over-the-air windows also guard the advertisement parser against malformed AD
structures appended with `addRaw`. The client concatenates the advertisement and
the scan response into one buffer before parsing, so any structure that halts
parsing hides every structure after it. That allows exactly one halting probe per
window, kept last, and it is why the two probes below are split across windows.

The `ADV_<name>` scan response ends with a manufacturer AD whose length byte
claims 20 octets when only 2 follow (issue #12801). Rejecting it must leave the
fields before it untouched, so the client asserts the genuine manufacturer field
still reads back verbatim as `mfgHex=e502455350` (company `0x02E5` little-endian
followed by `"ESP"`. `getManufacturerDataString()` hex-encodes the whole field,
company id included). A parser missing the bounds check instead reads a 19-octet
manufacturer field and overwrites that data with out-of-bounds bytes.

The `OSZ_<name>` scan response carries the non-halting probes followed by the
terminator probe:

- 16-bit, 32-bit and 128-bit service-UUID structures that are each one octet
  group short of a whole UUID, reported as `malformedUuidsRejected=1`, which holds
  only when the device ends up with no service UUID at all.
- a zero-length AD, which terminates the payload (Core Spec Vol 3, Part C, §11),
  hiding a deliberately well-formed manufacturer AD placed behind it. Nothing but
  correct terminator handling can keep that field out of the parsed data, so the
  client must report `terminatorHidMfg=1`. A parser missing the check reads the
  following length byte as the AD type and underflows its own length to 255, then
  walks a 32-bit UUID list far past the buffer: which the `svcCount` in
  `malformedUuidsRejected` catches as a burst of garbage UUIDs.

`basic_lifecycle` checks heap integrity (`heap_caps_check_integrity_all`) immediately before
and after the first `BLE.begin()` on both devices. A stack init that overruns a
heap block corrupts a canary silently and only panics much later in unrelated
code, so the check has to sit right around the call. It then calls `BLE.end()`
from scan `onComplete` (BTC / NimBLE host) and asserts that a same-callback
`begin()` returns `InvalidState`, including when worker creation is injected to
fail. A later user-thread `end()`/`begin()` recovers the stack. An idle
`end(true)` after `end(false)` must not latch into the next session: a
following `end(false)`/`begin()` still succeeds.

`write_no_response` follows the single write-without-response with a burst of three packets
sent back to back, with no delay and no ATT response in between so they queue up
in the stack. The server must observe `AAAAAA`, `BBBBBB` and `CCCCCC` in order. A
value buffer shared across queued packets shows up as three copies of the last
payload.

## Requirements

- **Hardware**: Two boards with BLE support (e.g. ESP32, ESP32-S3)
- **Wokwi/QEMU**: Not supported (multi-device test)
- **CI Runner**: `two_duts`
- **SoC Config**: `CONFIG_SOC_BLE_SUPPORTED=y`

## Serial Protocol

1. Both devices print `BOOT_READY role=ble_server|ble_client ...` at boot
2. pytest sends `NAME <id>` with a unique name to both devices, then `RESET` so
   each device starts from a clean baseline stack and an empty bond table
3. pytest sends `RUN <case>` to the server, then to the client. Each device
   prints `BEGIN <case>` and runs only that case
4. Inside a case, pytest relays the mid-case go signals between the two DUTs
   and checks the `[SERVER]` and `[CLIENT]` result lines, which keep the same
   formats as before
5. After the checks, pytest sends `CASE_DONE` to both DUTs. Each device then
   prints `RESULT <case> PASS|FAIL|SKIP`

## Notes

- Race injectors live in `libraries/BLE/src/core/BLEValidationHooks.{h,cpp}`
  and are compiled in by `-DBLE_VALIDATION_HOOKS` in each sketch's `build_opt.h`.
  Library code and both sketches share the `BLEHooks` singleton. Do not redeclare
  hook atomics in the `.ino` files.
- `RESET` deletes all bonds before every test, so each case starts with an empty bond table.
- Authentication is triggered on-demand (when reading the secure characteristic) rather than on connect, ensuring consistent ordering across Bluedroid and NimBLE.
- The test verifies PIN match between server and client via assertion.
- The BLE5 cases (`ble5_ext_periodic_adv`, `ble5_phy_dle`, `ble5_advanced`, `ble5_legacy_over_ext`, `ble5_legacy_plus_ext` and `periodic_adv_lifecycle`) and the L2CAP cases (`l2cap_coc`, `l2cap_bulk_reconnect`, `l2cap_full_mtu`) self-skip on targets or builds without support, so the suite runs unchanged on non-BLE5 silicon.
- The `conn_params_reject` case self-skips on Bluedroid, which negotiates connection-parameter updates inside L2CAP and exposes no application pre-accept hook.

## Host stack logging

Published Arduino SDK builds (`-D default` / `-D none` in
`esp32-arduino-lib-builder`) disable ESP-IDF's NimBLE and Bluedroid host stack
logs via Kconfig (`CONFIG_BT_NIMBLE_LOG_LEVEL_NONE=y`,
`# CONFIG_BT_NIMBLE_PRINT_ERR_NAME is not set`, and `CONFIG_BT_STACK_NO_LOG=y`),
so normal BLE protocol statuses never print raw stack `E (...)` lines on user
Serial consoles. Rebuilding the SDK with `-D error`, `-D warning`, `-D info`,
`-D debug`, or `-D verbose` enables the corresponding NimBLE and Bluedroid
trace levels in `configs/defconfig.debug_*` without any runtime override in
`libraries/BLE`. In [`../../conftest.py`](../../conftest.py), the log check after
each case guards against library-triggered stack errors (`ble_l2cap_coc_send rc=15` and
`BTA_GATTC_DeregisterForNotifications registration not found`) so the suite
passes against both default and debug SDK builds.

## Coverage gaps (HITL-pending)

The following remain to be added as multi-device cases and require extra
hardware or stack support that this 2-DUT suite cannot exercise (see also
known gaps in `libraries/BLE/DESIGN.md`):

- BLEStream / BluetoothSerial **multi-client server** (two simultaneous centrals,
  per-peer routing under load): needs a third DUT or two external phones.
  Single-peer `peerCount()`, `peers()`, `writeTo()`, and `onPeerData` are
  regression-guarded in the `bt_classic` suite and `blestream`. See `libraries/BLE/examples/MultiClientUART` and
  `libraries/BluetoothSerial/examples/MultiClientSerial` for manual multi-central
  testing.
- **EATT** (Enhanced ATT, multiple ATT bearers on one ACL) has no public API.
  Two `BLEClient` instances on one central also share a single ACL with this
  peripheral (one local address), so overlapping cross-client snapshots and
  per-peer CCCD need a third DUT. `gatt_read_write` covers abandon-and-reconnect on one
  link. `pending_send_edges` covers CCCD notify-vs-indicate bit routing on one link.
- **Withheld Handle Value Confirmation** / the 30 s ATT indication timeout: both
  hosts auto-confirm indications, so a peer cannot be made to withhold CONF.
  `pending_send_edges` covers a short `readValue` timeout then destroy/re-read instead.
