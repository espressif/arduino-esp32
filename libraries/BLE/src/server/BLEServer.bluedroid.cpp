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
 * @file BLEServer.bluedroid.cpp
 * @brief BLE GATT server implementation for the Arduino BLE library using the
 *        ESP-IDF Bluedroid GATTS stack.
 */

#include "core/BLEGuards.h"
#include "core/BLEAddressUtil.h"
#include "core/BLEAudioHooks.h"
#if BLE_BLUEDROID

#if BLE_GATT_SERVER_SUPPORTED

#include "BLE.h"

#include "server/BLEServer.bluedroid.h"
#include "BLE.bluedroid.h"
#include "gatt/BLEGattAttributes.bluedroid.h"
#include "types/BLEUUID.bluedroid.h"
#include "core/BLESync.h"
#include "core/BLEImplHelpers.h"
#include "gatt/BLECharacteristicValidation.h"
#include "types/BLEConnInfoData.h"
#include "types/BLEConnInfo.bluedroid.h"
#include "core/BLEMutex.h"
#include "core/BLEBackend.h"
#include "esp32-hal-log.h"

#include <esp_gap_ble_api.h>
#include <esp_gatts_api.h>
#include <esp_bt_device.h>
#include <atomic>
#include <string.h>
#if BLE_SMP_SUPPORTED
#include "security/BLESecurity.bluedroid.h"
#include <cstdio>
#include <nvs.h>
#endif

#include "core/BLEValidationHooks.h"

// API contract is documented on the declarations in the public BLE*.h headers; the definitions below carry implementation notes only.

// --------------------------------------------------------------------------
// Prepared (long) write buffers -- per ATT bearer, keyed by conn_id
// --------------------------------------------------------------------------

std::vector<BLEServer::Impl::PrepWrite> &BLEServer::Impl::prepWritesFor(uint16_t connId) {
  for (auto &entry : prepWrites) {
    if (entry.first == connId) {
      return entry.second;
    }
  }
  prepWrites.emplace_back(connId, std::vector<PrepWrite>{});
  return prepWrites.back().second;
}

std::vector<BLEServer::Impl::PrepWrite> *BLEServer::Impl::findPrepWrites(uint16_t connId) {
  for (auto &entry : prepWrites) {
    if (entry.first == connId) {
      return &entry.second;
    }
  }
  return nullptr;
}

void BLEServer::Impl::erasePrepWrites(uint16_t connId) {
  for (auto it = prepWrites.begin(); it != prepWrites.end(); ++it) {
    if (it->first == connId) {
      prepWrites.erase(it);
      return;
    }
  }
}

void BLEServer::Impl::scheduleBusyRetry() {
  BLELockGuard lock(mtx);
  if (!active) {
    return;
  }
  if (!indicationRetryTimer) {
    esp_timer_create_args_t retryArgs = {};
    retryArgs.callback = [](void *arg) {
      auto *s = static_cast<BLEServer::Impl *>(arg);
      s->retryIndications();
    };
    retryArgs.arg = this;
    retryArgs.name = "ble_ind_retry";
    if (esp_timer_create(&retryArgs, &indicationRetryTimer) != ESP_OK) {
      log_e("Server: failed to create indication retry timer");
      return;
    }
  }
  esp_timer_stop(indicationRetryTimer);
  esp_timer_start_once(indicationRetryTimer, 20000);
}

// --------------------------------------------------------------------------
// Helpers
// --------------------------------------------------------------------------

namespace {

// Pure mapping from user-declared permissions to Bluedroid's esp_gatt_perm_t;
// read @ref toEspGattPermissions documentation for the authorize-bit behavior.

/**
 * @brief Maps @ref BLEPermission to Bluedroid @c esp_gatt_perm_t for GATT registration.
 * @param perm Declared attribute permissions.
 * @return Bluedroid permission bitfield for @c esp_ble_gatts_add_char and descriptors.
 * @note Unlike NimBLE, there are no separate read/write authorize perm bits; authorized
 *       access is implemented in software in @ref BLEServer::Impl::handleGATTS.
 */
esp_gatt_perm_t toEspGattPermissions(BLEPermission perm) {
  esp_gatt_perm_t result = 0;
  if (perm & BLEPermission::ReadOpen) {
    result |= ESP_GATT_PERM_READ;
  }
  if (perm & BLEPermission::ReadEncrypted) {
    result |= ESP_GATT_PERM_READ_ENCRYPTED;
  }
  if (perm & BLEPermission::ReadAuthenticated) {
    result |= ESP_GATT_PERM_READ_ENC_MITM;
  }
  if (perm & BLEPermission::ReadAuthorized) {
    result |= ESP_GATT_PERM_READ;
  }
  if (perm & BLEPermission::WriteOpen) {
    result |= ESP_GATT_PERM_WRITE;
  }
  if (perm & BLEPermission::WriteEncrypted) {
    result |= ESP_GATT_PERM_WRITE_ENCRYPTED;
  }
  if (perm & BLEPermission::WriteAuthenticated) {
    result |= ESP_GATT_PERM_WRITE_ENC_MITM;
  }
  if (perm & BLEPermission::WriteAuthorized) {
    result |= ESP_GATT_PERM_WRITE;
  }
  return result;
}

// Fail-closed property mapping: see @ref toEspGattProperties.

/**
 * @brief Maps @ref BLEProperty and @ref BLEPermission to Bluedroid characteristic properties.
 * @param props Requested GATT property bits to advertise.
 * @param perms Attribute permissions; read/write GATT property bits are gated on these.
 * @return @c esp_gatt_char_prop_t for @c esp_ble_gatts_add_char.
 */
esp_gatt_char_prop_t toEspGattProperties(BLEProperty props, BLEPermission perms) {
  const bool anyReadPerm = (perms & BLEPermission::ReadOpen) || (perms & BLEPermission::ReadEncrypted) || (perms & BLEPermission::ReadAuthenticated)
                           || (perms & BLEPermission::ReadAuthorized);
  const bool anyWritePerm = (perms & BLEPermission::WriteOpen) || (perms & BLEPermission::WriteEncrypted) || (perms & BLEPermission::WriteAuthenticated)
                            || (perms & BLEPermission::WriteAuthorized);

  esp_gatt_char_prop_t r = 0;
  if (props & BLEProperty::Broadcast) {
    r |= ESP_GATT_CHAR_PROP_BIT_BROADCAST;
  }
  if ((props & BLEProperty::Read) && anyReadPerm) {
    r |= ESP_GATT_CHAR_PROP_BIT_READ;
  }
  if ((props & BLEProperty::WriteNR) && anyWritePerm) {
    r |= ESP_GATT_CHAR_PROP_BIT_WRITE_NR;
  }
  if ((props & BLEProperty::Write) && anyWritePerm) {
    r |= ESP_GATT_CHAR_PROP_BIT_WRITE;
  }
  if (props & BLEProperty::Notify) {
    r |= ESP_GATT_CHAR_PROP_BIT_NOTIFY;
  }
  if (props & BLEProperty::Indicate) {
    r |= ESP_GATT_CHAR_PROP_BIT_INDICATE;
  }
  if ((props & BLEProperty::SignedWrite) && anyWritePerm) {
    r |= ESP_GATT_CHAR_PROP_BIT_AUTH;
  }
  if (props & BLEProperty::ExtendedProps) {
    r |= ESP_GATT_CHAR_PROP_BIT_EXT_PROP;
  }
  return r;
}

constexpr uint16_t CCCD_UUID16 = BLE_DSC_UUID16_CCCD;

#if BLE_SMP_SUPPORTED
// --------------------------------------------------------------------------
// Bonded CCCD persistence in NVS (BT Core Spec v5.x, Vol 3, Part G, §3.3.3.3)
//
// Bluedroid persists SMP bonding keys in NVS ("bt_config.conf"), unlike NimBLE
// it has no host-stack store for GATTS Client Characteristic Configuration
// descriptors (0x2902). Persist non-zero CCCD subscriptions per bonded peer in
// namespace "ble_cccd" and restore them when a bonded peer re-encrypts with an
// existing LTK, matching NimBLE's ble_gatts_bonding_established /
// ble_gatts_bonding_restored semantics.
// --------------------------------------------------------------------------

constexpr const char *kCccdNvsNamespace = "ble_cccd";
constexpr size_t kMaxPersistedCccdsPerPeer = 128;

struct PersistedCccdEntry {
  uint16_t attrHandle;
  uint16_t subVal;
};
static_assert(sizeof(PersistedCccdEntry) == 4, "PersistedCccdEntry must be 4 bytes");

struct NvsKeyBuf {
  char key[16];
};

SemaphoreHandle_t cccdNvsMutex() {
  static StaticSemaphore_t storage;
  static SemaphoreHandle_t mtx = xSemaphoreCreateMutexStatic(&storage);
  return mtx;
}

bool isZeroBdAddr(const esp_bd_addr_t bda) {
  for (size_t i = 0; i < sizeof(esp_bd_addr_t); ++i) {
    if (bda[i] != 0) {
      return false;
    }
  }
  return true;
}

void formatBdAddrKey(const esp_bd_addr_t bda, char outKey[13]) {
  snprintf(outKey, 13, "%02x%02x%02x%02x%02x%02x", bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
}

bool resolveCanonicalPeerUnlocked(const esp_bd_addr_t bda, esp_bd_addr_t outCanonical) {
  return BLESecurityInternal::resolveBondedPeer(bda, outCanonical);
}

BLEServer::Impl::SmpConnState *findSmpConnStateLocked(BLEServer::Impl *impl, uint16_t connId) {
  if (!impl) {
    return nullptr;
  }
  for (auto &st : impl->smpConnStates) {
    if (st.connId == connId) {
      return &st;
    }
  }
  return nullptr;
}

void resetSmpConnStateLocked(BLEServer::Impl *impl, uint16_t connId, const esp_bd_addr_t otaBda) {
  if (!impl) {
    return;
  }
  BLEServer::Impl::SmpConnState *target = findSmpConnStateLocked(impl, connId);
  if (!target) {
    impl->smpConnStates.push_back({});
    target = &impl->smpConnStates.back();
  }
  target->connId = connId;
  memcpy(target->otaBda, otaBda, sizeof(esp_bd_addr_t));
  memset(target->idBda, 0, sizeof(esp_bd_addr_t));
  target->hasIdBda = false;
  target->keyExchanged = false;
}

void eraseSmpConnStateLocked(BLEServer::Impl *impl, uint16_t connId) {
  if (!impl) {
    return;
  }
  for (auto it = impl->smpConnStates.begin(); it != impl->smpConnStates.end(); ++it) {
    if (it->connId == connId) {
      impl->smpConnStates.erase(it);
      return;
    }
  }
}

bool smpConnStateMatchesLocked(
  const BLEServer::Impl::SmpConnState &st, const BLEConnInfo *connInfo, const esp_bd_addr_t evtBda, const esp_bd_addr_t canonicalBda
) {
  if (memcmp(st.otaBda, evtBda, sizeof(esp_bd_addr_t)) == 0) {
    return true;
  }
  if (!isZeroBdAddr(canonicalBda) && memcmp(st.otaBda, canonicalBda, sizeof(esp_bd_addr_t)) == 0) {
    return true;
  }
  if (st.hasIdBda) {
    if (memcmp(st.idBda, evtBda, sizeof(esp_bd_addr_t)) == 0) {
      return true;
    }
    if (!isZeroBdAddr(canonicalBda) && memcmp(st.idBda, canonicalBda, sizeof(esp_bd_addr_t)) == 0) {
      return true;
    }
  }
  if (connInfo) {
    if (connInfo->getAddress().equalsEspBdAddr(evtBda)) {
      return true;
    }
    if (!isZeroBdAddr(canonicalBda) && connInfo->getAddress().equalsEspBdAddr(canonicalBda)) {
      return true;
    }
  }
  return false;
}

std::vector<PersistedCccdEntry> snapshotConnSubscriptionsLocked(BLEServer::Impl *impl, uint16_t connId) {
  std::vector<PersistedCccdEntry> entries;
  if (!impl) {
    return entries;
  }
  for (const auto &svc : impl->services) {
    for (const auto &chr : svc->characteristics) {
      if (chr->handle == 0) {
        continue;
      }
      for (const auto &kv : chr->subscribers) {
        if (kv.first == connId) {
          uint16_t mask = static_cast<uint16_t>(kv.second & (BLE_CCCD_NOTIFY | BLE_CCCD_INDICATE));
          if (mask != 0 && entries.size() < kMaxPersistedCccdsPerPeer) {
            entries.push_back({chr->handle, mask});
          }
          break;
        }
      }
    }
  }
  return entries;
}

void saveBondedCccds(const esp_bd_addr_t peerOrConnBda, const std::vector<PersistedCccdEntry> &entries) {
  BLELockGuard nvsLock(cccdNvsMutex());
  esp_bd_addr_t canonicalBda = {};
  resolveCanonicalPeerUnlocked(peerOrConnBda, canonicalBda);
  char key[13];
  char rawKey[13];
  formatBdAddrKey(canonicalBda, key);
  formatBdAddrKey(peerOrConnBda, rawKey);
  const bool hasAlias = (memcmp(canonicalBda, peerOrConnBda, sizeof(esp_bd_addr_t)) != 0);

  if (entries.empty()) {
    nvs_handle_t roHandle = 0;
    esp_err_t err = nvs_open(kCccdNvsNamespace, NVS_READONLY, &roHandle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
      return;
    }
    if (err != ESP_OK) {
      log_w("Server: nvs_open(%s, RO) failed: %s", kCccdNvsNamespace, esp_err_to_name(err));
      return;
    }
    size_t dummyLen = 0;
    const bool keyExists = (nvs_get_blob(roHandle, key, nullptr, &dummyLen) == ESP_OK);
    const bool rawExists = hasAlias && (nvs_get_blob(roHandle, rawKey, nullptr, &dummyLen) == ESP_OK);
    nvs_close(roHandle);
    if (!keyExists && !rawExists) {
      return;
    }

    nvs_handle_t rwHandle = 0;
    err = nvs_open(kCccdNvsNamespace, NVS_READWRITE, &rwHandle);
    if (err != ESP_OK) {
      log_w("Server: nvs_open(%s, RW) failed: %s", kCccdNvsNamespace, esp_err_to_name(err));
      return;
    }
    bool dirty = false;
    if (keyExists && nvs_erase_key(rwHandle, key) == ESP_OK) {
      dirty = true;
    }
    if (rawExists && nvs_erase_key(rwHandle, rawKey) == ESP_OK) {
      dirty = true;
    }
    if (dirty) {
      (void)nvs_commit(rwHandle);
    }
    nvs_close(rwHandle);
    return;
  }

  const size_t desiredBytes = entries.size() * sizeof(PersistedCccdEntry);
  nvs_handle_t rwHandle = 0;
  esp_err_t err = nvs_open(kCccdNvsNamespace, NVS_READWRITE, &rwHandle);
  if (err != ESP_OK) {
    log_w("Server: nvs_open(%s, RW) failed: %s", kCccdNvsNamespace, esp_err_to_name(err));
    return;
  }

  bool same = false;
  size_t existingBytes = 0;
  if (nvs_get_blob(rwHandle, key, nullptr, &existingBytes) == ESP_OK && existingBytes == desiredBytes) {
    std::vector<uint8_t> existing(existingBytes);
    if (nvs_get_blob(rwHandle, key, existing.data(), &existingBytes) == ESP_OK && memcmp(existing.data(), entries.data(), desiredBytes) == 0) {
      same = true;
    }
  }

  bool dirty = false;
  if (!same) {
    err = nvs_set_blob(rwHandle, key, entries.data(), desiredBytes);
    if (err != ESP_OK) {
      log_w("Server: nvs_set_blob(%s) failed: %s", key, esp_err_to_name(err));
    } else {
      dirty = true;
    }
  }
  if (hasAlias && nvs_erase_key(rwHandle, rawKey) == ESP_OK) {
    dirty = true;
  }
  if (dirty) {
    (void)nvs_commit(rwHandle);
  }
  nvs_close(rwHandle);
}

void loadBondedCccds(const esp_bd_addr_t peerOrConnBda, std::vector<PersistedCccdEntry> &outEntries) {
  outEntries.clear();
  BLELockGuard nvsLock(cccdNvsMutex());
  esp_bd_addr_t canonicalBda = {};
  resolveCanonicalPeerUnlocked(peerOrConnBda, canonicalBda);
  char key[13];
  char rawKey[13];
  formatBdAddrKey(canonicalBda, key);
  formatBdAddrKey(peerOrConnBda, rawKey);
  const bool hasAlias = (memcmp(canonicalBda, peerOrConnBda, sizeof(esp_bd_addr_t)) != 0);

  nvs_handle_t roHandle = 0;
  esp_err_t err = nvs_open(kCccdNvsNamespace, NVS_READONLY, &roHandle);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    return;
  }
  if (err != ESP_OK) {
    log_w("Server: nvs_open(%s, RO) failed: %s", kCccdNvsNamespace, esp_err_to_name(err));
    return;
  }

  const char *selectedKey = key;
  size_t blobBytes = 0;
  err = nvs_get_blob(roHandle, selectedKey, nullptr, &blobBytes);
  if (err == ESP_ERR_NVS_NOT_FOUND && hasAlias) {
    selectedKey = rawKey;
    err = nvs_get_blob(roHandle, selectedKey, nullptr, &blobBytes);
  }
  if (err == ESP_OK && blobBytes > 0 && (blobBytes % sizeof(PersistedCccdEntry)) == 0
      && (blobBytes / sizeof(PersistedCccdEntry)) <= kMaxPersistedCccdsPerPeer) {
    outEntries.resize(blobBytes / sizeof(PersistedCccdEntry));
    if (nvs_get_blob(roHandle, selectedKey, outEntries.data(), &blobBytes) != ESP_OK) {
      outEntries.clear();
    }
  }
  nvs_close(roHandle);
}
#endif /* BLE_SMP_SUPPORTED */

}  // namespace

