/*
 * Copyright 2017-2026 Espressif Systems (Shanghai) PTE LTD
 * Copyright 2017 Neil Kolban
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/**
 * @file BLE.bluedroid.cpp
 * @brief Bluedroid backend for `BLEClass`: stack init/teardown, identity, MTU, IRK, whitelist, and GAP/GATT callback dispatch.
 */

#include "core/BLEGuards.h"
#include "core/BLEAddressUtil.h"
#include "types/BLEConnInfo.bluedroid.h"
#if BLE_BLUEDROID

#include "BLE.h"
#include "BLE.bluedroid.h"
#if BLE_GATT_SERVER_SUPPORTED
#include "server/BLEServer.bluedroid.h"
#endif
#if BLE_GATT_CLIENT_SUPPORTED
#include "client/BLEClient.bluedroid.h"
#endif
#if BLE_ADVERTISING_SUPPORTED
#include "advertising/BLEAdvertising.bluedroid.h"
#endif
#if BLE_SCANNING_SUPPORTED
#include "scan/BLEScan.bluedroid.h"
#endif
#if BLE_SMP_SUPPORTED
#include "security/BLESecurity.bluedroid.h"
#endif
#if BLE_ISO_SUPPORTED
#include "iso/BLEIso.h"
#include "iso/BLEIsoHost.h"
#endif
#include "core/BLEImplHelpers.h"
#include "core/BLEAudioHooks.h"
#include "core/BLEMutex.h"
#include "core/BLETask.h"
#include "core/BLEValidationHooks.h"
#include "esp32-hal-bt.h"
#include "esp32-hal-alloc-ble-mem.h"
#include "esp32-hal-log.h"

#include <esp_bt.h>
#include <esp_bt_main.h>
#include <esp_gap_ble_api.h>
#if BLE_GATT_SERVER_SUPPORTED
#include <esp_gatts_api.h>
#endif
#if BLE_GATT_CLIENT_SUPPORTED
#include <esp_gattc_api.h>
#endif
#include <esp_gatt_common_api.h>
#include <esp_bt_device.h>
#include <esp_random.h>

#include "core/BLESync.h"
#include <cstring>
#include <algorithm>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#if BLE_SMP_SUPPORTED
// Defined in security/BLESecurity.bluedroid.cpp
void bluedroidSecurityHandleGAP(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param);
#endif

// API contract is documented on the declarations in the public BLE*.h headers; the definitions below carry implementation notes only.

bool BLETask::isHostStackTask() {
  TaskHandle_t current = xTaskGetCurrentTaskHandle();
  const char *name = current ? pcTaskGetName(current) : nullptr;
  return name && strcmp(name, "BTC_TASK") == 0;
}

// BLEClass::Impl (Bluedroid backend state) is declared in BLE.bluedroid.h.

/**
 * @brief Dispatches GAP events to advertising, scan, GATT, security, and custom handlers; signals local privacy completion.
 * @param event GAP event code from the Bluedroid callback.
 * @param param Event-specific parameters from Bluedroid.
 */
void BLEClass::Impl::gapCallback(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) {
  auto *impl = BLE._impl;
  if (!impl) {
    return;
  }

  if (event == ESP_GAP_BLE_SET_LOCAL_PRIVACY_COMPLETE_EVT) {
    BTStatus st = (param->local_privacy_cmpl.status == ESP_BT_STATUS_SUCCESS) ? BTStatus::OK : BTStatus::Fail;
    impl->privacySync.give(st);
  }

  if (event == ESP_GAP_BLE_SET_STATIC_RAND_ADDR_EVT) {
    impl->randAddrSync.give(param->set_rand_addr_cmpl.status == ESP_BT_STATUS_SUCCESS ? BTStatus::OK : BTStatus::Fail);
  }

  if (event == ESP_GAP_BLE_UPDATE_WHITELIST_COMPLETE_EVT) {
    BTStatus st = (param->update_whitelist_cmpl.status == ESP_BT_STATUS_SUCCESS) ? BTStatus::OK : BTStatus::Fail;
    if (st != BTStatus::OK) {
      log_w("Whitelist update complete status=%d op=%d", param->update_whitelist_cmpl.status, param->update_whitelist_cmpl.wl_operation);
    }
    impl->whitelistSync.give(st);
  }

#if BLE_GATT_SERVER_SUPPORTED
  if (auto hook = impl->loadHook(impl->serverGapHook)) {
    hook(event, param);
  }
#endif
#if BLE_ADVERTISING_SUPPORTED
  if (auto hook = impl->loadHook(impl->advGapHook)) {
    hook(event, param);
  }
#endif
#if BLE_SCANNING_SUPPORTED
  if (auto hook = impl->loadHook(impl->scanGapHook)) {
    hook(event, param);
  }
#endif
#if BLE_GATT_CLIENT_SUPPORTED
  if (auto hook = impl->loadHook(impl->clientGapHook)) {
    hook(event, param);
  }
#endif
#if BLE_AUDIO_SUPPORTED
  // SMP completion has no BTA path into the LE Audio engine; it gates the
  // engine's GATT discovery on audio links.
  if (auto hook = impl->loadHook(impl->audioGapHook)) {
    hook(event, param);
  }
#endif
#if BLE_SMP_SUPPORTED
  if (auto hook = impl->loadHook(impl->securityGapHook)) {
    hook(event, param);
  }
#if BLE_GATT_SERVER_SUPPORTED
  if (auto hook = impl->loadHook(impl->serverPostSecurityGapHook)) {
    hook(event, param);
  }
#endif
#endif

  if (auto custom = impl->loadHook(impl->customGapHandler)) {
    custom(reinterpret_cast<void *>(&event), param);
  }
}

