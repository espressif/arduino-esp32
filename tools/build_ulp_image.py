#!/usr/bin/env python3
"""Build the ULP RISC-V image from arduino_ulp_lp_code.h.

The Arduino prebuild hook runs this script for every sketch. On ESP32-S2 and
ESP32-S3, when the sketch folder contains arduino_ulp_lp_code.h, the script
compiles that file with riscv32-esp-elf-gcc and links the prebuilt
libulp_riscv.a and ulp_riscv.ld from the chip libraries. It writes
ulp_riscv_image.h. The sketch compiler on those chips is Xtensa, so this
script must not be given that compiler.

When the file is absent, or the chip has no RISC-V ULP, the script writes a
stub header and does not link an image.

When the same sketch folder also contains ulp_fsm_main.h, and the chip is
ESP32, ESP32-S2, or ESP32-S3, the script preprocesses and assembles that
header with esp32ulp-elf and writes ulp_fsm_image.h. This also works when
the sketch has no RISC-V file. Other chips skip it.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path


def tool_path() -> Path:
    """Path of this tool. A PyInstaller exe lives in tools/, same as the script."""
    if getattr(sys, "frozen", False):
        return Path(sys.executable).resolve()
    return Path(__file__).resolve()


ROOT = tool_path().parents[1]
LIBS = ROOT / "tools" / "esp32-arduino-libs"
ULP_CHIPS = {"esp32s2", "esp32s3"}
FSM_CHIPS = {"esp32", "esp32s2", "esp32s3"}
RTC_SLOW_BASE = 0x50000000

MARCH = "-march=rv32imc_zicsr_zifencei"
CFLAGS = [
    "-Os",
    "-ggdb",
    MARCH,
    "-mdiv",
    "-fdata-sections",
    "-ffunction-sections",
    "-DIS_ULP_COCPU",
    "-DULP_RISCV_REGISTER_OPS",
]
SYM_RE = re.compile(
    r"^.*(?P<address>[a-fA-F0-9]{8})\s+(?P<size>\d+) "
    r"(OBJECT|NOTYPE)\s+GLOBAL\s+DEFAULT\s+(?P<section>\S+) (?P<name>\S+)\s*$"
)
IDENT_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")


def die(message: str) -> None:
    print(f"build_ulp_image.py: {message}", file=sys.stderr)
    raise SystemExit(1)


def write_lf(path: Path, text: str) -> None:
    """Write UTF-8 text with LF endings. Path.write_text(newline=) needs Python 3.10."""
    with path.open("w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)


def compiler_file(path: Path) -> Path | None:
    """Return path when it is a compiler. Windows recipes omit the .exe suffix."""
    path = path.expanduser()
    if path.is_file():
        return Path(os.path.abspath(path))
    if path.suffix.lower() != ".exe":
        exe = Path(f"{path}.exe")
        if exe.is_file():
            return Path(os.path.abspath(exe))
    return None


def require_riscv(gcc: Path) -> Path:
    if "xtensa" in gcc.name.lower():
        die(
            "ULP RISC-V must be compiled with riscv32-esp-elf-gcc. "
            f"{gcc.name} is the Xtensa sketch compiler and rejects -march=rv32imc"
        )
    return gcc


def find_gcc(explicit: Path | None = None) -> Path:
    if explicit is not None:
        found = compiler_file(explicit)
        if found is not None:
            return require_riscv(found)
        die(f"--gcc is not a compiler: {explicit}")
    env = os.environ.get("RISCV_GCC")
    if env:
        found = compiler_file(Path(env))
        if found is not None:
            return require_riscv(found)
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
    die("riscv32-esp-elf-gcc was not found. Set RISCV_GCC or install the core toolchain.")


def find_preprocessor(gcc: Path | None, chip: str) -> Path:
    """C preprocessor used only with -E for ulp_fsm_main.h and the FSM linker script.

    Any C compiler works for preprocessing, so an FSM-only build without a
    RISC-V compiler can fall back to the chip Xtensa compiler or a host gcc/cc
    instead of running str(None) when --gcc is omitted.
    """
    if gcc is not None:
        return gcc
    env = os.environ.get("RISCV_GCC")
    if env:
        found = compiler_file(Path(env))
        if found is not None:
            return found
    bundled = ROOT / "tools" / "riscv32-esp-elf" / "bin" / "riscv32-esp-elf-gcc.exe"
    bundled_posix = ROOT / "tools" / "riscv32-esp-elf" / "bin" / "riscv32-esp-elf-gcc"
    if bundled.is_file():
        return bundled
    if bundled_posix.is_file():
        return bundled_posix
    for name in ("riscv32-esp-elf-gcc", f"xtensa-{base_chip(chip)}-elf-gcc", "gcc", "cc"):
        found = shutil.which(name)
        if found:
            return Path(found)
    die(
        "a C preprocessor was not found to preprocess ulp_fsm_main.h. "
        "Pass --gcc, set RISCV_GCC, or install riscv32-esp-elf-gcc or a host gcc/cc."
    )


def base_chip(chip: str) -> str:
    return chip.split("_", 1)[0]


def resolve_chip_root(chip: str, sdk: Path | None) -> Path:
    """Return the directory holding include/, lib/, ld/, and sdkconfig.h.

    Released packages place each chip's libraries in its own runtime tool
    directory and pass it as --sdk (compiler.sdk.path). A git checkout keeps
    them under tools/esp32-arduino-libs/<chip>.
    """
    if sdk is not None:
        sdk = sdk.expanduser()
        if not sdk.is_dir():
            die(f"--sdk is not a directory: {sdk}")
        return sdk.resolve()
    chip_root = LIBS / chip
    if not chip_root.is_dir():
        die(f"chip libraries are missing: {chip_root}")
    return chip_root


def sdkconfig_dir(chip_root: Path) -> Path:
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


def include_dirs(chip_root: Path, sdk_dir: Path, source_dir: Path) -> list[Path]:
    inc = chip_root / "include"
    flags_inc = chip_root / "flags" / "includes"
    # Coprocessor headers stay off the HP include list. This compile is where they are visible.
    dirs = [
        inc,
        sdk_dir,
        source_dir,
        inc / "ulp" / "ulp_riscv" / "ulp_core" / "include",
        inc / "ulp" / "ulp_riscv" / "shared" / "include",
    ]
    if flags_inc.is_file():
        tokens = flags_inc.read_text(encoding="utf-8", errors="replace").split()
        for idx, token in enumerate(tokens):
            if token == "-iwithprefixbefore" and idx + 1 < len(tokens):
                dirs.append(inc / tokens[idx + 1])
    unique = []
    seen = set()
    for path in dirs:
        key = str(path.resolve()) if path.exists() else str(path)
        if key not in seen and path.is_dir():
            seen.add(key)
            unique.append(path)
    return unique


def quote_rsp_arg(arg: str) -> str:
    """Quote an argument for a GNU @file response file so spaces stay intact."""
    escaped = arg.replace("\\", "/").replace('"', '\\"')
    return f'"{escaped}"'


def run(cmd: list[str], cwd: Path, check: bool = True) -> subprocess.CompletedProcess[str]:
    # Windows rejects a command line past 32767 characters. The chip include
    # list is that long, so the compiler reads it from a response file.
    if sum(len(part) + 1 for part in cmd) > 8000:
        rsp = cwd / "compiler_args.rsp"
        lines = [quote_rsp_arg(part) for part in cmd[1:]]
        write_lf(rsp, "\n".join(lines) + "\n")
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
    text = script.read_text(encoding="utf-8", errors="replace")
    origin = re.search(r"ORIGIN = \((0x[0-9A-Fa-f]+|[0-9]+)\)", text)
    if origin is None:
        origin = re.search(r"ORIGIN = (0x[0-9A-Fa-f]+|[0-9]+)", text)
    if origin is None:
        return None
    base = int(origin.group(1), 0)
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


def source_stamp(source: Path, headers: list[Path], sdk_files: list[Path], dep_files: list[Path]) -> str:
    """Fingerprint of the generator, the ULP source, sketch headers, SDK inputs, and compiler deps.

    File times go backward on a git checkout, a package install, or when
    another sketch reuses --out with an older copy. The cached ELF is then
    newer than those inputs and would be reused. The path and the bytes do
    not. Including tool_path(), SDK inputs, and compiler dependencies ensures
    an older timestamp cannot keep a stale image or header.
    """
    paths = {source.resolve(), tool_path()}
    paths.update(path.resolve() for path in headers)
    paths.update(path.resolve() for path in sdk_files)
    paths.update(path.resolve() for path in dep_files)
    digest = hashlib.sha256()
    for path in sorted(paths, key=str):
        digest.update(str(path).encode("utf-8"))
        digest.update(b"\0")
        digest.update(path.read_bytes())
        digest.update(b"\0")
    return digest.hexdigest() + "\n"


def local_header_inputs(source_dir: Path, skip_dir: Path | None = None) -> list[Path]:
    """Headers next to the ULP source. skip_dir is the build directory.

    A build directory inside the sketch contains ulp_riscv_image.h and
    ulp_fsm_image.h. Those headers are written after the ELF, so counting
    them as inputs makes every later build look stale.
    """
    header_suffixes = {".h", ".hh", ".hpp", ".hxx", ".inc"}
    skipped = skip_dir.resolve() if skip_dir is not None else None
    found = []
    for path in source_dir.rglob("*"):
        if not path.is_file() or path.suffix.lower() not in header_suffixes:
            continue
        resolved = path.resolve()
        if skipped is not None and (resolved == skipped or skipped in resolved.parents):
            continue
        found.append(path)
    return found


def depfile_inputs(depfile: Path) -> list[Path]:
    """Files named by a gcc -MMD file. The file is absent before the first compile."""
    if not depfile.is_file():
        return []
    text = depfile.read_text(encoding="utf-8", errors="replace").replace("\\\r\n", " ").replace("\\\n", " ")
    # The first ": " separates the target from its dependencies. A Windows
    # target can contain a drive-letter colon, so the separator is ": ".
    colon = text.find(": ")
    if colon < 0:
        return []
    deps = []
    token: list[str] = []
    body = text[colon + 2 :]
    index = 0
    while index < len(body):
        char = body[index]
        # A backslash before a space escapes that space. Other backslashes are Windows separators.
        if char == "\\" and index + 1 < len(body) and body[index + 1] == " ":
            token.append(" ")
            index += 2
            continue
        if char.isspace():
            if token:
                deps.append("".join(token))
                token = []
            index += 1
            continue
        token.append(char)
        index += 1
    if token:
        deps.append("".join(token))
    return [Path(name) for name in deps if Path(name).is_file()]


def compile_one(gcc: Path, source: Path, includes: list[Path], out_dir: Path, depfile: Path) -> Path:
    obj = out_dir / "obj" / (source.name + ".obj")
    obj.parent.mkdir(parents=True, exist_ok=True)
    print(f"riscv32-esp-elf-gcc -x c {source}", flush=True)
    cmd = [str(gcc), "-x", "c", "-c", *CFLAGS]
    for inc in includes:
        cmd.append(f"-I{inc}")
    cmd.extend(["-MMD", "-MF", str(depfile), str(source), "-o", str(obj)])
    run(cmd, out_dir)
    return obj


def link_image(
    gcc: Path, chip: str, chip_root: Path, script: Path, sketch_obj: Path, archive: Path, elf: Path, reserve: int
) -> None:
    mcu = base_chip(chip)
    peripherals = chip_root / "ld" / f"ulp_{mcu}.peripherals.ld"
    if not peripherals.is_file():
        die(f"ULP peripherals linker script is missing: {peripherals}")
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
        str(sketch_obj),
        "-Wl,--whole-archive",
        str(archive),
        "-Wl,--no-whole-archive",
    ]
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


DIE_RE = re.compile(r"^\s*<\d+><([0-9a-f]+)>: Abbrev Number: \d+ \((DW_TAG_\w+)\)")
NAME_RE = re.compile(r"DW_AT_name\s*:\s*(?:\(indirect (?:string|line string), offset: (?:0x)?[0-9a-f]+\):\s*)?(\S+)")
TYPE_RE = re.compile(r"DW_AT_type\s*:\s*<0x([0-9a-f]+)>")
SIZE_RE = re.compile(r"DW_AT_byte_size\s*:\s*(\d+)")
ENCODING_RE = re.compile(r"DW_AT_encoding\s*:\s*(\d+)")
WRAP_TAGS = {"DW_TAG_typedef", "DW_TAG_volatile_type", "DW_TAG_const_type", "DW_TAG_restrict_type"}
SIGNED_BY_WIDTH = {1: "int8_t", 2: "int16_t", 4: "int32_t", 8: "int64_t"}
UNSIGNED_BY_WIDTH = {1: "uint8_t", 2: "uint16_t", 4: "uint32_t", 8: "uint64_t"}
FLOAT_BY_WIDTH = {4: "float", 8: "double"}
ATE_BOOLEAN = 2
ATE_FLOAT = 4
ATE_SIGNED = 5
ATE_SIGNED_CHAR = 6
ATE_UNSIGNED = 7
ATE_UNSIGNED_CHAR = 8


def c_type(encoding: object, width: object) -> str | None:
    """C type for a DWARF base type. A pointer has no encoding and stays unsigned."""
    if not isinstance(width, int):
        return None
    if encoding in (ATE_SIGNED, ATE_SIGNED_CHAR):
        return SIGNED_BY_WIDTH.get(width)
    if encoding in (ATE_UNSIGNED, ATE_UNSIGNED_CHAR):
        return UNSIGNED_BY_WIDTH.get(width)
    if encoding == ATE_FLOAT:
        return FLOAT_BY_WIDTH.get(width)
    if encoding == ATE_BOOLEAN and width == 1:
        return "bool"
    if encoding is None:
        return UNSIGNED_BY_WIDTH.get(width)
    return None


def dwarf_access(info: str) -> dict[str, tuple[str, str | None]]:
    """Map each external global to ('scalar'|'array'|'bytes', C element type).

    The symbol table only has the whole object size. uint16_t readings[3] is 6
    bytes, and a uint32_t pointer would stride by 4. The DWARF type is the
    element type the sketch has to use, including signed and floating types.
    """
    dies: dict[int, dict[str, object]] = {}
    current: dict[str, object] | None = None
    for line in info.splitlines():
        header = DIE_RE.match(line)
        if header:
            current = {"tag": header.group(2)}
            dies[int(header.group(1), 16)] = current
            continue
        if current is None:
            continue
        name = NAME_RE.search(line)
        if name:
            current["name"] = name.group(1)
        kind = TYPE_RE.search(line)
        if kind:
            current["type"] = int(kind.group(1), 16)
        size = SIZE_RE.search(line)
        if size:
            current["size"] = int(size.group(1))
        encoding = ENCODING_RE.search(line)
        if encoding:
            current["encoding"] = int(encoding.group(1))
        if "DW_AT_external" in line and re.search(r"DW_AT_external\s*:\s*1\b", line):
            current["external"] = True

    def classify(offset: object, seen: set[int]) -> tuple[str, str | None]:
        if not isinstance(offset, int) or offset in seen:
            return ("bytes", None)
        seen.add(offset)
        die = dies.get(offset)
        if die is None:
            return ("bytes", None)
        tag = die["tag"]
        if tag in WRAP_TAGS:
            return classify(die.get("type"), seen)
        if tag in ("DW_TAG_base_type", "DW_TAG_enumeration_type", "DW_TAG_pointer_type"):
            width = die.get("size", 4 if tag == "DW_TAG_pointer_type" else 0)
            encoding = None if tag == "DW_TAG_pointer_type" else die.get("encoding")
            ctype = c_type(encoding, width)
            if ctype is None:
                return ("bytes", None)
            return ("scalar", ctype)
        if tag == "DW_TAG_array_type":
            kind, ctype = classify(die.get("type"), seen)
            # uint32_t values[2][2] is an array of arrays. Keep the innermost scalar type.
            if kind in ("scalar", "array") and ctype:
                return ("array", ctype)
            return ("bytes", None)
        return ("bytes", None)

    found: dict[str, tuple[str, str | None]] = {}
    for die in dies.values():
        if die["tag"] != "DW_TAG_variable" or not die.get("external") or "name" not in die:
            continue
        found[str(die["name"])] = classify(die.get("type"), set())
    return found


def access_macro(name: str, addr: int, kind: str, ctype: str | None) -> str:
    if kind == "scalar" and ctype:
        return f"#define {name} (*(volatile {ctype} *)0x{addr:08x})"
    if kind == "array" and ctype:
        return f"#define {name} ((volatile {ctype} *)0x{addr:08x})"
    return f"#define {name} ((volatile uint8_t *)0x{addr:08x})"


def write_header(readelf: Path, elf: Path, binary: Path, header: Path, chip: str) -> None:
    sym = subprocess.run([str(readelf), "-sW", str(elf)], text=True, capture_output=True, check=False)
    if sym.returncode != 0:
        sys.stderr.write(sym.stderr)
        die("readelf failed")
    debug = subprocess.run([str(readelf), "--debug-dump=info", str(elf)], text=True, capture_output=True, check=False)
    if debug.returncode != 0:
        sys.stderr.write(debug.stderr)
        die("readelf debug info failed")
    types = dwarf_access(debug.stdout)
    macros = []
    for line in sym.stdout.splitlines():
        match = SYM_RE.match(line)
        if not match or int(match.group("size")) <= 0 or not IDENT_RE.match(match.group("name")):
            continue
        # ulp_riscv.ld links at address 0. The HP core sees that RAM at 0x50000000.
        addr = int(match.group("address"), 16) + RTC_SLOW_BASE
        kind, ctype = types.get(match.group("name"), ("bytes", None))
        macros.append(access_macro("ulp_" + match.group("name"), addr, kind, ctype))
    data = binary.read_bytes()
    body = ", ".join(f"0x{byte:02x}" for byte in data)
    text = f"""#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Chip variant: {chip} */