#if BLE_SMP_SUPPORTED
namespace BLEServerInternal {

void resolveBondedCccdPeer(const esp_bd_addr_t bda, esp_bd_addr_t outCanonical) {
  BLELockGuard nvsLock(cccdNvsMutex());
  resolveCanonicalPeerUnlocked(bda, outCanonical);
}

void eraseBondedCccdsForPeer(const esp_bd_addr_t bda, const esp_bd_addr_t canonicalBda) {
  BLELockGuard nvsLock(cccdNvsMutex());
  nvs_handle_t roHandle = 0;
  if (nvs_open(kCccdNvsNamespace, NVS_READONLY, &roHandle) != ESP_OK) {
    return;
  }
  char keyA[13];
  char keyB[13];
  formatBdAddrKey(canonicalBda, keyA);
  formatBdAddrKey(bda, keyB);
  const bool hasSecond = (memcmp(canonicalBda, bda, sizeof(esp_bd_addr_t)) != 0);
  size_t dummyLen = 0;
  const bool existsA = (nvs_get_blob(roHandle, keyA, nullptr, &dummyLen) == ESP_OK);
  const bool existsB = hasSecond && (nvs_get_blob(roHandle, keyB, nullptr, &dummyLen) == ESP_OK);
  nvs_close(roHandle);
  if (!existsA && !existsB) {
    return;
  }

  nvs_handle_t rwHandle = 0;
  if (nvs_open(kCccdNvsNamespace, NVS_READWRITE, &rwHandle) != ESP_OK) {
    return;
  }
  bool dirty = false;
  if (existsA && nvs_erase_key(rwHandle, keyA) == ESP_OK) {
    dirty = true;
  }
  if (existsB && nvs_erase_key(rwHandle, keyB) == ESP_OK) {
    dirty = true;
  }
  if (dirty) {
    (void)nvs_commit(rwHandle);
  }
  nvs_close(rwHandle);
}

void clearAllBondedCccds() {
  BLELockGuard nvsLock(cccdNvsMutex());
  nvs_handle_t roHandle = 0;
  if (nvs_open(kCccdNvsNamespace, NVS_READONLY, &roHandle) != ESP_OK) {
    return;
  }
  nvs_close(roHandle);

  nvs_handle_t rwHandle = 0;
  if (nvs_open(kCccdNvsNamespace, NVS_READWRITE, &rwHandle) != ESP_OK) {
    return;
  }
  if (nvs_erase_all(rwHandle) == ESP_OK) {
    (void)nvs_commit(rwHandle);
  }
  nvs_close(rwHandle);
}

void pruneOrphanedBondedCccds() {
  BLELockGuard nvsLock(cccdNvsMutex());
  nvs_handle_t roHandle = 0;
  if (nvs_open(kCccdNvsNamespace, NVS_READONLY, &roHandle) != ESP_OK) {
    return;
  }

  std::vector<NvsKeyBuf> validKeys;
  int num = esp_ble_get_bond_device_num();
#if BLE_VALIDATION_HOOKS
  if (BLEValidationHooks::consumeFailure(BLEHooks.security.bondNumQueryFailures)) {
    num = -1;
  }
#endif
  if (num < 0) {
    nvs_close(roHandle);
    return;
  }
  if (num > 0) {
    std::vector<esp_ble_bond_dev_t> devList(num);
    esp_err_t listErr = ESP_OK;
#if BLE_VALIDATION_HOOKS
    if (BLEValidationHooks::consumeFailure(BLEHooks.security.bondListQueryFailures)) {
      listErr = ESP_FAIL;
    } else
#endif
    {
      listErr = esp_ble_get_bond_device_list(&num, devList.data());
    }
    if (listErr != ESP_OK) {
      nvs_close(roHandle);
      return;
    }
    validKeys.reserve(static_cast<size_t>(num) * 2);
    for (int i = 0; i < num; ++i) {
      const auto &dev = devList[i];
      NvsKeyBuf kb = {};
      formatBdAddrKey(dev.bd_addr, kb.key);
      validKeys.push_back(kb);
      if ((dev.bond_key.key_mask & ESP_BLE_ID_KEY_MASK) && !isZeroBdAddr(dev.bond_key.pid_key.static_addr)) {
        NvsKeyBuf pidKb = {};
        formatBdAddrKey(dev.bond_key.pid_key.static_addr, pidKb.key);
        validKeys.push_back(pidKb);
      }
    }
  }

  std::vector<NvsKeyBuf> staleKeys;
  nvs_iterator_t it = nullptr;
  esp_err_t iterErr = nvs_entry_find_in_handle(roHandle, NVS_TYPE_BLOB, &it);
  while (iterErr == ESP_OK && it != nullptr) {
    nvs_entry_info_t info = {};
    if (nvs_entry_info(it, &info) == ESP_OK) {
      bool valid = false;
      for (const auto &vk : validKeys) {
        if (strncmp(info.key, vk.key, sizeof(vk.key)) == 0) {
          valid = true;
          break;
        }
      }
      if (!valid) {
        NvsKeyBuf stale = {};
        strncpy(stale.key, info.key, sizeof(stale.key) - 1);
        staleKeys.push_back(stale);
      }
    }
    iterErr = nvs_entry_next(&it);
  }
  if (it != nullptr) {
    nvs_release_iterator(it);
  }
  nvs_close(roHandle);

  if (staleKeys.empty()) {
    return;
  }
  nvs_handle_t rwHandle = 0;
  if (nvs_open(kCccdNvsNamespace, NVS_READWRITE, &rwHandle) != ESP_OK) {
    return;
  }
  bool dirty = false;
  for (const auto &stale : staleKeys) {
    if (nvs_erase_key(rwHandle, stale.key) == ESP_OK) {
      dirty = true;
    }
  }
  if (dirty) {
    (void)nvs_commit(rwHandle);
  }
  nvs_close(rwHandle);
}

}  // namespace BLEServerInternal
#endif /* BLE_SMP_SUPPORTED */

// --------------------------------------------------------------------------
// Static instance & makeHandle
// --------------------------------------------------------------------------

BLEServer::Impl *BLEServer::Impl::s_instance = nullptr;

SemaphoreHandle_t bluedroidReAdvertiseMutex() {
  auto *srv = BLEServer::Impl::s_instance;
  return srv ? srv->reAdvMtx : nullptr;
}

void bluedroidInvalidatePendingReAdvertise() {
  auto *srv = BLEServer::Impl::s_instance;
  if (!srv) {
    return;
  }
  srv->reAdvEpoch.fetch_add(1, std::memory_order_acq_rel);
  if (srv->advRestartTimer) {
    esp_timer_stop(srv->advRestartTimer);
  }
}

void bluedroidCancelPendingReAdvertise() {
  BLELockGuard reAdv(bluedroidReAdvertiseMutex());
  bluedroidInvalidatePendingReAdvertise();
}

// --------------------------------------------------------------------------
// Callback dispatch (snapshot under lock, invoke outside)
// --------------------------------------------------------------------------