#if BLE_GATT_SERVER_SUPPORTED
/**
 * @brief Forwards GATTS events to the server stack and the optional custom GATTS `RawEventHandler`.
 * @param event GATTS event code.
 * @param gatts_if GATTS application interface index.
 * @param param GATTS callback parameters.
 */
void BLEClass::Impl::gattsCallback(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param) {
  auto *impl = BLE._impl;
  if (!impl) {
    return;
  }

  if (auto hook = impl->loadHook(impl->serverGattsHook)) {
    hook(event, gatts_if, param);
  }

  if (auto custom = impl->loadHook(impl->customGattsHandler)) {
    custom(reinterpret_cast<void *>(&event), param);
  }
}
#endif

#if BLE_GATT_CLIENT_SUPPORTED
/**
 * @brief Forwards GATTC events to the client stack and the optional custom GATTC `RawEventHandler`.
 * @param event GATTC event code.
 * @param gattc_if GATTC application interface index.
 * @param param GATTC callback parameters.
 */
void BLEClass::Impl::gattcCallback(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if, esp_ble_gattc_cb_param_t *param) {
  auto *impl = BLE._impl;
  if (!impl) {
    return;
  }

  if (auto hook = impl->loadHook(impl->clientGattcHook)) {
    hook(event, gattc_if, param);
  }

  if (auto custom = impl->loadHook(impl->customGattcHandler)) {
    custom(reinterpret_cast<void *>(&event), param);
  }
}
#endif

// --------------------------------------------------------------------------
// BLEClass::Impl backend lifecycle hooks (called from BLE.cpp)
// --------------------------------------------------------------------------

void BLEClass::Impl::abandonStart() {
  if (hostUser) {
    hostUser = false;
    (void)btBluedroidHostRelease();
  }
  // A failed begin has no later end() to run the deferred controller stop.
  btBluedroidHostFinalize();
}

BTStatus BLEClass::Impl::backendBegin(const String &deviceName) {
  // Bluedroid is a single host shared with Bluetooth Classic (BluetoothSerial).
  // The core starts it for the first user and stops it for the last; a host
  // already enabled by an external component is adopted and left up.
  if (!btBluedroidHostAcquire()) {
    log_e("Bluedroid host start failed");
    return BTStatus::Fail;
  }
  hostUser = true;

  esp_err_t err = esp_ble_gap_register_callback(BLEClass::Impl::gapCallback);
  if (err != ESP_OK) {
    log_e("esp_ble_gap_register_callback: %s", esp_err_to_name(err));
    abandonStart();
    return BTStatus::Fail;
  }

#if BLE_GATT_SERVER_SUPPORTED
  err = esp_ble_gatts_register_callback(BLEClass::Impl::gattsCallback);
  if (err != ESP_OK) {
    log_e("esp_ble_gatts_register_callback: %s", esp_err_to_name(err));
    abandonStart();
    return BTStatus::Fail;
  }
#endif

#if BLE_GATT_CLIENT_SUPPORTED
  err = esp_ble_gattc_register_callback(BLEClass::Impl::gattcCallback);
  if (err != ESP_OK) {
    log_e("esp_ble_gattc_register_callback: %s", esp_err_to_name(err));
    abandonStart();
    return BTStatus::Fail;
  }
#endif

  BLE._deviceName = deviceName;
  if (deviceName.length() > 0) {
    esp_ble_gap_set_device_name(deviceName.c_str());
  }

  if (localMTU != 23) {
    esp_ble_gatt_set_local_mtu(localMTU);
  }
  return BTStatus::OK;
}

void BLEClass::Impl::backendAfterHooks() {
#if BLE_GATT_CLIENT_SUPPORTED
  BLEClient::Impl::openTerminalCloseAdmission();
#endif
}

void BLEClass::Impl::backendFinishBegin() {}

void BLEClass::Impl::backendPreAdvScanEnd() {
#if BLE_GATT_SERVER_SUPPORTED
  // Prevent deferred work from racing host shutdown. Keep the GATT tree alive
  // until Bluedroid is fully stopped so any final native callbacks can still
  // resolve their attribute handles safely.
  if (auto hook = loadHook(serverPreEndHook)) {
    hook();
  }
#endif
}

