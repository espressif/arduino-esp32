// Copyright 2015-2016 Espressif Systems (Shanghai) PTE LTD
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at

//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "esp32-hal-bt.h"

#if SOC_BT_SUPPORTED
#if (defined(CONFIG_BLUEDROID_ENABLED) || defined(CONFIG_NIMBLE_ENABLED)) && __has_include("esp_bt.h")

#include "esp_bt.h"
#if defined(CONFIG_BLUEDROID_ENABLED)
#include "esp_bt_main.h"
#endif

// Flags set by constructors in esp32-hal-alloc-ble-mem.h and esp32-hal-alloc-bt-classic-mem.h
// when BLE and/or BT Classic libraries are linked
bool _bleLibraryInUse = false;
bool _btClassicLibraryInUse = false;

#if defined(BTDM_CONTROLLER_MODE_EFF)
#define BT_MODE BTDM_CONTROLLER_MODE_EFF
#else
#define BT_MODE ESP_BT_MODE_BLE
#endif

// Track whether BT memory has been released per mode.
// ESP-IDF provides no API to query release state, so we track it here.
#if defined(CONFIG_IDF_TARGET_ESP32)
// esp32/bt.c reserves both BLE and BR/EDR ROM/EM regions unconditionally at
// boot (regardless of CONFIG_BTDM_CTRL_MODE_*), and shared BTDM regions are
// only freed once both mode bits are released.
static bool _bleMemReleased = false;
static bool _classicMemReleased = false;
#elif defined(CONFIG_BT_DUAL_MODE_ARCH)
// Split porting_btdm controllers (ESP32-S31, ESP32-H4) link only the halves
// selected at build time (libble_app / libbredr_app). Absent halves start
// marked released so BTDM bitmask queries only see halves in this build.
#if defined(CONFIG_BT_CTRL_BLE_ENABLE)
static bool _bleMemReleased = false;
#else
static bool _bleMemReleased = true;
#endif
#if defined(CONFIG_BT_CTRL_BREDR_ENABLE)
static bool _classicMemReleased = false;
#else
static bool _classicMemReleased = true;
#endif
#else
// BLE-only controllers (ESP32-C2/C3/C5/C6/C61/H2/H21/S3).
static bool _bleMemReleased = false;
static bool _classicMemReleased = true;
#endif

// Does this target's controller really free the memory behind these flags?
//
// The ESP32's monolithic BTDM controller and all BLE-only controllers
// (ESP32-C2/C3/C5/C6/C61/H2/H21/S3) implement esp_bt_mem_release(): the freed
// region is really gone and that mode can no longer run.
//
// The split-controller targets (ESP32-S31, ESP32-H4 — CONFIG_BT_DUAL_MODE_ARCH)
// are built from independent BLE and BR/EDR halves (libble_app + libbredr_app)
// joined by a broker.  Which halves exist is fixed at build time (BT_MODE),
// esp_bt_controller_enable() enables every built half, and esp_bt_mem_release()
// / esp_bt_controller_mem_release() are currently unimplemented stubs in all
// modes there.  In a BTDM build a release is recorded as the end(true) contract
// only (freeing one half would leave the other enable path referencing freed
// memory), while a single-half build calls the physical API and will start
// freeing automatically once the controller implements it.  btStartMode() must
// not narrow a BTDM request as if memory were gone — handing a dual-mode host a
// controller that lacks one half makes it assert or hang (see btStartMode).
//
// Future (S31 runtime mode selection): once the controller honors the enable
// mode and implements the release APIs, remove this gate, the
// CONFIG_BT_DUAL_MODE_ARCH clamp in btStartMode(), and the BTDM early return in
// btMemRelease() together. Implementing the release stubs alone is not enough.
// See DESIGN.md, "To reclaim the unused half in a BTDM build".
#if defined(CONFIG_BT_DUAL_MODE_ARCH)
#define BT_MODE_MEM_RELEASE_PHYSICAL 0
#else
#define BT_MODE_MEM_RELEASE_PHYSICAL 1
#endif

// Default behavior: release BTDM memory (~36KB) unless a BT library is used or user overrides.
// BT libraries include esp32-hal-alloc-ble-mem.h and esp32-hal-alloc-bt-classic-mem.h which set
// _bleLibraryInUse and _btClassicLibraryInUse to true via constructor.
// Users can also provide their own strong *InUse() implementation.
__attribute__((weak)) bool btClassicInUse(void) {
  return _btClassicLibraryInUse;
}

