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

/**
 * @file BLESecurity.bluedroid.cpp
 * @brief BLE stack security parameters, GAP security events, and bond management (Bluedroid / BLE_SMP_SUPPORTED).
 *
 * Spec references:
 *  - BT Core Spec v5.x, Vol 3, Part H (SMP — Security Manager Protocol).
 *  - §2.3.2   — I/O capability definitions: DisplayOnly=0, DisplayYesNo=1,
 *               KeyboardOnly=2, NoInputNoOutput=3 (None), KeyboardDisplay=4.
 *  - §2.3.3   — Association model selection table based on combined IO capabilities.
 *  - §2.3.5.2 — Passkey Entry: passkey is 6-digit decimal (0–999 999).
 *  - §2.3.5.6 — Numeric Comparison: both devices display and the user must confirm.
 *  - §3.5.1   — Pairing Request/Response Authentication Requirements flags:
 *               Bonding_Flags [1:0], MITM [2], SC [3], Keypress [4], CT2 [5].
 *  - §3.6.1   — Key Distribution/Generation field bits:
 *               EncKey=0x01, IdKey=0x02, SignKey=0x04, LinkKey=0x08.
 */

#include "core/BLEGuards.h"
#include "core/BLEAddressUtil.h"
#if BLE_BLUEDROID

#if BLE_SMP_SUPPORTED

#include "BLE.h"

#include "BLE.bluedroid.h"
#include "security/BLESecurity.bluedroid.h"
#if BLE_GATT_SERVER_SUPPORTED
#include "server/BLEServer.bluedroid.h"
#endif
#include "core/BLEImplHelpers.h"
#include "core/BLESync.h"
#include "core/BLEMutex.h"
#include "core/BLEValidationHooks.h"
#include "types/BLEConnInfoData.h"
#include "types/BLEConnInfo.bluedroid.h"
#include "esp32-hal-log.h"

#include <esp_gap_ble_api.h>
#include <esp_random.h>
#include <cstring>
#include <vector>

extern "C" {
struct BluedroidSmpEnc {
  uint8_t status;
  uint8_t paramLen;
  uint16_t opcode;
  uint8_t paramBuf[16];
};
static_assert(sizeof(BluedroidSmpEnc) == 20, "BluedroidSmpEnc must match tSMP_ENC");

uint8_t SMP_Encrypt(uint8_t *key, uint8_t keyLen, uint8_t *plainText, uint8_t ptLen, BluedroidSmpEnc *pOut);
}

namespace {

bool isZeroBdAddr(const esp_bd_addr_t bda) {
  for (size_t i = 0; i < sizeof(esp_bd_addr_t); ++i) {
    if (bda[i] != 0) {
      return false;
    }
  }
  return true;
}

bool isResolvablePrivateAddress(const esp_bd_addr_t bda) {
  return (bda[0] & 0xC0) == 0x40;
}

bool rpaMatchesIrk(const esp_bd_addr_t rpa, const esp_bt_octet16_t irk) {
  if (!isResolvablePrivateAddress(rpa)) {
    return false;
  }
  bool nonZeroIrk = false;
  for (size_t i = 0; i < sizeof(esp_bt_octet16_t); ++i) {
    if (irk[i] != 0) {
      nonZeroIrk = true;
      break;
    }
  }
  if (!nonZeroIrk) {
    return false;
  }
  // Bluedroid's esp_bd_addr_t is MSB-first (rpa[0..2] = prand, rpa[3..5] = hash),
  // while SMP_Encrypt takes/returns LSB-first bytes (see btm_ble_addr_resolvable
  // in esp-idf btm_ble_addr.c).
  uint8_t prand[3] = {rpa[2], rpa[1], rpa[0]};
  uint8_t localHash[3] = {rpa[5], rpa[4], rpa[3]};
  uint8_t irkCopy[16];
  memcpy(irkCopy, irk, sizeof(irkCopy));
  BluedroidSmpEnc enc = {};
  if (!SMP_Encrypt(irkCopy, sizeof(irkCopy), prand, sizeof(prand), &enc)) {
    return false;
  }
  return memcmp(enc.paramBuf, localHash, sizeof(localHash)) == 0;
}

bool isBluedroidCallbackTask() {
  const char *taskName = pcTaskGetName(nullptr);
  return taskName && strcmp(taskName, "BTC_TASK") == 0;
}

}  // namespace

