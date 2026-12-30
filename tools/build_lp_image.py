#!/usr/bin/env python3
"""Build the LP-core image from arduino_ulp_lp_code.h.

The Arduino prebuild hook runs this script. When the sketch folder contains
arduino_ulp_lp_code.h, the script compiles that file with riscv32-esp-elf-gcc
and links it with the prebuilt libulp_lp_core.a and lp_core_riscv.ld from the
chip libraries. It writes lp_core_image.h. When the file is absent, the script
writes a stub header and does not link an image.

The hook passes --sdk with compiler.sdk.path. In a git checkout that directory
is tools/esp32-arduino-libs/<chip>. A Boards Manager install puts the same
layout in a per-chip libs package, outside this core. Without --sdk the script
uses the checkout tree so it can still be run by hand.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import shutil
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
SYM_RE = re.compile(
    r"^.*(?P<address>[a-fA-F0-9]{8})\s+(?P<size>\d+) " r"(OBJECT|NOTYPE)\s+GLOBAL\s+DEFAULT\s+\S+ (?P<name>\S+)\s*$"
)
IDENT_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")


def die(message: str) -> None:
    print(f"build_lp_image.py: {message}", file=sys.stderr)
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


def find_gcc(explicit: Path | None = None) -> Path:
    if explicit is not None:
        found = compiler_file(explicit)
        if found is not None:
            return found
        die(f"--gcc is not a compiler: {explicit}")
    env = os.environ.get("RISCV_GCC")
    if env:
        found = compiler_file(Path(env))
        if found is not None:
            return found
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


def resolve_chip_root(chip: str, sdk: Path | None) -> Path | None:
    """Directory that holds this chip's include/, lib/, and ld/ trees."""
    if sdk is not None:
        root = sdk.expanduser()
        if not root.is_dir():
            die(f"--sdk is not a directory: {sdk}")
        return root.resolve()
    root = LIBS / chip
    return root if root.is_dir() else None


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


def config_enabled(text: str, name: str) -> bool:
    value = config_value(text, name)
    return value not in (None, "0")


def include_dirs(chip: str, chip_root: Path, sdk_dir: Path, source_dir: Path) -> list[Path]:
    inc = chip_root / "include"
    flags_inc = chip_root / "flags" / "includes"
    # LP-only headers stay off the HP include list. This compile is the one place they are visible.
    dirs = [sdk_dir, source_dir, inc / "ulp" / "lp_core" / "lp_core" / "include"]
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


def quote_rsp_arg(arg: str) -> str:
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
    origin = re.search(r"ORIGIN = \((0x[0-9A-Fa-f]+)\)", text)
    if origin is None:
        origin = re.search(r"ORIGIN = (0x[0-9A-Fa-f]+)", text)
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


def source_stamp(source: Path, headers: list[Path], sdk_files: list[Path], dep_headers: list[Path]) -> str:
    """Fingerprint of the generator, the LP source, the sketch headers, and the SDK inputs.

    File times go backward on a git checkout, a package install, or when
    another sketch reuses --out with an older copy. The cached ELF is then
    newer than those inputs and would be reused. The path and the bytes do
    not. sdkconfig.h, the LP linker script, libulp_lp_core.a, and the headers
    the previous compile included are part of the stamp, so an older chip
    library cannot keep an image built against a different runtime or helper.
    """
    paths = {source.resolve(), tool_path()}
    paths.update(path.resolve() for path in headers)
    paths.update(path.resolve() for path in sdk_files)
    paths.update(path.resolve() for path in dep_headers)
    digest = hashlib.sha256()
    for path in sorted(paths, key=str):
        digest.update(str(path).encode("utf-8"))
        digest.update(b"\0")
        digest.update(path.read_bytes())
        digest.update(b"\0")
    return digest.hexdigest() + "\n"


