// Copyright 2026 Espressif Systems (Shanghai) PTE LTD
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

#include "Arduino.h"
#include <algorithm>
#include "ZigbeeColorDimmableLight.h"
#if CONFIG_ZB_ENABLED
#include "ezbee/zha.h"
#include "ezbee/zcl/cluster/on_off_desc.h"
#include "ezbee/zcl/cluster/level_desc.h"
#include "ezbee/zcl/cluster/color_control_desc.h"

ZigbeeColorDimmableLight::ZigbeeColorDimmableLight(uint8_t endpoint) : ZigbeeEP(endpoint) {
  _device_id = EZB_ZHA_COLOR_DIMMABLE_LIGHT_DEVICE_ID;
  _color_capabilities = ZIGBEE_COLOR_CAPABILITY_X_Y;
  _color_temp_physical_min_mireds = EZB_ZCL_COLOR_CONTROL_COLOR_TEMP_PHYSICAL_MIN_MIREDS_DEFAULT_VALUE;
  _color_temp_physical_max_mireds = EZB_ZCL_COLOR_CONTROL_COLOR_TEMP_PHYSICAL_MAX_MIREDS_DEFAULT_VALUE;

  _ep_config = {
    .ep_id = endpoint, .app_profile_id = EZB_AF_HA_PROFILE_ID, .app_device_id = EZB_ZHA_COLOR_DIMMABLE_LIGHT_DEVICE_ID, .app_device_version = 0, .reserved = 0
  };

  //set default values
  _current_state = false;
  _on_off_value = 0;
  _current_level = 255;
  _current_color = {255, 255, 255};
  _current_hsv = {0, 0, 255};
  _current_color_temperature = EZB_ZCL_COLOR_CONTROL_COLOR_TEMPERATURE_MIREDS_DEFAULT_VALUE;
  _current_color_mode = ZIGBEE_COLOR_MODE_CURRENT_X_Y;  //default XY color mode

  // Initialize callbacks to nullptr
  _on_light_change_rgb = nullptr;
  _on_light_change_hsv = nullptr;
  _on_light_change_temp = nullptr;

  ezb_zha_color_dimmable_light_config_t light_cfg = EZB_ZHA_COLOR_DIMMABLE_LIGHT_CONFIG();
  light_cfg.on_off_cfg.on_off = _current_state;
  light_cfg.level_cfg.current_level = _current_level;
  light_cfg.color_cfg.color_capabilities = _color_capabilities;
  light_cfg.color_cfg.color_mode = _current_color_mode;

  _ep_desc = ezb_zha_create_color_dimmable_light(_endpoint, &light_cfg);
  if (_ep_desc == nullptr) {
    log_e("Failed to create color dimmable light endpoint descriptor");
    return;
  }
  addOnOffEffectAttributes();

  // Optional color attributes are not all created from color_cfg; add only if missing.
  addOrSetEpClusterAttr(
    EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_HUE_ID, (void *)&_current_hsv.h,
    ezb_zcl_color_control_cluster_desc_add_attr
  );
  addOrSetEpClusterAttr(
    EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_SATURATION_ID, (void *)&_current_hsv.s,
    ezb_zcl_color_control_cluster_desc_add_attr
  );
  addOrSetEpClusterAttr(
    EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMPERATURE_MIREDS_ID, (void *)&_current_color_temperature,
    ezb_zcl_color_control_cluster_desc_add_attr
  );
  addOrSetEpClusterAttr(
    EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMP_PHYSICAL_MIN_MIREDS_ID,
    (void *)&_color_temp_physical_min_mireds, ezb_zcl_color_control_cluster_desc_add_attr
  );
  addOrSetEpClusterAttr(
    EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMP_PHYSICAL_MAX_MIREDS_ID,
    (void *)&_color_temp_physical_max_mireds, ezb_zcl_color_control_cluster_desc_add_attr
  );
}