void BLESecurity::Impl::armBondWait(const esp_bd_addr_t bda, const esp_bd_addr_t canonicalBda) {
  BLELockGuard lock(mtx);
  memcpy(bondWaitBda, bda, sizeof(esp_bd_addr_t));
  memcpy(bondWaitCanonicalBda, canonicalBda, sizeof(esp_bd_addr_t));
  bondWaitArmed = true;
  bondSync.take();
}

void BLESecurity::Impl::disarmBondWait() {
  BLELockGuard lock(mtx);
  bondWaitArmed = false;
  memset(bondWaitBda, 0, sizeof(esp_bd_addr_t));
  memset(bondWaitCanonicalBda, 0, sizeof(esp_bd_addr_t));
}

bool BLESecurity::Impl::giveBondWaitIfMatching(const esp_bd_addr_t completedBda, BTStatus status) {
  BLELockGuard lock(mtx);
  if (!bondWaitArmed
      || (memcmp(bondWaitBda, completedBda, sizeof(esp_bd_addr_t)) != 0 && memcmp(bondWaitCanonicalBda, completedBda, sizeof(esp_bd_addr_t)) != 0)) {
    return false;
  }
  bondWaitArmed = false;
  memset(bondWaitBda, 0, sizeof(esp_bd_addr_t));
  memset(bondWaitCanonicalBda, 0, sizeof(esp_bd_addr_t));
  bondSync.give(status);
  return true;
}

void BLESecurity::Impl::resetSessionState() {
  BLELockGuard lock(mtx);
  bondWaitArmed = false;
  memset(bondWaitBda, 0, sizeof(esp_bd_addr_t));
  memset(bondWaitCanonicalBda, 0, sizeof(esp_bd_addr_t));
}

bool BLESecurityInternal::resolveBondedPeer(const esp_bd_addr_t bda, esp_bd_addr_t outCanonicalIdentity) {
  memcpy(outCanonicalIdentity, bda, sizeof(esp_bd_addr_t));
  int num = esp_ble_get_bond_device_num();
  if (num <= 0) {
    return false;
  }
  std::vector<esp_ble_bond_dev_t> devList(num);
  if (esp_ble_get_bond_device_list(&num, devList.data()) != ESP_OK) {
    return false;
  }
  for (int i = 0; i < num; ++i) {
    const auto &dev = devList[i];
    const bool hasPid = (dev.bond_key.key_mask & ESP_BLE_ID_KEY_MASK) != 0;
    const bool hasStaticAddr = hasPid && !isZeroBdAddr(dev.bond_key.pid_key.static_addr);
    const bool matchBondAddr = (memcmp(bda, dev.bd_addr, sizeof(esp_bd_addr_t)) == 0);
    const bool matchPidAddr = hasStaticAddr && (memcmp(bda, dev.bond_key.pid_key.static_addr, sizeof(esp_bd_addr_t)) == 0);
    const bool matchRpa = hasPid && !matchBondAddr && !matchPidAddr && rpaMatchesIrk(bda, dev.bond_key.pid_key.irk);
    if (matchBondAddr || matchPidAddr || matchRpa) {
      memcpy(outCanonicalIdentity, hasStaticAddr ? dev.bond_key.pid_key.static_addr : dev.bd_addr, sizeof(esp_bd_addr_t));
      return true;
    }
  }
  return false;
}

// BLESecurityImplCommon::s_instance is defined once in BLESecurity.cpp (shared base).

// API contract is documented on the declarations in the public BLE*.h headers; the definitions below carry implementation notes only.

/**
 * @brief Configures the Bluedroid stack SMP parameters to match the current @c Impl fields.
 * @note IO capability values map to SMP Pairing Request/Response IO_Capability field
 *       (BT Core Spec v5.x, Vol 3, Part H, §2.3.2, Table 2.7):
 *       DisplayOnly (spec 0x00 → ESP_IO_CAP_OUT), DisplayYesNo (0x01 → ESP_IO_CAP_IO),
 *       KeyboardOnly (0x02 → ESP_IO_CAP_IN), NoInputNoOutput (0x03 → ESP_IO_CAP_NONE),
 *       KeyboardDisplay (0x04 → ESP_IO_CAP_KBDISP).
 *       Authentication Requirements flags (Vol 3, Part H, §3.5.1):
 *       Bonding_Flags=ESP_LE_AUTH_BOND, MITM=ESP_LE_AUTH_REQ_MITM,
 *       Secure Connections=ESP_LE_AUTH_REQ_SC_ONLY.
 *       Key distribution bits (Vol 3, Part H, §3.6.1):
 *       EncKey=ESP_BLE_ENC_KEY_MASK, IdKey=ESP_BLE_ID_KEY_MASK,
 *       SignKey=ESP_BLE_CSR_KEY_MASK, LinkKey=ESP_BLE_LINK_KEY_MASK.
 */