namespace {

/**
 * @brief Finds a characteristic by its GATTS attribute handle.
 * @param impl Server state containing the service tree.
 * @param handle Attribute handle from the stack.
 * @return Pointer to the characteristic @c Impl, or null if not found.
 */
BLECharacteristic::Impl *findCharByHandle(BLEServer::Impl *impl, uint16_t handle) {
  BLELockGuard lock(impl->mtx);
  for (auto &svc : impl->services) {
    for (auto &chr : svc->characteristics) {
      if (chr->handle == handle) {
        return chr.get();
      }
    }
  }
  return nullptr;
}

/**
 * @brief Finds a descriptor by its GATTS attribute handle.
 * @param impl Server state containing the service tree.
 * @param handle Attribute handle from the stack.
 * @return Pointer to the descriptor @c Impl, or null if not found.
 */
BLEDescriptor::Impl *findDescByHandle(BLEServer::Impl *impl, uint16_t handle) {
  BLELockGuard lock(impl->mtx);
  for (auto &svc : impl->services) {
    for (auto &chr : svc->characteristics) {
      BLELockGuard chrLock(chr->mtx);
      for (auto &desc : chr->descriptors) {
        if (desc->handle == handle) {
          return desc.get();
        }
      }
    }
  }
  return nullptr;
}

// A few connection intervals: long enough for the indication holding the slot to be confirmed.
/**
 * @brief ATT_MTU of a connection, or the LE default when it is unknown.
 */
uint16_t connMtu(BLEServer::Impl *impl, uint16_t connId) {
  BLELockGuard lock(impl->mtx);
  const BLEConnInfo *info = impl->connFind(connId);
  return info ? info->getMTU() : 23;
}

/**
 * @brief Answers a read of an attribute value at @p offset.
 * @param impl      Server state owning the per-connection long-read snapshot.
 * @param mtx       The attribute's mtx, guarding @p value.
 * @param value     The attribute's current value.
 * @note A Read Blob past the end of the value gets Invalid Offset (Core Vol 3 Part F §3.4.4.5).
 */
void sendReadResponse(
  BLEServer::Impl *impl, esp_gatt_if_t gattsIf, uint16_t connId, uint32_t transId, uint16_t handle, uint16_t offset, uint16_t mtu, SemaphoreHandle_t mtx,
  const std::vector<uint8_t> &value
) {
  esp_gatt_rsp_t rsp = {};
  rsp.attr_value.handle = handle;
  rsp.attr_value.offset = offset;
  esp_gatt_status_t status = ESP_GATT_OK;
  // Single lock order: snapshot the value under the attribute mtx alone,
  // release it, then take the server mtx for the long-read snapshot table.
  std::vector<uint8_t> snapshot;
  {
    BLELockGuard lock(mtx);
    snapshot = value;
  }
  {
    BLELockGuard serverLock(impl->mtx);
    const std::vector<uint8_t> &src = impl->selectLongRead(connId, handle, offset, mtu, snapshot);
    if (offset > src.size()) {
      status = ESP_GATT_INVALID_OFFSET;
    } else {
      size_t sendLen = src.size() - offset;
      if (sendLen > ESP_GATT_MAX_ATTR_LEN) {
        sendLen = ESP_GATT_MAX_ATTR_LEN;
      }
      rsp.attr_value.len = sendLen;
      if (sendLen > 0) {
        memcpy(rsp.attr_value.value, src.data() + offset, sendLen);
      }
    }
    impl->finishLongRead(connId, handle, offset, mtu);
  }
  if (esp_ble_gatts_send_response(gattsIf, connId, transId, status, (status == ESP_GATT_OK) ? &rsp : nullptr) != ESP_OK) {
    log_e("esp_ble_gatts_send_response failed");
  }
}

/**
 * @brief Finds the characteristic that owns a descriptor with the given handle.
 * @param impl Server state containing the service tree.
 * @param descHandle Attribute handle of the descriptor.
 * @return Parent characteristic @c Impl, or null if not found.
 */
BLECharacteristic::Impl *findCharForDesc(BLEServer::Impl *impl, uint16_t descHandle) {
  for (auto &svc : impl->services) {
    for (auto &chr : svc->characteristics) {
      for (auto &desc : chr->descriptors) {
        if (desc->handle == descHandle) {
          return chr.get();
        }
      }
    }
  }
  return nullptr;
}

BLEConnInfo getConnInfoCopy(BLEServer::Impl *impl, uint16_t connId) {
  BLEConnInfo connInfo;
  BLELockGuard lock(impl->mtx);
  if (BLEConnInfo *ci = impl->connFind(connId)) {
    connInfo = *ci;
  }
  return connInfo;
}

bool checkAuthorized(BLEServer::Impl *impl, uint16_t connId, uint16_t handle, BLEPermission perms, BLEPermission reqPerm, bool isRead) {
  if (!(perms & reqPerm)) {
    return true;
  }
  auto *sec = BLESecurity::Impl::instance();
  if (!sec) {
    log_w("BLESecurity: attribute 0x%04x requires authorization but no handler is installed — denying %s", handle, isRead ? "read" : "write");
    return false;
  }
  return sec->notifyAuthorization(getConnInfoCopy(impl, connId), handle, isRead);
}

// Registration iterates snapshots, never the live vectors: characteristics are
// appended under the server mtx and descriptors under each chr->mtx, while
// native registration calls block waiting for stack events.
std::vector<std::shared_ptr<BLECharacteristic::Impl>> snapshotCharacteristics(BLEServer::Impl &server, BLEService::Impl &svc) {
  BLELockGuard lock(server.mtx);
  return svc.characteristics;
}

std::vector<std::shared_ptr<BLEDescriptor::Impl>> snapshotDescriptors(BLECharacteristic::Impl &chr) {
  BLELockGuard lock(chr.mtx);
  return chr.descriptors;
}

std::vector<std::shared_ptr<BLEService::Impl>> snapshotIncludedServices(BLEServer::Impl &server, BLEService::Impl &svc) {
  BLELockGuard lock(server.mtx);
  return svc.includedServices;
}

bool serviceHasUnregisteredAttributes(BLEServer::Impl &server, BLEService::Impl &svc) {
  for (auto &chr : snapshotCharacteristics(server, svc)) {
    if (chr->handle == 0) {
      return true;
    }
    for (auto &desc : snapshotDescriptors(*chr)) {
      if (desc->handle == 0) {
        return true;
      }
    }
  }
  return false;
}

}  // namespace

// --------------------------------------------------------------------------
// BLEServer public API -- Bluedroid backend
// --------------------------------------------------------------------------

// Bluedroid registers incrementally (create_service, add_char, add_char_descr, start_service
// per service), unlike NimBLE's full ble_gatts_reset and bulk re-register.
BTStatus BLEServer::start() {
  BLE_CHECK_IMPL(BTStatus::InvalidState);

  std::vector<std::shared_ptr<BLEService::Impl>> services;
  {
    BLELockGuard lock(impl.mtx);
    if (!impl.active || impl.gattsIf == ESP_GATT_IF_NONE) {
      return BTStatus::InvalidState;
    }
    if (impl.started) {
      bool hasNew = false;
      for (auto &s : impl.services) {
        if (!s->started) {
          hasNew = true;
          break;
        }
        // A characteristic (or descriptor) with handle 0 added to an
        // already-started service is new too; NimBLE rebuilds for this case,
        // so Bluedroid must not silently ignore it (handled below by
        // stop / add / start of that one service).
        for (auto &c : s->characteristics) {
          if (c->handle == 0) {
            hasNew = true;
            break;
          }
          BLELockGuard chrLock(c->mtx);
          for (auto &d : c->descriptors) {
            if (d->handle == 0) {
              hasNew = true;
              break;
            }
          }
          if (hasNew) {
            break;
          }
        }
        if (hasNew) {
          break;
        }
      }
      if (!hasNew) {
        return BTStatus::OK;
      }
      // Same freeze as NimBLE (which returns InvalidState from its rebuild):
      // roles that register services must be created before audio.begin().
      // Bluedroid could register natively, but the observable contract is
      // one table state on both backends. Without the audio engine compiled
      // in there is nothing to freeze, so the check compiles out.
#if BLE_AUDIO_SUPPORTED
      if (bleAudioGattFrozen && bleAudioGattFrozen()) {
        log_w("Server: services cannot be staged after audio.begin(); end/begin the audio engine first");
        return BTStatus::InvalidState;
      }
#endif
      log_d("Server: registering new service(s)");
    } else {
      // A first start after audio.begin() stages classic services into a
      // committed table, exactly like the restart path above.
#if BLE_AUDIO_SUPPORTED
      if (!impl.services.empty() && bleAudioGattFrozen && bleAudioGattFrozen()) {
        log_w("Server: services cannot be staged after audio.begin(); end/begin the audio engine first");
        return BTStatus::InvalidState;
      }
#endif
      log_d("Server: starting with %u service(s)", (unsigned)impl.services.size());
    }
    services = impl.services;
  }

  // First pass: validate all unstarted services (and unregistered
  // characteristics on started ones), then create the unstarted services so
  // every service obtains a GATT handle before Included Service declarations
  // are added.
  for (auto &svc : services) {
    bool svcStarted;
    {
      BLELockGuard lock(impl.mtx);
      svcStarted = svc->started;
    }
    if (svcStarted && !serviceHasUnregisteredAttributes(impl, *svc)) {
      continue;
    }
    if (!svcStarted && svc->handle != 0) {
      continue;
    }

    // Auto-create CCCD descriptors before validation and handle counting.
    for (auto &chr : snapshotCharacteristics(impl, *svc)) {
      if (svcStarted && chr->handle != 0) {
        continue;  // Already registered; its CCCD already exists.
      }
      if ((chr->properties & BLEProperty::Notify) || (chr->properties & BLEProperty::Indicate)) {
        bool hasCCCD = false;
        for (auto &d : snapshotDescriptors(*chr)) {
          if (d->uuid == BLEUUID(CCCD_UUID16)) {
            hasCCCD = true;
            break;
          }
        }
        if (!hasCCCD) {
          auto cccd = std::make_shared<BLEDescriptor::Impl>();
          cccd->uuid = BLEUUID(CCCD_UUID16);
          cccd->chr = chr.get();
          cccd->chrOwner = chr;
          cccd->permissions = BLEPermission::ReadWriteOpen;
          cccd->value.resize(2, 0);
          BLELockGuard lock(chr->mtx);
          if (!chr->service) {
            continue;
          }
          bool stillMissing = true;
          for (auto &d : chr->descriptors) {
            if (d->uuid == BLEUUID(CCCD_UUID16)) {
              stillMissing = false;
              break;
            }
          }
          if (stillMissing) {
            chr->descriptors.push_back(cccd);
          }
        }
      }
      if (!BLEGattInternal::validateCharForRegistration(*chr, /*stackIsNimble=*/false)) {
        log_e("Server: characteristic %s rejected by validation", chr->uuid.toString().c_str());
        return BTStatus::InvalidState;
      }
    }
  }

  for (auto &svc : services) {
    if (svc->started || svc->handle != 0) {
      continue;
    }

    // 1 (service) + 1 per include + 2 per char + 1 per descriptor.
    uint32_t needed = 1 + static_cast<uint32_t>(snapshotIncludedServices(impl, *svc).size());
    for (const auto &chr : snapshotCharacteristics(impl, *svc)) {
      needed += 2 + snapshotDescriptors(*chr).size();
    }
    if (svc->numHandles < needed) {
      svc->numHandles = needed;
    }

    log_d("Server: creating service %s", svc->uuid.toString().c_str());
    esp_gatt_srvc_id_t srvc_id = {};
    srvc_id.is_primary = true;
    srvc_id.id.inst_id = svc->instId;
    bluedroidUuidFromPublic(svc->uuid, srvc_id.id.uuid);

    impl.pendingHandle = &svc->handle;
    impl.createSync.take();
    esp_err_t err = esp_ble_gatts_create_service(impl.gattsIf, &srvc_id, svc->numHandles);
    if (err != ESP_OK) {
      log_e("esp_ble_gatts_create_service: %s", esp_err_to_name(err));
      impl.pendingHandle = nullptr;
      return BTStatus::Fail;
    }
    BTStatus st = impl.createSync.wait(5000);
    impl.pendingHandle = nullptr;
    if (st != BTStatus::OK) {
      log_e("Create service failed/timeout");
      return st;
    }
  }

  // Second pass: add included services, characteristics, descriptors, and start.
  for (auto &svc : services) {
    bool wasStarted = false;
    {
      BLELockGuard lock(impl.mtx);
      wasStarted = svc->started;
    }
    if (wasStarted && !serviceHasUnregisteredAttributes(impl, *svc)) {
      continue;
    }
    if (wasStarted) {
      // Bluedroid cannot add a characteristic to a started service. Stop the
      // service, add only the unregistered characteristics/descriptors
      // through the same incremental flow used at first registration, then
      // start it again. (If the service was created without spare attribute
      // handles the stack rejects the add and the createSync wait below
      // surfaces that as Fail instead of a silent no-op.)
      log_i("Server: service %s re-registering added characteristic(s) (stop/add/start)", svc->uuid.toString().c_str());
      impl.createSync.take();
      esp_err_t stopErr = esp_ble_gatts_stop_service(svc->handle);
      if (stopErr != ESP_OK) {
        log_e("esp_ble_gatts_stop_service: %s", esp_err_to_name(stopErr));
        return BTStatus::Fail;
      }
      BTStatus stopSt = impl.createSync.wait(5000);
      if (stopSt != BTStatus::OK) {
        log_e("Stop service for re-registration failed/timeout");
        return stopSt;
      }
      BLELockGuard lock(impl.mtx);
      svc->started = false;
    }

    // 1. Add Included Service declarations (GATT §3.2). Already declared on a
    // service being re-registered after a stop; do not declare them twice.
    std::vector<std::shared_ptr<BLEService::Impl>> includes =
      wasStarted ? std::vector<std::shared_ptr<BLEService::Impl>>{} : snapshotIncludedServices(impl, *svc);
    for (auto &inc : includes) {
      if (inc->handle == 0) {
        log_e("Server: included service %s has no handle", inc->uuid.toString().c_str());
        return BTStatus::InvalidState;
      }
      uint16_t inclHandle = 0;
      impl.pendingHandle = &inclHandle;
      impl.createSync.take();
      esp_err_t err = esp_ble_gatts_add_included_service(svc->handle, inc->handle);
      if (err != ESP_OK) {
        log_e("esp_ble_gatts_add_included_service: %s", esp_err_to_name(err));
        impl.pendingHandle = nullptr;
        return BTStatus::Fail;
      }
      BTStatus st = impl.createSync.wait(5000);
      impl.pendingHandle = nullptr;
      if (st != BTStatus::OK) {
        log_e("Add included service failed/timeout");
        return st;
      }
    }

    // 2. Add characteristics (only unregistered ones; a handle != 0 means the
    // stack already has it, e.g. on a service re-registered after a stop).
    bool reregFailed = false;
    BTStatus reregSt = BTStatus::Fail;
    for (auto &chr : snapshotCharacteristics(impl, *svc)) {
      esp_err_t err = ESP_OK;
      BTStatus st = BTStatus::OK;
      if (chr->handle == 0) {
        esp_bt_uuid_t char_uuid;
        bluedroidUuidFromPublic(chr->uuid, char_uuid);
        esp_gatt_perm_t perm = toEspGattPermissions(chr->permissions);
        esp_gatt_char_prop_t prop = toEspGattProperties(chr->properties, chr->permissions);

        impl.pendingHandle = &chr->handle;
        impl.createSync.take();
        err = esp_ble_gatts_add_char(svc->handle, &char_uuid, perm, prop, nullptr, nullptr);
        if (err != ESP_OK) {
          log_e("esp_ble_gatts_add_char: %s", esp_err_to_name(err));
          impl.pendingHandle = nullptr;
          reregFailed = true;
          reregSt = BTStatus::Fail;
          break;
        }
        st = impl.createSync.wait(5000);
        impl.pendingHandle = nullptr;
        if (st != BTStatus::OK) {
          log_e("Add char failed/timeout");
          reregFailed = true;
          reregSt = st;
          break;
        }
      }

      // 3. Add descriptors for this characteristic (unregistered ones only).
      for (auto &desc : snapshotDescriptors(*chr)) {
        if (desc->handle != 0) {
          continue;
        }
        esp_bt_uuid_t desc_uuid;
        bluedroidUuidFromPublic(desc->uuid, desc_uuid);
        esp_gatt_perm_t descPerm = toEspGattPermissions(desc->permissions);

        impl.pendingHandle = &desc->handle;
        impl.createSync.take();
        err = esp_ble_gatts_add_char_descr(svc->handle, &desc_uuid, descPerm, nullptr, nullptr);
        if (err != ESP_OK) {
          log_e("esp_ble_gatts_add_char_descr: %s", esp_err_to_name(err));
          impl.pendingHandle = nullptr;
          reregFailed = true;
          reregSt = BTStatus::Fail;
          break;
        }
        st = impl.createSync.wait(5000);
        impl.pendingHandle = nullptr;
        if (st != BTStatus::OK) {
          log_e("Add descr failed/timeout");
          reregFailed = true;
          reregSt = st;
          break;
        }
      }
      if (reregFailed) {
        break;
      }
    }

    if (reregFailed) {
      if (wasStarted) {
        impl.createSync.take();
        if (esp_ble_gatts_start_service(svc->handle) == ESP_OK && impl.createSync.wait(5000) == BTStatus::OK) {
          BLELockGuard lock(impl.mtx);
          svc->started = true;
        }
      }
      return reregSt;
    }

    // 4. Start service
    {
      impl.createSync.take();
      esp_err_t err = esp_ble_gatts_start_service(svc->handle);
      if (err != ESP_OK) {
        log_e("esp_ble_gatts_start_service: %s", esp_err_to_name(err));
        return BTStatus::Fail;
      }
      BTStatus st = impl.createSync.wait(5000);
      if (st != BTStatus::OK) {
        log_e("Start service failed/timeout");
        return st;
      }
    }
    log_i("Server: service %s started (handle=0x%04x)", svc->uuid.toString().c_str(), svc->handle);
    {
      BLELockGuard lock(impl.mtx);
      svc->started = true;
    }
  }

  log_i("Server: started, %u service(s) registered", (unsigned)services.size());
  {
    BLELockGuard lock(impl.mtx);
    impl.started = true;
  }
  return BTStatus::OK;
}