void ZigbeeColorDimmableLight::addOnOffEffectAttributes() {
  uint8_t global_scene_control = EZB_ZCL_ON_OFF_GLOBAL_SCENE_CONTROL_DEFAULT_VALUE;
  uint16_t on_time = EZB_ZCL_ON_OFF_ON_TIME_DEFAULT_VALUE;
  uint16_t off_wait_time = EZB_ZCL_ON_OFF_OFF_WAIT_TIME_DEFAULT_VALUE;

  addOrSetEpClusterAttr(
    EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_ON_OFF_GLOBAL_SCENE_CONTROL_ID, &global_scene_control, ezb_zcl_on_off_cluster_desc_add_attr
  );
  addOrSetEpClusterAttr(EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_ON_OFF_ON_TIME_ID, &on_time, ezb_zcl_on_off_cluster_desc_add_attr);
  addOrSetEpClusterAttr(
    EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_ON_OFF_OFF_WAIT_TIME_ID, &off_wait_time, ezb_zcl_on_off_cluster_desc_add_attr
  );
}

uint16_t ZigbeeColorDimmableLight::getCurrentColorX() {
  uint16_t value = 0;
  getClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_X_ID, &value, sizeof(value));
  return value;
}

uint16_t ZigbeeColorDimmableLight::getCurrentColorY() {
  uint16_t value = 0;
  getClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_Y_ID, &value, sizeof(value));
  return value;
}

uint8_t ZigbeeColorDimmableLight::getCurrentColorHue() {
  uint8_t value = 0;
  getClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_HUE_ID, &value, sizeof(value));
  return value;
}

uint8_t ZigbeeColorDimmableLight::getCurrentColorSaturation() {
  uint8_t value = 0;
  getClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_SATURATION_ID, &value, sizeof(value));
  return value;
}

uint16_t ZigbeeColorDimmableLight::getCurrentColorTemperature() {
  uint16_t value = 0;
  getClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMPERATURE_MIREDS_ID, &value, sizeof(value));
  return value;
}

uint16_t ZigbeeColorDimmableLight::readColorAttributeU16(uint16_t attr_id) {
  // Stack callback context: read straight from the data model without taking the Zigbee lock.
  ezb_zcl_attr_desc_t attr = ezb_zcl_get_attr_desc(_endpoint, EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, attr_id, EZB_ZCL_STD_MANUF_CODE);
  if (attr == nullptr) {
    log_w("Cannot read color attribute 0x%04x", attr_id);
    return 0;
  }
  uint16_t value = 0;
  if (ezb_zcl_attr_desc_get_value(attr, &value) != EZB_ERR_NONE) {
    log_w("Cannot read color attribute 0x%04x", attr_id);
    return 0;
  }
  return value;
}

uint8_t ZigbeeColorDimmableLight::readColorAttributeU8(uint16_t attr_id) {
  // Stack callback context: read straight from the data model without taking the Zigbee lock.
  ezb_zcl_attr_desc_t attr = ezb_zcl_get_attr_desc(_endpoint, EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, attr_id, EZB_ZCL_STD_MANUF_CODE);
  if (attr == nullptr) {
    log_w("Cannot read color attribute 0x%04x", attr_id);
    return 0;
  }
  uint8_t value = 0;
  if (ezb_zcl_attr_desc_get_value(attr, &value) != EZB_ERR_NONE) {
    log_w("Cannot read color attribute 0x%04x", attr_id);
    return 0;
  }
  return value;
}

void ZigbeeColorDimmableLight::syncOnOffFromDataModel() {
  // Stack callback context: read straight from the data model without taking the Zigbee lock.
  ezb_zcl_attr_desc_t attr =
    ezb_zcl_get_attr_desc(_endpoint, EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID, EZB_ZCL_STD_MANUF_CODE);
  if (attr == nullptr) {
    return;
  }
  uint8_t value = 0;
  if (ezb_zcl_attr_desc_get_value(attr, &value) != EZB_ERR_NONE) {
    return;
  }
  _on_off_value = value;
  _current_state = value != 0;
}

