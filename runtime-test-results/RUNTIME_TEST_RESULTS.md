## Runtime Test Results

:x: **The test workflows are failing. Please check the run logs.** :x:

### Validation Tests

#### Hardware

Test|ESP32|ESP32-C3|ESP32-C5|ESP32-C6|ESP32-H2|ESP32-P4|ESP32-S2|ESP32-S3
-|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:
adc_pwm|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
ble|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|-|-|Error :fire:
ble_audio|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|-|-|Error :fire:
ble_dual_role|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|-|-|Error :fire:
bt_classic|Error :fire:|-|-|-|-|-|-|-
bt_inuse_override|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|-|-|Error :fire:
bt_mem_wrap|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|-|-|Error :fire:
clock|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
dac|Error :fire:|-|-|-|-|-|Error :fire:|-
democfg|Error :fire:|-|Error :fire:|Error :fire:|-|-|Error :fire:|Error :fire:
eeprom|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
esp_now|Error :fire:|Error :fire:|Error :fire:|Error :fire:|-|-|Error :fire:|Error :fire:
ethernet|Error :fire:|-|-|-|-|Error :fire:|-|-
fs|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
hash|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
hello_world|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
i2s|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
keyboard_layout|-|-|-|-|-|Error :fire:|Error :fire:|Error :fire:
multitasking|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
network_client|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
networking|Error :fire:|Error :fire:|Error :fire:|Error :fire:|-|-|Error :fire:|Error :fire:
nvs|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
openthread|-|-|Error :fire:|Error :fire:|Error :fire:|-|-|-
ota|Error :fire:|Error :fire:|Error :fire:|Error :fire:|-|-|Error :fire:|Error :fire:
periman|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
power_management|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
psram|Error :fire:|-|Error :fire:|-|-|Error :fire:|Error :fire:|Error :fire:
signed_ota|Error :fire:|Error :fire:|Error :fire:|Error :fire:|-|-|Error :fire:|Error :fire:
ticker|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
timer|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
tls_http|Error :fire:|Error :fire:|Error :fire:|Error :fire:|-|-|Error :fire:|Error :fire:
touch|Error :fire:|-|-|-|-|Error :fire:|Error :fire:|Error :fire:
uart|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
unity|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
update_partition_label|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:|Error :fire:
webserver|Error :fire:|Error :fire:|Error :fire:|Error :fire:|-|-|Error :fire:|Error :fire:
wifi|Error :fire:|Error :fire:|Error :fire:|Error :fire:|-|-|Error :fire:|Error :fire:
wifi_ap|Error :fire:|Error :fire:|Error :fire:|Error :fire:|-|-|Error :fire:|Error :fire:
zigbee|-|-|Error :fire:|Error :fire:|Error :fire:|-|-|-

#### Wokwi