BTStatus BLEServer::disconnect(uint16_t connHandle, uint8_t /*reason*/) {
  BLE_CHECK_IMPL(BTStatus::InvalidState);
  const char *taskName = pcTaskGetName(nullptr);
  bool wait = !(taskName && strcmp(taskName, "BTC_TASK") == 0);
  esp_gatt_if_t gattsIf = ESP_GATT_IF_NONE;
  {
    BLELockGuard lock(impl.mtx);
    if (!impl.connFind(connHandle)) {
      log_w("Server: disconnect handle=%u not connected", connHandle);
      return BTStatus::NotConnected;
    }
    gattsIf = impl.gattsIf;
    if (wait) {
      // Single wait slot (see the NimBLE disconnect): claim it atomically inside
      // mtx while connHandle is still present so overlapping disconnect() waits
      // cannot corrupt each other and an in-flight DISCONNECT_EVT signals us.
      uint16_t expected = 0xFFFF;
      if (!impl.pendingDisconnectHandle.compare_exchange_strong(expected, connHandle)) {
        log_w("Server: disconnect handle=%u - another disconnect wait is in progress", connHandle);
        return BTStatus::Busy;
      }
      impl.disconnectSync.take();
    }
  }
  esp_err_t err = esp_ble_gatts_close(gattsIf, connHandle);
  if (err != ESP_OK) {
    if (wait) {
      impl.disconnectSync.give(BTStatus::Fail);
      impl.pendingDisconnectHandle.store(0xFFFF, std::memory_order_release);
    }
    log_e("Server: esp_ble_gatts_close handle=%u: %s", connHandle, esp_err_to_name(err));
    return BTStatus::Fail;
  }
  if (wait) {
    BTStatus waited = impl.disconnectSync.wait(5000);
    impl.pendingDisconnectHandle.store(0xFFFF, std::memory_order_release);
    return waited;
  }
  return BTStatus::OK;
}

BLEServerInternal::IndicationSend BLEServerInternal::sendIndication(
  BLEServer::Impl *impl, uint16_t connHandle, uint16_t attrHandle, const uint8_t *data, size_t length, BLECharacteristic::NotifyStatus &status, uint32_t &code
) {
  esp_gatt_if_t gattsIf = ESP_GATT_IF_NONE;
  {
    BLELockGuard lock(impl->mtx);
    if (!impl->active || !impl->started || impl->gattsIf == ESP_GATT_IF_NONE || !impl->connFind(connHandle)) {
      status = BLECharacteristic::ERROR_NO_CLIENT;
      code = ESP_ERR_INVALID_STATE;
      return BLEServerInternal::IndicationSend::Failed;
    }
    gattsIf = impl->gattsIf;
  }
  // Bluedroid copies the payload; the outcome arrives as ESP_GATTS_CONF_EVT.
  esp_err_t err = esp_ble_gatts_send_indicate(gattsIf, connHandle, attrHandle, length, const_cast<uint8_t *>(data), true);
  if (err == ESP_OK) {
    return BLEServerInternal::IndicationSend::Sent;
  }
  if (err == ESP_FAIL) {
    // The public API returns ESP_FAIL when ATT's L2CAP channel is congested
    // (and also for a transient BTC queue allocation failure). Retry both
    // cases within the bounded queue deadline.
    status = BLECharacteristic::ERROR_INDICATE_FAILURE;
    code = static_cast<uint32_t>(err);
    impl->scheduleBusyRetry();
    return BLEServerInternal::IndicationSend::Busy;
  }
  log_e("Server: esp_ble_gatts_send_indicate (indicate) conn=%u: %s", connHandle, esp_err_to_name(err));
  status = (err == ESP_ERR_INVALID_STATE) ? BLECharacteristic::ERROR_NO_CLIENT : BLECharacteristic::ERROR_INDICATE_FAILURE;
  code = static_cast<uint32_t>(err);
  return BLEServerInternal::IndicationSend::Failed;
}

uint16_t BLEServer::getPeerMTU(uint16_t connHandle) const {
  BLE_CHECK_IMPL(0);
  BLELockGuard lock(impl.mtx);
  BLEConnInfo *info = const_cast<BLEServer::Impl &>(impl).connFind(connHandle);
  return info ? info->getMTU() : 23;
}

BTStatus BLEServer::updateConnParams(uint16_t connHandle, const BLEConnParams &params) {
  BLE_CHECK_IMPL(BTStatus::InvalidState);

  if (!params.isValid()) {
    log_e("Server: updateConnParams — parameters out of spec");
    return BTStatus::InvalidParam;
  }

  BTAddress addr;
  {
    BLELockGuard lock(impl.mtx);
    BLEConnInfo *info = impl.connFind(connHandle);
    if (!info) {
      log_w("Server: updateConnParams - connection handle=%u not found", connHandle);
      return BTStatus::InvalidState;
    }
    addr = info->getAddress();
  }

  esp_ble_conn_update_params_t connParams = {};
  BLEAddressUtil::toNative(addr, connParams.bda);
  connParams.min_int = params.minInterval;
  connParams.max_int = params.maxInterval;
  connParams.latency = params.latency;
  connParams.timeout = params.timeout;

  esp_err_t err = esp_ble_gap_update_conn_params(&connParams);
  if (err != ESP_OK) {
    log_e("Server: esp_ble_gap_update_conn_params: %s", esp_err_to_name(err));
    return BTStatus::Fail;
  }
  return BTStatus::OK;
}

#if BLE5_SUPPORTED
BTStatus BLEServer::setPhy(uint16_t connHandle, BLEPhy txPhy, BLEPhy rxPhy) {
  BLE_CHECK_IMPL(BTStatus::InvalidState);
  esp_bd_addr_t bda;
  {
    BLELockGuard lock(impl.mtx);
    BLEConnInfo *conn = impl.connFind(connHandle);
    if (!conn) {
      log_w("Server: setPhy - unknown connHandle %u", connHandle);
      return BTStatus::NotConnected;
    }
    BLEAddressUtil::toNative(conn->getAddress(), bda);
  }
  impl.phySync.take();
  esp_err_t err = esp_ble_gap_set_preferred_phy(bda, 0, bluedroidPhyToPrefMask(txPhy), bluedroidPhyToPrefMask(rxPhy), ESP_BLE_GAP_PHY_OPTIONS_NO_PREF);
  if (err != ESP_OK) {
    log_e("Server: esp_ble_gap_set_preferred_phy: %s", esp_err_to_name(err));
    impl.phySync.give(BTStatus::Fail);
    return BTStatus::Fail;
  }
  return impl.phySync.wait(2000);
}

BTStatus BLEServer::getPhy(uint16_t connHandle, BLEPhy &txPhy, BLEPhy &rxPhy) const {
  txPhy = BLEPhy::PHY_1M;
  rxPhy = BLEPhy::PHY_1M;
  if (!_impl) {
    return BTStatus::InvalidState;
  }
  auto &impl = *_impl;
  esp_bd_addr_t bda;
  {
    BLELockGuard lock(impl.mtx);
    BLEConnInfo *conn = impl.connFind(connHandle);
    if (!conn) {
      log_w("Server: getPhy - unknown connHandle %u", connHandle);
      return BTStatus::NotConnected;
    }
    BLEAddressUtil::toNative(conn->getAddress(), bda);
  }
  impl.phySync.take();
  esp_err_t err = esp_ble_gap_read_phy(bda);
  if (err != ESP_OK) {
    log_e("Server: esp_ble_gap_read_phy: %s", esp_err_to_name(err));
    impl.phySync.give(BTStatus::Fail);
    return BTStatus::Fail;
  }
  BTStatus st = impl.phySync.wait(2000);
  if (st == BTStatus::OK) {
    txPhy = impl.pendingTxPhy;
    rxPhy = impl.pendingRxPhy;
  }
  return st;
}
#endif

// Bluedroid's set_pkt_data_len takes only tx octets; txTime is accepted for API parity and ignored.
BTStatus BLEServer::setDataLen(uint16_t connHandle, uint16_t txOctets, uint16_t /*txTime*/) {
#if BLE5_SUPPORTED
  BLE_CHECK_IMPL(BTStatus::InvalidState);
  esp_bd_addr_t bda;
  {
    BLELockGuard lock(impl.mtx);
    BLEConnInfo *conn = impl.connFind(connHandle);
    if (!conn) {
      log_w("Server: setDataLen - unknown connHandle %u", connHandle);
      return BTStatus::NotConnected;
    }
    BLEAddressUtil::toNative(conn->getAddress(), bda);
  }
  impl.dataLenSync.take();
  esp_err_t err = esp_ble_gap_set_pkt_data_len(bda, txOctets);
  if (err != ESP_OK) {
    log_e("Server: esp_ble_gap_set_pkt_data_len: %s", esp_err_to_name(err));
    impl.dataLenSync.give(BTStatus::Fail);
    return BTStatus::Fail;
  }
  return impl.dataLenSync.wait(2000);
#else
  (void)connHandle;
  (void)txOctets;
  log_w("%s not supported on Bluedroid (BLE 5.0 unavailable)", __func__);
  return BTStatus::NotSupported;
#endif
}

// Unused on the GATTS path: server GAP events are handled via handleGAP. Present for API symmetry.
int BLEServer::handleGapEvent(void * /*event*/) {
  return 0;
}

// --------------------------------------------------------------------------
// handleGATTS -- dispatches ESP GATTS events to server, services & chars
// --------------------------------------------------------------------------

/**
 * @brief Central GATTS event dispatcher: registration, service build, read/write, connections.
 * @param event GATTS callback event id.
 * @param gatts_if GATTS application interface, or @c ESP_GATT_IF_NONE for some events.
 * @param param Event parameters from the Bluedroid stack.
 */
