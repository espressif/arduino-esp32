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

#include "ZigbeeFanControl.h"
#if CONFIG_ZB_ENABLED
#include "ezbee/zha.h"
#include "ezbee/zcl/cluster/fan_control_desc.h"

ZigbeeFanControl::ZigbeeFanControl(uint8_t endpoint) : ZigbeeEP(endpoint) {
  _device_id = EZB_ZHA_THERMOSTAT_DEVICE_ID;  //There is no FAN_CONTROL_DEVICE_ID in the Zigbee spec
  _on_fan_mode_change = nullptr;
  _current_fan_mode = FAN_MODE_OFF;
  _current_fan_mode_sequence = FAN_MODE_SEQUENCE_LOW_MED_HIGH;

  // Endpoint descriptor: Basic + Identify + Fan Control.
  // _device_id is Thermostat (no Fan Control device ID in the spec); the endpoint is registered as a Heating/Cooling Unit.
  ezb_af_ep_config_t ep_config = {
    .ep_id = _endpoint, .app_profile_id = EZB_AF_HA_PROFILE_ID, .app_device_id = EZB_ZHA_HEATING_COOLING_UNIT_DEVICE_ID, .app_device_version = 0, .reserved = 0
  };
  _ep_config = ep_config;
  _ep_desc = ezb_af_create_endpoint_desc(&_ep_config);
  if (_ep_desc == nullptr) {
    log_e("Failed to create fan control endpoint descriptor");
  }
  ezb_af_endpoint_add_cluster_desc(_ep_desc, ezb_zcl_basic_create_cluster_desc(nullptr, EZB_ZCL_CLUSTER_SERVER));
  ezb_af_endpoint_add_cluster_desc(_ep_desc, ezb_zcl_identify_create_cluster_desc(nullptr, EZB_ZCL_CLUSTER_SERVER));
  ezb_af_endpoint_add_cluster_desc(_ep_desc, ezb_zcl_fan_control_create_cluster_desc(nullptr, EZB_ZCL_CLUSTER_SERVER));
}

bool ZigbeeFanControl::setFanModeSequence(ZigbeeFanModeSequence sequence) {
  _current_fan_mode_sequence = sequence;
  _current_fan_mode = FAN_MODE_OFF;
  if (!configureEpClusterAttr(
        "setFanModeSequence", EZB_ZCL_CLUSTER_ID_FAN_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_FAN_CONTROL_FAN_MODE_SEQUENCE_ID,
        (void *)&_current_fan_mode_sequence, ezb_zcl_fan_control_cluster_desc_add_attr
      )) {
    return false;
  }
  return configureEpClusterAttr(
    "setFanModeSequence", EZB_ZCL_CLUSTER_ID_FAN_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_FAN_CONTROL_FAN_MODE_ID, (void *)&_current_fan_mode,
    ezb_zcl_fan_control_cluster_desc_add_attr
  );
}

//set attribute method -> method overridden in child class
void ZigbeeFanControl::zbAttributeSet(const ezb_zcl_set_attr_value_message_t *message) {
  //check the data and call right method
  if (message->info.cluster_id == EZB_ZCL_CLUSTER_ID_FAN_CONTROL) {
    if (message->in.attribute.id == EZB_ZCL_ATTR_FAN_CONTROL_FAN_MODE_ID && message->in.attribute.data.type == EZB_ZCL_ATTR_TYPE_ENUM8) {
      if (message->in.attribute.data.value != nullptr && message->in.attribute.data.size >= 1) {
        uint8_t raw_mode = *(const uint8_t *)message->in.attribute.data.value;
        if (raw_mode <= FAN_MODE_SMART) {
          _current_fan_mode = (ZigbeeFanMode)raw_mode;
          fanModeChanged();
        } else {
          log_w("Fan mode value out of range: %u, ignoring", raw_mode);
        }
      } else {
        log_w("Invalid fan mode attribute: value=%p size=%u", message->in.attribute.data.value, message->in.attribute.data.size);
      }
    } else {
      log_w("Received message ignored. Attribute ID: %u not supported for Fan Control", message->in.attribute.id);
    }
  } else {
    log_w("Received message ignored. Cluster ID: %u not supported for Fan Control", message->info.cluster_id);
  }
}

bool ZigbeeFanControl::setAttributePersistent(ZigbeeFanControlAttribute attribute, bool persistent) {
  if (attribute != ZIGBEE_FAN_MODE) {
    log_e("Unknown fan attribute");
    return false;
  }
  return ZigbeeEP::setAttributePersistent(EZB_ZCL_CLUSTER_ID_FAN_CONTROL, EZB_ZCL_ATTR_FAN_CONTROL_FAN_MODE_ID, persistent);
}

void ZigbeeFanControl::restorePersistedState() {
  uint8_t mode = FAN_MODE_OFF;
  if (!getClusterAttribute(EZB_ZCL_CLUSTER_ID_FAN_CONTROL, EZB_ZCL_CLUSTER_SERVER, EZB_ZCL_ATTR_FAN_CONTROL_FAN_MODE_ID, &mode, sizeof(mode))) {
    return;
  }
  if (mode > FAN_MODE_SMART) {
    return;
  }
  _current_fan_mode = (ZigbeeFanMode)mode;
  if (_on_fan_mode_change) {
    fanModeChanged();
  }
}

void ZigbeeFanControl::fanModeChanged() {
  if (_on_fan_mode_change) {
    _on_fan_mode_change(_current_fan_mode);
  } else {
    log_w("No callback function set for fan mode change");
  }
}

#endif  // CONFIG_ZB_ENABLED
