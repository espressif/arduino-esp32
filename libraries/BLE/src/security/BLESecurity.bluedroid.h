/*
 * Copyright 2017-2026 Espressif Systems (Shanghai) PTE LTD
 * Copyright 2017 chegewara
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

#pragma once

#include "security/BLESecurity.h"
#include "security/BLESecurityImpl.h"
#include "core/BLEMutex.h"

#if BLE_BLUEDROID

#include <esp_gap_ble_api.h>

/**
 * @brief Bluedroid security implementation (@c BLESecurity::Impl).
 *
 * Defined in a @c .bluedroid.* file, so everything here is Bluedroid-specific; it inherits the
 * stack-agnostic @c BLESecurityImplCommon (shared config + pairing hooks), giving one uniform
 * @c impl.member type. Layer is disclosed by file/type: members on @c BLESecurity::Impl are
 * Bluedroid, members on @c BLESecurityImplCommon are shared.
 *
 * Passkey Entry (both roles) uses the shared BLESecurityImplCommon helpers
 * (resolvePasskeyForInput / notifyPasskeyDisplay); the Bluedroid stack supplies the
 * displayed value, so there is no backend-specific display resolver here.
 */
struct BLESecurity::Impl : BLESecurityImplCommon {
  using KeyDist = BLESecurity::KeyDist;

  /// Bridges @c esp_ble_remove_bond_device (async) to the blocking public
  /// @c deleteBond / @c deleteAllBonds APIs. Signaled from
  /// @c ESP_GAP_BLE_REMOVE_BOND_DEV_COMPLETE_EVT only when the completed
  /// address matches the armed synchronous waiter (@c bondWaitArmed).
  /// @c bondOpMtx serializes synchronous callers across tasks so two concurrent
  /// removals cannot overwrite or disarm each other's waiter (never taken on @c BTC_TASK).
  BLESharedMutex bondOpMtx;
  BLESync bondSync{"bondSync"};
  bool bondWaitArmed = false;
  esp_bd_addr_t bondWaitBda = {};
  esp_bd_addr_t bondWaitCanonicalBda = {};

  void armBondWait(const esp_bd_addr_t bda, const esp_bd_addr_t canonicalBda);
  void disarmBondWait();
  bool giveBondWaitIfMatching(const esp_bd_addr_t completedBda, BTStatus status);
  void resetSessionState();

  /// @brief Bluedroid-specific: GAP security event dispatch (routed from BLE.bluedroid.cpp via
  /// @c bluedroidSecurityHandleGAP). Static because the stack calls it by function pointer.
  static void handleGAP(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param);

  /// @brief Bluedroid-specific: push the current config into the Bluedroid stack
  /// (@c esp_ble_gap_set_security_param).
  void applySecurityParams();
};

#if BLE_SMP_SUPPORTED
namespace BLESecurityInternal {

/// Resolves @a bda against the Bluedroid bond list (exact bond address, peer static identity
/// address, or RPA resolved via the peer's IRK) and copies the canonical identity address into
/// @a outCanonicalIdentity (falling back to @a bda if unbonded).
bool resolveBondedPeer(const esp_bd_addr_t bda, esp_bd_addr_t outCanonicalIdentity);

}  // namespace BLESecurityInternal
#endif /* BLE_SMP_SUPPORTED */

#endif /* BLE_BLUEDROID */