void BLEServer::Impl::handleGATTS(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param) {
  auto *impl = s_instance;
  if (!impl) {
    return;
  }

  // REG_EVT: match by app_id (gatts_if not assigned yet)
  if (event == ESP_GATTS_REG_EVT) {
    if (param->reg.app_id == impl->appId) {
      if (param->reg.status == ESP_GATT_OK) {
        impl->gattsIf = gatts_if;
        impl->regSync.give(BTStatus::OK);
      } else {
        log_e("GATTS REG failed: status=%d", param->reg.status);
        impl->regSync.give(BTStatus::Fail);
      }
    }
    return;
  }

  // Ignore events for other GATTS interfaces
  if (gatts_if != ESP_GATT_IF_NONE && gatts_if != impl->gattsIf) {
    return;
  }

  switch (event) {

      // ----- Connection lifecycle -----

    case ESP_GATTS_CONNECT_EVT:
    {
      uint16_t connId = param->connect.conn_id;
      log_i("Server: client connected, connId=%u", connId);
#if !BLE5_SUPPORTED && BLE_ADVERTISING_SUPPORTED
      if (param->connect.link_role != 0 && BLEAdvertising::Impl::s_instance) {
        BLEAdvertising::Impl::s_instance->isAdvertising = false;
      }
#endif
      BLEConnInfo connInfo =
        BLEConnInfoImpl::make(connId, param->connect.remote_bda, 23, param->connect.link_role == 0, static_cast<BTAddress::Type>(param->connect.ble_addr_type));
      {
        BLELockGuard lock(impl->mtx);
        impl->connSet(connId, connInfo);
#if BLE_SMP_SUPPORTED
        resetSmpConnStateLocked(impl, connId, param->connect.remote_bda);
#endif
      }
      impl->dispatchConnect(connInfo);
      break;
    }

    case ESP_GATTS_DISCONNECT_EVT:
    {
      uint16_t connId = param->disconnect.conn_id;
      uint8_t reason = static_cast<uint8_t>(param->disconnect.reason);
      log_i("Server: client disconnected, connId=%u reason=0x%02x", connId, reason);
#if BLE_VALIDATION_HOOKS && BLE_SMP_SUPPORTED
      esp_bd_addr_t origRemoteBda = {};
      memcpy(origRemoteBda, param->disconnect.remote_bda, sizeof(esp_bd_addr_t));
      if (BLEHooks.security.injectRpaKeyBeforeDisconnect.exchange(false, std::memory_order_acq_rel)) {
        esp_bd_addr_t realCanonical = {};
        BLEServerInternal::resolveBondedCccdPeer(origRemoteBda, realCanonical);
        const esp_bd_addr_t fakeRpa = {0x5A, 0x11, 0x22, 0x33, 0x44, 0x55};
        {
          BLELockGuard lock(impl->mtx);
          if (BLEConnInfo *existing = impl->connFind(connId)) {
            *existing = BLEConnInfoImpl::make(connId, fakeRpa, existing->getMTU(), existing->isCentral(), BTAddress::Type::Random);
          }
          if (SmpConnState *st = findSmpConnStateLocked(impl, connId)) {
            memcpy(st->otaBda, fakeRpa, sizeof(esp_bd_addr_t));
            memset(st->idBda, 0, sizeof(esp_bd_addr_t));
            st->hasIdBda = false;
          }
        }
        esp_ble_gap_cb_param_t keyEvt = {};
        memcpy(keyEvt.ble_security.ble_key.bd_addr, fakeRpa, sizeof(esp_bd_addr_t));
        keyEvt.ble_security.ble_key.key_type = ESP_LE_KEY_PID;
        memcpy(keyEvt.ble_security.ble_key.p_key_value.pid_key.static_addr, realCanonical, sizeof(esp_bd_addr_t));
        handleGAP(ESP_GAP_BLE_KEY_EVT, &keyEvt);
        memcpy(param->disconnect.remote_bda, fakeRpa, sizeof(esp_bd_addr_t));
      }
#endif
      BLEConnInfo connInfo;
      bool shouldAdvertise = false;
      std::vector<std::pair<std::shared_ptr<BLECharacteristic::Impl>, uint16_t>> droppedNotifications;
      {
        BLELockGuard lock(impl->mtx);
        if (const BLEConnInfo *existing = impl->connFind(connId)) {
          connInfo = *existing;
        } else {
          connInfo = BLEConnInfoImpl::make(connId, param->disconnect.remote_bda);
        }
        // Clean up subscriber state for this connection
        for (auto &svc : impl->services) {
          for (auto &chr : svc->characteristics) {
            auto &subs = chr->subscribers;
            for (auto it = subs.begin(); it != subs.end(); ++it) {
              if (it->first == connId) {
                subs.erase(it);
                break;
              }
            }
          }
        }
        for (const auto &pending : impl->pendingNotifies) {
          if (pending.connHandle != connId || pending.total() == 0) {
            continue;
          }
          if (BLECharacteristic::Impl *found = findCharByHandle(impl, pending.attrHandle)) {
            droppedNotifications.emplace_back(found->shared_from_this(), pending.total());
          }
        }
        impl->erasePendingNotifies(connId);
#if BLE_SMP_SUPPORTED
        eraseSmpConnStateLocked(impl, connId);
        for (auto it = impl->pendingRestoredSubscribes.begin(); it != impl->pendingRestoredSubscribes.end();) {
          if (it->connId == connId) {
            it = impl->pendingRestoredSubscribes.erase(it);
          } else {
            ++it;
          }
        }
#endif
        impl->connErase(connId);
        shouldAdvertise = impl->advertiseOnDisconnect;
      }
      // Prepared writes belong to this ATT bearer and must not survive a
      // disconnect; Bluedroid may reuse conn_id for a later peer.
      impl->erasePrepWrites(connId);
      // Bluedroid drops the link when an indication waits 30 s for its
      // confirmation, without a CONF event; dropIndications() reports that one.
      impl->dropIndications(connId);
      // Every accepted notification gets exactly one terminal status. Report
      // link-loss before onDisconnect; any late CONF is ignored below because
      // its pending entry has already been consumed here.
      for (auto &[chr, count] : droppedNotifications) {
        for (uint16_t i = 0; i < count; i++) {
          chr->dispatchStatus(BLECharacteristic::ERROR_NO_CLIENT, 0);
        }
      }
      impl->dispatchDisconnect(connInfo, reason);
      if (impl->pendingDisconnectHandle.load() == connId) {
        impl->disconnectSync.give(BTStatus::OK);
      }
      if (shouldAdvertise && impl->advRestartTimer) {
        // Defer to esp_timer task — calling BLE.startAdvertising() directly
        // from the BTC callback would deadlock (BLESync blocks for GAP
        // events that are also delivered on the BTC task).
        impl->reAdvArmedEpoch.store(impl->reAdvEpoch.load(std::memory_order_relaxed), std::memory_order_release);
        esp_timer_start_once(impl->advRestartTimer, 0);
      }
#if BLE_VALIDATION_HOOKS && BLE_SMP_SUPPORTED
      if (BLEHooks.security.injectUnmatchedAuthCmplOnDisconnect.exchange(false, std::memory_order_acq_rel)) {
        esp_ble_gap_cb_param_t keyEvt = {};
        memcpy(keyEvt.ble_security.ble_key.bd_addr, origRemoteBda, sizeof(esp_bd_addr_t));
        keyEvt.ble_security.ble_key.key_type = ESP_LE_KEY_PENC;
        handleGAP(ESP_GAP_BLE_KEY_EVT, &keyEvt);

        esp_ble_gap_cb_param_t authEvt = {};
        memcpy(authEvt.ble_security.auth_cmpl.bd_addr, origRemoteBda, sizeof(esp_bd_addr_t));
        authEvt.ble_security.auth_cmpl.success = true;
        authEvt.ble_security.auth_cmpl.auth_mode = ESP_LE_AUTH_REQ_SC_BOND;
        handleGAP(ESP_GAP_BLE_AUTH_CMPL_EVT, &authEvt);
        handlePostSecurityGAP(ESP_GAP_BLE_AUTH_CMPL_EVT, &authEvt);
      }
      if (BLEHooks.security.injectUnmatchedKeyOnDisconnect.exchange(false, std::memory_order_acq_rel)) {
        esp_ble_gap_cb_param_t keyEvt = {};
        memcpy(keyEvt.ble_security.ble_key.bd_addr, origRemoteBda, sizeof(esp_bd_addr_t));
        keyEvt.ble_security.ble_key.key_type = ESP_LE_KEY_PENC;
        handleGAP(ESP_GAP_BLE_KEY_EVT, &keyEvt);
      }
#endif
      break;
    }

    case ESP_GATTS_MTU_EVT:
    {
      uint16_t connId = param->mtu.conn_id;
      uint16_t mtu = param->mtu.mtu;
      log_d("Server: MTU changed connId=%u mtu=%u", connId, mtu);

      BLEConnInfo connInfo;
      {
        BLELockGuard lock(impl->mtx);
        BLEConnInfo *existing = impl->connFind(connId);
        if (existing) {
          BLEConnInfoImpl::setMTU(*existing, mtu);
          connInfo = *existing;
        }
      }
      if (connInfo) {
        impl->dispatchMtuChanged(connInfo, mtu);
      }
      break;
    }

      // ----- Service/characteristic registration (sequential from start()) -----

    case ESP_GATTS_CREATE_EVT:
    {
      if (param->create.status == ESP_GATT_OK && impl->pendingHandle) {
        *impl->pendingHandle = param->create.service_handle;
      }
      impl->createSync.give(param->create.status == ESP_GATT_OK ? BTStatus::OK : BTStatus::Fail);
      break;
    }

    case ESP_GATTS_ADD_INCL_SRVC_EVT:
    {
      if (param->add_incl_srvc.status == ESP_GATT_OK && impl->pendingHandle) {
        *impl->pendingHandle = param->add_incl_srvc.attr_handle;
      }
      impl->createSync.give(param->add_incl_srvc.status == ESP_GATT_OK ? BTStatus::OK : BTStatus::Fail);
      break;
    }

    case ESP_GATTS_ADD_CHAR_EVT:
    {
      if (param->add_char.status == ESP_GATT_OK && impl->pendingHandle) {
        *impl->pendingHandle = param->add_char.attr_handle;
      }
      impl->createSync.give(param->add_char.status == ESP_GATT_OK ? BTStatus::OK : BTStatus::Fail);
      break;
    }

    case ESP_GATTS_ADD_CHAR_DESCR_EVT:
    {
      if (param->add_char_descr.status == ESP_GATT_OK && impl->pendingHandle) {
        *impl->pendingHandle = param->add_char_descr.attr_handle;
      }
      impl->createSync.give(param->add_char_descr.status == ESP_GATT_OK ? BTStatus::OK : BTStatus::Fail);
      break;
    }

    case ESP_GATTS_START_EVT:
    {
      impl->createSync.give(param->start.status == ESP_GATT_OK ? BTStatus::OK : BTStatus::Fail);
      break;
    }

    case ESP_GATTS_STOP_EVT:
    {
      impl->createSync.give(param->stop.status == ESP_GATT_OK ? BTStatus::OK : BTStatus::Fail);
      break;
    }

    case ESP_GATTS_DELETE_EVT:
    {
      impl->createSync.give(param->del.status == ESP_GATT_OK ? BTStatus::OK : BTStatus::Fail);
      break;
    }

      // ----- Read / Write dispatch -----

    case ESP_GATTS_READ_EVT:
    {
      uint16_t handle = param->read.handle;
      uint16_t connId = param->read.conn_id;
      uint32_t transId = param->read.trans_id;
      uint16_t offset = param->read.offset;

      BLECharacteristic::Impl *chr = findCharByHandle(impl, handle);
      BLEDescriptor::Impl *desc = chr ? nullptr : findDescByHandle(impl, handle);

      if (chr) {
        log_d("Server: read characteristic handle=0x%04x connId=%u offset=%u", handle, connId, offset);
      } else if (desc) {
        log_d("Server: read descriptor handle=0x%04x connId=%u offset=%u", handle, connId, offset);
      } else {
        log_w("Server: read unknown handle=0x%04x connId=%u", handle, connId);
      }

      if (chr) {
        // Software-level authorization gate for ReadAuthorized
        if (!checkAuthorized(impl, connId, handle, chr->permissions, BLEPermission::ReadAuthorized, true)) {
          if (param->read.need_rsp && esp_ble_gatts_send_response(gatts_if, connId, transId, ESP_GATT_INSUF_AUTHORIZATION, nullptr) != ESP_OK) {
            log_e("esp_ble_gatts_send_response failed");
          }
          break;
        }

        if (offset == 0) {
          BLECharacteristic::ReadHandler readCb;
          {
            BLELockGuard lock(chr->mtx);
            readCb = chr->onReadCb;
          }
          if (readCb) {
            auto chrHandle = BLECharacteristicImplCommon::makeHandle(chr->shared_from_this());
            readCb(chrHandle, getConnInfoCopy(impl, connId));
          }
        }

        if (param->read.need_rsp) {
          // value is guarded by the per-characteristic mtx (same lock as the
          // public getValue/setValue), not the server mtx.
          sendReadResponse(impl, gatts_if, connId, transId, handle, offset, connMtu(impl, connId), chr->mtx, chr->value);
        }
      } else if (desc) {
        if (!checkAuthorized(impl, connId, handle, desc->permissions, BLEPermission::ReadAuthorized, true)) {
          if (param->read.need_rsp && esp_ble_gatts_send_response(gatts_if, connId, transId, ESP_GATT_INSUF_AUTHORIZATION, nullptr) != ESP_OK) {
            log_e("esp_ble_gatts_send_response failed");
          }
          break;
        }
        bool isCccd = desc->uuid == BLEUUID(CCCD_UUID16);
        if (offset == 0 && !isCccd) {
          BLEDescriptor::ReadHandler readCb;
          {
            BLELockGuard lock(desc->mtx);
            readCb = desc->onReadCb;
          }
          if (readCb) {
            auto descHandle = BLEDescriptorImplCommon::makeHandle(desc->shared_from_this());
            readCb(descHandle, getConnInfoCopy(impl, connId));
          }
        }

        if (param->read.need_rsp) {
          if (isCccd) {
            uint16_t subVal = 0;
            BLECharacteristic::Impl *ownerChr = findCharForDesc(impl, handle);
            if (ownerChr) {
              BLELockGuard lock(impl->mtx);
              for (const auto &sub : ownerChr->subscribers) {
                if (sub.first == connId) {
                  subVal = sub.second;
                  break;
                }
              }
            }
            uint8_t cccdBytes[2] = {static_cast<uint8_t>(subVal), static_cast<uint8_t>(subVal >> 8)};
            esp_gatt_rsp_t rsp = {};
            rsp.attr_value.handle = handle;
            rsp.attr_value.offset = offset;
            esp_gatt_status_t status = (offset > sizeof(cccdBytes)) ? ESP_GATT_INVALID_OFFSET : ESP_GATT_OK;
            if (status == ESP_GATT_OK) {
              rsp.attr_value.len = sizeof(cccdBytes) - offset;
              if (rsp.attr_value.len > 0) {
                memcpy(rsp.attr_value.value, cccdBytes + offset, rsp.attr_value.len);
              }
            }
            if (esp_ble_gatts_send_response(gatts_if, connId, transId, status, (status == ESP_GATT_OK) ? &rsp : nullptr) != ESP_OK) {
              log_e("esp_ble_gatts_send_response failed");
            }
          } else {
            sendReadResponse(impl, gatts_if, connId, transId, handle, offset, connMtu(impl, connId), desc->mtx, desc->value);
          }
        }
      } else {
        if (param->read.need_rsp) {
          if (esp_ble_gatts_send_response(gatts_if, connId, transId, ESP_GATT_NOT_FOUND, nullptr) != ESP_OK) {
            log_e("esp_ble_gatts_send_response failed");
          }
        }
      }
      break;
    }

    case ESP_GATTS_WRITE_EVT:
    {
      uint16_t handle = param->write.handle;
      uint16_t connId = param->write.conn_id;
      uint32_t transId = param->write.trans_id;
      bool needRsp = param->write.need_rsp;
      bool isPrep = param->write.is_prep;
      log_d("Server: write handle=0x%04x connId=%u len=%u needRsp=%d isPrep=%d", handle, connId, param->write.len, needRsp, isPrep);

      BLECharacteristic::Impl *chr = findCharByHandle(impl, handle);
      BLEDescriptor::Impl *desc = chr ? nullptr : findDescByHandle(impl, handle);

      if (isPrep) {
        esp_gatt_status_t prepStatus = ESP_GATT_OK;
        if (!chr && !desc) {
          prepStatus = ESP_GATT_NOT_FOUND;
        } else if (!checkAuthorized(impl, connId, handle, chr ? chr->permissions : desc->permissions, BLEPermission::WriteAuthorized, false)) {
          // CCCD prepare writes are queued like any other descriptor write
          // (parity with NimBLE, which has no prepare/execute split); the
          // subscription is validated and applied at Execute Write below.
          prepStatus = ESP_GATT_INSUF_AUTHORIZATION;
        }

        if (prepStatus == ESP_GATT_OK) {
          auto &pending = impl->prepWritesFor(connId);
          size_t queuedBytes = 0;
          for (const auto &queued : pending) {
            queuedBytes += queued.data.size();
          }
          // Core Spec Vol 3, Part F, §3.4.6.1: only queue capacity is checked on
          // Prepare Write Request; offset and attribute length are validated on
          // Execute Write Request (§3.4.6.2).
          if (pending.size() >= 32 || queuedBytes + param->write.len > 4096) {
            prepStatus = ESP_GATT_PREPARE_Q_FULL;
          } else {
            PrepWrite pw;
            pw.handle = handle;
            pw.offset = param->write.offset;
            pw.data.assign(param->write.value, param->write.value + param->write.len);
            pending.push_back(std::move(pw));
          }
        }
        if (prepStatus != ESP_GATT_OK) {
          if (needRsp && esp_ble_gatts_send_response(gatts_if, connId, transId, prepStatus, nullptr) != ESP_OK) {
            log_e("esp_ble_gatts_send_response failed");
          }
          break;
        }
        if (needRsp) {
          esp_gatt_rsp_t rsp = {};
          rsp.attr_value.handle = handle;
          rsp.attr_value.offset = param->write.offset;
          rsp.attr_value.len = param->write.len;
          if (param->write.len <= ESP_GATT_MAX_ATTR_LEN) {
            memcpy(rsp.attr_value.value, param->write.value, param->write.len);
          }
          if (esp_ble_gatts_send_response(gatts_if, connId, transId, ESP_GATT_OK, &rsp) != ESP_OK) {
            log_e("esp_ble_gatts_send_response failed");
          }
        }
        break;
      }

      if (chr) {
        // Software-level authorization gate for WriteAuthorized
        if (!checkAuthorized(impl, connId, handle, chr->permissions, BLEPermission::WriteAuthorized, false)) {
          if (needRsp && esp_ble_gatts_send_response(gatts_if, connId, transId, ESP_GATT_INSUF_AUTHORIZATION, nullptr) != ESP_OK) {
            log_e("esp_ble_gatts_send_response failed");
          }
          break;
        }

        {
          BLECharacteristic::WriteHandler writeCb;
          {
            // value is guarded by the per-characteristic mtx (same lock as the
            // public getValue/setValue and the read/notify paths).
            BLELockGuard lock(chr->mtx);
            chr->value.assign(param->write.value, param->write.value + param->write.len);
            writeCb = chr->onWriteCb;
          }
          if (writeCb) {
            auto chrHandle = BLECharacteristicImplCommon::makeHandle(chr->shared_from_this());
            writeCb(chrHandle, getConnInfoCopy(impl, connId));
          }
        }
        if (needRsp) {
          if (esp_ble_gatts_send_response(gatts_if, connId, transId, ESP_GATT_OK, nullptr) != ESP_OK) {
            log_e("esp_ble_gatts_send_response failed");
          }
        }
      } else if (desc) {
        esp_gatt_status_t writeStatus = ESP_GATT_OK;
        bool isCccd = desc->uuid == BLEUUID(CCCD_UUID16);
        BLECharacteristic::Impl *ownerChr = isCccd ? findCharForDesc(impl, handle) : nullptr;
        uint16_t subVal = 0;
        if (!checkAuthorized(impl, connId, handle, desc->permissions, BLEPermission::WriteAuthorized, false)) {
          writeStatus = ESP_GATT_INSUF_AUTHORIZATION;
        }
        if (writeStatus == ESP_GATT_OK && isCccd) {
          if (param->write.offset != 0) {
            writeStatus = ESP_GATT_INVALID_OFFSET;
          } else if (param->write.len != 2) {
            writeStatus = ESP_GATT_INVALID_ATTR_LEN;
          } else if (!ownerChr) {
            writeStatus = ESP_GATT_NOT_FOUND;
          } else {
            subVal = param->write.value[0] | (param->write.value[1] << 8);
            uint16_t allowed = 0;
            if (ownerChr->properties & BLEProperty::Notify) {
              allowed |= BLE_CCCD_NOTIFY;
            }
            if (ownerChr->properties & BLEProperty::Indicate) {
              allowed |= BLE_CCCD_INDICATE;
            }
            if (subVal & ~allowed) {
              writeStatus = ESP_GATT_CCC_CFG_ERR;
            }
          }
        }

        BLECharacteristic::SubscribeHandler subCb;
        BLEConnInfo subConnInfo;
        bool subChanged = false;
#if BLE_SMP_SUPPORTED
        bool persistBonded = false;
        std::vector<PersistedCccdEntry> persistedEntries;
#endif
        if (writeStatus == ESP_GATT_OK && isCccd) {
          if (ownerChr) {
            {
              BLELockGuard lock(impl->mtx);
              uint16_t prevVal = 0;
              if (subVal > 0) {
                bool found = false;
                for (auto &kv : ownerChr->subscribers) {
                  if (kv.first == connId) {
                    prevVal = kv.second;
                    kv.second = subVal;
                    found = true;
                    break;
                  }
                }
                if (!found) {
                  ownerChr->subscribers.emplace_back(connId, subVal);
                }
              } else {
                for (auto it = ownerChr->subscribers.begin(); it != ownerChr->subscribers.end(); ++it) {
                  if (it->first == connId) {
                    prevVal = it->second;
                    ownerChr->subscribers.erase(it);
                    break;
                  }
                }
              }
              subChanged = (prevVal != subVal);
              if (subChanged) {
                if (BLEConnInfo *ci = impl->connFind(connId)) {
                  subConnInfo = *ci;
#if BLE_SMP_SUPPORTED
                  if (subConnInfo.isBonded()) {
                    persistedEntries = snapshotConnSubscriptionsLocked(impl, connId);
                    persistBonded = true;
                  }
#endif
                }
              }
            }
            if (subChanged) {
              BLELockGuard lock(ownerChr->mtx);
              subCb = ownerChr->onSubscribeCb;
            }
#if BLE_SMP_SUPPORTED
            if (persistBonded) {
              esp_bd_addr_t peerBda;
              BLEAddressUtil::toNative(subConnInfo.getAddress(), peerBda);
              saveBondedCccds(peerBda, persistedEntries);
            }
#endif
          }
        } else if (writeStatus == ESP_GATT_OK && param->write.len > desc->maxLen) {
          writeStatus = ESP_GATT_INVALID_ATTR_LEN;
        } else if (writeStatus == ESP_GATT_OK) {
          BLEDescriptor::WriteHandler writeCb;
          {
            BLELockGuard lock(desc->mtx);
            desc->value.assign(param->write.value, param->write.value + param->write.len);
            writeCb = desc->onWriteCb;
          }
          if (writeCb) {
            auto descHandle = BLEDescriptorImplCommon::makeHandle(desc->shared_from_this());
            writeCb(descHandle, getConnInfoCopy(impl, connId));
          }
        }
        if (needRsp) {
          if (esp_ble_gatts_send_response(gatts_if, connId, transId, writeStatus, nullptr) != ESP_OK) {
            log_e("esp_ble_gatts_send_response failed");
          }
        }
        if (subChanged && subCb && ownerChr) {
          auto chrHandle = BLECharacteristicImplCommon::makeHandle(ownerChr->shared_from_this());
          subCb(chrHandle, subConnInfo, subVal);
        }
      } else {
        if (needRsp) {
          if (esp_ble_gatts_send_response(gatts_if, connId, transId, ESP_GATT_NOT_FOUND, nullptr) != ESP_OK) {
            log_e("esp_ble_gatts_send_response failed");
          }
        }
      }
      break;
    }

    case ESP_GATTS_EXEC_WRITE_EVT:
    {
      uint16_t connId = param->exec_write.conn_id;
      bool execute = (param->exec_write.exec_write_flag == ESP_GATT_PREP_WRITE_EXEC);

      auto *pending = impl->findPrepWrites(connId);
      esp_gatt_status_t execStatus = ESP_GATT_OK;
      // CCCD subscriptions applied at Execute are reported after the Execute
      // response is sent, mirroring the immediate CCCD write path.
      struct DeferredSubscribe {
        BLECharacteristic::Impl *chr = nullptr;
        BLECharacteristic::SubscribeHandler cb;
        BLEConnInfo connInfo;
        uint16_t subVal = 0;
      };
      std::vector<DeferredSubscribe> deferredSubs;
      if (execute && pending != nullptr && !pending->empty()) {
        struct PreparedTrack {
          uint16_t handle = 0;
          BLECharacteristic::Impl *chr = nullptr;
          BLEDescriptor::Impl *desc = nullptr;
          size_t curLen = 0;
          size_t maxLen = 0;
          bool clearFirst = false;
          bool isCccd = false;
          BLECharacteristic::Impl *cccdChr = nullptr;
          uint16_t cccdValue = 0;
        };
        PreparedTrack tracks[32];
        size_t trackCount = 0;

        // First pass: validate all fragments across all queued attributes
        // (Core Spec Vol 3, Part F, §3.4.6.2) before committing any state.
        for (const auto &pw : *pending) {
          PreparedTrack *track = nullptr;
          for (size_t i = 0; i < trackCount; ++i) {
            if (tracks[i].handle == pw.handle) {
              track = &tracks[i];
              break;
            }
          }
          if (!track) {
            BLECharacteristic::Impl *foundChr = findCharByHandle(impl, pw.handle);
            BLEDescriptor::Impl *foundDesc = foundChr ? nullptr : findDescByHandle(impl, pw.handle);
            if (!foundChr && !foundDesc) {
              execStatus = ESP_GATT_NOT_FOUND;
              break;
            }
            track = &tracks[trackCount++];
            track->handle = pw.handle;
            track->chr = foundChr;
            track->desc = foundDesc;
            track->clearFirst = (pw.offset == 0);
            track->isCccd = foundDesc && foundDesc->uuid == BLEUUID(CCCD_UUID16);
            if (track->isCccd) {
              track->cccdChr = findCharForDesc(impl, pw.handle);
              if (!track->cccdChr) {
                execStatus = ESP_GATT_NOT_FOUND;
                break;
              }
            }
            track->maxLen = track->isCccd ? 2 : (foundDesc ? std::min<size_t>(foundDesc->maxLen, ESP_GATT_MAX_ATTR_LEN) : ESP_GATT_MAX_ATTR_LEN);
            if (!track->clearFirst) {
              if (foundChr) {
                BLELockGuard lock(foundChr->mtx);
                track->curLen = foundChr->value.size();
              } else {
                BLELockGuard lock(foundDesc->mtx);
                track->curLen = foundDesc->value.size();
              }
            }
          }

          size_t end = static_cast<size_t>(pw.offset) + pw.data.size();
          if (pw.offset > track->curLen) {
            execStatus = ESP_GATT_INVALID_OFFSET;
            break;
          }
          if (end > track->maxLen) {
            execStatus = ESP_GATT_INVALID_ATTR_LEN;
            break;
          }
          if (end > track->curLen) {
            track->curLen = end;
          }
        }

        // CCCD tracks: assemble and validate the subscription value before
        // committing anything, exactly as an immediate CCCD write is checked.
        if (execStatus == ESP_GATT_OK) {
          for (size_t i = 0; i < trackCount; ++i) {
            PreparedTrack &track = tracks[i];
            if (!track.isCccd) {
              continue;
            }
            if (track.curLen != 2) {
              execStatus = ESP_GATT_INVALID_ATTR_LEN;
              break;
            }
            uint8_t bytes[2] = {0, 0};
            if (!track.clearFirst) {
              BLELockGuard lock(impl->mtx);
              for (const auto &sub : track.cccdChr->subscribers) {
                if (sub.first == connId) {
                  bytes[0] = static_cast<uint8_t>(sub.second);
                  bytes[1] = static_cast<uint8_t>(sub.second >> 8);
                  break;
                }
              }
            }
            for (const auto &pw : *pending) {
              if (pw.handle == track.handle && !pw.data.empty()) {
                memcpy(bytes + pw.offset, pw.data.data(), pw.data.size());
              }
            }
            track.cccdValue = static_cast<uint16_t>(bytes[0] | (bytes[1] << 8));
            uint16_t allowed = 0;
            if (track.cccdChr->properties & BLEProperty::Notify) {
              allowed |= BLE_CCCD_NOTIFY;
            }
            if (track.cccdChr->properties & BLEProperty::Indicate) {
              allowed |= BLE_CCCD_INDICATE;
            }
            if (track.cccdValue & ~allowed) {
              execStatus = ESP_GATT_CCC_CFG_ERR;
              break;
            }
          }
        }

        if (execStatus == ESP_GATT_OK) {
          BLEConnInfo connInfo = getConnInfoCopy(impl, connId);
#if BLE_SMP_SUPPORTED
          bool anyCccdChanged = false;
#endif
          for (size_t i = 0; i < trackCount; ++i) {
            PreparedTrack &track = tracks[i];
            if (track.isCccd) {
              // Apply the subscription (not the descriptor's stored value)
              // and defer onSubscribe until after the Execute response.
              BLECharacteristic::SubscribeHandler subCb;
              bool subChanged = false;
              {
                BLELockGuard lock(impl->mtx);
                uint16_t prevVal = 0;
                if (track.cccdValue > 0) {
                  bool found = false;
                  for (auto &kv : track.cccdChr->subscribers) {
                    if (kv.first == connId) {
                      prevVal = kv.second;
                      kv.second = track.cccdValue;
                      found = true;
                      break;
                    }
                  }
                  if (!found) {
                    track.cccdChr->subscribers.emplace_back(connId, track.cccdValue);
                  }
                } else {
                  for (auto it = track.cccdChr->subscribers.begin(); it != track.cccdChr->subscribers.end(); ++it) {
                    if (it->first == connId) {
                      prevVal = it->second;
                      track.cccdChr->subscribers.erase(it);
                      break;
                    }
                  }
                }
                subChanged = (prevVal != track.cccdValue);
              }
              if (subChanged) {
#if BLE_SMP_SUPPORTED
                anyCccdChanged = true;
#endif
                BLELockGuard lock(track.cccdChr->mtx);
                subCb = track.cccdChr->onSubscribeCb;
              }
              if (subChanged && subCb) {
                deferredSubs.push_back({track.cccdChr, subCb, connInfo, track.cccdValue});
              }
              continue;
            }
            SemaphoreHandle_t attrMtx = track.chr ? track.chr->mtx : track.desc->mtx;
            std::vector<uint8_t> &attrVal = track.chr ? track.chr->value : track.desc->value;
            {
              BLELockGuard lock(attrMtx);
              if (track.clearFirst) {
                attrVal.clear();
              }
              attrVal.resize(track.curLen);
              for (const auto &pw : *pending) {
                if (pw.handle == track.handle && !pw.data.empty()) {
                  memcpy(attrVal.data() + pw.offset, pw.data.data(), pw.data.size());
                }
              }
            }
            if (track.chr) {
              BLECharacteristic::WriteHandler callback;
              {
                BLELockGuard lock(track.chr->mtx);
                callback = track.chr->onWriteCb;
              }
              if (callback) {
                auto chrHandle = BLECharacteristicImplCommon::makeHandle(track.chr->shared_from_this());
                callback(chrHandle, connInfo);
              }
            } else if (track.desc) {
              BLEDescriptor::WriteHandler callback;
              {
                BLELockGuard lock(track.desc->mtx);
                callback = track.desc->onWriteCb;
              }
              if (callback) {
                auto descHandle = BLEDescriptorImplCommon::makeHandle(track.desc->shared_from_this());
                callback(descHandle, connInfo);
              }
            }
          }
#if BLE_SMP_SUPPORTED
          if (anyCccdChanged && connInfo.isBonded()) {
            std::vector<PersistedCccdEntry> persistedEntries;
            {
              BLELockGuard lock(impl->mtx);
              persistedEntries = snapshotConnSubscriptionsLocked(impl, connId);
            }
            esp_bd_addr_t peerBda;
            BLEAddressUtil::toNative(connInfo.getAddress(), peerBda);
            saveBondedCccds(peerBda, persistedEntries);
          }
#endif
        }
      }
      impl->erasePrepWrites(connId);

      if (esp_ble_gatts_send_response(gatts_if, connId, param->exec_write.trans_id, execStatus, nullptr) != ESP_OK) {
        log_e("esp_ble_gatts_send_response failed");
      }
      for (auto &deferred : deferredSubs) {
        auto chrHandle = BLECharacteristicImplCommon::makeHandle(deferred.chr->shared_from_this());
        deferred.cb(chrHandle, deferred.connInfo, deferred.subVal);
      }
      break;
    }

    case ESP_GATTS_CONGEST_EVT:
      if (!param->congest.congested) {
        impl->retryIndications();
      }
      break;

    case ESP_GATTS_CONF_EVT:
    {
      uint16_t connId = param->conf.conn_id;
      uint16_t attrHandle = param->conf.handle;
      esp_gatt_status_t st = param->conf.status;
      std::shared_ptr<BLECharacteristic::Impl> chr;
      bool isIndication = false;
      bool wasPendingNotification = false;
      bool heldPendingNotification = false;
      {
        BLELockGuard lock(impl->mtx);
        if (BLECharacteristic::Impl *found = findCharByHandle(impl, attrHandle)) {
          chr = found->shared_from_this();
        }
        // Consume a submitted notify first: its CONF is local TX-complete and
        // arrives before the peer indication confirm. Preferring in-flight
        // indication would steal leftover notify CONFs after the next queued
        // indication is sent. A reservation that has not been handed to the
        // stack must still not steal an indication confirmation.
#if BLE_VALIDATION_HOOKS
        if (BLEHooks.gatt.holdNotifyCompletions.load(std::memory_order_relaxed)) {
          for (const auto &pending : impl->pendingNotifies) {
            if (pending.connHandle == connId && pending.attrHandle == attrHandle && pending.submitted > 0) {
              heldPendingNotification = true;
              break;
            }
          }
        }
#endif
        if (heldPendingNotification) {
          // Deterministic validation barrier: leave the accepted send pending
          // so the real disconnect path must terminate it.
        } else if (impl->consumePendingNotify(connId, attrHandle)) {
          wasPendingNotification = true;
          isIndication = false;
        } else if (auto *link = impl->indicationLink(connId); link && link->inFlight && link->inFlight->handle == attrHandle) {
          isIndication = true;
        }
      }

      if (heldPendingNotification) {
        break;
      }

      // ESP_GATT_CONGESTED: the PDU was queued anyway. For an indication the
      // confirmation still follows as a second CONF event.
      bool sent = st == ESP_GATT_OK || st == ESP_GATT_CONGESTED;
      if (!isIndication) {
        if (wasPendingNotification && chr) {
          if (!sent) {
            log_w("Server: notification on handle %u connId=%u failed, status=%d", attrHandle, connId, st);
          }
          chr->dispatchStatus(sent ? BLECharacteristic::SUCCESS_NOTIFY : BLECharacteristic::ERROR_GATT, sent ? 0 : st);
        }
      } else if (st == ESP_GATT_CONGESTED) {
        break;
      } else if (st == ESP_GATT_BUSY) {
        // The slot is held by an indication the queue did not send (e.g. the
        // stack's own Service Changed), whose confirmation raises no event here.
        if (impl->indicationBusy(connId, attrHandle, st)) {
          impl->scheduleBusyRetry();
        }
      } else {
        if (st != ESP_GATT_OK) {
          log_w("Server: indication on handle %u connId=%u failed, status=%d", attrHandle, connId, st);
        }
        impl->indicationDone(connId, attrHandle, (st == ESP_GATT_OK) ? BLECharacteristic::SUCCESS_INDICATE : BLECharacteristic::ERROR_INDICATE_FAILURE, st);
      }
      break;
    }

    default: break;
  }
}