__attribute__((weak)) bool bleInUse(void) {
  return _bleLibraryInUse;
}

static void _btUpdateMemReleasedFlags(esp_bt_mode_t mode);
static esp_bt_mode_t _btAvailableMemForMode(esp_bt_mode_t mode);
static void _btLogReleasedMemError(esp_bt_mode_t missing);

// Convert a bt_mode value to the corresponding ESP-IDF mode bitmask.
static esp_bt_mode_t _btModeToEspMode(bt_mode mode) {
  switch (mode) {
    case BT_MODE_BLE:        return ESP_BT_MODE_BLE;
    case BT_MODE_CLASSIC_BT: return ESP_BT_MODE_CLASSIC_BT;
    case BT_MODE_BTDM:
    case BT_MODE_DEFAULT:
    default:                 return ESP_BT_MODE_BTDM;
  }
}

static __attribute__((unused)) const char *btModeStr(esp_bt_mode_t mode) {
  switch (mode) {
    case ESP_BT_MODE_BLE:        return "BLE";
    case ESP_BT_MODE_CLASSIC_BT: return "Classic BT";
    case ESP_BT_MODE_BTDM:       return "BT Dual Mode";
    default:                     return "Unknown";
  }
}

static esp_bt_mode_t _btActiveMode = 0;

bool btStarted() {
  return (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED);
}

#if defined(CONFIG_BLUEDROID_ENABLED)
static StaticSemaphore_t _btHostMtxBuf;
static SemaphoreHandle_t _btHostMtx = NULL;
static int _btHostUsers = 0;
static bool _btHostExternal = false;
static bool _btHostStopPending = false;
static portMUX_TYPE _btHostMux = portMUX_INITIALIZER_UNLOCKED;

static SemaphoreHandle_t btHostMutex(void) {
  portENTER_CRITICAL(&_btHostMux);
  if (_btHostMtx == NULL) {
    _btHostMtx = xSemaphoreCreateMutexStatic(&_btHostMtxBuf);
  }
  SemaphoreHandle_t mtx = _btHostMtx;
  portEXIT_CRITICAL(&_btHostMux);
  return mtx;
}

bool btBluedroidHostAcquire(void) {
  SemaphoreHandle_t mtx = btHostMutex();
  if (mtx == NULL || xSemaphoreTake(mtx, portMAX_DELAY) != pdTRUE) {
    return false;
  }

  bool ok = true;
  if (_btHostUsers == 0) {
    // A previous last-user release may have disabled Bluedroid while leaving
    // the controller stop deferred (pending finalize). Reusing the still-up
    // controller here cancels that deferred stop; the new session now owns it.
    _btHostStopPending = false;
    _btHostExternal = (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED);
    if (!_btHostExternal) {
      if (!btStart()) {
        ok = false;
      } else if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_UNINITIALIZED && esp_bluedroid_init() != ESP_OK) {
        btStop();
        ok = false;
      } else if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_INITIALIZED && esp_bluedroid_enable() != ESP_OK) {
        esp_bluedroid_deinit();
        btStop();
        ok = false;
      }
    }
  }
  if (ok) {
    _btHostUsers++;
  }

  xSemaphoreGive(mtx);
  return ok;
}

bt_host_release_result_t btBluedroidHostRelease(void) {
  SemaphoreHandle_t mtx = btHostMutex();
  if (mtx == NULL || xSemaphoreTake(mtx, portMAX_DELAY) != pdTRUE) {
    return BT_HOST_STILL_IN_USE;
  }

  bt_host_release_result_t result = BT_HOST_STILL_IN_USE;
  if (_btHostUsers > 0 && --_btHostUsers == 0) {
    if (_btHostExternal) {
      _btHostExternal = false;
      result = BT_HOST_EXTERNAL;
    } else {
      esp_bluedroid_disable();
      esp_bluedroid_deinit();
      _btHostStopPending = true;
      result = BT_HOST_STOPPED;
    }
  }

  xSemaphoreGive(mtx);
  return result;
}