Test|ESP32|ESP32-C3|ESP32-C6|ESP32-H2|ESP32-P4|ESP32-S2|ESP32-S3
-|:-:|:-:|:-:|:-:|:-:|:-:|:-:
console|17/17 :white_check_mark:|17/17 :white_check_mark:|17/17 :white_check_mark:|17/17 :white_check_mark:|17/17 :white_check_mark:|17/17 :white_check_mark:|17/17 :white_check_mark:
eeprom|38/38 :white_check_mark:|38/38 :white_check_mark:|38/38 :white_check_mark:|38/38 :white_check_mark:|38/38 :white_check_mark:|38/38 :white_check_mark:|38/38 :white_check_mark:
fs|64/64 :white_check_mark:|64/64 :white_check_mark:|64/64 :white_check_mark:|64/64 :white_check_mark:|64/64 :white_check_mark:|64/64 :white_check_mark:|64/64 :white_check_mark:
gpio|1/1 :white_check_mark:|1/1 :white_check_mark:|1/1 :white_check_mark:|1/1 :white_check_mark:|1/1 :white_check_mark:|1/1 :white_check_mark:|1/1 :white_check_mark:
hash|115/115 :white_check_mark:|115/115 :white_check_mark:|115/115 :white_check_mark:|115/115 :white_check_mark:|115/115 :white_check_mark:|115/115 :white_check_mark:|115/115 :white_check_mark:
hello_world|1/1 :white_check_mark:|1/1 :white_check_mark:|1/1 :white_check_mark:|1/1 :white_check_mark:|1/1 :white_check_mark:|1/1 :white_check_mark:|1/1 :white_check_mark:
i2c_master|8/8 :white_check_mark:|8/8 :white_check_mark:|8/8 :white_check_mark:|7/7 :white_check_mark:|7/7 :white_check_mark:|8/8 :white_check_mark:|8/8 :white_check_mark:
keyboard_layout|-|-|-|-|10/10 :white_check_mark:|10/10 :white_check_mark:|10/10 :white_check_mark:
mdns_cleanup|6/6 :white_check_mark:|6/6 :white_check_mark:|6/6 :white_check_mark:|6/6 :white_check_mark:|6/6 :white_check_mark:|6/6 :white_check_mark:|6/6 :white_check_mark:
multitasking|10/10 :white_check_mark:|9/9 :white_check_mark:|9/9 :white_check_mark:|9/9 :white_check_mark:|10/10 :white_check_mark:|9/9 :white_check_mark:|10/10 :white_check_mark:
network_client|29/29 :white_check_mark:|29/29 :white_check_mark:|29/29 :white_check_mark:|29/29 :white_check_mark:|29/29 :white_check_mark:|29/29 :white_check_mark:|29/29 :white_check_mark:
networking|30/30 :white_check_mark:|30/30 :white_check_mark:|30/30 :white_check_mark:|-|29/29 :white_check_mark:|30/30 :white_check_mark:|30/30 :white_check_mark:
nvs|54/54 :white_check_mark:|54/54 :white_check_mark:|108/108 :white_check_mark:|108/108 :white_check_mark:|108/108 :white_check_mark:|54/54 :white_check_mark:|81/81 :white_check_mark:
psram|14/14 :white_check_mark:|-|-|-|11/11 :white_check_mark:|14/14 :white_check_mark:|14/14 :white_check_mark:
sdcard|11/11 :white_check_mark:|11/11 :white_check_mark:|11/11 :white_check_mark:|11/11 :white_check_mark:|11/11 :white_check_mark:|11/11 :white_check_mark:|11/11 :white_check_mark:
spi|16/16 :white_check_mark:|16/16 :white_check_mark:|16/16 :white_check_mark:|16/16 :white_check_mark:|16/16 :white_check_mark:|16/16 :white_check_mark:|16/16 :white_check_mark:
ticker|19/19 :white_check_mark:|19/19 :white_check_mark:|19/19 :white_check_mark:|19/19 :white_check_mark:|19/19 :white_check_mark:|19/19 :white_check_mark:|19/19 :white_check_mark:
timer|10/10 :white_check_mark:|11/11 :white_check_mark:|11/11 :white_check_mark:|11/11 :white_check_mark:|11/11 :white_check_mark:|11/11 :white_check_mark:|11/11 :white_check_mark:
uart|26/26 :white_check_mark:|25/25 :white_check_mark:|25/25 :white_check_mark:|25/25 :white_check_mark:|25/25 :white_check_mark:|26/26 :white_check_mark:|25/25 :white_check_mark:
unity|41/41 :white_check_mark:|41/41 :white_check_mark:|41/41 :white_check_mark:|41/41 :white_check_mark:|41/41 :white_check_mark:|41/41 :white_check_mark:|41/41 :white_check_mark:
update_partition_label|14/14 :white_check_mark:|14/14 :white_check_mark:|14/14 :white_check_mark:|14/14 :white_check_mark:|14/14 :white_check_mark:|14/14 :white_check_mark:|14/14 :white_check_mark:
wifi|38/38 :white_check_mark:|19/19 :white_check_mark:|19/19 :white_check_mark:|-|-|38/38 :white_check_mark:|57/57 :white_check_mark:

### Performance Tests

- **coremark**
  - ESP32 - Error - :fire:
  - ESP32-C3 - Error - :fire:
  - ESP32-C5 - Error - :fire:
  - ESP32-C6 - Error - :fire:
  - ESP32-H2 - Error - :fire:
  - ESP32-P4 - Error - :fire:
  - ESP32-S2 - Error - :fire:
  - ESP32-S3 - Error - :fire:

- **fibonacci**
  - ESP32 - Error - :fire:
  - ESP32-C3 - Error - :fire:
  - ESP32-C5 - Error - :fire:
  - ESP32-C6 - Error - :fire:
  - ESP32-H2 - Error - :fire:
  - ESP32-P4 - Error - :fire:
  - ESP32-S2 - Error - :fire:
  - ESP32-S3 - Error - :fire:

- **linpack_double**
  - ESP32 - Error - :fire:
  - ESP32-C3 - Error - :fire:
  - ESP32-C5 - Error - :fire:
  - ESP32-C6 - Error - :fire:
  - ESP32-H2 - Error - :fire:
  - ESP32-P4 - Error - :fire:
  - ESP32-S2 - Error - :fire:
  - ESP32-S3 - Error - :fire:

- **linpack_float**
  - ESP32 - Error - :fire:
  - ESP32-C3 - Error - :fire:
  - ESP32-C5 - Error - :fire:
  - ESP32-C6 - Error - :fire:
  - ESP32-H2 - Error - :fire:
  - ESP32-P4 - Error - :fire:
  - ESP32-S2 - Error - :fire:
  - ESP32-S3 - Error - :fire:

- **psramspeed**
  - ESP32 - Error - :fire:
  - ESP32-C5 - Error - :fire:
  - ESP32-P4 - Error - :fire:
  - ESP32-S2 - Error - :fire:
  - ESP32-S3 - Error - :fire:

- **ramspeed**
  - ESP32 - Error - :fire:
  - ESP32-C3 - Error - :fire:
  - ESP32-C5 - Error - :fire:
  - ESP32-C6 - Error - :fire:
  - ESP32-H2 - Error - :fire:
  - ESP32-P4 - Error - :fire:
  - ESP32-S2 - Error - :fire:
  - ESP32-S3 - Error - :fire:

- **stream_string**
  - ESP32 - Error - :fire:
  - ESP32-C3 - Error - :fire:
  - ESP32-C5 - Error - :fire:
  - ESP32-C6 - Error - :fire:
  - ESP32-H2 - Error - :fire:
  - ESP32-P4 - Error - :fire:
  - ESP32-S2 - Error - :fire:
  - ESP32-S3 - Error - :fire:

- **superpi**
  - ESP32 - Error - :fire:
  - ESP32-C3 - Error - :fire:
  - ESP32-C5 - Error - :fire:
  - ESP32-C6 - Error - :fire:
  - ESP32-H2 - Error - :fire:
  - ESP32-P4 - Error - :fire:
  - ESP32-S2 - Error - :fire:
  - ESP32-S3 - Error - :fire:



Generated on: 2026/12/16 01:25:24 UTC

[Commit](https://github.com/espressif/arduino-esp32/commit/3594ab50062dfe8fc2869ad7278e8be01b277c39) / [Build and QEMU run](https://github.com/espressif/arduino-esp32/actions/runs/49680779478) / [Hardware and Wokwi run](https://github.com/espressif/arduino-esp32/actions/runs/49685406761) / [Results processing](https://github.com/espressif/arduino-esp32/actions/runs/49690931842)

[Test results](https://github.com/espressif/arduino-esp32/runs/153069724318)
