// Helper compiled as C so ESP-IDF's BT_CONTROLLER_INIT_CONFIG_DEFAULT() macro
// (which uses C99 compound literals on CONFIG_BT_DUAL_MODE_ARCH targets) works
// cleanly across all SoCs without C++ compound-literal / missing-initializer
// diagnostics.

#include "sdkconfig.h"
#include "soc/soc_caps.h"

#if SOC_BT_SUPPORTED && (defined(CONFIG_BLUEDROID_ENABLED) || defined(CONFIG_NIMBLE_ENABLED)) \
  && __has_include("esp_bt.h") && defined(CONFIG_BT_CONTROLLER_ENABLED)

#include "esp_bt.h"

esp_err_t bt_mem_wrap_controller_init_ble(void) {
  esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
#if defined(CONFIG_BT_DUAL_MODE_ARCH)
  cfg.btdm.bluetooth_mode = ESP_BT_MODE_BLE;
#elif defined(CONFIG_IDF_TARGET_ESP32)
  cfg.mode = ESP_BT_MODE_BLE;
#endif
  return esp_bt_controller_init(&cfg);
}

#if CONFIG_SOC_BT_CLASSIC_SUPPORTED
esp_err_t bt_mem_wrap_controller_init_btdm(void) {
  esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
#if defined(CONFIG_BT_DUAL_MODE_ARCH)
  cfg.btdm.bluetooth_mode = ESP_BT_MODE_BTDM;
#else
  cfg.mode = ESP_BT_MODE_BTDM;
#endif
  return esp_bt_controller_init(&cfg);
}
#endif

#endif