void BLEClass::Impl::backendPreSessionClose() {}

void BLEClass::Impl::backendStopAndDeinitHost() {
#if BLE_GATT_CLIENT_SUPPORTED
  // Close terminal-retry admission and wait until no worker can enter a native
  // GATTC API before Bluedroid is disabled.
  BLEClient::Impl::stopTerminalCloseWorkers();
#endif
  // Release this session's reference to the shared Bluedroid host. The core
  // stops it for the last user unless an external owner keeps it up.
  {
    BLELockGuard lifecycle(lifecycleMtx);
    releasedHostUser = hostUser;
    hostUser = false;
  }
  const bt_host_release_result_t hostResult = releasedHostUser ? btBluedroidHostRelease() : BT_HOST_STILL_IN_USE;
  releasedHostStopped = (hostResult == BT_HOST_STOPPED);

#if BLE_GATT_CLIENT_SUPPORTED
  // No GATTC callback can arrive after deinit. Detach retained public handles
  // before a later begin() can reuse native interface IDs, then release clients
  // quarantined by terminal-close submission failures.
  BLEClient::Impl::invalidateAfterHostDeinit();
  BLEClient::Impl::releaseTerminalCloseOwners();
#endif
}

void BLEClass::Impl::backendFinalizeEnd(bool releaseMemory) {
  // The host is down; complete the controller stop now that the post-end hooks
  // have run (the previous ordering kept the controller up until this point).
  btBluedroidHostFinalize();

  // Releasing BLE controller memory under a still-running Classic owner would
  // break that owner; only the last user that started the host may release it.
  // Otherwise record the terminal end(true) contract without a physical free.
  if (releaseMemory && releasedHostUser) {
    if (releasedHostStopped) {
      btMemRelease(BT_MODE_BLE);
    } else {
      btMarkMemReleased(BT_MODE_BLE);
    }
  }
  releasedHostUser = false;
  releasedHostStopped = false;
}

// --------------------------------------------------------------------------
// Identity
// --------------------------------------------------------------------------

BTAddress BLEClass::getAddress() const {
  if (!isInitialized()) {
    return BTAddress();
  }
  const uint8_t *addr = esp_bt_dev_get_address();
  if (!addr) {
    return BTAddress();
  }
  return BLEAddressUtil::fromNative(addr, BTAddress::Type::Public);
}

// Configures the controller-side identity backing BTAddress::Type:
//   Public                  -> public device address, LL privacy off
//   Random                  -> random *device* address (needs HCI_LE_Set_Random_Address)
//   PublicID / RandomID     -> resolvable private address, LL privacy on
// Privacy is toggled only when the desired level differs from the current one
// (2 s privacySync wait); a plain random address is programmed once, because the
// controller rejects an advertising enable with 0x12 (Invalid HCI Command
// Parameters) while own_addr_type is Random but no random address exists.
BTStatus BLEClass::setOwnAddressType(BTAddress::Type type) {
  if (!_impl || !isInitialized()) {
    return BTStatus::NotInitialized;
  }

  const bool privacyNeeded = (type == BTAddress::Type::PublicID || type == BTAddress::Type::RandomID);
  if (privacyNeeded != _impl->privacyEnabled) {
    _impl->privacySync.take();
    esp_err_t err = esp_ble_gap_config_local_privacy(privacyNeeded);
    if (err != ESP_OK) {
      _impl->privacySync.give(BTStatus::Fail);
      return BTStatus::Fail;
    }
    BTStatus st = _impl->privacySync.wait(2000);
    if (st != BTStatus::OK) {
      // Leaving the controller in the previous privacy state keeps ownAddrType
      // consistent with it; the caller sees the failure.
      log_e("setOwnAddressType: privacy config failed: %s", st.toString());
      return st;
    }
    _impl->privacyEnabled = privacyNeeded;
    if (privacyNeeded) {
      // A static random address is meaningless while privacy generates an RPA.
      _impl->randomAddrSet = false;
    }
  }

  if (type == BTAddress::Type::Random && !_impl->randomAddrSet) {
    esp_bd_addr_t rnd;
    for (int i = 0; i < 6; i++) {
      rnd[i] = static_cast<uint8_t>(esp_random());
    }
    // Static random address: the two most significant bits of the most
    // significant octet (esp_bd_addr_t is MSB-first) are both set.
    rnd[0] = static_cast<uint8_t>((rnd[0] & 0x3F) | 0xC0);
    _impl->randAddrSync.take();
    esp_err_t err = esp_ble_gap_set_rand_addr(rnd);
    if (err != ESP_OK) {
      _impl->randAddrSync.give(BTStatus::Fail);
      log_e("setOwnAddressType: esp_ble_gap_set_rand_addr: %s", esp_err_to_name(err));
      return BTStatus::Fail;
    }
    BTStatus st = _impl->randAddrSync.wait(2000);
    if (st != BTStatus::OK) {
      log_e("setOwnAddressType: random address config failed: %s", st.toString());
      return st;
    }
    memcpy(_impl->ownRandomAddr, rnd, sizeof(_impl->ownRandomAddr));
    _impl->randomAddrSet = true;
  }

  _impl->ownAddrType = static_cast<uint8_t>(type);
  _ownAddressType = type;
  return BTStatus::OK;
}