def local_header_inputs(source_dir: Path, skip_dir: Path | None = None) -> list[Path]:
    """Headers next to the LP source. skip_dir is the build directory.

    A build directory inside the sketch contains lp_core_image.h. That header
    is written after ulp.elf, so counting it as an input makes every later
    build look stale.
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


def depfile_headers(depfile: Path) -> list[Path]:
    """Headers named by a gcc -MMD file. The file is absent before the first compile."""
    if not depfile.is_file():
        return []
    text = depfile.read_text(encoding="utf-8", errors="replace").replace("\\\r\n", " ").replace("\\\n", " ")
    # The first ": " separates the target from its dependencies. A Windows
    # target can contain a drive-letter colon, so the separator is ": ".
    colon = text.find(": ")
    if colon < 0:
        return []
    headers = []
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
                headers.append("".join(token))
                token = []
            index += 1
            continue
        token.append(char)
        index += 1
    if token:
        headers.append("".join(token))
    return [Path(name) for name in headers if Path(name).is_file()]


def compile_one(gcc: Path, source: Path, includes: list[Path], out_dir: Path, depfile: Path) -> Path:
    obj = out_dir / "obj" / (source.name + ".obj")
    obj.parent.mkdir(parents=True, exist_ok=True)
    lang = ["-x", "assembler-with-cpp"] if source.suffix.lower() == ".s" else ["-x", "c"]
    if source.name == "arduino_ulp_lp_code.h":
        print(f"riscv32-esp-elf-gcc -x c {source}", flush=True)
    cmd = [str(gcc), *lang, "-c", *CFLAGS]
    for inc in includes:
        cmd.append(f"-I{inc}")
    cmd.extend(["-MMD", "-MF", str(depfile), str(source), "-o", str(obj)])
    run(cmd, out_dir)
    return obj


def link_image(
    gcc: Path,
    chip: str,
    chip_root: Path,
    script: Path,
    sketch_obj: Path,
    archive: Path,
    elf: Path,
    reserve: int,
    sdk_text: str,
) -> None:
    mcu = base_chip(chip)
    peripherals = chip_root / "ld" / f"{mcu}.peripherals.ld"
    if not peripherals.is_file():
        die(f"peripherals linker script is missing: {peripherals}")
    # Whole-archive keeps the runtime startup and lets a strong sketch ISR replace a weak one.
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
    if config_enabled(sdk_text, "CONFIG_ESP_ROM_HAS_LP_ROM"):
        rom = chip_root / "ld"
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
    return addr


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
        addr = hp_address(int(match.group("address"), 16), chip)
        kind, ctype = types.get(match.group("name"), ("bytes", None))
        macros.append(access_macro("ulp_" + match.group("name"), addr, kind, ctype))
    data = binary.read_bytes()
    body = ", ".join(f"0x{byte:02x}" for byte in data)
    text = f"""#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* Chip variant: {chip} */
/* Addresses the HP core uses for LP-core globals. */
{chr(10).join(macros)}

#ifdef __cplusplus
extern "C" {{
#endif
void lp_core_hold_reserve(void);
#ifdef __cplusplus
}}
#endif

/* The constructor runs in the sketch. The cached core sees the flag and keeps the LP reserve. */
#define LP_CORE_IMAGE_DECLARE() \\
  static const uint8_t lp_core_image[] __attribute__((used, retain)) = {{ {body} }}; \\
  static const size_t lp_core_image_len __attribute__((used, retain)) = sizeof(lp_core_image); \\
  static void lp_core_hold_reserve_ctor(void) __attribute__((constructor)); \\
  static void lp_core_hold_reserve_ctor(void) {{ lp_core_hold_reserve(); }}
"""
    write_lf(header, text)


def lp_core_available(chip: str, sdk: Path | None) -> bool:
    """True when this chip's libraries publish an LP-core image.

    ESP32-S2 and ESP32-S3 ship a RISC-V ULP instead. Their sketches use the
    same arduino_ulp_lp_code.h name, and the ULP hook links that file. This
    script must leave those builds alone.
    """
    chip_root = resolve_chip_root(chip, sdk)
    if chip_root is None:
        return False
    preferred = chip_root / "qio_qspi" / "include" / "sdkconfig.h"
    if preferred.is_file():
        sdk = preferred
    else:
        found = sorted(chip_root.glob("*/include/sdkconfig.h"))
        if not found:
            return False
        sdk = found[0]
    text = sdk.read_text(encoding="utf-8", errors="replace")
    return config_enabled(text, "CONFIG_ULP_COPROC_TYPE_LP_CORE")


def write_stub(header: Path, other_chip: bool = False) -> None:
    header.parent.mkdir(parents=True, exist_ok=True)
    # The ULP RISC-V hook keeps ulp_riscv.elf in the same build directory.
    for name in ("ulp.elf", "ulp.bin", "ulp.d", "lp_core_source.sha256"):
        image = header.parent / name
        if image.is_file():
            image.unlink()
    if other_chip:
        reason = "LP-core images are built only for chips with an LP core."
    else:
        reason = "Add arduino_ulp_lp_code.h to the sketch folder before using LP_CORE_IMAGE_DECLARE()."
    write_lf(
        header,
        f"""#pragma once