void BLESecurity::Impl::applySecurityParams() {
  // mitm/ioCap/passKeyIsStatic/passKey/keySize come from the BLESecurityImplCommon base;
  // bonding/secureConnection/*Keys are Bluedroid's.

  esp_ble_auth_req_t authReq = ESP_LE_AUTH_NO_BOND;
  if (bonding) {
    authReq = static_cast<esp_ble_auth_req_t>(authReq | ESP_LE_AUTH_BOND);
  }
  if (mitm) {
    authReq = static_cast<esp_ble_auth_req_t>(authReq | ESP_LE_AUTH_REQ_MITM);
  }
  if (secureConnection) {
    authReq = static_cast<esp_ble_auth_req_t>(authReq | ESP_LE_AUTH_REQ_SC_ONLY);
  }

  esp_ble_io_cap_t espIoCap;
  switch (ioCap) {
    case BLEIOCapability::DisplayOnly:     espIoCap = ESP_IO_CAP_OUT; break;
    case BLEIOCapability::DisplayYesNo:    espIoCap = ESP_IO_CAP_IO; break;
    case BLEIOCapability::KeyboardOnly:    espIoCap = ESP_IO_CAP_IN; break;
    case BLEIOCapability::KeyboardDisplay: espIoCap = ESP_IO_CAP_KBDISP; break;
    default:                               espIoCap = ESP_IO_CAP_NONE; break;
  }

  uint8_t initKeyDist = 0;
  if (static_cast<uint8_t>(initiatorKeys) & static_cast<uint8_t>(KeyDist::EncKey)) {
    initKeyDist |= ESP_BLE_ENC_KEY_MASK;
  }
  if (static_cast<uint8_t>(initiatorKeys) & static_cast<uint8_t>(KeyDist::IdKey)) {
    initKeyDist |= ESP_BLE_ID_KEY_MASK;
  }
  if (static_cast<uint8_t>(initiatorKeys) & static_cast<uint8_t>(KeyDist::SignKey)) {
    initKeyDist |= ESP_BLE_CSR_KEY_MASK;
  }
  if (static_cast<uint8_t>(initiatorKeys) & static_cast<uint8_t>(KeyDist::LinkKey)) {
    initKeyDist |= ESP_BLE_LINK_KEY_MASK;
  }

  uint8_t rspKeyDist = 0;
  if (static_cast<uint8_t>(responderKeys) & static_cast<uint8_t>(KeyDist::EncKey)) {
    rspKeyDist |= ESP_BLE_ENC_KEY_MASK;
  }
  if (static_cast<uint8_t>(responderKeys) & static_cast<uint8_t>(KeyDist::IdKey)) {
    rspKeyDist |= ESP_BLE_ID_KEY_MASK;
  }
  if (static_cast<uint8_t>(responderKeys) & static_cast<uint8_t>(KeyDist::SignKey)) {
    rspKeyDist |= ESP_BLE_CSR_KEY_MASK;
  }
  if (static_cast<uint8_t>(responderKeys) & static_cast<uint8_t>(KeyDist::LinkKey)) {
    rspKeyDist |= ESP_BLE_LINK_KEY_MASK;
  }

  esp_err_t err;
  if (passKeyIsStatic) {
    err = esp_ble_gap_set_security_param(ESP_BLE_SM_SET_STATIC_PASSKEY, &passKey, sizeof(uint32_t));
    if (err != ESP_OK) {
      log_e("esp_ble_gap_set_security_param(STATIC_PASSKEY): %s", esp_err_to_name(err));
    }
  }

  err = esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE, &authReq, sizeof(authReq));
  if (err != ESP_OK) {
    log_e("esp_ble_gap_set_security_param(AUTHEN_REQ_MODE): %s", esp_err_to_name(err));
  }
  err = esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &espIoCap, sizeof(espIoCap));
  if (err != ESP_OK) {
    log_e("esp_ble_gap_set_security_param(IOCAP_MODE): %s", esp_err_to_name(err));
  }
  err = esp_ble_gap_set_security_param(ESP_BLE_SM_MAX_KEY_SIZE, &keySize, sizeof(keySize));
  if (err != ESP_OK) {
    log_e("esp_ble_gap_set_security_param(MAX_KEY_SIZE): %s", esp_err_to_name(err));
  }
  err = esp_ble_gap_set_security_param(ESP_BLE_SM_SET_INIT_KEY, &initKeyDist, sizeof(initKeyDist));
  if (err != ESP_OK) {
    log_e("esp_ble_gap_set_security_param(SET_INIT_KEY): %s", esp_err_to_name(err));
  }
  err = esp_ble_gap_set_security_param(ESP_BLE_SM_SET_RSP_KEY, &rspKeyDist, sizeof(rspKeyDist));
  if (err != ESP_OK) {
    log_e("esp_ble_gap_set_security_param(SET_RSP_KEY): %s", esp_err_to_name(err));
  }
  uint8_t oobSupport = 0;