bool BLEClass::getOwnRandomAddress(uint8_t out[6]) const {
  if (!_impl || !isInitialized() || !_impl->randomAddrSet || !out) {
    return false;
  }
  // ownRandomAddr is stored in esp_bd_addr_t (MSB-first) order; BLE.h specifies LSB-first.
  for (int i = 0; i < 6; i++) {
    out[i] = _impl->ownRandomAddr[5 - i];
  }
  return true;
}

// Setting a random static identity is not implemented on the Bluedroid path; always returns NotSupported.
BTStatus BLEClass::setOwnAddress(const BTAddress & /*addr*/) {
  log_w("setOwnAddress not supported on Bluedroid");
  return BTStatus::NotSupported;
}

// --------------------------------------------------------------------------
// MTU
// --------------------------------------------------------------------------

BTStatus BLEClass::setMTU(uint16_t mtu) {
  if (!_impl || !isInitialized()) {
    return BTStatus::NotInitialized;
  }
  esp_err_t err = esp_ble_gatt_set_local_mtu(mtu);
  if (err != ESP_OK) {
    log_e("setMTU: esp_ble_gatt_set_local_mtu(%u): %s", mtu, esp_err_to_name(err));
    return BTStatus::InvalidParam;
  }
  _impl->localMTU = mtu;
  return BTStatus::OK;
}

// --------------------------------------------------------------------------
// IRK (Bluedroid uses different bond storage API)
// --------------------------------------------------------------------------

// Uses the Espressif Bluedroid helper esp_ble_gap_get_local_irk rather than NimBLE store iteration.
bool BLEClass::getLocalIRK(uint8_t irk[16]) const {
  if (!_impl || !isInitialized() || !irk) {
    return false;
  }
  esp_err_t ret = esp_ble_gap_get_local_irk(irk);
  if (ret != ESP_OK) {
    log_e("esp_ble_gap_get_local_irk: %s", esp_err_to_name(ret));
    return false;
  }
  return true;
}

// Skips entries with an all-zero IRK; compares both the bond connection address and pid_key.static_addr to peer as public addresses.
bool BLEClass::getPeerIRK(const BTAddress &peer, uint8_t irk[16]) const {
  if (!_impl || !isInitialized() || !irk) {
    return false;
  }

  int num = esp_ble_get_bond_device_num();
  if (num <= 0) {
    return false;
  }

  std::vector<esp_ble_bond_dev_t> devList(num);
  esp_err_t err = esp_ble_get_bond_device_list(&num, devList.data());
  if (err != ESP_OK) {
    return false;
  }

  for (int i = 0; i < num; i++) {
    if (!(devList[i].bond_key.key_mask & ESP_LE_KEY_PID)) {
      continue;
    }

    BTAddress bondAddr = BLEAddressUtil::fromNative(devList[i].bd_addr, BTAddress::Type::Public);
    BTAddress identityAddr = BLEAddressUtil::fromNative(devList[i].bond_key.pid_key.static_addr, BTAddress::Type::Public);

    if (bondAddr == peer || identityAddr == peer) {
      bool nonzero = false;
      for (int k = 0; k < 16; k++) {
        if (devList[i].bond_key.pid_key.irk[k] != 0) {
          nonzero = true;
          break;
        }
      }
      if (!nonzero) {
        continue;
      }
      memcpy(irk, devList[i].bond_key.pid_key.irk, 16);
      return true;
    }
  }
  return false;
}

// --------------------------------------------------------------------------
// Default PHY (BLE 5.0)
// --------------------------------------------------------------------------

// Only available when BLE5_SUPPORTED is on; older targets return NotSupported.
// Bluedroid takes preferred-PHY *masks* (not the single-PHY enum values NimBLE uses).
#if BLE5_SUPPORTED
BTStatus BLEClass::setDefaultPhy(BLEPhy txPhy, BLEPhy rxPhy) {
  if (!_impl || !isInitialized()) {
    return BTStatus::NotInitialized;
  }
  esp_err_t err = esp_ble_gap_set_preferred_default_phy(bluedroidPhyToPrefMask(txPhy), bluedroidPhyToPrefMask(rxPhy));
  if (err != ESP_OK) {
    log_e("setDefaultPhy: esp_ble_gap_set_preferred_default_phy: %s", esp_err_to_name(err));
    return BTStatus::Fail;
  }
  return BTStatus::OK;
}
#endif