void btBluedroidHostFinalize(void) {
  SemaphoreHandle_t mtx = btHostMutex();
  if (mtx == NULL || xSemaphoreTake(mtx, portMAX_DELAY) != pdTRUE) {
    return;
  }
  // Only the still-last user may stop the controller. An acquire that landed
  // between the last release and this finalize owns the controller now; leave
  // it up and drop the stale pending stop.
  const bool stop = _btHostStopPending && _btHostUsers == 0;
  _btHostStopPending = false;
  if (stop) {
    btStop();
  }
  xSemaphoreGive(mtx);
}
#else
bool btBluedroidHostAcquire(void) {
  return true;
}

bt_host_release_result_t btBluedroidHostRelease(void) {
  return BT_HOST_STOPPED;
}

void btBluedroidHostFinalize(void) {}
#endif

bool btStart() {
  return btStartMode(BT_MODE);
}

#if defined(CONFIG_BT_DUAL_MODE_ARCH)
#define cfg_bt_mode cfg.btdm.bluetooth_mode
#else
#define cfg_bt_mode cfg.mode
#endif

bool btStartMode(bt_mode mode) {
  esp_bt_mode_t esp_bt_mode;
  esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
#if CONFIG_SOC_BT_CLASSIC_SUPPORTED
  switch (mode) {
    case BT_MODE_BLE:        esp_bt_mode = ESP_BT_MODE_BLE; break;
    case BT_MODE_CLASSIC_BT: esp_bt_mode = ESP_BT_MODE_CLASSIC_BT; break;
    case BT_MODE_BTDM:       esp_bt_mode = ESP_BT_MODE_BTDM; break;
    default:                 esp_bt_mode = BT_MODE; break;
  }
  // esp_bt_controller_enable(MODE) This mode must be equal as the mode in “cfg” of esp_bt_controller_init().
  cfg_bt_mode = esp_bt_mode;
#if BT_MODE_MEM_RELEASE_PHYSICAL
  if (cfg_bt_mode == ESP_BT_MODE_CLASSIC_BT && !_classicMemReleased) {
    btMemRelease(BT_MODE_BLE);
  }
#endif
#else
  esp_bt_mode = BT_MODE;
#endif

  // If any memory required for this mode has already been released,
  // esp_bt_controller_init() will crash — refuse the request gracefully.
  // For BTDM mode, gracefully downgrade to whichever sub-mode still has
  // memory (e.g. BLE-only when Classic memory was released by initArduino).
  esp_bt_mode_t available = _btAvailableMemForMode(esp_bt_mode);
  if (available != esp_bt_mode) {
#if CONFIG_SOC_BT_CLASSIC_SUPPORTED
    if (esp_bt_mode == ESP_BT_MODE_BTDM && available != ESP_BT_MODE_IDLE) {
#if BT_MODE_MEM_RELEASE_PHYSICAL
      esp_bt_mode = available;
      cfg_bt_mode = esp_bt_mode;
#endif
      // else: nothing was actually freed (see BT_MODE_MEM_RELEASE_PHYSICAL) —
      // keep the full mode so the host stack finds every half it probes.
    } else
#endif
    {
      _btLogReleasedMemError((esp_bt_mode_t)(esp_bt_mode & ~available));
      return false;
    }
  }

#if defined(CONFIG_BT_DUAL_MODE_ARCH)
  // Split-controller targets: the halves that exist are chosen at build time
  // (BTDM_CTRL_MODE → BT_MODE) and the host stacks compiled into this build
  // probe every half they were built for — a controller missing one makes the
  // dual-mode Bluedroid host assert at disable or hang at enable. Unlike the
  // ESP32's monolithic controller there is no per-mode runtime narrowing, so
  // clamp the request to the built-in mode and say so.
  if (esp_bt_mode != BT_MODE) {
    log_w("btStartMode(%s) not available on this controller; running %s", btModeStr(esp_bt_mode), btModeStr(BT_MODE));
    esp_bt_mode = BT_MODE;
    cfg_bt_mode = esp_bt_mode;
  }
#endif

  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
    return true;
  }
  esp_err_t ret;
  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
    if ((ret = esp_bt_controller_init(&cfg)) != ESP_OK) {
      log_e("BT controller init failed: %s (mode=%s)", esp_err_to_name(ret), btModeStr(esp_bt_mode));
      return false;
    }
    while (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {}
  }
  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED) {
    if ((ret = esp_bt_controller_enable(esp_bt_mode)) != ESP_OK) {
      log_e("BT controller enable failed: %s (mode=%s)", esp_err_to_name(ret), btModeStr(esp_bt_mode));
      return false;
    }
  }
  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
    _btActiveMode = esp_bt_mode;
    return true;
  }
  log_e("BT start failed: controller in unexpected state");
  return false;
}