/* Addresses the HP core uses for ULP RISC-V globals. */
{chr(10).join(macros)}

#define ULP_RISCV_IMAGE_DECLARE() \\
  static const uint8_t ulp_riscv_image[] __attribute__((used, retain, aligned(4))) = {{ {body} }}; \\
  static const size_t ulp_riscv_image_len __attribute__((used, retain)) = sizeof(ulp_riscv_image)
"""
    write_lf(header, text)


def write_stub(header: Path, present_on_other_chip: bool) -> None:
    header.parent.mkdir(parents=True, exist_ok=True)
    for name in ("ulp_riscv.elf", "ulp_riscv.bin", "ulp_riscv.d", "ulp_riscv_source.sha256"):
        image = header.parent / name
        if image.is_file():
            image.unlink()
    if present_on_other_chip:
        reason = "ULP RISC-V images are built only for ESP32-S2 and ESP32-S3."
    else:
        reason = "Add arduino_ulp_lp_code.h to the sketch folder before using ULP_RISCV_IMAGE_DECLARE()."
    write_lf(
        header,
        f"""#pragma once
/* This sketch has no ULP RISC-V image. */
#ifdef __cplusplus
#define ULP_RISCV_IMAGE_DECLARE() static_assert(0, "{reason}")
#else
#define ULP_RISCV_IMAGE_DECLARE() _Static_assert(0, "{reason}")
#endif
""",
    )
    print(f"no ULP RISC-V program for this build ({header})")


def build(gcc: Path, chip: str, chip_root: Path, source: Path, out_dir: Path) -> None:
    mcu = base_chip(chip)
    sdk_dir = sdkconfig_dir(chip_root)
    sdk_text = (sdk_dir / "sdkconfig.h").read_text(encoding="utf-8", errors="replace")
    reserve_text = config_value(sdk_text, "CONFIG_ULP_COPROC_RESERVE_MEM")
    if reserve_text is None:
        die("CONFIG_ULP_COPROC_RESERVE_MEM is not set in sdkconfig.h")
    reserve = int(reserve_text, 0)
    script = chip_root / "ld" / "ulp_riscv.ld"
    peripherals = chip_root / "ld" / f"ulp_{mcu}.peripherals.ld"
    archive = chip_root / "lib" / "libulp_riscv.a"
    ulp_headers = chip_root / "include" / "ulp" / "ulp_riscv" / "ulp_core" / "include"
    if not script.is_file():
        die(f"ULP linker script is missing: {script}")
    if not peripherals.is_file():
        die(f"ULP peripherals linker script is missing: {peripherals}")
    if not archive.is_file():
        die(f"ULP runtime archive is missing: {archive}")
    if not ulp_headers.is_dir():
        die(f"ULP headers are missing: {ulp_headers}")
    headers = local_header_inputs(source.parent, out_dir)
    sdk_files = [script, peripherals, archive, sdk_dir / "sdkconfig.h"]
    depfile = out_dir / "ulp_riscv.d"
    dep_files = depfile_inputs(depfile)
    inputs = [source, tool_path(), *sdk_files, *dep_files, *headers]
    elf = out_dir / "ulp_riscv.elf"
    binary = out_dir / "ulp_riscv.bin"
    header = out_dir / "ulp_riscv_image.h"
    stamp = out_dir / "ulp_riscv_source.sha256"
    expected = source_stamp(source, headers, sdk_files, dep_files)
    header_text = header.read_text(encoding="utf-8", errors="replace") if header.is_file() else ""
    header_ready = (
        "static const uint8_t ulp_riscv_image[]" in header_text and f"/* Chip variant: {chip} */" in header_text
    )
    stamp_ready = stamp.is_file() and stamp.read_text(encoding="utf-8") == expected
    if (
        elf.is_file()
        and binary.is_file()
        and header_ready
        and depfile.is_file()
        and stamp_ready
        and newest(inputs) <= elf.stat().st_mtime <= binary.stat().st_mtime <= header.stat().st_mtime
    ):
        size = binary.stat().st_size
        print(f"ulp riscv image {size} bytes (unchanged)")
        return
    out_dir.mkdir(parents=True, exist_ok=True)
    includes = include_dirs(chip_root, sdk_dir, source.parent)
    sketch_obj = compile_one(gcc, source, includes, out_dir, depfile)
    link_image(gcc, chip, chip_root, script, sketch_obj, archive, elf, reserve)
    suffix = ".exe" if gcc.suffix == ".exe" else ""
    objcopy = gcc.with_name(f"riscv32-esp-elf-objcopy{suffix}")
    readelf = gcc.with_name(f"riscv32-esp-elf-readelf{suffix}")
    run([str(objcopy), "-O", "binary", str(elf), str(binary)], out_dir)
    size = binary.stat().st_size
    print(f"ulp riscv image {size} bytes")
    if size > reserve:
        die(f"image is {size} bytes, larger than the {reserve} byte reserve")
    write_header(readelf, elf, binary, header, chip)
    write_lf(stamp, source_stamp(source, headers, sdk_files, depfile_inputs(depfile)))


FSM_LD = """
#define ULP_BIN_MAGIC 0x00706c75
#define HEADER_SIZE 12
MEMORY
{
    ram(RW) : ORIGIN = 0, LENGTH = CONFIG_ULP_COPROC_RESERVE_MEM
    meta(RW) : ORIGIN = 0x80000000, LENGTH = HEADER_SIZE
}
SECTIONS
{
    .text : AT(HEADER_SIZE)
    {
        *(.text)
    } >ram
    .data :
    {
        . = ALIGN(4);
        *(.data)
    } >ram
    .bss :
    {
        . = ALIGN(4);
        *(.bss)
    } >ram
    .header : AT(0)
    {
        LONG(ULP_BIN_MAGIC)
        SHORT(LOADADDR(.text))
        SHORT(SIZEOF(.text))
        SHORT(SIZEOF(.data))
        SHORT(SIZEOF(.bss))
    } >meta
}
"""


def find_ulp_tool(gcc: Path | None, name: str, fsm_bin: Path | None = None) -> Path:
    """esp32ulp-elf tool used to assemble ulp_fsm_main.h. Not used for RISC-V.

    get.py installs the package-index tool as tools/esp32ulp-elf next to the
    other compilers. A released core passes that bin directory as --fsm-bin.
    gcc may be None on FSM-only chips (e.g. ESP32), which have no RISC-V compiler.
    """
    if gcc is not None:
        suffix = ".exe" if gcc.suffix.lower() == ".exe" else ""
    else:
        suffix = ".exe" if os.name == "nt" else ""
    if fsm_bin is not None:
        direct = fsm_bin.expanduser() / f"{name}{suffix}"
        if not direct.is_file():
            direct = fsm_bin.expanduser() / name
        if direct.is_file():
            return Path(os.path.abspath(direct))
    found = shutil.which(name + suffix) or shutil.which(name)
    if found:
        return Path(found)
    roots = []
    if gcc is not None:
        sibling = gcc.resolve().parent.parent.parent / "esp32ulp-elf"
        if sibling.is_dir():
            roots.append(sibling)
    tools = os.environ.get("IDF_TOOLS_PATH")
    if tools:
        roots.append(Path(tools) / "tools" / "esp32ulp-elf")
        roots.append(Path(tools) / "esp32ulp-elf")
    roots.append(Path.home() / ".espressif" / "tools" / "esp32ulp-elf")
    roots.append(Path(r"C:\espressif\tools\esp32ulp-elf"))
    candidates = []
    for root in roots:
        if not root.is_dir():
            continue
        candidates.extend(root.glob(f"bin/{name}{suffix}"))
        candidates.extend(root.glob(f"bin/{name}"))
        candidates.extend(root.glob(f"*/esp32ulp-elf/bin/{name}{suffix}"))
        candidates.extend(root.glob(f"*/esp32ulp-elf/bin/{name}"))
    files = [path for path in candidates if path.is_file()]
    if not files:
        die(
            f"{name} was not found. Install the ESP-IDF ULP FSM toolchain, "
            "or put it on PATH, to build ulp_fsm_main.h."
        )
    return sorted(files)[-1]


def section_names(readelf: Path, elf: Path) -> dict[str, str]:
    """Map a symbol-table section index to its name. The FSM assembler leaves sizes at 0."""
    listed = subprocess.run([str(readelf), "-SW", str(elf)], text=True, capture_output=True, check=False)
    if listed.returncode != 0:
        sys.stderr.write(listed.stderr)
        die("readelf failed")
    names = {}
    for line in listed.stdout.splitlines():
        match = re.match(r"\s*\[\s*(?P<index>\d+)\]\s+(?P<name>\S+)", line)
        if match:
            names[str(int(match.group("index")))] = match.group("name")
    return names


def write_fsm_header(readelf: Path, elf: Path, binary: Path, header: Path, chip: str, mcu: str) -> None:
    sections = section_names(readelf, elf)
    sym = subprocess.run([str(readelf), "-sW", str(elf)], text=True, capture_output=True, check=False)
    if sym.returncode != 0:
        sys.stderr.write(sym.stderr)
        die("readelf failed")
    macros = []
    for line in sym.stdout.splitlines():
        match = SYM_RE.match(line)
        if not match or not IDENT_RE.match(match.group("name")):
            continue
        addr = int(match.group("address"), 16) + RTC_SLOW_BASE
        size = int(match.group("size"))
        name = "ulp_" + match.group("name")
        section = sections.get(match.group("section"), "")
        # A .text label is an address. &ulp_entry - RTC_SLOW_MEM is the word offset ulp_run() takes.
        if section == ".text" or (size == 0 and section not in {".bss", ".data"}):
            macros.append(f"#define {name} (*(uint32_t *)0x{addr:08x})")
        elif size > 4:
            macros.append(f"#define {name} ((volatile uint32_t *)0x{addr:08x})")
        else:
            macros.append(f"#define {name} (*(volatile uint32_t *)0x{addr:08x})")
    data = binary.read_bytes()
    if len(data) < 12 or int.from_bytes(data[:4], "little") != 0x00706C75:
        die("FSM image is missing the ULP binary header")
    if len(data) % 4 != 0:
        die(f"FSM image length {len(data)} is not a multiple of 4")
    body = ", ".join(f"0x{byte:02x}" for byte in data)
    text = f"""#pragma once