// --------------------------------------------------------------------------
// Whitelist
// --------------------------------------------------------------------------

// The GAP update must succeed (and complete) before _whiteList is updated; a
// failed call leaves the in-memory list unchanged. esp_ble_gap_update_whitelist
// is async — wait on UPDATE_WHITELIST_COMPLETE_EVT so the public API is
// synchronous (matching NimBLE's ble_gap_wl_set).
BTStatus BLEClass::whiteListAdd(const BTAddress &address) {
  if (!isInitialized()) {
    return BTStatus::NotInitialized;
  }
  if (!_impl) {
    return BTStatus::InvalidState;
  }
  esp_bd_addr_t bda;
  BLEAddressUtil::toNative(address, bda);
  _impl->whitelistSync.take();
  esp_err_t err = esp_ble_gap_update_whitelist(true, bda, static_cast<esp_ble_wl_addr_type_t>(address.type()));
  if (err != ESP_OK) {
    log_e("whiteListAdd: esp_ble_gap_update_whitelist: %s", esp_err_to_name(err));
    _impl->whitelistSync.give(BTStatus::Fail);
    return BTStatus::Fail;
  }
  BTStatus st = _impl->whitelistSync.wait(5000);
  if (st != BTStatus::OK) {
    log_e("whiteListAdd: whitelist update did not complete: %s", st.toString());
    return st;
  }
  _whiteList.push_back(address);
  return BTStatus::OK;
}

// Local _whiteList is pruned only after a successful GAP completion.
BTStatus BLEClass::whiteListRemove(const BTAddress &address) {
  if (!isInitialized()) {
    return BTStatus::NotInitialized;
  }
  if (!_impl) {
    return BTStatus::InvalidState;
  }
  esp_bd_addr_t bda;
  BLEAddressUtil::toNative(address, bda);
  _impl->whitelistSync.take();
  esp_err_t err = esp_ble_gap_update_whitelist(false, bda, static_cast<esp_ble_wl_addr_type_t>(address.type()));
  if (err != ESP_OK) {
    log_e("whiteListRemove: esp_ble_gap_update_whitelist: %s", esp_err_to_name(err));
    _impl->whitelistSync.give(BTStatus::Fail);
    return BTStatus::Fail;
  }
  BTStatus st = _impl->whitelistSync.wait(5000);
  if (st != BTStatus::OK) {
    log_e("whiteListRemove: whitelist update did not complete: %s", st.toString());
    return st;
  }
  for (auto it = _whiteList.begin(); it != _whiteList.end(); ++it) {
    if (*it == address) {
      _whiteList.erase(it);
      break;
    }
  }
  return BTStatus::OK;
}

// --------------------------------------------------------------------------
// Stack info
// --------------------------------------------------------------------------

BLEClass::Stack BLEClass::getStack() const {
  return Stack::Bluedroid;
}

const char *BLEClass::getStackName() const {
  return "Bluedroid";
}

// --------------------------------------------------------------------------
// Custom event handlers
// --------------------------------------------------------------------------

// The handler is invoked from gapCallback after the built-in GAP subsystems and security handling.
BTStatus BLEClass::setCustomGapHandler(RawEventHandler handler) {
  if (!_impl || !isInitialized()) {
    return BTStatus::NotInitialized;
  }
  _impl->storeHook(_impl->customGapHandler, handler);
  return BTStatus::OK;
}

// The handler is invoked from gattcCallback after the client handleGATTC logic.
BTStatus BLEClass::setCustomGattcHandler(RawEventHandler handler) {
  if (!_impl || !isInitialized()) {
    return BTStatus::NotInitialized;
  }
  _impl->storeHook(_impl->customGattcHandler, handler);
  return BTStatus::OK;
}

// The handler is invoked from gattsCallback after the server handleGATTS logic.
BTStatus BLEClass::setCustomGattsHandler(RawEventHandler handler) {
  if (!_impl || !isInitialized()) {
    return BTStatus::NotInitialized;
  }
  _impl->storeHook(_impl->customGattsHandler, handler);
  return BTStatus::OK;
}

// --------------------------------------------------------------------------
// BLEClass factory methods
// --------------------------------------------------------------------------

#if BLE_SCANNING_SUPPORTED
BLEScan BLEClass::getScan() {
  static std::shared_ptr<BLEScan::Impl> slot;
  BLELockGuard lifecycle(_impl ? _impl->lifecycleMtx : nullptr);
  if (!isInitialized() || _impl->ending) {
    log_e("getScan: BLE not initialized");
    return BLEScan();
  }
  if (!slot) {
    slot = std::make_shared<BLEScan::Impl>();
    BLEScan::Impl::s_instance = slot.get();
    _impl->storeHook(_impl->scanGapHook, BLEScan::Impl::handleGAP);
    _impl->storeHook(
      _impl->scanBeginHook,
      +[]() {
        BLEScan scan(slot);
        scan.prepareBackendStart();
      }
    );
    _impl->storeHook(
      _impl->scanEndHook,
      +[]() {
        if (!slot) {
          return;
        }
        BLEScan scan(slot);
        scan.beginBackendShutdown();
        scan.terminateAllPeriodicSyncs();
      }
    );
  }
  return BLEScan(slot);
}
#endif