bool btStop() {
  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
    _btActiveMode = 0;
    return true;
  }
  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
    esp_err_t ret = esp_bt_controller_disable();
    if (ret != ESP_OK) {
      log_e("BT controller disable failed: %s", esp_err_to_name(ret));
      return false;
    }
    while (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED);
  }
  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED) {
    esp_err_t ret = esp_bt_controller_deinit();
    if (ret != ESP_OK) {
      log_e("BT controller deinit failed: %s", esp_err_to_name(ret));
      return false;
    }
    vTaskDelay(1);
    if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) {
      log_e("BT stop failed: controller did not reach idle state");
      return false;
    }
    _btActiveMode = 0;
    return true;
  }
  log_e("BT stop failed: controller in unexpected state");
  return false;
}

bool btMemReleased(bt_mode mode) {
  switch (mode) {
    case BT_MODE_BLE:        return _bleMemReleased;
    case BT_MODE_CLASSIC_BT: return _classicMemReleased;
    case BT_MODE_BTDM:
    case BT_MODE_DEFAULT:
    default:                 return _bleMemReleased && _classicMemReleased;
  }
}

void btMarkMemReleased(bt_mode mode) {
  _btUpdateMemReleasedFlags(_btModeToEspMode(mode));
}

// Update tracking flags based on an ESP-IDF BT mode bitmask.
static void _btUpdateMemReleasedFlags(esp_bt_mode_t mode) {
  if (mode & ESP_BT_MODE_BLE) {
    _bleMemReleased = true;
  }
  if (mode & ESP_BT_MODE_CLASSIC_BT) {
    _classicMemReleased = true;
  }
}

// Return the subset of `mode` bits whose memory has not yet been released.
//
// Each bit in the ESP-IDF `esp_bt_mode_t` bitmask represents an independent BT
// sub-system (BLE, Classic, or both). Once memory for a sub-system has been
// freed via esp_bt_mem_release() or esp_bt_controller_mem_release(), attempting
// to use it again (e.g. by passing the same bits to a real release function or
// to the controller initializer) will cause an ESP-IDF error or memory
// corruption.
//
// This helper strips out any bits that are already tracked as released, so
// callers only ever act on bits that are still backed by physical memory.
//
// @param mode  Bitmask of BT mode bits to query (e.g. ESP_BT_MODE_BLE,
//              ESP_BT_MODE_CLASSIC_BT, or ESP_BT_MODE_BTDM).
// @return      The subset of `mode` bits whose memory is still available.
//              Returns 0 (ESP_BT_MODE_IDLE) if all requested memory has already
//              been released.
static esp_bt_mode_t _btAvailableMemForMode(esp_bt_mode_t mode) {
  if (_bleMemReleased) {
    mode = (esp_bt_mode_t)(mode & ~ESP_BT_MODE_BLE);
  }
  if (_classicMemReleased) {
    mode = (esp_bt_mode_t)(mode & ~ESP_BT_MODE_CLASSIC_BT);
  }
  return mode;
}