/* This sketch has no LP-core image. */
#ifdef __cplusplus
#define LP_CORE_IMAGE_DECLARE() static_assert(0, "{reason}")
#else
#define LP_CORE_IMAGE_DECLARE() _Static_assert(0, "{reason}")
#endif
""",
    )
    print(f"no LP program in this sketch ({header})")


def build(gcc: Path, chip: str, chip_root: Path, source: Path, out_dir: Path) -> None:
    sdk_dir = sdkconfig_dir(chip_root)
    sdk_text = (sdk_dir / "sdkconfig.h").read_text(encoding="utf-8", errors="replace")
    reserve_text = config_value(sdk_text, "CONFIG_ULP_COPROC_RESERVE_MEM")
    if reserve_text is None:
        die("CONFIG_ULP_COPROC_RESERVE_MEM is not set in sdkconfig.h")
    reserve = int(reserve_text, 0)
    script = chip_root / "ld" / "lp_core_riscv.ld"
    archive = chip_root / "lib" / "libulp_lp_core.a"
    lp_headers = chip_root / "include" / "ulp" / "lp_core" / "lp_core" / "include"
    if not script.is_file():
        die(f"LP linker script is missing: {script}")
    if not archive.is_file():
        die(f"LP runtime archive is missing: {archive}")
    if not lp_headers.is_dir():
        die(f"LP headers are missing: {lp_headers}")
    headers = local_header_inputs(source.parent, out_dir)
    sdk_files = [
        script,
        archive,
        sdk_dir / "sdkconfig.h",
        chip_root / "ld" / f"{base_chip(chip)}.peripherals.ld",
    ]
    if config_enabled(sdk_text, "CONFIG_ESP_ROM_HAS_LP_ROM"):
        sdk_files.extend(
            chip_root / "ld" / f"{base_chip(chip)}lp.rom{suffix}.ld" for suffix in ("", ".newlib", ".version", ".api")
        )
    depfile = out_dir / "ulp.d"
    dep_headers = depfile_headers(depfile)
    inputs = [source, tool_path(), *sdk_files, *dep_headers]
    inputs.extend(headers)
    elf = out_dir / "ulp.elf"
    binary = out_dir / "ulp.bin"
    header = out_dir / "lp_core_image.h"
    stamp = out_dir / "lp_core_source.sha256"
    expected = source_stamp(source, headers, sdk_files, dep_headers)
    header_text = header.read_text(encoding="utf-8", errors="replace") if header.is_file() else ""
    header_ready = (
        "static const uint8_t lp_core_image[] __attribute__((used, retain))" in header_text
        and "lp_core_hold_reserve" in header_text
        and f"/* Chip variant: {chip} */" in header_text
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
        print(f"lp core image {size} bytes (unchanged)")
        return
    out_dir.mkdir(parents=True, exist_ok=True)
    includes = include_dirs(chip, chip_root, sdk_dir, source.parent)
    sketch_obj = compile_one(gcc, source, includes, out_dir, depfile)
    link_image(gcc, chip, chip_root, script, sketch_obj, archive, elf, reserve, sdk_text)
    objcopy = gcc.with_name("riscv32-esp-elf-objcopy.exe" if gcc.suffix == ".exe" else "riscv32-esp-elf-objcopy")
    readelf = gcc.with_name("riscv32-esp-elf-readelf.exe" if gcc.suffix == ".exe" else "riscv32-esp-elf-readelf")
    run([str(objcopy), "-O", "binary", str(elf), str(binary)], out_dir)
    size = binary.stat().st_size
    print(f"lp core image {size} bytes")
    if size > reserve:
        die(f"image is {size} bytes, larger than the {reserve} byte reserve")
    write_header(readelf, elf, binary, header, chip)
    write_lf(stamp, source_stamp(source, headers, sdk_files, depfile_headers(depfile)))


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Build an LP-core image, or a stub header when the sketch has no LP program."
    )
    parser.add_argument("--source", type=Path, help="arduino_ulp_lp_code.h")
    parser.add_argument("--out", type=Path, required=True, help="directory for ulp.elf, ulp.bin, and lp_core_image.h")
    parser.add_argument("--chip", default="esp32c6", help="LP-core chip. Default: esp32c6")
    parser.add_argument("--gcc", type=Path, help="riscv32-esp-elf-gcc resolved by the Arduino platform")
    parser.add_argument("--sdk", type=Path, help="chip library directory (compiler.sdk.path)")
    parser.add_argument("--disable", action="store_true", help="write the stub header and do not link an image")
    args = parser.parse_args()
    if args.disable or args.source is None or not args.source.is_file():
        write_stub(args.out / "lp_core_image.h")
        return
    if not lp_core_available(args.chip, args.sdk):
        write_stub(args.out / "lp_core_image.h", other_chip=True)
        return
    chip_root = resolve_chip_root(args.chip, args.sdk)
    if chip_root is None:
        die(f"chip libraries are missing: {LIBS / args.chip}")
    build(find_gcc(args.gcc), args.chip, chip_root, args.source.resolve(), args.out.resolve())


if __name__ == "__main__":
    main()