#if BLE_ADVERTISING_SUPPORTED
BLEAdvertising BLEClass::getAdvertising() {
  static std::shared_ptr<BLEAdvertising::Impl> slot;
  BLELockGuard lifecycle(_impl ? _impl->lifecycleMtx : nullptr);
  if (!isInitialized() || _impl->ending) {
    log_e("getAdvertising: BLE not initialized");
    return BLEAdvertising();
  }
  if (!slot) {
    slot = std::make_shared<BLEAdvertising::Impl>();
    BLEAdvertising::Impl::s_instance = slot.get();
    _impl->storeHook(_impl->advGapHook, BLEAdvertising::Impl::handleGAP);
    _impl->storeHook(
      _impl->advBeginHook,
      +[]() {
        if (slot) {
          BLEAdvertising(slot).prepareBackendStart();
        }
      }
    );
    _impl->storeHook(
      _impl->advEndHook,
      +[]() {
        if (slot) {
          BLEAdvertising adv(slot);
          adv.beginBackendShutdown();
        }
      }
    );
  }
  return BLEAdvertising(slot);
}
#endif

#if BLE_GATT_SERVER_SUPPORTED
namespace {

void onBluedroidAdvRestartTimer(void *arg) {
  auto *server = static_cast<BLEServer::Impl *>(arg);
  if (!server) {
    return;
  }
  // Hold reAdvMtx across startAdvertising() so a concurrent stop() waits
  // for this in-flight restart to finish, then issues a native stop.
  BLELockGuard reAdv(server->reAdvMtx);
  const uint32_t armed = server->reAdvArmedEpoch.load(std::memory_order_acquire);
  if (server->reAdvEpoch.load(std::memory_order_acquire) != armed) {
    return;
  }
  bool restart = false;
  {
    BLELockGuard lock(server->mtx);
    restart = server->active && server->advertiseOnDisconnect;
  }
  if (server->reAdvEpoch.load(std::memory_order_acquire) != armed) {
    return;
  }
  if (restart && BLE.isInitialized()) {
#if BLE_VALIDATION_HOOKS
    if (BLEHooks.adv.holdReAdvStart.load(std::memory_order_acquire)) {
      BLEHooks.adv.reAdvStartEntered.store(true, std::memory_order_release);
      BLEValidationHooks::holdWhile(BLEHooks.adv.holdReAdvStart);
    }
#endif
    BLE.startAdvertising();
  }
}

void bluedroidServerPreEnd() {
  auto *srv = BLEServer::Impl::s_instance;
  if (!srv) {
    return;
  }
  if (srv->advRestartTimer) {
    esp_timer_stop(srv->advRestartTimer);
  }
  if (srv->indicationRetryTimer) {
    esp_timer_stop(srv->indicationRetryTimer);
  }
}

void bluedroidServerDeactivate() {
  auto *srv = BLEServer::Impl::s_instance;
  if (!srv) {
    return;
  }
  BLELockGuard lock(srv->mtx);
  srv->active = false;
}

void bluedroidServerPostEnd() {
  auto *srv = BLEServer::Impl::s_instance;
  if (!srv) {
    return;
  }
  srv->gattsIf = ESP_GATT_IF_NONE;
  srv->pendingHandle = nullptr;
  srv->prepWrites.clear();
  {
    BLELockGuard lock(srv->mtx);
    srv->pendingNotifies.clear();
#if BLE_SMP_SUPPORTED
    srv->smpConnStates.clear();
    srv->pendingRestoredSubscribes.clear();
#endif
  }
  srv->releaseGattTree();
}

}  // namespace

