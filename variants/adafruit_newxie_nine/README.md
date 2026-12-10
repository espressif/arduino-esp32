# Adafruit Newxie Nine

[Newxie Nine](https://www.adafruit.com/product/6580) uses an ESP32-S3-MINI-1-N4R2
with 4 MB flash and 2 MB quad PSRAM. The board definition enables PSRAM and USB
CDC by default. The nine display sockets use two SPI buses with a shared D/C
signal; `NEWXIE_CS`, `NEWXIE_BL`, and `NEWXIE_TOUCH` follow socket order J1–J9.
`Wire` uses the STEMMA QT/MPR121 bus and `SD_MMC` defaults to the microSD pins.

## Flash layout and TinyUF2

The supplied partition table reserves 2 MiB for the sketch at `0x10000`,
256 KiB for TinyUF2 at `0x210000`, and 1728 KiB for FAT storage at `0x250000`.
This matches the Newxie Nine graphics demos. Serial uploads include both
bootloader images and preserve the FAT partition unless Erase All Flash is
enabled. Exported merged binaries include TinyUF2 but erase existing FAT data
when flashed as a full image; back up settings and graphics before using them.

Tap RESET, then press BOOT during the purple NeoPixel window to enter TinyUF2.
Holding BOOT while resetting enters the ESP32-S3 ROM downloader instead.
USB IDs are `239A:8181` for Arduino, `239A:0181` for TinyUF2, and `239A:8182`
for CircuitPython. No TFT needs to be installed for programming.

The bundled binaries are the bench-tested November 10, 2026 ESP-IDF v6.1
TinyUF2 build, based on `dc2f6f8a898c566a29c2389b7220c1ef661f4149` with the
Newxie board support subsequently merged in
[adafruit/tinyuf2#641](https://github.com/adafruit/tinyuf2/pull/641).
The source board directory is `ports/espressif/boards/adafruit_newxie_menorah`.
The binaries were preserved from the working Newxie flash image; the factory
application is placed at `0x210000` by this board's partition table.

SHA-256 checksums:

- `bootloader-tinyuf2.bin`: `40f836983be1507cca9eb8b8dc4cbad23d051e596d6c0b951a05d3d3e7407471`
- `tinyuf2.bin`: `f02ef74aeed596e1bf8a2884e174aec088f0a96e7ed5c34ddd5e3a81dd0d7437`

TinyUF2 is Copyright (c) 2020 Ha Thach and distributed under the
[MIT license](LICENSE.tinyuf2).
