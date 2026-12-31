# Copyright 2014-present PlatformIO <contact@platformio.org>
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#    http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""
Arduino

Arduino Wiring-based Framework allows writing cross-platform software to
control devices attached to a wide range of Arduino boards to create all
kinds of creative coding, interactive objects, spaces or physical experiences.

http://arduino.cc/en/Reference/HomePage
"""

# Extends: https://github.com/pioarduino/platform-espressif32/blob/develop/builder/main.py

import importlib.util
from os.path import abspath, basename, isdir, isfile, join
from SCons.Script import DefaultEnvironment, SConscript

env = DefaultEnvironment()
platform = env.PioPlatform()
board_config = env.BoardConfig()
build_mcu = board_config.get("build.mcu", "").lower()
chip_variant = board_config.get("build.chip_variant", "").lower()
chip_variant = chip_variant if chip_variant else build_mcu
partitions_name = board_config.get("build.partitions", board_config.get("build.arduino.partitions", ""))

FRAMEWORK_DIR = platform.get_package_dir("framework-arduinoespressif32")
FRAMEWORK_LIBS_DIR = platform.get_package_dir("framework-arduinoespressif32-libs")
assert isdir(FRAMEWORK_DIR)


#
# Helpers
#


def get_partition_table_csv(variants_dir):
    fwpartitions_dir = join(FRAMEWORK_DIR, "tools", "partitions")
    variant_partitions_dir = join(variants_dir, board_config.get("build.variant", ""))

    if partitions_name:
        # A custom partitions file is selected
        if isfile(env.subst(join(variant_partitions_dir, partitions_name))):
            return join(variant_partitions_dir, partitions_name)

        return abspath(
            join(fwpartitions_dir, partitions_name)
            if isfile(env.subst(join(fwpartitions_dir, partitions_name)))
            else partitions_name
        )

    variant_partitions = join(variant_partitions_dir, "partitions.csv")
    return variant_partitions if isfile(env.subst(variant_partitions)) else join(fwpartitions_dir, "default.csv")


def get_boot_app0_offset(partitions_csv):
    """Return the flash offset for boot_app0.bin, or None if the partition table has no otadata partition"""
    custom_offset = board_config.get("upload.arduino.boot_app0", "")
    if custom_offset:
        return custom_offset

    # Use the same parser that generates partitions.bin, so that both always agree on the offsets
    spec = importlib.util.spec_from_file_location("gen_esp32part", join(FRAMEWORK_DIR, "tools", "gen_esp32part.py"))
    gen_esp32part = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gen_esp32part)
    gen_esp32part.quiet = True
    gen_esp32part.offset_part_table = 0x8000  # default of gen_esp32part.py

    try:
        with open(partitions_csv, "rb") as f:
            table, _ = gen_esp32part.PartitionTable.from_file(f)
    except (OSError, ValueError, gen_esp32part.InputError):
        # Missing or invalid table. The build reports it when it generates partitions.bin
        return "0xe000"

    otadata = next(table.find_by_type("data", "ota"), None)
    return hex(otadata.offset) if otadata else None


def get_bootloader_image(variants_dir):
    bootloader_image_file = "bootloader.bin"
    if partitions_name.endswith("tinyuf2.csv"):
        bootloader_image_file = "bootloader-tinyuf2.bin"

    variant_bootloader = join(
        variants_dir,
        board_config.get("build.variant", ""),
        board_config.get("build.arduino.custom_bootloader", bootloader_image_file),
    )

    return (
        variant_bootloader
        if isfile(env.subst(variant_bootloader))
        else generate_bootloader_image(
            join(
                FRAMEWORK_LIBS_DIR,
                chip_variant,
                "bin",
                "bootloader_${__get_board_boot_mode(__env__)}_${__get_board_f_boot(__env__)}.elf",
            )
        )
    )


def generate_bootloader_image(bootloader_elf):
    bootloader_cmd = env.Command(
        join("$BUILD_DIR", "bootloader.bin"),
        bootloader_elf,
        env.VerboseAction(
            " ".join(
                [
                    "$OBJCOPY",
                    "--chip",
                    build_mcu,
                    "elf2image",
                    "--flash-mode",
                    "${__get_board_flash_mode(__env__)}",
                    "--flash-freq",
                    "${__get_board_f_image(__env__)}",
                    "--flash-size",
                    board_config.get("upload.flash_size", "4MB"),
                    "-o",
                    "$TARGET",
                    "$SOURCES",
                ]
            ),
            "Building $TARGET",
        ),
    )

    env.Depends("$BUILD_DIR/$PROGNAME$PROGSUFFIX", bootloader_cmd)

    # Because the Command always returns a NodeList, we have to
    # access the first element in the list to get the Node object
    # that actually represents the bootloader image.
    # Also, this file is later used in generic Python code, so the
    # Node object in converted to a generic string
    return str(bootloader_cmd[0])


def add_tinyuf2_extra_image():
    tinuf2_image = board_config.get(
        "upload.arduino.tinyuf2_image",
        join(variants_dir, board_config.get("build.variant", ""), "tinyuf2.bin"),
    )

    # Add the UF2 image only if it exists and it's not already added
    if not isfile(env.subst(tinuf2_image)):
        print("Warning! The `%s` UF2 bootloader image doesn't exist" % env.subst(tinuf2_image))
        return

    if any("tinyuf2.bin" == basename(extra_image[1]) for extra_image in env.get("FLASH_EXTRA_IMAGES", [])):
        print("Warning! An extra UF2 bootloader image is already added!")
        return

    env.Append(
        FLASH_EXTRA_IMAGES=[
            (
                board_config.get(
                    "upload.arduino.uf2_bootloader_offset",
                    ("0x2d0000" if env.subst("$BOARD").startswith("adafruit") else "0x410000"),
                ),
                tinuf2_image,
            ),
        ]
    )


#
# Run target-specific script to populate the environment with proper build flags
#

SConscript(
    join(
        FRAMEWORK_LIBS_DIR,
        chip_variant,
        "pioarduino-build.py",
    )
)

# Keep Hosted startup code out of sketches that never reference Hosted.
if chip_variant in ("esp32p4", "esp32p4_es"):
    sdk_libs = env.Flatten(env.get("LIBS", []))
    hosted = "-lespressif__esp_hosted"
    wrapped_hosted = ["-Wl,--whole-archive", hosted, "-Wl,--no-whole-archive"]
    for i in range(len(sdk_libs) - 2):
        if sdk_libs[i : i + 3] == wrapped_hosted:
            sdk_libs[i : i + 3] = [hosted]
            env.Replace(LIBS=sdk_libs)
            env.AppendUnique(LINKFLAGS=["-Wl,--wrap=esp_wifi_remote_init"])
            break

#
# Additional flags specific to Arduino core (not based on IDF)
#

env.Append(
    CFLAGS=["-Werror=return-type"],
    CXXFLAGS=["-Werror=return-type"],
)

#
# Target: Build Core Library
#

# Set -DARDUINO_CORE_BUILD only for the core library
corelib_env = env.Clone()
corelib_env.Append(CPPDEFINES=["ARDUINO_CORE_BUILD"])

libs = []

variants_dir = join(FRAMEWORK_DIR, "variants")

if "build.variants_dir" in board_config:
    variants_dir = join("$PROJECT_DIR", board_config.get("build.variants_dir"))

if "build.variant" in board_config:
    env.Append(CPPPATH=[join(variants_dir, board_config.get("build.variant"))])
    corelib_env.Append(CPPPATH=[join(variants_dir, board_config.get("build.variant"))])
    corelib_env.BuildSources(
        join("$BUILD_DIR", "FrameworkArduinoVariant"),
        join(variants_dir, board_config.get("build.variant")),
    )

libs.append(
    corelib_env.BuildLibrary(
        join("$BUILD_DIR", "FrameworkArduino"),
        join(FRAMEWORK_DIR, "cores", board_config.get("build.core")),
    )
)

env.Prepend(LIBS=libs)

#
# Process framework extra images
#

partitions_csv = get_partition_table_csv(variants_dir)
boot_app0_offset = get_boot_app0_offset(env.subst(partitions_csv))

env.Append(
    ELF2BINFLAGS=["--elf-sha256-offset", "0xb0"],
    LIBSOURCE_DIRS=[join(FRAMEWORK_DIR, "libraries")],
    FLASH_EXTRA_IMAGES=[
        (
            (
                "0x1000"
                if build_mcu in ["esp32", "esp32s2"]
                else ("0x2000" if build_mcu in ["esp32p4", "esp32c5", "esp32s31"] else "0x0000")
            ),
            get_bootloader_image(variants_dir),
        ),
        (
            board_config.get("upload.arduino.partitions_bin", "0x8000"),
            join(env.subst("$BUILD_DIR"), "partitions.bin"),
        ),
    ]
    # boot_app0.bin initializes the otadata partition. Without one, it would overwrite unrelated data
    + ([(boot_app0_offset, join(FRAMEWORK_DIR, "tools", "partitions", "boot_app0.bin"))] if boot_app0_offset else [])
    + [(offset, join(FRAMEWORK_DIR, img)) for offset, img in board_config.get("upload.arduino.flash_extra_images", [])],
)

# Add an extra UF2 image if the 'TinyUF2' partition is selected
if partitions_name.endswith("tinyuf2.csv") or board_config.get("upload.arduino.tinyuf2_image", ""):
    add_tinyuf2_extra_image()

#
# Generate partition table
#

env.Replace(PARTITIONS_TABLE_CSV=partitions_csv)

partition_table = env.Command(
    join("$BUILD_DIR", "partitions.bin"),
    "$PARTITIONS_TABLE_CSV",
    env.VerboseAction(
        '"$PYTHONEXE" "%s" -q $SOURCE $TARGET' % join(FRAMEWORK_DIR, "tools", "gen_esp32part.py"),
        "Generating partitions $TARGET",
    ),
)
env.Depends("$BUILD_DIR/$PROGNAME$PROGSUFFIX", partition_table)

#
# LP-core image
#

_lp_core_spec = importlib.util.spec_from_file_location(
    "pioarduino_lp_core", join(FRAMEWORK_DIR, "tools", "pioarduino_lp_core.py")
)
_lp_core_mod = importlib.util.module_from_spec(_lp_core_spec)
_lp_core_spec.loader.exec_module(_lp_core_mod)
_lp_core_mod.configure_lp_core(env, chip_variant, FRAMEWORK_LIBS_DIR)
