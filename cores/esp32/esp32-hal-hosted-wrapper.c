// SPDX-License-Identifier: Apache-2.0

#include "sdkconfig.h"

#if defined(CONFIG_ESP_HOSTED_ENABLED)

#include "esp_hosted.h"
#include "esp_wifi.h"

extern esp_err_t __real_esp_wifi_remote_init(const wifi_init_config_t *config);

// TODO: Revert this workaround, including the linker changes, once both Arduino
// P4 SDK variants ship ESP-Hosted without the boot constructor and with first-use Wi-Fi initialization.

// The prebuilt P4 SDK link recipes only pull this object in when remote Wi-Fi
// is referenced. Arduino Wi-Fi has already initialized Hosted through its HAL.
// Raw esp_wifi_init() callers no longer have a startup constructor to do that.
esp_err_t __wrap_esp_wifi_remote_init(const wifi_init_config_t *config) {
  esp_err_t err = esp_hosted_init();
  return err == ESP_OK ? __real_esp_wifi_remote_init(config) : err;
}

#endif