void ZigbeeColorDimmableLight::syncColorModeFromCallback(uint8_t color_mode) {
  if (_current_color_mode == color_mode) {
    return;
  }
  if (!isColorModeSupported(color_mode)) {
    log_w("Color mode %u not supported by current capabilities: 0x%04x", color_mode, _color_capabilities);
    return;
  }
  // Stack callback context: update the attribute directly without taking the Zigbee lock.
  ezb_zcl_status_t ret = ezb_zcl_set_attr_value(
    _endpoint, EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_MODE_ID, EZB_ZCL_STD_MANUF_CODE, &color_mode, false
  );
  if (ret != EZB_ZCL_STATUS_SUCCESS) {
    log_e("Failed to set light color mode: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
    return;
  }
  _current_color_mode = color_mode;
  log_v("Color mode changed to: %u", _current_color_mode);
}

//set attribute method -> method overridden in child class
void ZigbeeColorDimmableLight::zbAttributeSet(const ezb_zcl_set_attr_value_message_t *message) {
  //check the data and call right method
  if (message->info.cluster_id == EZB_ZCL_CLUSTER_ID_ON_OFF) {
    if (message->in.attribute.id == EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID && message->in.attribute.data.type == EZB_ZCL_ATTR_TYPE_BOOL) {
      if (_current_state != *(bool *)message->in.attribute.data.value) {
        _current_state = *(bool *)message->in.attribute.data.value;
        lightChangedByMode();
      }
      return;
    } else if (message->in.attribute.id == EZB_ZCL_ATTR_ON_OFF_GLOBAL_SCENE_CONTROL_ID || message->in.attribute.id == EZB_ZCL_ATTR_ON_OFF_ON_TIME_ID
               || message->in.attribute.id == EZB_ZCL_ATTR_ON_OFF_OFF_WAIT_TIME_ID) {
      return;
    } else {
      log_w("Received message ignored. Attribute ID: %u not supported for On/Off Light", message->in.attribute.id);
    }
  } else if (message->info.cluster_id == EZB_ZCL_CLUSTER_ID_LEVEL) {
    if (message->in.attribute.id == EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID && message->in.attribute.data.type == EZB_ZCL_ATTR_TYPE_UINT8) {
      if (_current_level != *(uint8_t *)message->in.attribute.data.value) {
        _current_level = *(uint8_t *)message->in.attribute.data.value;
        // Update HSV value if in HSV mode
        if (_current_color_mode == ZIGBEE_COLOR_MODE_HUE_SATURATION) {
          _current_hsv.v = _current_level;
        }
        lightChangedByMode();
      }
      return;
    } else {
      log_w("Received message ignored. Attribute ID: %u not supported for Level Control", message->in.attribute.id);
    }
  } else if (message->info.cluster_id == EZB_ZCL_CLUSTER_ID_COLOR_CONTROL) {
    if (message->in.attribute.id == EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_MODE_ID && message->in.attribute.data.type == EZB_ZCL_ATTR_TYPE_ENUM8) {
      uint8_t new_color_mode = (*(uint8_t *)message->in.attribute.data.value);
      if (new_color_mode > ZIGBEE_COLOR_MODE_TEMPERATURE) {
        log_w("Invalid color mode received: %u", new_color_mode);
        return;
      }

      // Validate that the requested color mode is supported by capabilities
      if (!isColorModeSupported(new_color_mode)) {
        log_w("Color mode %u not supported by current capabilities: 0x%x", new_color_mode, _color_capabilities);
        return;
      }

      _current_color_mode = new_color_mode;
      log_v("Color mode changed to: %u", _current_color_mode);
      // Don't call setLightColorMode() here - the attribute was already set externally
      // Just update our internal state
      return;
    } else if (message->in.attribute.id == EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_X_ID && message->in.attribute.data.type == EZB_ZCL_ATTR_TYPE_UINT16) {
      // Validate XY capability
      if (!(_color_capabilities & ZIGBEE_COLOR_CAPABILITY_X_Y)) {
        log_w("XY color capability not enabled, but XY attribute received. Current capabilities: 0x%04x", _color_capabilities);
        return;
      }
      uint16_t light_color_x = (*(uint16_t *)message->in.attribute.data.value);
      uint16_t light_color_y = readColorAttributeU16(EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_Y_ID);
      syncColorModeFromCallback(ZIGBEE_COLOR_MODE_CURRENT_X_Y);
      //calculate RGB from XY and call RGB callback
      _current_color = espXYToRgbColor(255, light_color_x, light_color_y, false);
      lightChangedRgb();
      return;

    } else if (message->in.attribute.id == EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_Y_ID && message->in.attribute.data.type == EZB_ZCL_ATTR_TYPE_UINT16) {
      // Validate XY capability
      if (!(_color_capabilities & ZIGBEE_COLOR_CAPABILITY_X_Y)) {
        log_w("XY color capability not enabled, but XY attribute received. Current capabilities: 0x%04x", _color_capabilities);
        return;
      }
      uint16_t light_color_x = readColorAttributeU16(EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_X_ID);
      uint16_t light_color_y = (*(uint16_t *)message->in.attribute.data.value);
      syncColorModeFromCallback(ZIGBEE_COLOR_MODE_CURRENT_X_Y);
      //calculate RGB from XY and call RGB callback
      _current_color = espXYToRgbColor(255, light_color_x, light_color_y, false);
      lightChangedRgb();
      return;
    } else if (message->in.attribute.id == EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_HUE_ID && message->in.attribute.data.type == EZB_ZCL_ATTR_TYPE_UINT8) {
      // Validate Hue/Saturation capability
      if (!(_color_capabilities & ZIGBEE_COLOR_CAPABILITY_HUE_SATURATION)) {
        log_w("Hue/Saturation color capability not enabled, but Hue attribute received. Current capabilities: 0x%04x", _color_capabilities);
        return;
      }
      uint8_t light_color_hue = (*(uint8_t *)message->in.attribute.data.value);
      syncColorModeFromCallback(ZIGBEE_COLOR_MODE_HUE_SATURATION);
      // Store HSV values and call HSV callback (don't convert to RGB)
      _current_hsv.h = light_color_hue;
      _current_hsv.s = readColorAttributeU8(EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_SATURATION_ID);
      _current_hsv.v = _current_level;  // Use level as value
      lightChangedHsv();
      return;
    } else if (message->in.attribute.id == EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_SATURATION_ID && message->in.attribute.data.type == EZB_ZCL_ATTR_TYPE_UINT8) {
      // Validate Hue/Saturation capability
      if (!(_color_capabilities & ZIGBEE_COLOR_CAPABILITY_HUE_SATURATION)) {
        log_w("Hue/Saturation color capability not enabled, but Saturation attribute received. Current capabilities: 0x%04x", _color_capabilities);
        return;
      }
      uint8_t light_color_saturation = (*(uint8_t *)message->in.attribute.data.value);
      syncColorModeFromCallback(ZIGBEE_COLOR_MODE_HUE_SATURATION);
      // Store HSV values and call HSV callback (don't convert to RGB)
      _current_hsv.h = readColorAttributeU8(EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_HUE_ID);
      _current_hsv.s = light_color_saturation;
      _current_hsv.v = _current_level;  // Use level as value
      lightChangedHsv();
      return;
    } else if (message->in.attribute.id == EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMPERATURE_MIREDS_ID
               && message->in.attribute.data.type == EZB_ZCL_ATTR_TYPE_UINT16) {
      // Validate Color Temperature capability
      if (!(_color_capabilities & ZIGBEE_COLOR_CAPABILITY_COLOR_TEMP)) {
        log_w("Color temperature capability not enabled, but Temperature attribute received. Current capabilities: 0x%04x", _color_capabilities);
        return;
      }
      uint16_t light_color_temp = (*(uint16_t *)message->in.attribute.data.value);
      syncColorModeFromCallback(ZIGBEE_COLOR_MODE_TEMPERATURE);
      if (_current_color_temperature != light_color_temp) {
        _current_color_temperature = light_color_temp;
        lightChangedTemp();
      }
      return;
    } else {
      log_w("Received message ignored. Attribute ID: %u not supported for Color Control", message->in.attribute.id);
    }
  } else {
    log_w("Received message ignored. Cluster ID: %u not supported for Color dimmable Light", message->info.cluster_id);
  }
}

bool ZigbeeColorDimmableLight::setAttributePersistent(ZigbeeColorLightAttribute attribute, bool persistent) {
  switch (attribute) {
    case ZIGBEE_COLOR_LIGHT_ON_OFF:
      return ZigbeeEP::setAttributePersistent(EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID, persistent);
    case ZIGBEE_COLOR_LIGHT_LEVEL:
      return ZigbeeEP::setAttributePersistent(EZB_ZCL_CLUSTER_ID_LEVEL, EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID, persistent);
    case ZIGBEE_COLOR_LIGHT_CURRENT_X:
      return ZigbeeEP::setAttributePersistent(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_X_ID, persistent);
    case ZIGBEE_COLOR_LIGHT_CURRENT_Y:
      return ZigbeeEP::setAttributePersistent(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_Y_ID, persistent);
    case ZIGBEE_COLOR_LIGHT_COLOR_MODE:
      return ZigbeeEP::setAttributePersistent(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_MODE_ID, persistent);
    case ZIGBEE_COLOR_LIGHT_ENHANCED_COLOR_MODE:
      return ZigbeeEP::setAttributePersistent(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_ATTR_COLOR_CONTROL_ENHANCED_COLOR_MODE_ID, persistent);
    case ZIGBEE_COLOR_LIGHT_HUE:
      return ZigbeeEP::setAttributePersistent(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_HUE_ID, persistent);
    case ZIGBEE_COLOR_LIGHT_SATURATION:
      return ZigbeeEP::setAttributePersistent(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_SATURATION_ID, persistent);
    case ZIGBEE_COLOR_LIGHT_COLOR_TEMPERATURE:
      return ZigbeeEP::setAttributePersistent(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMPERATURE_MIREDS_ID, persistent);
    default: log_e("Unknown color light attribute"); return false;
  }
}

void ZigbeeColorDimmableLight::restorePersistedState() {
  uint8_t on_off = 0;
  uint8_t level = _current_level;
  uint8_t mode = _current_color_mode;
  uint16_t x = 0;
  uint16_t y = 0;
  uint8_t hue = _current_hsv.h;
  uint8_t saturation = _current_hsv.s;
  uint16_t temperature = _current_color_temperature;

  if (getClusterAttribute(EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID, &on_off, sizeof(on_off))) {
    _on_off_value = on_off;
    _current_state = on_off != 0;
  }
  if (getClusterAttribute(EZB_ZCL_CLUSTER_ID_LEVEL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID, &level, sizeof(level))) {
    _current_level = level;
    _current_hsv.v = level;
  }
  if (getClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_MODE_ID, &mode, sizeof(mode))) {
    _current_color_mode = mode;
  }
  if (getClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_X_ID, &x, sizeof(x))
      && getClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_Y_ID, &y, sizeof(y))) {
    _current_color = espXYToRgbColor(255, x, y, false);
  }
  if (getClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_HUE_ID, &hue, sizeof(hue))) {
    _current_hsv.h = hue;
  }
  if (getClusterAttribute(
        EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_SATURATION_ID, &saturation, sizeof(saturation)
      )) {
    _current_hsv.s = saturation;
  }
  if (getClusterAttribute(
        EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMPERATURE_MIREDS_ID, &temperature, sizeof(temperature)
      )) {
    _current_color_temperature = temperature;
  }
  lightChangedByMode();
}