// Emit an error visible even at CORE_DEBUG_LEVEL=0 (Arduino IDE default "None")
// when BT controller initialization is attempted after memory was released.
static void _btLogReleasedMemError(esp_bt_mode_t missing) {
#if defined(CONFIG_BT_DUAL_MODE_ARCH)
#if !defined(CONFIG_BT_CTRL_BREDR_ENABLE)
  if (missing == ESP_BT_MODE_CLASSIC_BT) {
    log_n("Classic BT is not enabled in this controller build.");
    return;
  }
  missing = (esp_bt_mode_t)(missing & ~ESP_BT_MODE_CLASSIC_BT);
#endif
#if !defined(CONFIG_BT_CTRL_BLE_ENABLE)
  if (missing == ESP_BT_MODE_BLE) {
    log_n("BLE is not enabled in this controller build.");
    return;
  }
  missing = (esp_bt_mode_t)(missing & ~ESP_BT_MODE_BLE);
#endif
#endif
#if CONFIG_SOC_BT_CLASSIC_SUPPORTED
  if (missing == ESP_BT_MODE_CLASSIC_BT) {
    log_n("Classic BT memory was released before controller init. "
          "Add '#include \"esp32-hal-alloc-bt-classic-mem.h\"' to your sketch or library.");
    return;
  }
  if (missing == ESP_BT_MODE_BTDM) {
    log_n("Bluetooth memory was released before controller init. "
          "Add '#include \"esp32-hal-alloc-ble-mem.h\"' and/or '#include \"esp32-hal-alloc-bt-classic-mem.h\"' to your sketch or library.");
    return;
  }
#else
  (void)missing;
#endif
  log_n("BLE memory was released before controller init. "
        "Add '#include \"esp32-hal-alloc-ble-mem.h\"' to your sketch or library.");
}

// ============================================================================
// Linker --wrap intercepts for esp_bt_mem_release /
//                               esp_bt_controller_mem_release /
//                               esp_bt_controller_init
// ============================================================================
//
// WHY THIS IS NEEDED
// ------------------
// 1. External memory release:
//    ESP-IDF's BT memory-release functions can be called by code outside of
//    Arduino (most notably the Matter stack, via
//    connectedhomeip/.../bluedroid/BLEManagerImpl::InitESPBleLayer(), which
//    calls esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT)).
//    Without interception, those external calls would free memory that our
//    tracking flags do not know about, making btMemReleased() return stale
//    values.  Worse, a later call to btMemRelease() could try to release memory
//    that is already gone, causing an ESP-IDF error or memory corruption.
//
// 2. Post-release controller init:
//    initArduino() releases unused Classic BT and BLE memory before setup()
//    unless esp32-hal-alloc-ble-mem.h / esp32-hal-alloc-bt-classic-mem.h is
//    included.  Third-party BT/BLE libraries (e.g. ArduinoBLE, NimBLE-Arduino)
//    and sketches using ESP-IDF BT APIs call esp_bt_controller_init() directly,
//    bypassing btStartMode().  On most ESP32-family targets ESP-IDF's
//    esp_bt_controller_init() does not check whether esp_bt_mem_release() was
//    already called and zeroes BSS/data regions already handed to the system
//    heap, corrupting live allocations.  Wrapping esp_bt_controller_init lets
//    us log a clear diagnostic naming the required header and fail cleanly
//    with ESP_ERR_INVALID_STATE instead of crashing.
//
// HOW --wrap WORKS
// ----------------
// The GNU linker --wrap=<symbol> flag redirects every reference to <symbol>
// in the final link to __wrap_<symbol> instead, and makes the original
// function available as __real_<symbol>.  The flags are added in platform.txt
// and CMakeLists.txt:
//
//   -Wl,--wrap=esp_bt_mem_release
//   -Wl,--wrap=esp_bt_controller_mem_release
//   -Wl,--wrap=esp_bt_controller_init
//
// This works because IDF component libraries ship as independent static
// archives (.a files, built by esp32-arduino-lib-builder) whose object files
// carry unresolved cross-archive references.  Those references are resolved
// only at the final Arduino sketch link step, so --wrap is applied in time.
// When a sketch does not reference esp_bt_controller_init, --gc-sections
// discards __wrap_esp_bt_controller_init so non-BT sketches pay zero Flash/RAM
// overhead.
//
// WHY IT WORKS WITH esp-matter
// ----------------------------
// The connectedhomeip chip library (libespressif__esp_matter.a / libCHIP.a)
// is also shipped as a plain static archive with no partial linking (ld -r).
// The call to esp_bt_controller_mem_release inside BLEManagerImpl.o therefore
// remains an unresolved external reference until the final sketch link, where
// our --wrap flag redirects it to __wrap_esp_bt_controller_mem_release.
//
// DOUBLE-RELEASE AND POST-RELEASE INIT GUARDS
// -------------------------------------------
// Each release wrapper strips out any mode bits already tracked as released.
// If nothing remains to release it returns ESP_OK immediately, turning a
// would-be double-release into a harmless no-op.  If unreleased bits remain it
// calls the real function for only those bits and updates tracking on success.
// __wrap_esp_bt_controller_init checks that memory for the requested mode is
// still available before delegating to __real_esp_bt_controller_init.
//
// WHAT COULD BREAK THIS MECHANISM
// --------------------------------
// 1. Partial linking (ld -r / --relocatable):
//    If a future version of esp32-arduino-lib-builder or esp-matter merges
//    the BLEManagerImpl object directly into the bt library via a partial link
//    step, the call to esp_bt_controller_mem_release would be resolved inside
//    the partially-linked archive before the final link, bypassing --wrap.
//    Monitor both repos for any ld -r / OBJECT_LIBRARY / link_whole usage
//    that touches BLEManagerImpl.
//
// 2. Inlining or LTO:
//    If link-time optimization (LTO) is ever enabled across the IDF libraries,
//    the linker may inline esp_bt_controller_mem_release directly at the
//    call site before --wrap runs, bypassing the intercept.  LTO across
//    prebuilt static archives is currently not used in this SDK.
//
// 3. Direct ROM calls:
//    If Espressif were to move esp_bt_mem_release or
//    esp_bt_controller_mem_release into ROM (as some boot/sys functions are),
//    the call would resolve against the ROM symbol, not the RAM copy, and
//    --wrap would not intercept it.  This has not happened as of ESP-IDF 5.x,
//    but check the ROM symbol map when upgrading IDF major versions.
//
// 4. dlopen / dynamic loading:
//    --wrap is a static-link-time mechanism.  Any code loaded dynamically at
//    runtime that calls the ESP-IDF functions directly would bypass it.
//    The ESP32 does not support dynamic loading in normal Arduino builds, so
//    this is not currently a concern.
// ============================================================================

