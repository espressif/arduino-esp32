#########
Libraries
#########

Arduino libraries help you use the features of the ESP32 family of chips with the familiar Arduino API.

Supported Features and Peripherals
----------------------------------

Currently, the Arduino ESP32 supports almost everything available on the ESP32 family with an Arduino-like API.

Not all features are available on all SoCs. Please check the `Product Selector <https://products.espressif.com>`_ page
for more details.

Here is a matrix of the library support status for the main features and peripherals per SoC:

- |yes| Supported through the Arduino Core
- |no| Not supported through the Arduino Core. It can still be used through the ESP-IDF API, but might require rebuilding the static libraries.
- |n/a| Not available on the SoC

.. rst-class:: table-wrap

.. Using substitutions rather than emojis directly because in macOS vscode the emojis don't take a fixed space in the text
   and the table looks weird and hard to edit. This is a workaround to make the table easier to edit. Just write
   |yes|, |no|, |n/a| instead of emojis.

+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Feature              | ESP32 | C2    | C3    | C5    | C6    | C61   | H2    | P4    | S2    | S3    | S31   |
+======================+=======+=======+=======+=======+=======+=======+=======+=======+=======+=======+=======+
| ADC [1]_             | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| BT Classic [9]_      | |yes| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |no|  |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| BLE [2]_             | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |n/a| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Console              | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| DAC                  | |yes| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |yes| | |n/a| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| ESP-NOW [3]_         | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |n/a| | |n/a| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Ethernet [4]_        | |yes| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |yes| | |n/a| | |n/a| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| GPIO                 | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Hall Sensor          | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| I2C                  | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| I2S                  | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| I3C                  | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |no|  | |n/a| | |n/a| | |n/a| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| LEDC                 | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| LP Core [10]_        | |n/a| | |n/a| | |n/a| | |yes| | |yes| | |n/a| | |n/a| | |yes| | |n/a| | |n/a| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Matter (Thread) [6]_ | |n/a| | |n/a| | |n/a| | |yes| | |yes| | |n/a| | |yes| | |n/a| | |n/a| | |n/a| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Matter (Wi-Fi) [7]_  | |yes| | |no|  | |yes| | |yes| | |yes| | |no|  | |n/a| | |n/a| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Matter Ethernet [8]_ | |yes| | |no|  | |yes| | |yes| | |yes| | |no|  | |yes| | |n/a| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| MIPI CSI             | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |no|  | |n/a| | |n/a| | |n/a| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| MIPI DSI             | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |no|  | |n/a| | |n/a| | |n/a| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Motor PWM            | |no|  | |n/a| | |n/a| | |no|  | |no|  | |n/a| | |no|  | |no|  | |n/a| | |no|  | |no|  |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| MSPI                 | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |no|  | |n/a| | |n/a| | |n/a| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Pulse Counter        | |no|  | |no|  | |no|  | |no|  | |no|  | |no|  | |no|  | |no|  | |no|  | |no|  | |no|  |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| RMT                  | |yes| | |yes| | |yes| | |yes| | |yes| | |n/a| | |yes| | |yes| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| SDIO                 | |no|  | |n/a| | |n/a| | |no|  | |no|  | |no|  | |n/a| | |no|  | |n/a| | |no|  | |n/a| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| SDMMC                | |yes| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| PSRAM                | |yes| | |n/a| | |n/a| | |yes| | |n/a| | |yes| | |n/a| | |yes| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Temp. Sensor         | |n/a| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Thread               | |n/a| | |n/a| | |n/a| | |yes| | |yes| | |n/a| | |yes| | |n/a| | |n/a| | |n/a| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Timer                | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Touch                | |yes| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |yes| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| TWAI/CAN-FD          | |no|  | |n/a| | |no|  | |no|  | |no|  | |n/a| | |no|  | |no|  | |no|  | |no|  | |no|  |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| UART                 | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| ULP FSM [11]_        | |yes| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |yes| | |yes| | |n/a| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| ULP RISC-V [12]_     | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |yes| | |yes| | |n/a| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| USB OTG              | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |n/a| | |yes| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| USB Serial           | |n/a| | |n/a| | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |n/a| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Wi-Fi [2]_           | |yes| | |yes| | |yes| | |yes| | |yes| | |yes| | |n/a| | |yes| | |yes| | |yes| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+
| Zigbee [5]_          | |n/a| | |n/a| | |n/a| | |yes| | |yes| | |n/a| | |yes| | |n/a| | |n/a| | |n/a| | |yes| |
+----------------------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+-------+

