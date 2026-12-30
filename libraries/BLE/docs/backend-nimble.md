# NimBLE backend

NimBLE implementation of the public BLE API. Built when `BLE_NIMBLE` is set (see
`core/BLEGuards.h`), i.e. when the SDK selects the Apache NimBLE host
(`CONFIG_BT_NIMBLE_ENABLED`, e.g. `esp32s3`, `esp32c3`). Cross-backend obligations
(two-layer Impl model, subsystem pairs, ordering contract, enforcement) live in
[`DESIGN.md`](../DESIGN.md#backend-contract); this file only covers what is
specific to NimBLE.

## High-level architecture

- **Host task.** `BLEClass::begin()` initializes the controller, configures the NimBLE port and
  store, and starts the NimBLE host on its own FreeRTOS task (`BLEClass::Impl::hostTask` runs
  `nimble_port_run()`). All host callbacks execute on that task, so any state they share with the
  application task is mutex-guarded. `BLE.end()` from the host task claims `ending` before
  returning and defers teardown to a `ble-end` worker so `begin()` cannot revive the session
  while the host is still up.
- **Sync/reset.** The host signals readiness via `BLEClass::Impl::onSync` (sets the GAP name and
  ensures an identity address) and clears readiness on `onReset`.
- **Async GATT client.** NimBLE's GATT client is callback-driven. The remote read/write/subscribe
  and service/characteristic/descriptor discovery paths issue the `ble_gattc_*` call, then block on
  a `BLESync` that the corresponding completion callback releases.

## Event routing

Native events reach the shared handlers as follows:

- **GAP.** A single `ble_gap_event_listener` (registered in `BLE.nimble`) plus per-object GAP callbacks
  fan out to `BLEServer::Impl`, `BLEClient::Impl`, `BLEAdvertising::Impl`, and `BLEScan::Impl`, and
  to the security hooks on `BLESecurity::Impl::instance()`. ISO GAP events and
  periodic-transfer events are also forwarded to the active LE Audio/raw-ISO
  engine; the core installs those hooks lazily with the corresponding factory.
- **GATTS.** The characteristic/descriptor access callbacks
  (`BLECharacteristic::Impl::accessCallback` / `descAccessCallback`) invoke the user read/write
  hooks and copy the value to/from the ATT mbuf.
- **GATTC.** Discovery and read/write completion callbacks (in `remote/BLERemoteGatt.nimble`) fill the
  shared caches and release the waiting `BLESync`.
- **SMP.** Pairing/bonding events feed the shared `BLESecurityImplCommon` pairing/notify hooks.
- **Connection info.** Every handler builds `BLEConnInfo` through `BLEConnInfoImpl::fromDesc`
  (`types/BLEConnInfo.nimble`) so all paths report identical link data.

## File map

Strict `.h`/`.cpp` subsystem pairs (same layout as Bluedroid, plus L2CAP). Each pair
is the `BLEFoo.nimble.{h,cpp}` file inside its component folder:

| File | Owns |
| --- | --- |
| `BLE.nimble` *(src/ root)* | `BLEClass::Impl`; host task, init/teardown, identity, MTU, IRK, whitelist |
| `server/BLEServer.nimble` | `BLEServer::Impl`; GATTS registration and server events |
| `gatt/BLEGattAttributes.nimble` | `BLEService`/`BLECharacteristic`/`BLEDescriptor` `Impl`s; `nimbleRegisterGattServices`, access callbacks, notify/indicate |
| `client/BLEClient.nimble` | `BLEClient::Impl`; connection management and GATTC events |
| `remote/BLERemoteGatt.nimble` | remote service/characteristic/descriptor `Impl`s; async read/write/subscribe/discovery + notify routing |
| `scan/BLEScan.nimble` | `BLEScan::Impl` |
| `advertising/BLEAdvertising.nimble` | `BLEAdvertising::Impl`; legacy and (when `BLE5_SUPPORTED`) extended/periodic adv |
| `security/BLESecurity.nimble` | `BLESecurity::Impl` |
| `types/BLEConnInfo.nimble` | `BLEConnInfoImpl::fromDesc` |
| `types/BLEUUID.nimble` | `nimbleUuidFromPublic` / `nimbleUuidToPublic` |
| `l2cap/BLEL2CAP.nimble` | `BLEL2CAPServer`/`BLEL2CAPChannel` `Impl`s (NimBLE-only feature) |

## Two-layer Impl model here

Every `Foo::Impl` in a `.nimble.*` file inherits its `FooImplCommon` base (`BLEClass`, `Server`, `Service`,
`Characteristic`, `Descriptor`, `Client`, `Remote*`, `Scan`, `Advertising`, `Security`) and adds
only NimBLE-native state (e.g. `ble_uuid_any_t nimbleUUID`, per-request `BLESync` objects, connection
handles). Only NimBLE-exclusive `BLEL2CAPServer`/`BLEL2CAPChannel` `Impl`s have no shared base. Access is
always cast-free `impl.member`.

## Stack-specific quirks

- **Async discovery is lazy and blocking to the caller.** The aggregate getters
  (`getCharacteristics()`, `getDescriptors()`) trigger a one-time discovery if the cache is empty,
  matching the targeted getters.
- **128-bit UUID byte order** is little-endian in `ble_uuid_any_t` and big-endian in `BLEUUID`;
  the `types/BLEUUID.nimble` converter reverses the 16 bytes.
- **CCCD discovery** on `subscribe()`/`unsubscribe()` resolves `0x2902` via `getDescriptor(0x2902)` within the characteristic's bounded handle range rather than assuming `valHandle + 1`.
- **Service Changed invalidation** caches and delivers the peer's real four-byte 0x2A05 range, but conservatively detaches the full discovered remote tree before the callback because remote handles do not retain enough range metadata for partial invalidation. The sketch must rediscover before reusing remote handles.
- **Service removal while connected.** `ble_gatts_reset()` returns `BLE_HS_EBUSY` while GAP is active or a peer is connected; `bleServerRemoveService` falls back to `ble_gatts_svc_set_visibility(startHandle, 0)` + `ble_svc_gatt_changed(startHandle, endHandle)` so runtime removal and Service Changed (`0x2A05`) match Bluedroid.
- **Duplicate-UUID service handles.** `ble_gatts_find_svc` returns the first service with a given UUID, so two instances (`instId`) would share one start handle and `removeService` would hide the wrong range. `ble_hs_cfg.gatts_register_cb` records each `BLE_GATT_REGISTER_OP_SVC` handle from the matching `ble_gatt_svc_def` during `ble_gatts_start()`. `find_svc` is only a fallback when that handle is still zero. Visibility hide also refuses to guess a missing handle.
- **Audio-owned GATT table.** Between `BLE.begin()` and `audio.begin()`, the
  classic server records its latest service tree through `BLEGattDatabase`.
  The coordinator publishes that tree once immediately before the audio
  engine's single commit, so repeated pre-commit staging cannot duplicate
  services or invalidate a retained NimBLE definition pointer. After that
  commit, late server restaging returns `InvalidState`. Removing a committed
  classic service hides its range and emits Service Changed without resetting
  the audio table.
- **PAST receive.** `BLEScan::receivePeriodicSync()` and
  `stopPeriodicSyncReceive()` use NimBLE's periodic-transfer receive API when
  `BLE_PAST_SUPPORTED` is set. That guard now also requires a controller that
  implements BLE 5.1 PAST (`SOC_BLE_PERIODIC_ADV_ENH_SUPPORTED`), so BLE 5.0
  silicon (ESP32-S3/C3) returns `NotSupported` instead of failing at runtime.
  Hosted NimBLE builds have no local controller caps and are assumed capable,
  since all supported hosted companions implement PAST.
  They share the retained-handle admission gate with periodic sync creation,
  validate the Core skip/timeout ranges, map invalid parameters, missing ACLs,
  allocation failures, busy and disabled states to public statuses, and reject
  calls after shutdown admission closes.
- **Re-advertise event lifetime.** `nimbleResetReAdvertiseEvent()` drops the deferred
  re-advertise event's backing reference on `end()` so a later `begin()` re-initializes it (avoids a
  use-after-free across a stack restart — the FreeRTOS NimBLE port frees the event pool on
  `nimble_port_deinit()`). `stop()`/`start()` also dequeue that event and bump a generation so a
  late `advertiseOnDisconnect` restart cannot enable GAP while `ble_gatts_reset()` is running
  (`BLE_HS_EBUSY` — NimBLE host refuses GATT rebuild while advertising or a connection is active).
  An in-flight host-queue callback that has already been dequeued still holds `sReAdvMtx` across
  `startAdvertising()`; public advertising calls take that mutex before admission so `stop()` waits
  the restart out and then stops native GAP.