#if CONFIG_BT_CONTROLLER_ENABLED
extern esp_err_t __real_esp_bt_mem_release(esp_bt_mode_t mode);
esp_err_t __wrap_esp_bt_mem_release(esp_bt_mode_t mode) {
  mode = _btAvailableMemForMode(mode);
  if (!mode) {
    return ESP_OK;
  }
  esp_err_t ret = __real_esp_bt_mem_release(mode);
  if (ret == ESP_OK) {
    _btUpdateMemReleasedFlags(mode);
  }
  return ret;
}

extern esp_err_t __real_esp_bt_controller_mem_release(esp_bt_mode_t mode);
esp_err_t __wrap_esp_bt_controller_mem_release(esp_bt_mode_t mode) {
  mode = _btAvailableMemForMode(mode);
  if (!mode) {
    return ESP_OK;
  }
  esp_err_t ret = __real_esp_bt_controller_mem_release(mode);
  if (ret == ESP_OK) {
    _btUpdateMemReleasedFlags(mode);
  }
  return ret;
}

extern esp_err_t __real_esp_bt_controller_init(esp_bt_controller_config_t *cfg);
esp_err_t __wrap_esp_bt_controller_init(esp_bt_controller_config_t *cfg) {
  if (cfg != NULL && esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
#if defined(CONFIG_BT_DUAL_MODE_ARCH)
    esp_bt_mode_t req_mode = (esp_bt_mode_t)cfg->btdm.bluetooth_mode;
#elif defined(CONFIG_IDF_TARGET_ESP32)
    esp_bt_mode_t req_mode = (esp_bt_mode_t)cfg->mode;
#else
    esp_bt_mode_t req_mode = ESP_BT_MODE_BLE;
#endif
    esp_bt_mode_t available = _btAvailableMemForMode(req_mode);
    if (available != req_mode) {
#if !BT_MODE_MEM_RELEASE_PHYSICAL && defined(CONFIG_BT_CTRL_BLE_ENABLE) && defined(CONFIG_BT_CTRL_BREDR_ENABLE)
      if (req_mode == ESP_BT_MODE_BTDM && available != ESP_BT_MODE_IDLE) {
        // Split-controller BTDM builds record partial release as a logical
        // contract without freeing either half, and cannot narrow to one half
        // at runtime; allow BTDM init while at least one half remains unreleased.
      } else
#endif
      {
        _btLogReleasedMemError((esp_bt_mode_t)(req_mode & ~available));
        return ESP_ERR_INVALID_STATE;
      }
    }
  }
  return __real_esp_bt_controller_init(cfg);
}
#endif /* CONFIG_BT_CONTROLLER_ENABLED */