#include <stddef.h>
#include <stdint.h>

/* Chip variant: {chip} */
/* FSM target: {mcu} */
/* Addresses the HP core uses for ULP FSM symbols. */
{chr(10).join(macros)}

#define ULP_FSM_IMAGE_DECLARE() \\
  static const uint8_t ulp_fsm_image[] __attribute__((used, retain, aligned(4))) = {{ {body} }}; \\
  static const size_t ulp_fsm_image_len __attribute__((used, retain)) = sizeof(ulp_fsm_image)
"""
    write_lf(header, text)


def write_fsm_stub(out_dir: Path) -> None:
    """Write a stub FSM header so including ulp_fsm_image.h fails at DECLARE()."""
    out_dir.mkdir(parents=True, exist_ok=True)
    write_lf(
        out_dir / "ulp_fsm_image.h",
        """#pragma once
/* This sketch has no ULP FSM image. */
#ifdef __cplusplus
#define ULP_FSM_IMAGE_DECLARE() \\
  static_assert(0, "Add ulp_fsm_main.h to the sketch folder before using ULP_FSM_IMAGE_DECLARE().")
#else
#define ULP_FSM_IMAGE_DECLARE() \\
  _Static_assert(0, "Add ulp_fsm_main.h to the sketch folder before using ULP_FSM_IMAGE_DECLARE().")
