# Matter Enhanced Smart Button Example

This example is still **one** physical button (BOOT), not several tagged switches. It enables Switch `FEATURE_ALL` and maps those actions to named gestures:

| Physical action | Gesture printed on Serial | Matter events |
| --- | --- | --- |
| One tap | `SINGLE CLICK` | `InitialPress` + `ShortRelease` + `MultiPressComplete` (1) |
| Two taps | `DOUBLE CLICK` | plus `MultiPressOngoing` (2) + `MultiPressComplete` (2) |
| Three taps | `TRIPLE CLICK` | same pattern, count 3 (up to `multiPressMax`) |
| Hold ~1 s | `LONG PRESS` | `LongPress` + `LongRelease` |
| Hold 5 s | factory reset | `Matter.decommission()` — not a Switch event |

For a short-click-only single button, see [MatterSmartButton](../MatterSmartButton). For **three** short-click buttons with Descriptor tags, see [MatterSmartButtonsTagList](../MatterSmartButtonsTagList).

Hubs advertise those features from the FeatureMap. Home Assistant typically exposes separate triggers. Apple Home, Alexa, and Google Home often treat a Generic Switch as a single press and may ignore long-press / multi-press.

## Supported Targets

| SoC      | This sketch            | CHIPoBLE | Also in prebuild       |
| -------- | ---------------------- | -------- | ---------------------- |
| ESP32    | Wi-Fi (SSID in sketch) | Off      | Ethernet (EMAC or SPI) |
| ESP32-S2 | Wi-Fi (SSID in sketch) | Off      | Ethernet (SPI)         |
| ESP32-S3 | Wi-Fi (hub)            | On       | Ethernet (SPI)         |
| ESP32-C3 | Wi-Fi (hub)            | On       | Ethernet (SPI)         |
| ESP32-C5 | Wi-Fi (hub)            | On       | Ethernet (SPI)         |
| ESP32-C6 | Wi-Fi (hub, default)   | On       | Thread, Ethernet (SPI) |
| ESP32-S31 | Wi-Fi (hub, default)   | On       | Thread, Ethernet (SPI) |
| ESP32-H2 | Thread (hub)           | On       | Ethernet (SPI)         |
| ESP32-H4 | Thread (hub)           | On       | Ethernet (SPI)         |

### Note on Commissioning

This table is what **this sketch** does. It does not call `Matter.selectNetwork()` or start Ethernet.

- **ESP32 / ESP32-S2:** no CHIPoBLE in the Arduino IDE prebuild. The sketch calls `matterConnectWiFi(WIFI_SSID, WIFI_PASSWORD)`.
- **ESP32-C6 / ESP32-S31:** prebuild is dual-stack. Without `selectNetwork()` this sketch uses **Wi-Fi + CHIPoBLE**. Thread stays unused.
- **ESP32-H2 / ESP32-H4:** Thread + CHIPoBLE (no Wi-Fi).
- **ESP32-C5:** Wi-Fi + CHIPoBLE by default (Tools → Matter Network → Wi-Fi). Thread is Tools → Matter Network → Thread.

To change the path, call `Matter.selectNetwork()` **before** any accessory `begin()`. On-network: `selectNetwork(net, true)` (CHIPoBLE off). CHIPoBLE: `selectNetwork(net)` (BLE stays on). Do not also call `setBLECommissioningEnabled()`.

- Wi-Fi + CHIPoBLE: [MatterCHIPoBLEWiFi](../../Commissioning/MatterCHIPoBLEWiFi)
- Wi-Fi on-network (CHIPoBLE off): [MatterOnNetworkWiFi](../../Commissioning/MatterOnNetworkWiFi)
- Thread + CHIPoBLE (ESP32-C5 / ESP32-C6 / ESP32-H2 / ESP32-H4 / ESP32-S31): [MatterCHIPoBLEThread](../../Commissioning/MatterCHIPoBLEThread)
- Thread on-network (ESP32-C5 / ESP32-C6 / ESP32-H2 / ESP32-H4 / ESP32-S31): [MatterOnNetworkThread](../../Commissioning/MatterOnNetworkThread)
- Ethernet (CHIPoBLE off): [MatterOnNetworkEthernet](../../Commissioning/MatterOnNetworkEthernet)

## Features

- Matter Generic Switch with **all momentary gesture features** enabled (`FEATURE_ALL`)
- Single / double / triple click (400 ms window, up to 5 taps)
- Long press (default 1 s): `LongPress` + `LongRelease`
- Factory reset via 5 s hold (decommission, not a Matter event)
- Serial logging of each gesture for debugging

## Gesture Mapping

| Physical action | Matter event(s) |
| --- | --- |
| Press down (first in sequence) | `InitialPress` |
| Release (short) | `ShortRelease` |
| Hold ≥ 1 s | `LongPress` |
| Release after long hold | `LongRelease` |
| Press down (2nd+ within window) | `MultiPressOngoing` |
| Window expires after last release | `MultiPressComplete` |

## Configuration

Adjust timing constants at the top of the sketch:

```cpp
const uint32_t longPressMs = 1000;        // long-press threshold
const uint32_t multiPressWindowMs = 400;  // gap between taps for double/triple click
const uint8_t multiPressMax = 5;          // max presses reported to Matter
```

## Building and Flashing

Same steps as MatterSmartButton:

1. Open `MatterEnhancedSmartButton.ino` in the Arduino IDE
2. Select your board and **Matter 4 MB with spiffs** partition scheme
3. Enable **Erase All Flash Before Sketch Upload**
4. Upload

After `Matter.begin()`, the sketch waits for commissioning / CASE via `matterWaitUntilReady()`. `loop()` calls `matterRestartIfNoFabric()` if the hub removed the fabric.

## Expected Serial Output

```
>>> Gesture: SINGLE CLICK (MultiPressComplete count=1)

Tap 2 in this sequence. Sending MultiPressOngoing (count=2).
>>> Gesture: DOUBLE CLICK (MultiPressComplete count=2)

Hold reached 1 s. Sending LongPress.
Button up after hold. Sending LongRelease.
>>> Gesture: LONG PRESS
```

## Smart Home Integration

Hubs read the Switch cluster **FeatureMap** to determine supported gestures. With `FEATURE_ALL` (FeatureMap = 0x1E), Home Assistant and other controllers can expose separate automation triggers for short press, long press, and multi-press.

## Related Documentation

- [Matter Generic Switch Endpoint](https://docs.espressif.com/projects/arduino-esp32/en/latest/matter/ep_generic_switch.html)
- [MatterSmartButton](../MatterSmartButton) — simple short-click example
- [MatterSmartButtonsTagList](../MatterSmartButtonsTagList) — three tagged short-click buttons

## License

This example is licensed under the Apache License, Version 2.0.