#if BLE_VALIDATION_HOOKS
  if (BLEHooks.security.advertiseOob.load(std::memory_order_relaxed)) {
    oobSupport = 1;
  }
#endif
  err = esp_ble_gap_set_security_param(ESP_BLE_SM_OOB_SUPPORT, &oobSupport, sizeof(oobSupport));
  if (err != ESP_OK) {
    log_e("esp_ble_gap_set_security_param(OOB_SUPPORT): %s", esp_err_to_name(err));
  }
}

#if ARDUHAL_LOG_LEVEL >= ARDUHAL_LOG_LEVEL_WARN
/**
 * @brief Names an SMP pairing failure reason for logging.
 * @param reason fail_reason from ESP_GAP_BLE_AUTH_CMPL_EVT.
 * @return Static description, or "unknown reason" for codes outside the enum.
 * @note The first block is the Pairing Failed reason codes from BT Core Spec
 *       v5.x, Vol 3, Part H, §3.5.5; the rest are Bluedroid-internal states
 *       that never travel on air.
 */
static const char *smpFailReasonName(esp_ble_auth_fail_rsn_t reason) {
  switch (reason) {
    case ESP_AUTH_SMP_PASSKEY_FAIL:            return "passkey entry failed";
    case ESP_AUTH_SMP_OOB_FAIL:                return "OOB data not available";
    case ESP_AUTH_SMP_PAIR_AUTH_FAIL:          return "authentication requirements cannot be met";
    case ESP_AUTH_SMP_CONFIRM_VALUE_FAIL:      return "confirm value mismatch";
    case ESP_AUTH_SMP_PAIR_NOT_SUPPORT:        return "pairing not supported by peer";
    case ESP_AUTH_SMP_ENC_KEY_SIZE:            return "encryption key size too short";
    case ESP_AUTH_SMP_INVALID_CMD:             return "SMP command not supported";
    case ESP_AUTH_SMP_UNKNOWN_ERR:             return "unspecified reason";
    case ESP_AUTH_SMP_REPEATED_ATTEMPT:        return "repeated attempts, pairing disallowed";
    case ESP_AUTH_SMP_INVALID_PARAMETERS:      return "invalid parameters";
    case ESP_AUTH_SMP_DHKEY_CHK_FAIL:          return "DHKey check failed";
    case ESP_AUTH_SMP_NUM_COMP_FAIL:           return "numeric comparison mismatch";
    case ESP_AUTH_SMP_BR_PARING_IN_PROGR:      return "BR/EDR pairing in progress";
    case ESP_AUTH_SMP_XTRANS_DERIVE_NOT_ALLOW: return "cross-transport key derivation not allowed";
    case ESP_AUTH_SMP_INTERNAL_ERR:            return "host internal error";
    case ESP_AUTH_SMP_UNKNOWN_IO:              return "unknown IO capability, no association model";
    case ESP_AUTH_SMP_INIT_FAIL:               return "pairing initiation failed";
    case ESP_AUTH_SMP_CONFIRM_FAIL:            return "host confirm value mismatch";
    case ESP_AUTH_SMP_BUSY:                    return "security request already pending";
    case ESP_AUTH_SMP_ENC_FAIL:                return "controller failed to start encryption";
    case ESP_AUTH_SMP_STARTED:                 return "pairing started";
    case ESP_AUTH_SMP_RSP_TIMEOUT:             return "SMP response timeout";
    case ESP_AUTH_SMP_DIV_NOT_AVAIL:           return "diversifier not available";
    case ESP_AUTH_SMP_UNSPEC_ERR:              return "host unspecified failure";
    case ESP_AUTH_SMP_CONN_TOUT:               return "connection timed out during pairing";
    default:                                   return "unknown reason";
  }
}
#endif