// A successful create isn't the end of the story here -- GATTS app registration
// with the stack is asynchronous, so an existing slot may still be waiting on
// its `gattsIf`. Every call re-checks that and retries registration (and drops
// the slot on repeated failure) instead of a strict once-and-done create.
BLEServer BLEClass::createServer() {
  static std::shared_ptr<BLEServer::Impl> slot;
  BLELockGuard lifecycle(_impl ? _impl->lifecycleMtx : nullptr);
  if (!isInitialized() || _impl->ending) {
    log_e("createServer: BLE not initialized");
    return BLEServer();
  }
  // Install dispatch before app registration: Bluedroid may deliver the
  // registration event as soon as esp_ble_gatts_app_register() succeeds.
  _impl->storeHook(_impl->serverGapHook, BLEServer::Impl::handleGAP);
#if BLE_SMP_SUPPORTED
  _impl->storeHook(_impl->serverPostSecurityGapHook, BLEServer::Impl::handlePostSecurityGAP);
#endif
  _impl->storeHook(_impl->serverGattsHook, BLEServer::Impl::handleGATTS);
  if (!slot) {
    auto fresh = std::make_shared<BLEServer::Impl>();
    esp_timer_create_args_t timerArgs = {};
    timerArgs.callback = onBluedroidAdvRestartTimer;
    timerArgs.arg = fresh.get();
    timerArgs.name = "ble_adv_restart";
    esp_err_t err = esp_timer_create(&timerArgs, &fresh->advRestartTimer);
    if (err != ESP_OK) {
      log_e("createServer: advertising timer: %s", esp_err_to_name(err));
      return BLEServer();
    }
    BLEServer::Impl::s_instance = fresh.get();
    if (!bluedroidRegisterGattsApp(fresh)) {
      BLEServer::Impl::s_instance = nullptr;
      return BLEServer();
    }
    slot = fresh;
  } else if (slot->gattsIf == ESP_GATT_IF_NONE) {
    if (!bluedroidRegisterGattsApp(slot)) {
      BLEServer::Impl::s_instance = slot.get();
      BLELockGuard lock(slot->mtx);
      slot->active = false;
      return BLEServer();
    }
  }
  {
    BLELockGuard lock(slot->mtx);
    slot->active = true;
  }
  _impl->storeHook(_impl->serverPreEndHook, bluedroidServerPreEnd);
  _impl->storeHook(_impl->serverDeactivateHook, bluedroidServerDeactivate);
  _impl->storeHook(_impl->serverPostEndHook, bluedroidServerPostEnd);
  return BLEServer(slot);
}
#endif

#if BLE_GATT_CLIENT_SUPPORTED
BLEClient BLEClass::createClient() {
  BLELockGuard lifecycle(_impl ? _impl->lifecycleMtx : nullptr);
  if (!isInitialized() || _impl->ending) {
    log_e("createClient: BLE not initialized");
    return BLEClient();
  }
  _impl->storeHook(_impl->clientGapHook, BLEClient::Impl::handleGAP);
  _impl->storeHook(_impl->clientGattcHook, BLEClient::Impl::handleGATTC);
  auto impl = std::make_shared<BLEClient::Impl>();
  if (!bluedroidRegisterClient(impl)) {
    return BLEClient();
  }
  return BLEClient(impl);
}
#endif

bool bluedroidFindPeerAddress(uint16_t connHandle, BTAddress &peerAddress) {
  if (connHandle == 0xFFFF) {
    return false;
  }

  bool haveClient = false;
  bool haveServer = false;
  BTAddress clientPeer;
  BTAddress serverPeer;

#if BLE_GATT_CLIENT_SUPPORTED
  // Central links: the client keeps the GATT connection id and the ACL handle.
  for (auto &client : BLEClient::Impl::snapshotClients()) {
    if (!client || !client->connected.load()) {
      continue;
    }
    if (client->connId.load() == connHandle || client->aclHandle.load() == connHandle) {
      clientPeer = client->peerAddress;
      haveClient = static_cast<bool>(clientPeer);
      break;
    }
  }
#endif
#if BLE_GATT_SERVER_SUPPORTED
  // Peripheral links: the server connection table is keyed by the handle the
  // public API reports (the GATT connection id on Bluedroid).
  auto *server = BLEServer::Impl::s_instance;
  if (server) {
    BLELockGuard lock(server->mtx);
    BLEConnInfo *info = server->connFind(connHandle);
    if (info) {
      serverPeer = info->getAddress();
      haveServer = static_cast<bool>(serverPeer);
    }
  }
#endif

  if (haveClient && haveServer && clientPeer != serverPeer) {
    // Native client/server connection ids share a numeric space on Bluedroid.
    // A collision between links to different peers must not resolve to the
    // wrong one; make the caller retry with a role-specific handle/address.
    log_w(
      "connection handle %u matches a client link (%s) and a server link (%s); refusing ambiguous lookup", (unsigned)connHandle, clientPeer.toString().c_str(),
      serverPeer.toString().c_str()
    );
    return false;
  }
  if (haveClient) {
    peerAddress = clientPeer;
    return true;
  }
  if (haveServer) {
    peerAddress = serverPeer;
    return true;
  }
  return false;
}

void bluedroidFindConnections(const BTAddress &peerAddress, std::vector<BLEConnInfo> &connections);

void bluedroidFindConnHandles(const BTAddress &peerAddress, std::vector<uint16_t> &handles) {
  std::vector<BLEConnInfo> connections;
  bluedroidFindConnections(peerAddress, connections);
  handles.clear();
  handles.reserve(connections.size());
  for (const auto &connection : connections) {
    handles.push_back(connection.getHandle());
  }
}

