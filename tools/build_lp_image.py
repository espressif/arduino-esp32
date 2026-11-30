#!/usr/bin/env python3
"""Build the LP-core image from arduino_ulp_lp_code.h.

The Arduino prebuild hook runs this script. When the sketch folder contains
arduino_ulp_lp_code.h, the script compiles it with riscv32-esp-elf-gcc, links
the runtime in tools/lp_core/runtime, and writes lp_core_image.h. Headers and
sdkconfig.h come from the installed chip libraries. When the file is absent,
the script writes a stub header and does not link an image.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUNTIME = ROOT / "tools" / "lp_core" / "runtime"
LD_DIR = ROOT / "tools" / "lp_core" / "ld"
LIBS = ROOT / "tools" / "esp32-arduino-libs"

MARCH = "-march=rv32imac_zicsr_zifencei_zaamo_zalrsc"
CFLAGS = [
    "-Os",
    "-ggdb",
    MARCH,
    "-mdiv",
    "-fdata-sections",
    "-ffunction-sections",
    "-DIS_ULP_COCPU",
]
P4_ALIAS = 0x40000000
P4_LP_BASE = 0x50000000
SYM_RE = re.compile(
    r"^.*(?P<address>[a-fA-F0-9]{8})\s+(?P<size>\d+) "
    r"(OBJECT|NOTYPE)\s+GLOBAL\s+DEFAULT\s+\S+ (?P<name>\S+)\s*$"
)


def die(message: str) -> None:
    print(f"build_lp_image.py: {message}", file=sys.stderr)
    raise SystemExit(1)


def find_gcc() -> Path:
    env = os.environ.get("RISCV_GCC")
    if env:
        path = Path(env)
        if path.is_file():
            return path
        die(f"RISCV_GCC is not a compiler: {env}")
    bundled = ROOT / "tools" / "riscv32-esp-elf" / "bin" / "riscv32-esp-elf-gcc.exe"
    bundled_posix = ROOT / "tools" / "riscv32-esp-elf" / "bin" / "riscv32-esp-elf-gcc"
    if bundled.is_file():
        return bundled
    if bundled_posix.is_file():
        return bundled_posix
    found = shutil.which("riscv32-esp-elf-gcc")
    if found:
        return Path(found)
    roots = [Path(r"C:\espressif\tools\riscv32-esp-elf"), Path("/opt/espressif/tools/riscv32-esp-elf")]
    candidates = []
    for root in roots:
        if root.is_dir():
            candidates.extend(root.glob("*/riscv32-esp-elf/bin/riscv32-esp-elf-gcc*"))
    files = [p for p in candidates if p.is_file() and not p.name.endswith(".py")]
    if not files:
        die("riscv32-esp-elf-gcc was not found. Set RISCV_GCC or install the core toolchain.")
    return sorted(files)[-1]


def base_chip(chip: str) -> str:
    return chip.split("_", 1)[0]


def sdkconfig_dir(chip: str) -> Path:
    chip_root = LIBS / chip
    if not chip_root.is_dir():
        die(f"chip libraries are missing: {chip_root}")
    preferred = chip_root / "qio_qspi" / "include" / "sdkconfig.h"
    if preferred.is_file():
        return preferred.parent
    found = sorted(chip_root.glob("*/include/sdkconfig.h"))
    if not found:
        die(f"sdkconfig.h was not found under {chip_root}")
    return found[0].parent


def config_value(text: str, name: str) -> str | None:
    match = re.search(rf"^\s*#define\s+{name}\s+(\S+)", text, re.M)
    return match.group(1) if match else None


def config_enabled(text: str, name: str) -> bool:
    value = config_value(text, name)
    return value not in (None, "0")


def include_dirs(chip: str, sdk_dir: Path, source_dir: Path) -> list[Path]:
    inc = LIBS / chip / "include"
    flags_inc = LIBS / chip / "flags" / "includes"
    dirs = [sdk_dir, source_dir, RUNTIME / "lp_core" / "include", RUNTIME / "shared" / "include", LD_DIR, LD_DIR / base_chip(chip)]
    if flags_inc.is_file():
        tokens = flags_inc.read_text(encoding="utf-8", errors="replace").split()
        for idx, token in enumerate(tokens):
            if token == "-iwithprefixbefore" and idx + 1 < len(tokens):
                dirs.append(inc / tokens[idx + 1])
    elif inc.is_dir():
        for path in inc.rglob("*"):
            if path.is_dir() and path.name in ("include", "register", chip):
                dirs.append(path)
    unique = []
    seen = set()
    for path in dirs:
        key = str(path.resolve()) if path.exists() else str(path)
        if key not in seen and path.is_dir():
            seen.add(key)
            unique.append(path)
    return unique


def runtime_sources(chip: str, sdk: str) -> list[Path]:
    core = RUNTIME / "lp_core"
    shared = RUNTIME / "shared"
    sources = [
        core / "start.S",
        core / "vector.S",
        core / "port" / base_chip(chip) / "vector_table.S",
        shared / "ulp_lp_core_memory_shared.c",
        shared / "ulp_lp_core_lp_timer_shared.c",
        core / "lp_core_startup.c",
        core / "lp_core_pmp.c",
        core / "lp_core_utils.c",
        core / "lp_core_print.c",
        core / "lp_core_panic.c",
        core / "lp_core_interrupt.c",
        core / "lp_core_ubsan.c",
        core / "lp_core_mailbox.c",
        shared / "ulp_lp_core_lp_adc_shared.c",
        shared / "ulp_lp_core_lp_vad_shared.c",
        shared / "ulp_lp_core_critical_section_shared.c",
    ]
    if config_enabled(sdk, "CONFIG_SOC_LP_CORE_SUPPORT_I2C"):
        sources.append(core / "lp_core_i2c.c")
    if config_enabled(sdk, "CONFIG_SOC_LP_SPI_SUPPORTED"):
        sources.append(core / "lp_core_spi.c")
    if config_enabled(sdk, "CONFIG_SOC_ULP_LP_UART_SUPPORTED"):
        sources.extend(
            [
                shared / "ulp_lp_core_lp_uart_shared.c",
                RUNTIME / "driver" / "uart_wakeup.c",
                RUNTIME / "hal" / "uart_hal_iram.c",
                RUNTIME / "hal" / "uart_hal.c",
                core / "lp_core_uart.c",
            ]
        )
    if config_enabled(sdk, "CONFIG_SOC_LP_MAILBOX_SUPPORTED"):
        sources.append(core / "port" / "lp_core_mailbox_impl_hw.c")
    else:
        sources.append(core / "port" / "lp_core_mailbox_impl_sw.c")
    if config_enabled(sdk, "CONFIG_SOC_TOUCH_SENSOR_SUPPORTED"):
        sources.append(core / "lp_core_touch.c")
    missing = [str(path) for path in sources if not path.is_file()]
    if missing:
        die("LP runtime file is missing:\n  " + "\n  ".join(missing))
    return sources


def run(cmd: list[str], cwd: Path, check: bool = True) -> subprocess.CompletedProcess[str]:
    # Windows rejects a command line past 32767 characters. The chip include
    # list is that long, so the compiler reads it from a response file.
    if sum(len(part) + 1 for part in cmd) > 8000:
        rsp = cwd / "compiler_args.rsp"
        lines = [part.replace("\\", "/") for part in cmd[1:]]
        rsp.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
        cmd = [cmd[0], f"@{rsp}"]
    result = subprocess.run(cmd, cwd=cwd, text=True, capture_output=True)
    if check and result.returncode != 0:
        sys.stderr.write(result.stdout)
        sys.stderr.write(result.stderr)
        die("command failed: " + cmd[0])
    return result


def linked_image_size(log: str, script: Path) -> int | None:
    if not any(phrase in log for phrase in ("not within region", "overflowed", "overlaps section")):
        return None
    origin = re.search(r"ORIGIN = \((0x[0-9A-Fa-f]+)\)", script.read_text(encoding="utf-8", errors="replace"))
    if origin is None:
        return None
    base = int(origin.group(1), 16)
    ends = [int(addr, 16) for addr in re.findall(r"address (0x[0-9A-Fa-f]+)", log)]
    ends.extend(int(end, 16) + 1 for end in re.findall(r"LMA \[[0-9A-Fa-f]+,([0-9A-Fa-f]+)\]", log))
    if not ends:
        return None
    size = max(ends) - base
    if size <= 0:
        return None
    return size


def newest(paths: list[Path]) -> float:
    return max(path.stat().st_mtime for path in paths)


def preprocess_script(gcc: Path, chip: str, includes: list[Path], out_dir: Path) -> Path:
    script = out_dir / "lp_core_riscv.ld"
    cmd = [str(gcc), "-D__ASSEMBLER__", "-E", "-P", "-xc", "-o", str(script)]
    for inc in includes:
        cmd.append(f"-I{inc}")
    cmd.append(str(LD_DIR / "lp_core_riscv.ld"))
    run(cmd, out_dir)
    return script


def compile_one(gcc: Path, source: Path, includes: list[Path], out_dir: Path) -> Path:
    obj = out_dir / "obj" / (source.name + ".obj")
    obj.parent.mkdir(parents=True, exist_ok=True)
    lang = ["-x", "assembler-with-cpp"] if source.suffix.lower() == ".s" else ["-x", "c"]
    if source.name == "arduino_ulp_lp_code.h":
        print(f"riscv32-esp-elf-gcc -x c {source}", flush=True)
    cmd = [str(gcc), *lang, "-c", *CFLAGS]
    for inc in includes:
        cmd.append(f"-I{inc}")
    cmd.extend([str(source), "-o", str(obj)])
    run(cmd, out_dir)
    return obj


def link_image(gcc: Path, chip: str, script: Path, objects: list[Path], elf: Path, reserve: int) -> None:
    mcu = base_chip(chip)
    peripherals = LIBS / chip / "ld" / f"{mcu}.peripherals.ld"
    if not peripherals.is_file():
        die(f"peripherals linker script is missing: {peripherals}")
    cmd = [
        str(gcc),
        MARCH,
        "-nostartfiles",
        "--specs=nano.specs",
        "--specs=nosys.specs",
        "-Wl,--gc-sections",
        "-Wl,--no-warn-rwx-segments",
        f"-Wl,-T,{script}",
        f"-Wl,-T,{peripherals}",
        "-o",
        str(elf),
        *[str(obj) for obj in objects],
    ]
    if config_enabled((sdkconfig_dir(chip) / "sdkconfig.h").read_text(encoding="utf-8", errors="replace"), "CONFIG_ESP_ROM_HAS_LP_ROM"):
        rom = LIBS / chip / "ld"
        for name in (f"{mcu}lp.rom.ld", f"{mcu}lp.rom.newlib.ld", f"{mcu}lp.rom.version.ld", f"{mcu}lp.rom.api.ld"):
            path = rom / name
            if not path.is_file():
                die(f"LP ROM linker script is missing: {path}")
            cmd.append(f"-Wl,-T,{path}")
    result = run(cmd, elf.parent, check=False)
    if result.returncode == 0:
        return
    log = result.stdout + result.stderr
    sys.stderr.write(log)
    if elf.is_file():
        elf.unlink()
    size = linked_image_size(log, script)
    if size is not None and size > reserve:
        die(f"image is {size} bytes, larger than the {reserve} byte reserve")
    die("command failed: " + cmd[0])


def hp_address(addr: int, chip: str) -> int:
    if base_chip(chip) == "esp32p4" and addr < P4_LP_BASE:
        return addr + P4_ALIAS
    return addr


def write_header(readelf: Path, elf: Path, binary: Path, header: Path, chip: str) -> None:
    sym = subprocess.run([str(readelf), "-sW", str(elf)], text=True, capture_output=True, check=False)
    if sym.returncode != 0:
        sys.stderr.write(sym.stderr)
        die("readelf failed")
    macros = []
    for line in sym.stdout.splitlines():
        match = SYM_RE.match(line)
        if not match:
            continue
        addr = hp_address(int(match.group("address"), 16), chip)
        size = int(match.group("size"))
        name = "ulp_" + match.group("name")
        if size > 4:
            macros.append(f"#define {name} ((volatile uint32_t *)0x{addr:08x})")
        else:
            macros.append(f"#define {name} (*(volatile uint32_t *)0x{addr:08x})")
    data = binary.read_bytes()
    body = ", ".join(f"0x{byte:02x}" for byte in data)
    text = f"""#pragma once