/**
 * @brief Dispatches Bluedroid GAP security events to the active @c Impl instance (passkey, confirm, security request, auth complete).
 * @param event GAP event identifier.
 * @param param Event parameters from the Bluedroid callback; must match @a event.
 */
void BLESecurity::Impl::handleGAP(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) {
  BLESecurity::Impl *sec = BLESecurity::Impl::instance();
  if (!sec) {
    return;
  }

  switch (event) {
    case ESP_GAP_BLE_PASSKEY_REQ_EVT:
    {
      // Passkey Entry — input role: this device must supply the passkey
      // displayed on the peer.  Shared resolver: PassKeyRequestHandler result, else
      // the configured passkey.
      // BT Core Spec v5.x, Vol 3, Part H, §2.3.5.2 (Passkey Entry protocol).
      BLEConnInfo conn = BLEConnInfoImpl::make(param->ble_security.ble_req.bd_addr);
      esp_ble_passkey_reply(param->ble_security.ble_req.bd_addr, true, sec->resolvePasskeyForInput(conn));
      break;
    }

    case ESP_GAP_BLE_PASSKEY_NOTIF_EVT:
    {
      // Passkey Entry — display role: display the passkey the Bluedroid stack
      // generated so the user can enter it on the peer. Unlike NimBLE, the value
      // comes from the stack event, not from us; only the callback dispatch is shared.
      // BT Core Spec v5.x, Vol 3, Part H, §2.3.5.2 (Passkey Entry protocol).
      BLEConnInfo conn = BLEConnInfoImpl::make(param->ble_security.key_notif.bd_addr);
      sec->notifyPasskeyDisplay(conn, param->ble_security.key_notif.passkey);
      break;
    }

    case ESP_GAP_BLE_NC_REQ_EVT:
    {
      // Numeric Comparison: both devices display a 6-digit value; the user
      // must confirm that the values match on both devices before authentication
      // proceeds.  Without a callback the pairing is auto-accepted (equivalent
      // to Just Works, no MitM protection).
      // BT Core Spec v5.x, Vol 3, Part H, §2.3.5.6 (Numeric Comparison protocol).
      BLEConnInfo conn = BLEConnInfoImpl::make(param->ble_security.key_notif.bd_addr);
      BLESecurity::ConfirmPassKeyHandler confirmCb;
      {
        BLELockGuard lock(sec->mtx);
        confirmCb = sec->confirmPassKeyCb;
      }
      bool accept = true;
      if (confirmCb) {
        accept = confirmCb(conn, param->ble_security.key_notif.passkey);
      }
      esp_ble_confirm_reply(param->ble_security.key_notif.bd_addr, accept);
      break;
    }

    case ESP_GAP_BLE_OOB_REQ_EVT:
    case ESP_GAP_BLE_SC_OOB_REQ_EVT:
    {
      // OOB is not supported. Do not reply with a zero TK: that is the public
      // Temporary Key and pairing would succeed (Vol 3, Part H, §2.3.5.4).
      // Drop the ACL so SMP aborts instead of hanging on a TK the application
      // cannot supply; Bluedroid emits ESP_GAP_BLE_AUTH_CMPL_EVT on link-down
      // to deliver the single failure notification (calling notifyAuthComplete
      // here as well fires the callback twice and races subsequent tests).
      log_w("Security: OOB not supported; failing pairing");
      if (esp_ble_gap_disconnect(param->ble_security.ble_req.bd_addr) != ESP_OK) {
        BLEConnInfo conn = BLEConnInfoImpl::make(param->ble_security.ble_req.bd_addr);
        sec->notifyAuthComplete(conn, false);
      }
      break;
    }

    case ESP_GAP_BLE_SEC_REQ_EVT:
    {
      // Security Request from the peer (peripheral requesting encryption).
      // The central may accept or reject; accepting triggers pairing/encryption.
      // BT Core Spec v5.x, Vol 3, Part H, §3.7.1 (Security Request PDU).
      BLEConnInfo conn = BLEConnInfoImpl::make(param->ble_security.ble_req.bd_addr);
      BLESecurity::SecurityRequestHandler secReqCb;
      {
        BLELockGuard lock(sec->mtx);
        secReqCb = sec->securityRequestCb;
      }
      bool accept = true;
      if (secReqCb) {
        accept = secReqCb(conn);
      }
      esp_ble_gap_security_rsp(param->ble_security.ble_req.bd_addr, accept);
      break;
    }

    case ESP_GAP_BLE_AUTH_CMPL_EVT:
    {
      // Pairing/authentication complete.  auth_cmpl.success indicates whether
      // the SMP procedure succeeded or failed (e.g. passkey mismatch, timeout).
      // BT Core Spec v5.x, Vol 3, Part H, §3.5 (Pairing Confirm/Random/DHKey).
      BLEConnInfo conn = BLEConnInfoImpl::make(param->ble_security.auth_cmpl.bd_addr, static_cast<BTAddress::Type>(param->ble_security.auth_cmpl.addr_type));
      bool success = param->ble_security.auth_cmpl.success;
      if (success) {
        BLEConnInfoImpl::updateSecurityFromAuthComplete(conn, param->ble_security.auth_cmpl.auth_mode);
      } else {
        // fail_reason carries the SMP Pairing Failed reason code (BT Core Spec
        // v5.x, Vol 3, Part H, 3.5.5). Without it a rejected pairing, a key
        // mismatch and a timeout all reach the application as a bare false.
        log_w(
          "Security: pairing with " ESP_BD_ADDR_STR " failed: %s (SMP reason=0x%02x)", ESP_BD_ADDR_HEX(param->ble_security.auth_cmpl.bd_addr),
          smpFailReasonName(param->ble_security.auth_cmpl.fail_reason), param->ble_security.auth_cmpl.fail_reason
        );
      }

      sec->notifyAuthComplete(conn, success);
      break;
    }

    case ESP_GAP_BLE_KEY_EVT:
    {
      log_d("BLE key type: %d", param->ble_security.ble_key.key_type);
      break;
    }

    case ESP_GAP_BLE_REMOVE_BOND_DEV_COMPLETE_EVT:
    {
      // Completes a matching blocking deleteBond / deleteAllBonds wait. Async
      // removals initiated from BTC_TASK do not arm bondSync, so matching the
      // completed peer address prevents an earlier callback removal from waking
      // a subsequent synchronous wait prematurely.
      BTStatus st = (param->remove_bond_dev_cmpl.status == ESP_BT_STATUS_SUCCESS) ? BTStatus::OK : BTStatus::Fail;
      if (st != BTStatus::OK) {
        log_w(
          "Security: remove bond complete status=%d addr=" ESP_BD_ADDR_STR, param->remove_bond_dev_cmpl.status,
          ESP_BD_ADDR_HEX(param->remove_bond_dev_cmpl.bd_addr)
        );
      }
      const bool matchedWaiter = sec->giveBondWaitIfMatching(param->remove_bond_dev_cmpl.bd_addr, st);
#if BLE_GATT_SERVER_SUPPORTED
      if (!matchedWaiter && st == BTStatus::OK) {
        BLEServerInternal::pruneOrphanedBondedCccds();
      }
#endif
      break;
    }

    default: break;
  }
}