.. [1] ESP32-P4 calibration schemes not supported yet in IDF and ADC Continuous also lacks IDF support.
   ESP32-S31 has a single attenuation, ``ADC_11db``.

.. [2] ESP32-P4 only supports Wi-Fi and BLE through another SoC by using ``ESP-Hosted``.

.. [3] ESP-NOW is not supported through ``ESP-Hosted``.

.. [4] SPI Ethernet is supported by all ESP32 families and RMII only for ESP32 and ESP32-P4. ESP32-S31 uses RGMII.

.. [5] Non-native Zigbee SoCs can also run Zigbee, but must use another SoC (with Zigbee radio) as a RCP connected by UART/SPI.
   Check the `Gateway example <https://github.com/espressif/arduino-esp32/tree/master/libraries/Zigbee/examples/Zigbee_Gateway>`_ for more details.

.. [6] Matter-over-Thread is in the Arduino IDE prebuild for ESP32-C6 and ESP32-S31 (dual-stack with Wi-Fi), ESP32-H2 (Thread only), and ESP32-C5 when **Tools → Matter Network → Thread** (same ``esp32c5/`` folder; ``libespressif__esp_matter.thread.a``).
   Check the `Arduino_ESP_Matter_over_OpenThread example <https://github.com/espressif/arduino-esp32/tree/master/idf_component_examples/Arduino_ESP_Matter_over_OpenThread>`_ for more details.

.. [7] Matter-over-Wi-Fi is in the Arduino IDE prebuild for ESP32, ESP32-S2, ESP32-S3, ESP32-S31, ESP32-C3, ESP32-C5, and ESP32-C6.
   ESP32-H2 has no Wi-Fi. ESP32-C2 and ESP32-C61 need Arduino as an ESP-IDF component or rebuilt static libraries.

.. [8] Matter-over-Ethernet is on-network only (no Network Commissioning cluster; CHIPoBLE off).
   SPI PHYs (W5500, DM9051, KSZ8851SNL) work on every Arduino Matter SoC; tested with ESP32 + W5500.
   Internal RMII EMAC is original ESP32 only. ESP32-S31 uses RGMII. See the `MatterOnNetworkEthernet <https://github.com/espressif/arduino-esp32/tree/master/libraries/Matter/examples/Commissioning/MatterOnNetworkEthernet>`_ example.

.. [9] ESP32-S31 has Bluetooth Classic hardware. The prebuild enables NimBLE only, so ``BluetoothSerial`` requires using Arduino as an ESP-IDF component or rebuilding the static libraries.
   For more information, see the :doc:`Arduino as an ESP-IDF component documentation </esp-idf_component>` or the
   :doc:`Lib Builder documentation </lib_builder>`, respectively.

.. [10] The LP core program is ``arduino_ulp_lp_code.h`` in the sketch folder. The LP program uses all of LP RAM except about 7 KB, which stays available for the deep-sleep wake stub and ``RTC_DATA_ATTR``. See :doc:`/libraries/lp_core`.

.. [11] The FSM program is ``ulp_fsm_main.h`` in the sketch folder. The original ESP32 reserve is 512 bytes. The ESP32-S2 and ESP32-S3 share a 4096-byte RTC slow-memory reserve with the RISC-V ULP, and the two coprocessors run one at a time. See :doc:`/libraries/ulp_riscv`.

.. [12] The ULP RISC-V program is ``arduino_ulp_lp_code.h`` in the sketch folder. The build compiles it with the RISC-V toolchain. The main CPU on the ESP32-S2 and ESP32-S3 is Xtensa. See :doc:`/libraries/ulp_riscv`.

.. note:: The ESP32-C2 and ESP32-C61 are only supported using Arduino as an ESP-IDF component or by rebuilding the static libraries.

.. include:: ../common/datasheet.inc


The documentation for each library is grouped below. Libraries that opt in to
header-generated API documentation include an **API Reference** subpage under
their library entry.

.. note::
    Please be advised that we cannot ensure continuous compatibility between the Arduino Core ESP32 APIs and ESP8266 APIs, as well as Arduino-Core APIs (Arduino.cc).
    While our aim is to maintain harmony, the addition of new features may result in occasional divergence. We strive to achieve the best possible integration but acknowledge
    that perfect compatibility might not always be feasible. Please refer to the documentation for any specific considerations.

Library Documentation
---------------------

.. libraries-toctree::