// --------------------------------------------------------------------------
// handleGAP -- connection parameter updates
// --------------------------------------------------------------------------

/**
 * @brief GAP event handler for the server, currently connection parameter update completion.
 * @param event GAP event id.
 * @param param GAP event parameters; used for @c conn params in the update event.
 */
void BLEServer::Impl::handleGAP(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) {
  auto *impl = s_instance;
  if (!impl) {
    return;
  }

  switch (event) {
    case ESP_GAP_BLE_UPDATE_CONN_PARAMS_EVT:
    {
      if (param->update_conn_params.status != ESP_BT_STATUS_SUCCESS) {
        break;
      }

      BLEConnInfo connInfo;
      {
        BLELockGuard lock(impl->mtx);
        for (auto &entry : impl->connections) {
          if (entry.second.getAddress().equalsEspBdAddr(param->update_conn_params.bda)) {
            BLEConnInfoImpl::setConnParams(
              entry.second, param->update_conn_params.conn_int, param->update_conn_params.latency, param->update_conn_params.timeout
            );
            connInfo = entry.second;
            break;
          }
        }
      }
      if (connInfo) {
        impl->dispatchConnParamsUpdate(connInfo);
      }
      break;
    }
#if BLE5_SUPPORTED
    case ESP_GAP_BLE_READ_PHY_COMPLETE_EVT:
    {
      BTStatus st = (param->read_phy.status == ESP_BT_STATUS_SUCCESS) ? BTStatus::OK : BTStatus::Fail;
      if (st == BTStatus::OK) {
        BLELockGuard lock(impl->mtx);
        for (auto &entry : impl->connections) {
          if (entry.second.getAddress().equalsEspBdAddr(param->read_phy.bda)) {
            BLEConnInfoImpl::setPhy(entry.second, param->read_phy.tx_phy, param->read_phy.rx_phy);
            impl->pendingTxPhy = static_cast<BLEPhy>(param->read_phy.tx_phy);
            impl->pendingRxPhy = static_cast<BLEPhy>(param->read_phy.rx_phy);
            break;
          }
        }
      }
      impl->phySync.give(st);
      break;
    }
    case ESP_GAP_BLE_PHY_UPDATE_COMPLETE_EVT:
    {
      BTStatus st = (param->phy_update.status == ESP_BT_STATUS_SUCCESS) ? BTStatus::OK : BTStatus::Fail;
      if (st == BTStatus::OK) {
        BLELockGuard lock(impl->mtx);
        for (auto &entry : impl->connections) {
          if (entry.second.getAddress().equalsEspBdAddr(param->phy_update.bda)) {
            BLEConnInfoImpl::setPhy(entry.second, param->phy_update.tx_phy, param->phy_update.rx_phy);
            break;
          }
        }
      }
      impl->phySync.give(st);
      break;
    }
    case ESP_GAP_BLE_SET_PKT_LENGTH_COMPLETE_EVT:
      // Completion has no BDA; only one dataLenSync waiter is in flight at a time.
      impl->dataLenSync.give(param->pkt_data_length_cmpl.status == ESP_BT_STATUS_SUCCESS ? BTStatus::OK : BTStatus::Fail);
      break;
#endif /* BLE5_SUPPORTED */
#if BLE_SMP_SUPPORTED
    case ESP_GAP_BLE_KEY_EVT:
    {
      const esp_bd_addr_t &keyBda = param->ble_security.ble_key.bd_addr;
      const bool hasPidStatic =
        (param->ble_security.ble_key.key_type == ESP_LE_KEY_PID && !isZeroBdAddr(param->ble_security.ble_key.p_key_value.pid_key.static_addr));
      const esp_bd_addr_t &pidStatic = param->ble_security.ble_key.p_key_value.pid_key.static_addr;

      struct PendingRpaCheck {
        uint16_t connId = 0;
        esp_bd_addr_t otaBda = {};
      };
      std::vector<PendingRpaCheck> unresolved;
      bool matchedAny = false;
      {
        BLELockGuard lock(impl->mtx);
        if (!impl->active) {
          break;
        }
        for (auto &st : impl->smpConnStates) {
          const BLEConnInfo *ci = impl->connFind(st.connId);
          if (!ci) {
            continue;
          }
          bool matched = smpConnStateMatchesLocked(st, ci, keyBda, keyBda);
          if (!matched && hasPidStatic) {
            matched = smpConnStateMatchesLocked(st, ci, pidStatic, pidStatic);
          }
          if (matched) {
            st.keyExchanged = true;
            if (hasPidStatic) {
              memcpy(st.idBda, pidStatic, sizeof(esp_bd_addr_t));
              st.hasIdBda = true;
            }
            matchedAny = true;
          } else if (!st.hasIdBda) {
            PendingRpaCheck item;
            item.connId = st.connId;
            memcpy(item.otaBda, st.otaBda, sizeof(esp_bd_addr_t));
            unresolved.push_back(item);
          }
        }
      }
      if (!matchedAny && !unresolved.empty()) {
        esp_bd_addr_t keyCanonical = {};
        BLEServerInternal::resolveBondedCccdPeer(keyBda, keyCanonical);
        std::vector<std::pair<uint16_t, esp_bd_addr_t>> resolvedConns;
        resolvedConns.reserve(unresolved.size());
        for (const auto &u : unresolved) {
          std::pair<uint16_t, esp_bd_addr_t> entry{};
          entry.first = u.connId;
          BLEServerInternal::resolveBondedCccdPeer(u.otaBda, entry.second);
          resolvedConns.push_back(entry);
        }
        BLELockGuard lock(impl->mtx);
        if (impl->active) {
          for (auto &st : impl->smpConnStates) {
            const BLEConnInfo *ci = impl->connFind(st.connId);
            if (!ci) {
              continue;
            }
            for (const auto &rc : resolvedConns) {
              if (rc.first == st.connId && memcmp(rc.second, st.otaBda, sizeof(esp_bd_addr_t)) != 0) {
                memcpy(st.idBda, rc.second, sizeof(esp_bd_addr_t));
                st.hasIdBda = true;
                break;
              }
            }
            bool matched = smpConnStateMatchesLocked(st, ci, keyBda, keyCanonical);
            if (!matched && hasPidStatic) {
              matched = smpConnStateMatchesLocked(st, ci, pidStatic, pidStatic);
            }
            if (matched) {
              st.keyExchanged = true;
              if (hasPidStatic) {
                memcpy(st.idBda, pidStatic, sizeof(esp_bd_addr_t));
                st.hasIdBda = true;
              }
            }
          }
        }
      }
      break;
    }

    // The peer's identity is known once pairing/encryption completes, reported
    // here as AUTH_CMPL. Fire onIdentity for the matching link on success, and
    // either persist CCCDs (fresh pairing / re-pairing) or restore persisted
    // CCCDs (bonded LTK re-encryption). Subscriber tables are updated before
    // securityGapHook runs so onAuthenticationComplete and
    // waitForAuthenticationComplete() see the restored subscriptions, while
    // onSubscribe callbacks are dispatched immediately after securityGapHook
    // (handlePostSecurityGAP) to match NimBLE's IDENT -> AUTH -> SUB_* order.
    case ESP_GAP_BLE_AUTH_CMPL_EVT:
    {
      const esp_bd_addr_t &authBda = param->ble_security.auth_cmpl.bd_addr;
      const bool authSuccess = param->ble_security.auth_cmpl.success;
      const bool bonded = (param->ble_security.auth_cmpl.auth_mode & ESP_LE_AUTH_BOND) != 0;
      esp_bd_addr_t canonicalBda = {};
      BLEServerInternal::resolveBondedCccdPeer(authBda, canonicalBda);

      struct UnresolvedConn {
        uint16_t connId = 0;
        esp_bd_addr_t otaBda = {};
      };
      std::vector<UnresolvedConn> unresolved;
      {
        BLELockGuard lock(impl->mtx);
        bool directMatch = false;
        for (const auto &entry : impl->connections) {
          const SmpConnState *st = findSmpConnStateLocked(impl, entry.first);
          if ((st && smpConnStateMatchesLocked(*st, &entry.second, authBda, canonicalBda)) || entry.second.getAddress().equalsEspBdAddr(authBda)
              || entry.second.getAddress().equalsEspBdAddr(canonicalBda)) {
            directMatch = true;
            break;
          }
          if (st && !st->hasIdBda) {
            UnresolvedConn u;
            u.connId = st->connId;
            memcpy(u.otaBda, st->otaBda, sizeof(esp_bd_addr_t));
            unresolved.push_back(u);
          }
        }
        if (directMatch) {
          unresolved.clear();
        }
      }
      if (!unresolved.empty()) {
        std::vector<std::pair<uint16_t, esp_bd_addr_t>> resolved;
        resolved.reserve(unresolved.size());
        for (const auto &u : unresolved) {
          std::pair<uint16_t, esp_bd_addr_t> r{};
          r.first = u.connId;
          BLEServerInternal::resolveBondedCccdPeer(u.otaBda, r.second);
          resolved.push_back(r);
        }
        BLELockGuard lock(impl->mtx);
        for (const auto &r : resolved) {
          if (SmpConnState *st = findSmpConnStateLocked(impl, r.first)) {
            if (!st->hasIdBda && memcmp(r.second, st->otaBda, sizeof(esp_bd_addr_t)) != 0) {
              memcpy(st->idBda, r.second, sizeof(esp_bd_addr_t));
              st->hasIdBda = true;
            }
          }
        }
      }

      bool hadKeyExchange = false;
      bool foundConn = false;
      bool canPersist = false;
      uint16_t connId = 0;
      BLEConnInfo connInfo;
      std::vector<PersistedCccdEntry> entries;
      {
        BLELockGuard lock(impl->mtx);
        for (auto &entry : impl->connections) {
          SmpConnState *st = findSmpConnStateLocked(impl, entry.first);
          const bool connMatched = (st && smpConnStateMatchesLocked(*st, &entry.second, authBda, canonicalBda))
                                   || entry.second.getAddress().equalsEspBdAddr(authBda) || entry.second.getAddress().equalsEspBdAddr(canonicalBda);
          if (!connMatched) {
            continue;
          }
          if (st) {
            hadKeyExchange = st->keyExchanged;
            st->keyExchanged = false;
          }
          if (authSuccess) {
            BLEConnInfoImpl::setAddressType(entry.second, static_cast<BTAddress::Type>(param->ble_security.auth_cmpl.addr_type));
            BLEConnInfoImpl::updateSecurityFromAuthComplete(entry.second, param->ble_security.auth_cmpl.auth_mode);
            connId = entry.first;
            connInfo = entry.second;
            foundConn = true;
            if (bonded && hadKeyExchange && impl->active) {
              entries = snapshotConnSubscriptionsLocked(impl, connId);
              canPersist = true;
            }
          }
          break;
        }
      }

      if (!authSuccess) {
        BLEServerInternal::pruneOrphanedBondedCccds();
        break;
      }

      if (foundConn) {
        impl->dispatchIdentityResolved(connInfo);
      }

      if (!bonded) {
        BLEServerInternal::pruneOrphanedBondedCccds();
        break;
      }

      if (hadKeyExchange) {
        // Bonding established (fresh pairing or re-pairing) on a live server link:
        // persist this connection's active CCCDs, overwriting or erasing any prior
        // bond's CCCDs. Never touch NVS when no active server link matched AUTH_CMPL
        // or if BLE.end() deactivated the server concurrently.
        if (canPersist) {
          {
            BLELockGuard lock(impl->mtx);
            if (!impl->active) {
              canPersist = false;
            } else if (impl->connFind(connId)) {
              entries = snapshotConnSubscriptionsLocked(impl, connId);
            }
          }
          if (canPersist) {
            saveBondedCccds(canonicalBda, entries);
            BLEServerInternal::pruneOrphanedBondedCccds();
          }
        }
      } else if (foundConn) {
        // Bonding restored (LTK re-encryption on reconnect): load persisted CCCDs.
        std::vector<PersistedCccdEntry> entries;
        loadBondedCccds(canonicalBda, entries);
        if (!entries.empty()) {
          BLELockGuard lock(impl->mtx);
          if (impl->active && impl->connFind(connId)) {
            for (const auto &persisted : entries) {
              for (auto &svc : impl->services) {
                bool matched = false;
                for (auto &chr : svc->characteristics) {
                  if (chr->handle != persisted.attrHandle) {
                    continue;
                  }
                  matched = true;
                  uint16_t allowed = 0;
                  if (chr->properties & BLEProperty::Notify) {
                    allowed |= BLE_CCCD_NOTIFY;
                  }
                  if (chr->properties & BLEProperty::Indicate) {
                    allowed |= BLE_CCCD_INDICATE;
                  }
                  const uint16_t subVal = static_cast<uint16_t>(persisted.subVal & allowed);
                  if (subVal == 0) {
                    break;
                  }
                  bool alreadySubscribed = false;
                  for (const auto &kv : chr->subscribers) {
                    if (kv.first == connId) {
                      alreadySubscribed = true;
                      break;
                    }
                  }
                  if (!alreadySubscribed) {
                    chr->subscribers.emplace_back(connId, subVal);
                    impl->pendingRestoredSubscribes.push_back({connId, chr, subVal});
                  }
                  break;
                }
                if (matched) {
                  break;
                }
              }
            }
          }
        }
      }
      break;
    }
#endif /* BLE_SMP_SUPPORTED */
    default: break;
  }
}