#endif
""",
    )


def clean_fsm_artifacts(out_dir: Path) -> None:
    """Remove stale FSM outputs and write a stub header when ulp_fsm_main.h is absent or unsupported."""
    for name in (
        "ulp_fsm.elf",
        "ulp_fsm.bin",
        "ulp_fsm.d",
        "ulp_fsm_source.sha256",
        "ulp_fsm_main.ulp.S",
        "ulp_fsm_main.o",
        "ulp_fsm.ld.in",
        "ulp_fsm.ld",
        "ulp_fsm.map",
    ):
        artifact = out_dir / name
        if artifact.is_file():
            artifact.unlink()
    write_fsm_stub(out_dir)


def build_fsm(
    gcc: Path | None, chip: str, chip_root: Path, source: Path, out_dir: Path, reserve: int, fsm_bin: Path | None = None
) -> None:
    mcu = base_chip(chip)
    sdk_dir = sdkconfig_dir(chip_root)
    assembler = find_ulp_tool(gcc, "esp32ulp-elf-as", fsm_bin)
    linker = find_ulp_tool(gcc, "esp32ulp-elf-ld", fsm_bin)
    objcopy = find_ulp_tool(gcc, "esp32ulp-elf-objcopy", fsm_bin)
    readelf = find_ulp_tool(gcc, "esp32ulp-elf-readelf", fsm_bin)
    cpp = find_preprocessor(gcc, chip)
    elf = out_dir / "ulp_fsm.elf"
    binary = out_dir / "ulp_fsm.bin"
    header = out_dir / "ulp_fsm_image.h"
    depfile = out_dir / "ulp_fsm.d"
    stamp = out_dir / "ulp_fsm_source.sha256"
    headers = local_header_inputs(source.parent, out_dir)
    sdk_files = [sdk_dir / "sdkconfig.h"]
    dep_files = depfile_inputs(depfile)
    inputs = [source, tool_path(), *sdk_files, *dep_files, *headers]
    expected = source_stamp(source, headers, sdk_files, dep_files)
    header_text = header.read_text(encoding="utf-8", errors="replace") if header.is_file() else ""
    header_ready = (
        f"/* Chip variant: {chip} */" in header_text
        and f"/* FSM target: {mcu} */" in header_text
        and "ULP_FSM_IMAGE_DECLARE()" in header_text
    )
    stamp_ready = stamp.is_file() and stamp.read_text(encoding="utf-8") == expected
    if (
        elf.is_file()
        and binary.is_file()
        and header_ready
        and depfile.is_file()
        and stamp_ready
        and newest(inputs) <= elf.stat().st_mtime <= binary.stat().st_mtime <= header.stat().st_mtime
    ):
        print(f"ulp fsm image {binary.stat().st_size} bytes (unchanged)")
        return
    out_dir.mkdir(parents=True, exist_ok=True)
    preprocessed = out_dir / "ulp_fsm_main.ulp.S"
    includes = include_dirs(chip_root, sdk_dir, source.parent)
    cmd = [
        str(cpp),
        "-D__ASSEMBLER__",
        "-E",
        "-P",
        "-xc",
        "-MMD",
        "-MF",
        str(depfile),
        "-MT",
        str(preprocessed),
        "-o",
        str(preprocessed),
    ]
    for inc in includes:
        cmd.append(f"-I{inc}")
    cmd.append(str(source))
    print(f"preprocess {source}", flush=True)
    run(cmd, out_dir)
    obj = out_dir / "ulp_fsm_main.o"
    print(f"{assembler.name} --mcpu={mcu} {preprocessed.name}", flush=True)
    run([str(assembler), f"--mcpu={mcu}", "-o", str(obj), str(preprocessed)], out_dir)
    script_in = out_dir / "ulp_fsm.ld.in"
    script = out_dir / "ulp_fsm.ld"
    write_lf(script_in, FSM_LD)
    run(
        [
            str(cpp),
            "-E",
            "-P",
            "-xc",
            f"-DCONFIG_ULP_COPROC_RESERVE_MEM={reserve}",
            "-o",
            str(script),
            str(script_in),
        ],
        out_dir,
    )
    run(
        [
            str(linker),
            "-A",
            f"elf32-{mcu}ulp",
            "-nostdlib",
            f"-Map={out_dir / 'ulp_fsm.map'}",
            "-T",
            str(script),
            "-o",
            str(elf),
            str(obj),
        ],
        out_dir,
    )
    run([str(objcopy), "-O", "binary", str(elf), str(binary)], out_dir)
    raw = binary.read_bytes()
    size = len(raw)
    if size < 12:
        die("FSM image is missing the ULP binary header")
    magic, _text_offset, text_size, data_size, bss_size = struct.unpack_from("<IHHHH", raw)
    if magic != 0x00706C75:
        die("FSM image is missing the ULP binary header")
    loaded = text_size + data_size + bss_size
    print(f"ulp fsm image {size} bytes ({loaded} bytes in RTC memory)")
    if loaded > reserve:
        die(f"FSM image uses {loaded} bytes of RTC memory, larger than the {reserve} byte reserve")
    if size > reserve:
        die(
            f"FSM image is {size} bytes (including 12-byte header), "
            f"larger than the {reserve} byte reserve accepted by ulp_load_binary()"
        )
    write_fsm_header(readelf, elf, binary, header, chip, mcu)
    write_lf(stamp, source_stamp(source, headers, sdk_files, depfile_inputs(depfile)))


def main() -> None:
    parser = argparse.ArgumentParser(description="Build a ULP RISC-V image, or a stub header when the sketch has none.")
    parser.add_argument("--source", type=Path, help="arduino_ulp_lp_code.h")
    parser.add_argument(
        "--out",
        type=Path,
        required=True,
        help="directory for ulp_riscv.elf, ulp_riscv.bin, ulp_fsm.elf, ulp_fsm.bin, and the generated image headers",
    )
    parser.add_argument("--chip", required=True, help="chip variant, for example esp32s3")
    parser.add_argument("--gcc", type=Path, help="riscv32-esp-elf-gcc. Do not pass the Xtensa sketch compiler.")
    parser.add_argument("--sdk", type=Path, help="chip library directory (compiler.sdk.path)")
    parser.add_argument("--fsm-bin", type=Path, help="directory that contains esp32ulp-elf-as")
    args = parser.parse_args()
    mcu = base_chip(args.chip)
    source_ready = args.source is not None and args.source.is_file()
    out_dir = args.out.resolve()
    gcc = None
    chip_root = None
    if mcu in ULP_CHIPS and source_ready:
        gcc = find_gcc(args.gcc)
        chip_root = resolve_chip_root(args.chip, args.sdk)
        build(gcc, args.chip, chip_root, args.source.resolve(), out_dir)
    else:
        write_stub(out_dir / "ulp_riscv_image.h", present_on_other_chip=source_ready and mcu not in ULP_CHIPS)
    if args.source is None or mcu not in FSM_CHIPS:
        clean_fsm_artifacts(out_dir)
        return
    fsm = args.source.resolve().parent / "ulp_fsm_main.h"
    if not fsm.is_file():
        clean_fsm_artifacts(out_dir)
        return
    if gcc is None and args.gcc is not None:
        # An explicit --gcc is validated; FSM tools do not otherwise need the
        # RISC-V compiler (FSM-only ESP32 builds may not have one installed).
        gcc = find_gcc(args.gcc)
    if chip_root is None:
        chip_root = resolve_chip_root(args.chip, args.sdk)
    sdk_text = (sdkconfig_dir(chip_root) / "sdkconfig.h").read_text(encoding="utf-8", errors="replace")
    reserve_text = config_value(sdk_text, "CONFIG_ULP_COPROC_RESERVE_MEM")
    if reserve_text is None:
        die("CONFIG_ULP_COPROC_RESERVE_MEM is not set in sdkconfig.h")
    build_fsm(gcc, args.chip, chip_root, fsm, out_dir, int(reserve_text, 0), args.fsm_bin)


if __name__ == "__main__":
    main()