- **MTU exchange** runs after `connect()` returns, but `onConnect` has already fired, so
  `onMtuChanged` still lands after `onConnect` (matches Bluedroid ordering). Blocking `connect()`
  waits on `mtuSync` so `getMTU()` is valid on return.
- **BLE5 routing.** When `BLE5_SUPPORTED`, legacy `start()`/`scan` use the extended controller API
  with legacy PDUs on a reserved top instance (`kLegacyInstance`) so they coexist with user
  `startExtended` sets. `setScanResponse(false)` pushes an empty scan-response mbuf (`ble_gap_ext_adv_set`
  rejects a null mbuf). Extended scan reports merge scan responses via `mergeScanResponse`.
  Directed `start()` passes `setDirectedAddress` as `ble_gap_adv_start` `direct_addr` / ext `params.peer`.
  BLE5 directed `start()` removes the reserved instance first so leftover AD/SCAN_RSP cannot make
  high-duty `Set_Ext_Adv_Params` return HCI Invalid Parameters (0x12).
- **SMP OOB & mid-pairing link loss.** Production never sets `ble_hs_cfg.sm_oob_data_flag`. Legacy
  OOB returns `BLE_HS_SM_US_ERR(BLE_SM_ERR_OOB)` from `PASSKEY_ACTION` (no zero TK inject), and
  OOB-SC injects null `oob_sc_data` pointers. Packaged Arduino NimBLE enables
  `CONFIG_BT_NIMBLE_DEFER_CONN_EVENTS_UNTIL_CONNECT` with the NimBLE host patches in
  `esp32-arduino-lib-builder/patches/nimble/`, so mid-pairing ACL loss after `CONNECT`, rejected
  `PASSKEY_ACTION` callbacks, and pre-`CONNECT` completions flushed before disconnect all deliver
  their single authoritative `BLE_GAP_EVENT_ENC_CHANGE` while the connection descriptor is still
  valid.
  `ble_gap_ext_adv_clear()` returns `BLE_HS_EBUSY` if any instance (or periodic advertising) is
  still active, matching `HCI_LE_Clear_Advertising_Sets` Command Disallowed (Vol 4, Part E,
  §7.8.60). Public `clearExtended()` returns `Fail` and leaves advertising flags unchanged in that
  case; after `BLE.end()` it returns `OK` with no native call (stop-like). Reset/shutdown stop every
  instance first so the following clear can succeed.