bool bluedroidFindConnHandle(const BTAddress &peerAddress, uint16_t &connHandle) {
  std::vector<uint16_t> handles;
  bluedroidFindConnHandles(peerAddress, handles);
  if (handles.empty()) {
    return false;
  }
  connHandle = handles.front();
  return true;
}

namespace {

void appendUniqueConnection(std::vector<BLEConnInfo> &connections, const BLEConnInfo &info) {
  if (!info) {
    return;
  }
  for (const auto &existing : connections) {
    if (existing.getAddress() == info.getAddress()) {
      return;  // One descriptor per ACL; keep the first (client) entry.
    }
  }
  BLEConnInfo copy = info;
  BLEConnInfoImpl::clearVolatile(copy);
  connections.push_back(copy);
}

}  // namespace

void bluedroidFindConnections(const BTAddress &peerAddress, std::vector<BLEConnInfo> &connections) {
  connections.clear();
  if (!peerAddress) {
    return;
  }

#if BLE_GATT_CLIENT_SUPPORTED
  for (auto &client : BLEClient::Impl::snapshotClients()) {
    if (!client || !client->connected.load() || client->peerAddress != peerAddress) {
      continue;
    }
    BLEClient handle = BLEClientImplCommon::makeHandle(client.get());
    appendUniqueConnection(connections, handle.getConnInfo());
  }
#endif
#if BLE_GATT_SERVER_SUPPORTED
  auto *server = BLEServer::Impl::s_instance;
  if (server) {
    BLELockGuard lock(server->mtx);
    for (auto &entry : server->connections) {
      const BLEConnInfo &info = entry.second;
      if (info.getAddress() == peerAddress || info.getIdAddress() == peerAddress) {
        appendUniqueConnection(connections, info);
      }
    }
  }
#endif
}

bool bluedroidFindConnInfo(const BTAddress &peerAddress, BLEConnInfo &info) {
  uint16_t connHandle = 0xFFFF;
  if (!bluedroidFindConnHandle(peerAddress, connHandle)) {
    return false;
  }
#if BLE_GATT_CLIENT_SUPPORTED
  for (auto &client : BLEClient::Impl::snapshotClients()) {
    if (client && client->connected.load() && client->connId.load() == connHandle) {
      BLEClient handle = BLEClientImplCommon::makeHandle(client.get());
      info = handle.getConnInfo();
      BLEConnInfoImpl::clearVolatile(info);
      return static_cast<bool>(info);
    }
  }
#endif
#if BLE_GATT_SERVER_SUPPORTED
  auto *server = BLEServer::Impl::s_instance;
  if (server) {
    BLELockGuard lock(server->mtx);
    BLEConnInfo *found = server->connFind(connHandle);
    if (found) {
      info = *found;
      BLEConnInfoImpl::clearVolatile(info);
      return true;
    }
  }
#endif
  return false;
}

uint16_t BLEClass::getConnHandle(const BTAddress &peerAddress) const {
  if (!isInitialized() || isEnding()) {
    return 0xFFFF;
  }
  uint16_t connHandle = 0xFFFF;
  return bluedroidFindConnHandle(peerAddress, connHandle) ? connHandle : 0xFFFF;
}

std::vector<uint16_t> BLEClass::getConnHandles(const BTAddress &peerAddress) const {
  std::vector<uint16_t> handles;
  if (isInitialized() && !isEnding()) {
    bluedroidFindConnHandles(peerAddress, handles);
  }
  return handles;
}

std::vector<BLEConnInfo> BLEClass::getConnections(const BTAddress &peerAddress) const {
  std::vector<BLEConnInfo> connections;
  if (isInitialized() && !isEnding()) {
    bluedroidFindConnections(peerAddress, connections);
  }
  return connections;
}

BLEConnInfo BLEClass::getConnInfo(const BTAddress &peerAddress) const {
  BLEConnInfo info;
  if (isInitialized() && !isEnding()) {
    (void)bluedroidFindConnInfo(peerAddress, info);
  }
  return info;
}

#if BLE_SMP_SUPPORTED
BLESecurity BLEClass::getSecurity() {
  static std::shared_ptr<BLESecurity::Impl> slot;
  BLELockGuard lifecycle(_impl ? _impl->lifecycleMtx : nullptr);
  if (!isInitialized() || _impl->ending) {
    log_e("getSecurity: BLE not initialized");
    return BLESecurity();
  }
  if (!slot) {
    slot = std::make_shared<BLESecurity::Impl>();
    BLESecurity::Impl::s_instance = slot.get();
    _impl->storeHook(_impl->securityGapHook, bluedroidSecurityHandleGAP);
    _impl->storeHook(
      _impl->securityBeginHook,
      +[]() {
        if (BLESecurity::Impl *sec = BLESecurity::Impl::instance()) {
          sec->resetSessionState();
          sec->applySecurityParams();
        }
      }
    );
    slot->applySecurityParams();
  }
  return BLESecurity(slot);
}
#endif

#endif /* BLE_BLUEDROID */