bool btMemRelease(bt_mode mode) {
#if CONFIG_BT_CONTROLLER_ENABLED
  esp_bt_mode_t esp_mode = _btModeToEspMode(mode);

#if defined(CONFIG_BT_DUAL_MODE_ARCH)
  /* A BTDM build compiles both halves and the controller enables both, so
   * freeing either half would leave the enable path referencing freed memory.
   * Record the end(true) contract only. Single-half builds keep the physical
   * path: the other half is absent, and a future controller implementation
   * will free the requested half without any code change here.
   * When the controller gains runtime mode selection, remove this early return
   * together with the BT_MODE_MEM_RELEASE_PHYSICAL gate and the btStartMode
   * clamp; see DESIGN.md, "To reclaim the unused half in a BTDM build". */
  if (BT_MODE == ESP_BT_MODE_BTDM) {
    _btUpdateMemReleasedFlags(esp_mode);
    return true;
  }
#endif

  esp_mode = _btAvailableMemForMode(esp_mode);
  if (!esp_mode) {
    return true;  // Already released
  }

  // esp_bt_mem_release() releases both the controller memory and the host stack
  // memory for the given mode. It is a superset of esp_bt_controller_mem_release()
  // and is the correct API to use here to maximize freed memory.
  // The --wrap intercept above will update the tracking flags on success.
  esp_err_t ret = esp_bt_mem_release(esp_mode);
  if (ret != ESP_OK) {
    log_e("BT memory release failed: %s", esp_err_to_name(ret));
    return false;
  }

  return true;
#else
  return false;
#endif
}

bt_mode btGetMode(void) {
  if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_ENABLED) {
    return BT_MODE_DEFAULT;
  }
  switch (_btActiveMode) {
    case ESP_BT_MODE_BLE:        return BT_MODE_BLE;
    case ESP_BT_MODE_CLASSIC_BT: return BT_MODE_CLASSIC_BT;
    case ESP_BT_MODE_BTDM:       return BT_MODE_BTDM;
    default:                     return BT_MODE_DEFAULT;
  }
}

#else  // !__has_include("esp_bt.h") || !(defined(CONFIG_BLUEDROID_ENABLED) || defined(CONFIG_NIMBLE_ENABLED))
bool btStarted() {
  return false;
}

bool btStart() {
  return false;
}

bool btStop() {
  return false;
}

bool btMemRelease(bt_mode mode) {
  return true;
}

bool btMemReleased(bt_mode mode) {
  return true;
}

void btMarkMemReleased(bt_mode mode) {}

bt_mode btGetMode(void) {
  return BT_MODE_DEFAULT;
}

#if CONFIG_BT_CONTROLLER_ENABLED && __has_include("esp_bt.h")
#include "esp_bt.h"

// Pass-through wrappers for controller-only builds (CONFIG_BT_CONTROLLER_ONLY)
// where no host stack (Bluedroid/NimBLE) is enabled, but platform.txt still
// passes -Wl,--wrap=esp_bt_* unconditionally. initArduino() does not release
// BT memory in this configuration, so no Arduino memory tracking applies.
extern esp_err_t __real_esp_bt_mem_release(esp_bt_mode_t mode);
esp_err_t __wrap_esp_bt_mem_release(esp_bt_mode_t mode) {
  return __real_esp_bt_mem_release(mode);
}

extern esp_err_t __real_esp_bt_controller_mem_release(esp_bt_mode_t mode);
esp_err_t __wrap_esp_bt_controller_mem_release(esp_bt_mode_t mode) {
  return __real_esp_bt_controller_mem_release(mode);
}

extern esp_err_t __real_esp_bt_controller_init(esp_bt_controller_config_t *cfg);
esp_err_t __wrap_esp_bt_controller_init(esp_bt_controller_config_t *cfg) {
  return __real_esp_bt_controller_init(cfg);
}
#endif /* CONFIG_BT_CONTROLLER_ENABLED && __has_include("esp_bt.h") */

#endif /* !__has_include("esp_bt.h") || !(defined(CONFIG_BLUEDROID_ENABLED) || defined(CONFIG_NIMBLE_ENABLED)) */

#endif /* SOC_BT_SUPPORTED */