#include <stddef.h>
#include <stdint.h>

/* Chip variant: {chip} */
/* Addresses the HP core uses for LP-core globals. */
{chr(10).join(macros)}

#define LP_CORE_IMAGE_DECLARE() static const uint8_t lp_core_image[] __attribute__((used, retain)) = {{ {body} }}; static const size_t lp_core_image_len __attribute__((used, retain)) = sizeof(lp_core_image)
"""
    header.write_text(text, encoding="utf-8", newline="\n")


def write_stub(header: Path) -> None:
    header.parent.mkdir(parents=True, exist_ok=True)
    for name in ("ulp.elf", "ulp.bin"):
        image = header.parent / name
        if image.is_file():
            image.unlink()
    header.write_text(
        """#pragma once
/* This sketch has no arduino_ulp_lp_code.h, so there is no LP-core image. */
#define LP_CORE_IMAGE_DECLARE() _Static_assert(0, "Add arduino_ulp_lp_code.h to the sketch folder before using LP_CORE_IMAGE_DECLARE().")
""",
        encoding="utf-8",
        newline="\n",
    )
    print(f"no LP program in this sketch ({header})")


def build(gcc: Path, chip: str, source: Path, out_dir: Path) -> None:
    sdk_dir = sdkconfig_dir(chip)
    sdk_text = (sdk_dir / "sdkconfig.h").read_text(encoding="utf-8", errors="replace")
    reserve_text = config_value(sdk_text, "CONFIG_ULP_COPROC_RESERVE_MEM")
    if reserve_text is None:
        die("CONFIG_ULP_COPROC_RESERVE_MEM is not set in sdkconfig.h")
    reserve = int(reserve_text, 0)
    sources = [source, *runtime_sources(chip, sdk_text)]
    inputs = sources + [Path(__file__).resolve(), LD_DIR / "lp_core_riscv.ld", LD_DIR / "ld.common", sdk_dir / "sdkconfig.h"]
    elf = out_dir / "ulp.elf"
    binary = out_dir / "ulp.bin"
    header = out_dir / "lp_core_image.h"
    header_text = header.read_text(encoding="utf-8", errors="replace") if header.is_file() else ""
    header_ready = (
        "static const uint8_t lp_core_image[] __attribute__((used, retain))" in header_text
        and f"/* Chip variant: {chip} */" in header_text
    )
    if elf.is_file() and binary.is_file() and header_ready and newest(inputs) <= elf.stat().st_mtime:
        size = binary.stat().st_size
        print(f"lp core image {size} bytes (unchanged)")
        return
    out_dir.mkdir(parents=True, exist_ok=True)
    includes = include_dirs(chip, sdk_dir, source.parent)
    script = preprocess_script(gcc, chip, includes, out_dir)
    objects = [compile_one(gcc, path, includes, out_dir) for path in sources]
    link_image(gcc, chip, script, objects, elf, reserve)
    objcopy = gcc.with_name("riscv32-esp-elf-objcopy.exe" if gcc.suffix == ".exe" else "riscv32-esp-elf-objcopy")
    readelf = gcc.with_name("riscv32-esp-elf-readelf.exe" if gcc.suffix == ".exe" else "riscv32-esp-elf-readelf")
    run([str(objcopy), "-O", "binary", str(elf), str(binary)], out_dir)
    size = binary.stat().st_size
    print(f"lp core image {size} bytes")
    if size > reserve:
        die(f"image is {size} bytes, larger than the {reserve} byte reserve")
    write_header(readelf, elf, binary, header, chip)


def main() -> None:
    parser = argparse.ArgumentParser(description="Build an LP-core image, or a stub header when the sketch has no LP program.")
    parser.add_argument("--source", type=Path, help="arduino_ulp_lp_code.h")
    parser.add_argument("--out", type=Path, required=True, help="directory for ulp.elf, ulp.bin, and lp_core_image.h")
    parser.add_argument("--chip", default="esp32c6", help="LP-core chip. Default: esp32c6")
    parser.add_argument("--disable", action="store_true", help="write the stub header and do not link an image")
    args = parser.parse_args()
    if args.disable or args.source is None or not args.source.is_file():
        write_stub(args.out / "lp_core_image.h")
        return
    build(find_gcc(), args.chip, args.source.resolve(), args.out.resolve())


if __name__ == "__main__":
    main()