#if BLE_SMP_SUPPORTED
void BLEServer::Impl::handlePostSecurityGAP(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t * /*param*/) {
  if (event != ESP_GAP_BLE_AUTH_CMPL_EVT) {
    return;
  }
  auto *impl = s_instance;
  if (!impl) {
    return;
  }

  struct ReadySubscribe {
    std::shared_ptr<BLECharacteristic::Impl> chr;
    BLEConnInfo connInfo;
    uint16_t subVal = 0;
  };
  std::vector<ReadySubscribe> ready;
  {
    BLELockGuard lock(impl->mtx);
    if (!impl->pendingRestoredSubscribes.empty()) {
      ready.reserve(impl->pendingRestoredSubscribes.size());
      if (impl->active) {
        for (auto &item : impl->pendingRestoredSubscribes) {
          if (BLEConnInfo *ci = impl->connFind(item.connId)) {
            ready.push_back({std::move(item.chr), *ci, item.subVal});
          }
        }
      }
      impl->pendingRestoredSubscribes.clear();
    }
  }

  for (auto &item : ready) {
    BLECharacteristic::SubscribeHandler subCb;
    {
      BLELockGuard lock(item.chr->mtx);
      subCb = item.chr->onSubscribeCb;
    }
    if (subCb) {
      auto chrHandle = BLECharacteristicImplCommon::makeHandle(item.chr);
      subCb(chrHandle, item.connInfo, item.subVal);
    }
  }
}
#endif /* BLE_SMP_SUPPORTED */