// --------------------------------------------------------------------------
// Stack-specific BLESecurity methods
// --------------------------------------------------------------------------

void BLESecurity::setPassKey(bool isStatic, uint32_t pk) {
  BLE_CHECK_IMPL();
  BLELockGuard lock(impl.mtx);
  impl.passKeyIsStatic = isStatic;
  impl.passKey = pk;
  impl.applySecurityParams();
}

void BLESecurity::setStaticPassKey(uint32_t pk) {
  BLE_CHECK_IMPL();
  BLELockGuard lock(impl.mtx);
  impl.passKey = pk;
  impl.passKeyIsStatic = true;
  impl.applySecurityParams();
}

void BLESecurity::setRandomPassKey() {
  BLE_CHECK_IMPL();
  BLELockGuard lock(impl.mtx);
  impl.passKey = generateRandomPassKey();
  impl.passKeyIsStatic = true;
  impl.applySecurityParams();
}

BTStatus BLESecurity::deleteBond(const BTAddress &address) {
  if (!_impl || !BLE.isInitialized()) {
    log_w("Security: deleteBond called while BLE is not initialized");
    return BTStatus::InvalidState;
  }
  // esp_ble_remove_bond_device posts work to the BTC task and completes via
  // ESP_GAP_BLE_REMOVE_BOND_DEV_COMPLETE_EVT — wait so the public API is
  // synchronous (matching NimBLE's ble_gap_unpair), except when invoked on
  // BTC_TASK itself (e.g. inside onConnect) where waiting would self-deadlock.
  const bool wait = !isBluedroidCallbackTask();
  BLELockGuard bondOpLock(wait ? _impl->bondOpMtx.get() : nullptr);
  esp_bd_addr_t bda;
  BLEAddressUtil::toNative(address, bda);
  // Resolve the canonical identity address before Bluedroid deletes the bond
  // entry so RPA-paired peers still map to their persisted CCCD state (and so
  // ACL-teardown completions re-keyed under BLE_PERIPH_PSEUDO_ADDR_BOND match).
  esp_bd_addr_t canonicalBda = {};
  const bool wasBonded = BLESecurityInternal::resolveBondedPeer(bda, canonicalBda);
  if (!wait && !wasBonded) {
    return BTStatus::Fail;
  }
  if (wait) {
    _impl->armBondWait(bda, canonicalBda);
  }
#if BLE_VALIDATION_HOOKS
  if (wait && BLEHooks.security.injectStaleRemoveBondComplete.exchange(false, std::memory_order_acq_rel)) {
    esp_ble_gap_cb_param_t staleParam = {};
    const uint8_t staleBda[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    memcpy(staleParam.remove_bond_dev_cmpl.bd_addr, staleBda, sizeof(staleBda));
    staleParam.remove_bond_dev_cmpl.status = ESP_BT_STATUS_FAIL;
    BLESecurity::Impl::handleGAP(ESP_GAP_BLE_REMOVE_BOND_DEV_COMPLETE_EVT, &staleParam);
  }
#endif
  esp_err_t err = esp_ble_remove_bond_device(bda);
  if (err != ESP_OK) {
    log_e("Security: esp_ble_remove_bond_device for %s: %s", address.toString().c_str(), esp_err_to_name(err));
    if (wait) {
      _impl->disarmBondWait();
    }
    return BTStatus::Fail;
  }
  if (!wait) {
    return BTStatus::OK;
  }
  BTStatus st = _impl->bondSync.wait(5000);
  _impl->disarmBondWait();
  if (st == BTStatus::Timeout) {
    log_e("Security: deleteBond timed out waiting for remove-complete for %s", address.toString().c_str());
  }
#if BLE_GATT_SERVER_SUPPORTED
  if (st == BTStatus::OK) {
    BLEServerInternal::eraseBondedCccdsForPeer(bda, canonicalBda);
  }
#endif
  return st;
}

BTStatus BLESecurity::deleteAllBonds() {
  if (!_impl || !BLE.isInitialized()) {
    log_w("Security: deleteAllBonds called while BLE is not initialized");
    return BTStatus::InvalidState;
  }

  // Remove one-by-one and wait for each matching REMOVE_BOND_DEV_COMPLETE_EVT so
  // the store is empty by the time this returns (NimBLE ble_store_clear is sync),
  // except on BTC_TASK where waiting would self-deadlock.
  const bool wait = !isBluedroidCallbackTask();
  BLELockGuard bondOpLock(wait ? _impl->bondOpMtx.get() : nullptr);

  int num = esp_ble_get_bond_device_num();
#if BLE_VALIDATION_HOOKS
  if (BLEValidationHooks::consumeFailure(BLEHooks.security.bondNumQueryFailures)) {
    num = -1;
  }
#endif
  if (num < 0) {
    log_e("Security: esp_ble_get_bond_device_num failed (%d)", num);
    return BTStatus::Fail;
  }
  if (num == 0) {
#if BLE_GATT_SERVER_SUPPORTED
    BLEServerInternal::clearAllBondedCccds();
#endif
    return BTStatus::OK;
  }

  std::vector<esp_ble_bond_dev_t> devList(num);
  esp_err_t err = esp_ble_get_bond_device_list(&num, devList.data());
  if (err != ESP_OK) {
    log_e("Security: esp_ble_get_bond_device_list: %s", esp_err_to_name(err));
    return BTStatus::Fail;
  }

  bool allOk = true;
  for (int i = 0; i < num; i++) {
    esp_bd_addr_t canonicalBda = {};
    (void)BLESecurityInternal::resolveBondedPeer(devList[i].bd_addr, canonicalBda);
    if (wait) {
      _impl->armBondWait(devList[i].bd_addr, canonicalBda);
    }
    esp_err_t remErr = esp_ble_remove_bond_device(devList[i].bd_addr);
    if (remErr != ESP_OK) {
      log_w("Security: failed to remove bond device %d of %d: %s", i + 1, num, esp_err_to_name(remErr));
      if (wait) {
        _impl->disarmBondWait();
      }
      allOk = false;
      continue;
    }
    if (wait) {
      BTStatus st = _impl->bondSync.wait(5000);
      _impl->disarmBondWait();
      if (st != BTStatus::OK) {
        log_w("Security: remove bond device %d of %d did not complete: %s", i + 1, num, st.toString());
        allOk = false;
      }
    }
  }
#if BLE_GATT_SERVER_SUPPORTED
  if (wait) {
    if (allOk) {
      BLEServerInternal::clearAllBondedCccds();
    } else {
      BLEServerInternal::pruneOrphanedBondedCccds();
    }
  }
#endif
  return allOk ? BTStatus::OK : BTStatus::Fail;
}

std::vector<BTAddress> BLESecurity::getBondedDevices() const {
  std::vector<BTAddress> result;
  if (!_impl || !BLE.isInitialized()) {
    return result;
  }

  int num = esp_ble_get_bond_device_num();
  if (num <= 0) {
    return result;
  }

  std::vector<esp_ble_bond_dev_t> devList(num);
  esp_err_t err = esp_ble_get_bond_device_list(&num, devList.data());
  if (err != ESP_OK) {
    return result;
  }

  for (int i = 0; i < num; i++) {
    result.push_back(BLEAddressUtil::fromNative(devList[i].bd_addr, BTAddress::Type::Public));
  }
  return result;
}

// connHandle is unused on the Bluedroid path; security parameters are applied globally to the stack rather than per connection.
BTStatus BLESecurity::startSecurity(uint16_t connHandle) {
  BLE_CHECK_IMPL(BTStatus::InvalidState);
  if (!BLE.isInitialized()) {
    return BTStatus::InvalidState;
  }
  impl.applySecurityParams();

  BTAddress peerAddress;
  if (!bluedroidFindPeerAddress(connHandle, peerAddress)) {
    log_w("Security: startSecurity handle=%u is not connected", (unsigned)connHandle);
    return BTStatus::NotConnected;
  }

  esp_bd_addr_t bda;
  BLEAddressUtil::toNative(peerAddress, bda);
  // Honor the configured association model: ESP_BLE_SEC_ENCRYPT pairs with
  // the authreq installed by applySecurityParams() (MITM only when the
  // sketch asked for it), matching NimBLE's ble_gap_security_initiate().
  // Hardcoding ENCRYPT_MITM here would force MITM pairing on NoInputNoOutput
  // Just Works links (including the LE Audio default policy) and fail.
  esp_ble_sec_act_t secAct = impl.mitm ? ESP_BLE_SEC_ENCRYPT_MITM : ESP_BLE_SEC_ENCRYPT;
  esp_err_t err = esp_ble_set_encryption(bda, secAct);
  if (err != ESP_OK) {
    log_e("Security: esp_ble_set_encryption handle=%u: %s", (unsigned)connHandle, esp_err_to_name(err));
    return BTStatus::Fail;
  }
  return BTStatus::OK;
}

BTStatus BLESecurity::startSecurity(const BLEConnInfo &peer) {
  BLE_CHECK_IMPL(BTStatus::InvalidState);
  if (!(bool)peer) {
    return BTStatus::NotConnected;
  }
  impl.applySecurityParams();

  BTAddress peerAddress = peer.getAddress();
  if (!peerAddress) {
    return BTStatus::NotConnected;
  }
  esp_bd_addr_t bda;
  BLEAddressUtil::toNative(peerAddress, bda);
  // Same association-model contract as above: no forced MITM.
  esp_ble_sec_act_t secAct = impl.mitm ? ESP_BLE_SEC_ENCRYPT_MITM : ESP_BLE_SEC_ENCRYPT;
  esp_err_t err = esp_ble_set_encryption(bda, secAct);
  if (err != ESP_OK) {
    log_e("Security: esp_ble_set_encryption address=%s: %s", peerAddress.toString().c_str(), esp_err_to_name(err));
    return BTStatus::Fail;
  }
  return BTStatus::OK;
}

void bluedroidSecurityHandleGAP(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) {
  BLESecurity::Impl::handleGAP(event, param);
}

#endif /* BLE_SMP_SUPPORTED */

#endif /* BLE_BLUEDROID */