- **Advertising preemption.** NimBLE reports `ADV_COMPLETE` / `BLE_HS_EPREEMPTED` when it
  temporarily stops advertising (privacy list updates, `ble_gap_unpair`). Host-initiated disable
  does not generate `HCI_LE_Advertising_Set_Terminated` (Vol 4, Part E, §7.7.65.18); the stack
  synthesizes the preempted complete from `ble_gap_preempt_done`. The library resumes the set that
  was active with the time remaining on the original session deadline. Resume takes the
  advertiseOnDisconnect mutex without canceling a queued disconnect restart, rechecks
  `advSession`, and must not call public `start()` (that would `fetch_add` a new session and
  undo `stop()`). Public `stop()`/`start()` still cancel that restart. `stop()` bumps `advSession`
  even if the advertising flag was already cleared by the complete event, so an application stop
  that races the resume does not restart advertising. A late `ADV_COMPLETE` is ignored while
  `ble_gap_ext_adv_active` / `ble_gap_adv_active` still reports the instance running, so a previous
  stop cannot clear a session that `start()` has already restarted. Client `nimbleRef` is moved off
  the member before `disconnectSync.give()` / `connectSync.give()` so a reconnect can install a new
  keepalive without the dying handler wiping it.
- **L2CAP `write()`** splits payloads larger than `peer_coc_mtu` into MTU-sized SDUs and
  application-task calls may block between chunks on `COC_TX_UNSTALLED` (NimBLE itself does not
  segment oversized SDUs). Once the final SDU has been accepted by `ble_l2cap_send` (including
  `BLE_HS_ESTALLED`), `write()` completes with `OK` immediately while `txStalled` keeps the next
  write parked before NimBLE's single-SDU TX slot until `COC_TX_UNSTALLED`, preventing both
  `BLE_HS_EBUSY` races and false `Timeout` retries of already-accepted SDUs. Calls from host
  callbacks return `Busy` before any send when the buffer is larger than one SDU (a retry would
  otherwise resend a prefix) or when `txStalled` is active / more credits are needed. RX flatten
  uses a fixed 256-byte stack threshold; larger SDUs spill to the heap. Channel MTU is independent
  of that threshold (caller-configured: 128, 256, 512, …).
- **L2CAP channel operations** from application tasks use a tracked host-queue event while an
  operation is queued or in flight. The host task therefore owns all native channel-pointer
  dereferences, ordered with `COC_DISCONNECTED`; one operation mutex covers each complete public
  write/get-MTU/disconnect transaction. Completion returns the event backing to ESP-IDF's bounded
  NPL pool before waking the caller, so retained detached shells consume no slots. Shutdown closes
  the enqueue gate before stopping the host, then removes and deinitializes any still-active events
  and releases waiters before NimBLE destroys the pool. Detached shell write/disconnect calls return
  `NotConnected` consistently before and after an `end()`/`begin()` cycle, while detached `getMTU()`
  returns zero without queueing. The active registry owns each Impl strongly and the event callback
  takes a local strong copy before execution, covering the interval after completion wakes a caller
  that immediately drops the final public handle.
- **Late L2CAP connect completion** is deferred onto a host-queue callout after a blocking
  `connectL2CAP()` timeout. NimBLE invokes `COC_CONNECTED` before releasing its connect signaling
  procedure, so the orphan disconnect cannot be submitted inline; its context remains owned until
  `COC_DISCONNECTED` or host teardown.
- **Registered L2CAP servers** remain strongly owned by the backend until host shutdown because
  NimBLE retains their callback argument even when the sketch drops its public server handle.
- **`onIdentity`** fires at most once per connection (`identityDispatched` latch, reset on CONNECT).
- **`onConnParamsUpdateRequest`** is NimBLE-only (returns accept/reject for both LLCP `CONN_UPDATE_REQ` and L2CAP `L2CAP_UPDATE_REQ`; no Bluedroid equivalent).
