# Matter Device Identity Example

This example shows how to set node identity and commissioning codes on the `Matter` singleton before `Matter.begin()`. It is an on/off light (same hardware as Matter On/Off Light) plus VendorName, ProductName, DeviceName (NodeLabel), SerialNumber, hardware version, software version, and a non-default discriminator/PIN.

Other examples use `matterSetExampleIdentity("Color Light")` for vendor `Espressif` and product `<SoC> <endpoint>`. This sketch sets custom values instead.

Use the **generated** pairing codes from `matterWaitUntilReady()` after `Matter.begin()`. Before `begin()` the getters log a warning and return empty. Do not use a remembered Arduino test code (`34970112332`) when the PIN or discriminator has been changed.

## Supported Targets

| SoC      | This sketch            | CHIPoBLE | Also in prebuild       | LED      |
| -------- | ---------------------- | -------- | ---------------------- | -------- |
| ESP32    | Wi-Fi (SSID in sketch) | Off      | Ethernet (EMAC or SPI) | Required |
| ESP32-S2 | Wi-Fi (SSID in sketch) | Off      | Ethernet (SPI)         | Required |
| ESP32-S3 | Wi-Fi (hub)            | On       | Ethernet (SPI)         | Required |
| ESP32-C3 | Wi-Fi (hub)            | On       | Ethernet (SPI)         | Required |
| ESP32-C5 | Wi-Fi (hub)            | On       | Ethernet (SPI)         | Required |
| ESP32-C6 | Wi-Fi (hub, default)   | On       | Thread, Ethernet (SPI) | Required |
| ESP32-S31 | Wi-Fi (hub, default)   | On       | Thread, Ethernet (SPI) | Required |
| ESP32-H2 | Thread (hub)           | On       | Ethernet (SPI)         | Required |
| ESP32-H4 | Thread (hub)           | On       | Ethernet (SPI)         | Required |

### Note on Commissioning

This table is what **this sketch** does on the Arduino IDE prebuild. It does not call `Matter.selectNetwork()` or start Ethernet.

CHIPoBLE is compiled in only when `CONFIG_ENABLE_CHIPOBLE` is set:

- **Arduino IDE:** original ESP32 is Bluedroid (no CHIPoBLE) and ESP32-S2 has no Bluetooth. Those two call `matterConnectWiFi(WIFI_SSID, WIFI_PASSWORD)`. C3/C5/C6/S3/H2 use NimBLE + CHIPoBLE.
- **Arduino as an ESP-IDF component:** original ESP32 can enable `CONFIG_BT_ENABLED`, `CONFIG_BT_NIMBLE_ENABLED`, and `CONFIG_ENABLE_CHIPOBLE`. This sketch then skips the hardcoded Wi-Fi path and commissions over BLE.
- **ESP32-C6:** dual-stack prebuild. Without `selectNetwork()` this sketch uses **Wi-Fi + CHIPoBLE**.
- **ESP32-C5:** Wi-Fi + CHIPoBLE by default (Tools → Matter Network → Wi-Fi). Thread is Tools → Matter Network → Thread.

To change the path, call `Matter.selectNetwork()` **before** any accessory `begin()`. On-network: `selectNetwork(net, true)` (CHIPoBLE off). CHIPoBLE: `selectNetwork(net)` (BLE stays on). Do not also call `setBLECommissioningEnabled()`.

- Wi-Fi + CHIPoBLE: [MatterCHIPoBLEWiFi](../../Commissioning/MatterCHIPoBLEWiFi)
- Wi-Fi on-network (CHIPoBLE off): [MatterOnNetworkWiFi](../../Commissioning/MatterOnNetworkWiFi)
- Thread + CHIPoBLE (ESP32-C5 / ESP32-C6 / ESP32-H2 / ESP32-H4 / ESP32-S31): [MatterCHIPoBLEThread](../../Commissioning/MatterCHIPoBLEThread)
- Thread on-network (ESP32-C5 / ESP32-C6 / ESP32-H2 / ESP32-H4 / ESP32-S31): [MatterOnNetworkThread](../../Commissioning/MatterOnNetworkThread)
- Ethernet (CHIPoBLE off): [MatterOnNetworkEthernet](../../Commissioning/MatterOnNetworkEthernet)

## Call order

```cpp
Matter.setVendorName("Espressif");
Matter.setProductName("KitchenLight");
Matter.setDeviceName("KitchenHub");   // Basic Information NodeLabel
Matter.setSerialNumber("KH-000123");
Matter.setHardwareVersion(7);
Matter.setHardwareVersionString("RevA");
Matter.setSoftwareVersion(7);             // Alexa/controller firmware version
Matter.setSoftwareVersionString("1.0.7");
Matter.setSetupDiscriminator(0xF01);  // 0–0xFFF; test default is 0xF00
Matter.setSetupPasscode(20202024);    // valid PIN; test default is 20202021

OnOffLight.begin(lastOnOffState);
Matter.begin();  // applies identity and regenerates SPAKE2+ if the PIN changed
matterWaitUntilReady();  // prints live pairing codes after begin()
```

Setters after `Matter.begin()` log a warning and have no effect. String setters copy the text (literals, stack buffers, and `String` are all safe). Limits: names and serial 32, hardware version string 64.

`setDeviceName()` writes NodeLabel. On a single-endpoint node, controllers often use that as the device title. On a composed node it is the parent/node name; child lights are not renamed (use `MatterEndPoint::setTagList()` for switch-style tags, not light titles).

Do not change Vendor ID / Product ID from a sketch unless the DAC matches. SoftwareVersion is Basic Information from ConfigurationManager (in RAM for this boot). HardwareVersion is DeviceInstanceInfoProvider.

Production devices should use a unique random PIN and discriminator per unit (factory NVS). This example stores values in RAM and reapplies them every boot.

## Commissioned, connected, online

`setup()` waits for commissioning / CASE via `matterWaitUntilReady()`, then drives the LED from local Matter state (`updateAccessory()`). `loop()` keeps the button live, calls `matterRestartIfNoFabric()`, and samples `Matter.isOnline()` every 2.5 seconds, logging only when the CASE session goes up or down.

1. `Matter.isDeviceCommissioned()` — fabric exists (pairing wait)
2. `Matter.isDeviceConnected()` — Wi-Fi, Thread, or Ethernet IPv6 is up
3. `Matter.isOnline()` — a controller has an active CASE session (stays true until the session is idle-evicted, not when the user closes the app)

Do not gate the LED on `isOnline()`. After a power cycle the light restores last on/off even if the hub is off. See [Matter Status](../MatterStatus) for a periodic print of all three flags.

## Hardware

- LED: `LED_BUILTIN` or pin 2
- Button: `BOOT_PIN` — short press toggles, hold 5 s decommissions

## Building and Flashing

1. Open `MatterDeviceIdentity.ino`.
2. Board: your ESP32 target.
3. Partition Scheme: **Matter 4 MB with spiffs**.
4. Enable **Erase All Flash Before Sketch Upload**.
5. Upload. Serial 115200.

Erase flash after changing identity or pairing codes. Controllers cache names at commissioning.

## Related Documentation

- [Matter Overview](https://docs.espressif.com/projects/arduino-esp32/en/latest/matter/matter.html)
- [Matter Status](../MatterStatus) — commissioned / connected / online
- [Matter Smart Buttons TagList](../../Control/MatterSmartButtonsTagList) — Descriptor tags (not light names)

## License

Apache License 2.0.