// --------------------------------------------------------------------------
// GATTS app registration (used by BLEClass::createServer in BLE.bluedroid.cpp)
// --------------------------------------------------------------------------

bool bluedroidRegisterGattsApp(const std::shared_ptr<BLEServer::Impl> &server) {
  server->regSync.take();
  esp_err_t err = esp_ble_gatts_app_register(server->appId);
  if (err != ESP_OK) {
    log_e("esp_ble_gatts_app_register: %s", esp_err_to_name(err));
    return false;
  }
  BTStatus st = server->regSync.wait(5000);
  if (st != BTStatus::OK) {
    log_e("GATTS app registration failed/timeout");
    return false;
  }
  return true;
}

// --------------------------------------------------------------------------
// Dynamic service removal (esp_ble_gatts_delete_service)
// --------------------------------------------------------------------------

// Uses esp_ble_gatts_delete_service and clears local handles, instead of a NimBLE-wide
// ble_gatts_reset and full re-register of every service.
BTStatus BLEServerInternal::removeService(BLEServer::Impl *impl, std::shared_ptr<BLEService::Impl> svc) {
  if (!impl || !svc) {
    return BTStatus::InvalidState;
  }

  bool inList = false;
  {
    BLELockGuard lock(impl->mtx);
    if (impl->hasPendingNotifications(svc.get())) {
      log_w("Server: cannot remove a service with pending notifications");
      return BTStatus::Busy;
    }
    for (auto &s : impl->services) {
      if (s.get() == svc.get()) {
        inList = true;
        break;
      }
    }
  }
  if (!inList) {
    return BTStatus::InvalidState;
  }

  // Failed registration can leave a native service handle even though
  // started was never set. Delete every native service; only handle-less
  // staged services can be detached locally.
  if (svc->handle == 0 || impl->gattsIf == ESP_GATT_IF_NONE) {
    {
      BLELockGuard lock(impl->mtx);
      for (auto it = impl->services.begin(); it != impl->services.end(); ++it) {
        if (it->get() == svc.get()) {
          impl->services.erase(it);
          break;
        }
      }
    }
    BLEGattInternal::detachLocalService(svc);
    return BTStatus::OK;
  }

  impl->createSync.take();
  esp_err_t err = esp_ble_gatts_delete_service(svc->handle);
  if (err != ESP_OK) {
    impl->createSync.give(BTStatus::Fail);
    log_e("esp_ble_gatts_delete_service: %s", esp_err_to_name(err));
    return BTStatus::Fail;
  }
  BTStatus st = impl->createSync.wait(5000);
  if (st != BTStatus::OK) {
    log_e("Server: delete service failed or timed out");
    return st;
  }

  {
    BLELockGuard lock(impl->mtx);
    for (auto it = impl->services.begin(); it != impl->services.end(); ++it) {
      if (it->get() == svc.get()) {
        impl->services.erase(it);
        break;
      }
    }
  }
  BLEGattInternal::detachLocalService(svc);
  return BTStatus::OK;
}

#else /* !BLE_GATT_SERVER_SUPPORTED -- backend hook stub */

#include "core/BLEBackend.h"

BTStatus BLEServerInternal::removeService(BLEServer::Impl *, std::shared_ptr<BLEService::Impl>) {
  return BTStatus::NotSupported;
}

#endif /* BLE_GATT_SERVER_SUPPORTED */

#endif /* BLE_BLUEDROID */