void ZigbeeColorDimmableLight::lightChangedRgb() {
  if (_on_light_change_rgb) {
    _on_light_change_rgb(_current_state, _current_color.r, _current_color.g, _current_color.b, _current_level);
  }
}

void ZigbeeColorDimmableLight::lightChangedHsv() {
  if (_on_light_change_hsv) {
    _on_light_change_hsv(_current_state, _current_hsv.h, _current_hsv.s, _current_hsv.v);
  }
}

void ZigbeeColorDimmableLight::lightChangedTemp() {
  if (_on_light_change_temp) {
    _on_light_change_temp(_current_state, _current_level, _current_color_temperature);
  }
}

void ZigbeeColorDimmableLight::lightChangedByMode() {
  // Call the appropriate callback based on current color mode
  switch (_current_color_mode) {
    case ZIGBEE_COLOR_MODE_CURRENT_X_Y:    lightChangedRgb(); break;
    case ZIGBEE_COLOR_MODE_HUE_SATURATION: lightChangedHsv(); break;
    case ZIGBEE_COLOR_MODE_TEMPERATURE:    lightChangedTemp(); break;
    default:                               log_e("Unknown color mode: %u", _current_color_mode); break;
  }
}

bool ZigbeeColorDimmableLight::setLight(bool state, uint8_t level, uint8_t red, uint8_t green, uint8_t blue) {
  // Check if XY color capability is enabled
  if (!(_color_capabilities & ZIGBEE_COLOR_CAPABILITY_X_Y)) {
    log_e("XY color capability not enabled. Current capabilities: 0x%04x", _color_capabilities);
    return false;
  }
  if (!setLightColorMode(ZIGBEE_COLOR_MODE_CURRENT_X_Y)) {
    log_e("Failed to set light color mode: %d", ZIGBEE_COLOR_MODE_CURRENT_X_Y);
    return false;
  }
  ezb_zcl_status_t ret = EZB_ZCL_STATUS_SUCCESS;
  // Update all attributes
  _current_state = state;
  _on_off_value = state ? 1 : 0;
  _current_level = level;
  _current_color = {red, green, blue};
  lightChangedRgb();

  espXyColor_t xy_color = espRgbColorToXYColor(_current_color);
  espHsvColor_t hsv_color = espRgbColorToHsvColor(_current_color);
  // Clamp hue and saturation to valid Zigbee range (0-254, where 254 = 0xFE is max per ZCL spec)
  uint8_t hue = std::min(std::max((uint8_t)hsv_color.h, (uint8_t)0), (uint8_t)254);
  uint8_t saturation = std::min(std::max((uint8_t)hsv_color.s, (uint8_t)0), (uint8_t)254);
  // Update HSV state
  _current_hsv = hsv_color;

  log_v("Updating light state: %d, level: %u, color: %u, %u, %u", state, level, red, green, blue);
  ret = setClusterAttribute(EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID, &_on_off_value, false);
  if (ret != EZB_ZCL_STATUS_SUCCESS) {
    log_e("Failed to set light state: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
    return false;
  }
  ret = setClusterAttribute(EZB_ZCL_CLUSTER_ID_LEVEL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID, &_current_level, false);
  if (ret != EZB_ZCL_STATUS_SUCCESS) {
    log_e("Failed to set light level: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
    return false;
  }
  ret = setClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_X_ID, &xy_color.x, false);
  if (ret != EZB_ZCL_STATUS_SUCCESS) {
    log_e("Failed to set light xy color: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
    return false;
  }
  ret = setClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_Y_ID, &xy_color.y, false);
  if (ret != EZB_ZCL_STATUS_SUCCESS) {
    log_e("Failed to set light y color: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
    return false;
  }
  ret = setClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_HUE_ID, &hue, false);
  if (ret != EZB_ZCL_STATUS_SUCCESS) {
    log_e("Failed to set light hue: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
    return false;
  }
  ret = setClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_SATURATION_ID, &saturation, false);
  if (ret != EZB_ZCL_STATUS_SUCCESS) {
    log_e("Failed to set light saturation: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
    return false;
  }
  return true;
}

bool ZigbeeColorDimmableLight::setLightState(bool state) {
  if (_current_state == state) {
    return true;  // No change needed
  }

  _current_state = state;
  _on_off_value = state ? 1 : 0;
  ezb_zcl_status_t ret = setClusterAttribute(EZB_ZCL_CLUSTER_ID_ON_OFF, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_ON_OFF_ON_OFF_ID, &_on_off_value, false);

  if (ret == EZB_ZCL_STATUS_SUCCESS) {
    lightChangedByMode();  // Call appropriate callback based on current color mode
  } else {
    log_e("Failed to set light state: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
  }

  return ret == EZB_ZCL_STATUS_SUCCESS;
}

bool ZigbeeColorDimmableLight::setLightLevel(uint8_t level) {
  if (_current_level == level) {
    return true;  // No change needed
  }

  _current_level = level;
  // Update HSV value if in HSV mode
  if (_current_color_mode == ZIGBEE_COLOR_MODE_HUE_SATURATION) {
    _current_hsv.v = level;
  }

  ezb_zcl_status_t ret = setClusterAttribute(EZB_ZCL_CLUSTER_ID_LEVEL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID, &_current_level, false);

  if (ret == EZB_ZCL_STATUS_SUCCESS) {
    lightChangedByMode();  // Call appropriate callback based on current color mode
  } else {
    log_e("Failed to set light level: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
  }

  return ret == EZB_ZCL_STATUS_SUCCESS;
}

bool ZigbeeColorDimmableLight::setLightColor(uint8_t red, uint8_t green, uint8_t blue) {
  return setLight(_current_state, _current_level, red, green, blue);
}

bool ZigbeeColorDimmableLight::setLightColor(espRgbColor_t rgb_color) {
  return setLight(_current_state, _current_level, rgb_color.r, rgb_color.g, rgb_color.b);
}

bool ZigbeeColorDimmableLight::setLightColor(espHsvColor_t hsv_color) {
  // Check if Hue/Saturation color capability is enabled
  if (!(_color_capabilities & ZIGBEE_COLOR_CAPABILITY_HUE_SATURATION)) {
    log_e("Hue/Saturation color capability not enabled. Current capabilities: 0x%04x", _color_capabilities);
    return false;
  }

  ezb_zcl_status_t ret = EZB_ZCL_STATUS_SUCCESS;
  if (!setLightColorMode(ZIGBEE_COLOR_MODE_HUE_SATURATION)) {
    log_e("Failed to set light color mode: %d", ZIGBEE_COLOR_MODE_HUE_SATURATION);
    return false;
  }
  // Update HSV state and level from value component
  _current_hsv = hsv_color;
  _current_level = hsv_color.v;  // Use HSV value component to update brightness level
  lightChangedHsv();

  // Clamp hue and saturation to valid Zigbee range (0-254, where 254 = 0xFE is max per ZCL spec)
  uint8_t hue = std::clamp((uint8_t)hsv_color.h, (uint8_t)0, (uint8_t)254);
  uint8_t saturation = std::clamp((uint8_t)hsv_color.s, (uint8_t)0, (uint8_t)254);

  log_v("Updating light HSV: H=%u, S=%u, V=%u (level=%u)", hue, saturation, hsv_color.v, _current_level);
  ret = setClusterAttribute(EZB_ZCL_CLUSTER_ID_LEVEL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_LEVEL_CURRENT_LEVEL_ID, &_current_level, false);
  if (ret != EZB_ZCL_STATUS_SUCCESS) {
    log_e("Failed to set light level: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
    return false;
  }
  ret = setClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_HUE_ID, &hue, false);
  if (ret != EZB_ZCL_STATUS_SUCCESS) {
    log_e("Failed to set light hue: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
    return false;
  }
  ret = setClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_SATURATION_ID, &saturation, false);
  if (ret != EZB_ZCL_STATUS_SUCCESS) {
    log_e("Failed to set light saturation: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
    return false;
  }
  return true;
}

bool ZigbeeColorDimmableLight::setLightColorTemperature(uint16_t color_temperature) {
  // Check if Color Temperature capability is enabled
  if (!(_color_capabilities & ZIGBEE_COLOR_CAPABILITY_COLOR_TEMP)) {
    log_e("Color temperature capability not enabled. Current capabilities: 0x%04x", _color_capabilities);
    return false;
  }
  if (!setLightColorMode(ZIGBEE_COLOR_MODE_TEMPERATURE)) {
    log_e("Failed to set light color mode: %d", ZIGBEE_COLOR_MODE_TEMPERATURE);
    return false;
  }

  _current_color_temperature = color_temperature;
  lightChangedTemp();

  log_v("Updating light color temperature: %u", color_temperature);

  ezb_zcl_status_t ret = setClusterAttribute(
    EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMPERATURE_MIREDS_ID, &_current_color_temperature, false
  );
  if (ret != EZB_ZCL_STATUS_SUCCESS) {
    log_e("Failed to set light color temperature: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
    return false;
  }
  return true;
}

bool ZigbeeColorDimmableLight::isColorModeSupported(uint8_t color_mode) {
  switch (color_mode) {
    case ZIGBEE_COLOR_MODE_CURRENT_X_Y:    return (_color_capabilities & ZIGBEE_COLOR_CAPABILITY_X_Y) != 0;
    case ZIGBEE_COLOR_MODE_HUE_SATURATION: return (_color_capabilities & ZIGBEE_COLOR_CAPABILITY_HUE_SATURATION) != 0;
    case ZIGBEE_COLOR_MODE_TEMPERATURE:    return (_color_capabilities & ZIGBEE_COLOR_CAPABILITY_COLOR_TEMP) != 0;
    default:                               return false;
  }
}

bool ZigbeeColorDimmableLight::setLightColorMode(uint8_t color_mode) {
  if (color_mode > ZIGBEE_COLOR_MODE_TEMPERATURE) {
    log_e("Invalid color mode: %u", color_mode);
    return false;
  }

  // Check if the requested color mode is supported by capabilities
  if (!isColorModeSupported(color_mode)) {
    log_e("Color mode %u not supported by current capabilities: 0x%04x", color_mode, _color_capabilities);
    return false;
  }

  log_v("Setting color mode: %u", color_mode);
  ezb_zcl_status_t ret =
    setClusterAttribute(EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_MODE_ID, &color_mode, false);
  if (ret != EZB_ZCL_STATUS_SUCCESS) {
    log_e("Failed to set light color mode: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
    return false;
  }
  _current_color_mode = color_mode;
  return true;
}

bool ZigbeeColorDimmableLight::setLightColorCapabilities(uint16_t capabilities) {
  if (capabilities > 0x001f) {
    log_e("Invalid color capabilities value: 0x%04x (max: 0x001f)", capabilities);
    return false;
  }

  if (Zigbee.endpointsRegistered()) {
    _color_capabilities = capabilities;
    ezb_zcl_status_t ret = setClusterAttribute(
      EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_CAPABILITIES_ID, (void *)&_color_capabilities, false
    );
    if (ret != EZB_ZCL_STATUS_SUCCESS) {
      log_e("Failed to set color capabilities: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
      return false;
    }
    log_v("Color capabilities set to: 0x%04x", _color_capabilities);
    return true;
  }

  if (!requireBeforeAddEndpoint("setLightColorCapabilities")) {
    return false;
  }

  _color_capabilities = capabilities;
  if (!setEpClusterAttrValue(
        EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_CAPABILITIES_ID, &_color_capabilities
      )) {
    log_e("Failed to set color capabilities on endpoint descriptor");
    return false;
  }
  log_v("Color capabilities set to: 0x%04x", _color_capabilities);
  return true;
}

bool ZigbeeColorDimmableLight::setLightColorTemperatureRange(uint16_t min_temp, uint16_t max_temp) {
  if (!(_color_capabilities & ZIGBEE_COLOR_CAPABILITY_COLOR_TEMP)) {
    log_e("Color temperature capability not enabled. Current capabilities: 0x%04x", _color_capabilities);
    return false;
  }

  if (Zigbee.endpointsRegistered()) {
    _color_temp_physical_min_mireds = min_temp;
    _color_temp_physical_max_mireds = max_temp;
    ezb_zcl_status_t ret = setClusterAttribute(
      EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMP_PHYSICAL_MIN_MIREDS_ID,
      (void *)&_color_temp_physical_min_mireds, false
    );
    if (ret != EZB_ZCL_STATUS_SUCCESS) {
      log_e("Failed to set min color temperature: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
      return false;
    }
    ret = setClusterAttribute(
      EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMP_PHYSICAL_MAX_MIREDS_ID,
      (void *)&_color_temp_physical_max_mireds, false
    );
    if (ret != EZB_ZCL_STATUS_SUCCESS) {
      log_e("Failed to set max color temperature: 0x%x: %s", ret, esp_zb_zcl_status_to_name(ret));
      return false;
    }
    return true;
  }

  if (!requireBeforeAddEndpoint("setLightColorTemperatureRange")) {
    return false;
  }

  _color_temp_physical_min_mireds = min_temp;
  _color_temp_physical_max_mireds = max_temp;
  if (!addOrSetEpClusterAttr(
        EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMP_PHYSICAL_MIN_MIREDS_ID,
        (void *)&_color_temp_physical_min_mireds, ezb_zcl_color_control_cluster_desc_add_attr
      )) {
    log_e("Failed to set min color temperature on endpoint descriptor");
    return false;
  }
  if (!addOrSetEpClusterAttr(
        EZB_ZCL_CLUSTER_ID_COLOR_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMP_PHYSICAL_MAX_MIREDS_ID,
        (void *)&_color_temp_physical_max_mireds, ezb_zcl_color_control_cluster_desc_add_attr
      )) {
    log_e("Failed to set max color temperature on endpoint descriptor");
    return false;
  }
  return true;
}

#endif  // CONFIG_ZB_ENABLED
