# Matter CHIPoBLE Thread Example

Commission a Matter On/Off Light onto Thread **over CHIPoBLE**. The hub sends the Thread dataset. The sketch does **not** configure one.

This is the BLE half of the Thread pair. The other half is [MatterOnNetworkThread](../MatterOnNetworkThread) (BLE off + network key in the sketch).

**Do not start Arduino `ESPmDNS`.** **Do not use `BLE.h`.**

## What it does

- `Matter.selectNetwork(MATTER_NETWORK_THREAD)` before any accessory `begin()` (CHIPoBLE stays **on**)
- Starts the On/Off Light and `Matter.begin()`
- After `Matter.begin()`, waits for commissioning / CASE via `matterWaitUntilReady()`
- `loop()` calls `matterRestartIfNoFabric()` if the hub removed the fabric
- On dual-stack ESP32-C6, Thread Network Commissioning replaces Wi-Fi on endpoint 0

Do not call `OThread.begin()` or `commitDataSet()` here. After the hub finishes, CHIP has the dataset.

Do not type a Wi-Fi password into this example. The hub should offer Thread networks (or send a dataset) after BLE pairing.

## Supported targets

| SoC      | This sketch                           | CHIPoBLE | Also in prebuild       |
| -------- | ------------------------------------- | -------- | ---------------------- |
| ESP32    | Does not run (no Thread)              | Off      | Ethernet (EMAC or SPI) |
| ESP32-S2 | Does not run (no Thread)              | Off      | Ethernet (SPI)         |
| ESP32-S3 | Does not run (no Thread)              | On       | Ethernet (SPI)         |
| ESP32-C3 | Does not run (no Thread)              | On       | Ethernet (SPI)         |
| ESP32-C5 | Thread (hub; Matter Network → Thread) | On       | Ethernet (SPI)         |
| ESP32-C6 | Thread (hub)                          | On       | Wi-Fi, Ethernet (SPI)  |
| ESP32-S31 | Thread (hub)                          | On       | Wi-Fi, Ethernet (SPI)  |
| ESP32-H2 | Thread (hub)                          | On       | Ethernet (SPI)         |
| ESP32-H4 | Thread (hub)                          | On       | Ethernet (SPI)         |

This sketch calls `Matter.selectNetwork(MATTER_NETWORK_THREAD)` and leaves CHIPoBLE **on**. The hub sends the Thread dataset. Do not call `OThread.begin()` here.

- Arduino Matter prebuild Thread: **ESP32-C5** (Tools → Matter Network → Thread), **ESP32-C6**, and **ESP32-H2**.
- ESP32-C6 also has Wi-Fi; this sketch selects Thread. For Wi-Fi see [MatterCHIPoBLEWiFi](../MatterCHIPoBLEWiFi).
- Thread on-network (CHIPoBLE off): [MatterOnNetworkThread](../MatterOnNetworkThread).
- Ethernet (CHIPoBLE off): [MatterOnNetworkEthernet](../MatterOnNetworkEthernet).

**Arduino IDE:** C5: set **Matter Network → Thread**. C6 has no Matter Network menu — one dual-stack image; this sketch’s `selectNetwork(MATTER_NETWORK_THREAD)` picks Thread.

Change the path with `Matter.selectNetwork()` before any accessory `begin()`. Do not also call `setBLECommissioningEnabled()`.

## Setup

1. Partition scheme: **Matter 4 MB with spiffs**. Enable **Erase All Flash Before Sketch Upload**.
2. Serial Monitor 115200.
3. Commission with the printed code over BLE.

Long-press BOOT (>5 s) to decommission the node (`Matter.decommission()`). This removes fabrics; it is not a full flash erase.

## Expected Output

Open the Serial Monitor at **115200**. On ESP32-C6 the `[ready]` line should show `net=thread`. The last line before CASE is up has every flag `Y`:

```
BLE commissioning enabled: YES
Thread Network Commissioning is on endpoint 0.
Matter Node is not commissioned yet.
Commission it using the pairing code or QR code.
Manual pairing code: 34970112332
QR code URL: https://project-chip.github.io/connectedhomeip/qrcode.html?data=MT%3A6FCJ142C00KA0648G00
[ready] net=thread commissioned=N connected=N controller=N
[ready] net=thread commissioned=Y connected=Y controller=N
...
[ready] net=thread commissioned=Y connected=Y controller=Y
Controller CASE session is up.
```

## Related

- [MatterOnNetworkThread](../MatterOnNetworkThread) — BLE off, network key in the sketch
- [MatterCHIPoBLEWiFi](../MatterCHIPoBLEWiFi) — same BLE path for Wi-Fi (hub sends SSID/password)
- [MatterCHIPoBLERelease](../MatterCHIPoBLERelease) — CHIPoBLE then BLE RAM reclaim
