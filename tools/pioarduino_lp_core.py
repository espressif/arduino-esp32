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

"""Build the LP-core image from arduino_ulp_lp_code.h for PlatformIO."""

from __future__ import annotations

import re
import subprocess
import sys
from os.path import join
from pathlib import Path

def _write_lf(path: Path, text: str) -> None:
    """Write UTF-8 text with LF endings. Path.write_text(newline=) needs Python 3.10."""
    with path.open("w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)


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


def _base_chip(chip: str) -> str:
    return chip.split("_", 1)[0]


def _find_lp_source(env) -> Path | None:
    """Locate arduino_ulp_lp_code.h in the PlatformIO project."""
    for var in ("$PROJECT_SRC_DIR", "$PROJECT_INCLUDE_DIR", "$PROJECT_DIR"):
        candidate_dir = env.subst(var)
        if not candidate_dir or candidate_dir.startswith("$"):
            continue
        candidate = Path(candidate_dir) / "arduino_ulp_lp_code.h"
        if candidate.is_file():
            return candidate.resolve()
    return None


def _find_riscv_tool(env, platform, name: str) -> Path | None:
    """Resolve a RISC-V toolchain executable via PlatformIO's toolchain package."""
    toolchain_dir = platform.get_package_dir("toolchain-riscv32-esp")
    if toolchain_dir:
        bin_dir = str(Path(toolchain_dir) / "bin")
        found = env.WhereIs(name, bin_dir)
        if found:
            return Path(found)
    found = env.WhereIs(name)
    return Path(found) if found else None


def _sdkconfig_dir(libs_dir: Path, chip: str, memory_type: str = "") -> Path | None:
    chip_root = libs_dir / chip
    if not chip_root.is_dir():
        return None
    candidates = []
    if memory_type:
        candidates.append(chip_root / memory_type / "include" / "sdkconfig.h")
    candidates.append(chip_root / "qio_qspi" / "include" / "sdkconfig.h")
    for preferred in candidates:
        if preferred.is_file():
            return preferred.parent
    found = sorted(chip_root.glob("*/include/sdkconfig.h"))
    return found[0].parent if found else None


def _config_value(text: str, name: str) -> str | None:
    match = re.search(rf"^\s*#define\s+{name}\s+(\S+)", text, re.M)
    return match.group(1) if match else None


def _config_enabled(text: str, name: str) -> bool:
    value = _config_value(text, name)
    return value not in (None, "0")


def _include_dirs(libs_dir: Path, chip: str, sdk_dir: Path, source_dir: Path) -> list[Path]:
    inc = libs_dir / chip / "include"
    flags_inc = libs_dir / chip / "flags" / "includes"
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


def _local_header_inputs(source_dir: Path, skip_dir: Path | None = None) -> list[Path]:
    """Headers next to the LP source. skip_dir is the PlatformIO build tree.

    When arduino_ulp_lp_code.h lives in the project root, that tree contains
    .pio/build and the generated lp_core_image.h. Listing that header as an
    input makes the command depend on its own output.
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


def _depfile_headers(depfile: Path) -> list[Path]:
    """Headers named by a gcc -MMD file. The file is absent before the first compile."""
    if not depfile.is_file():
        return []
    text = depfile.read_text(encoding="utf-8", errors="replace").replace("\\\r\n", " ").replace("\\\n", " ")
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
    suffixes = {".h", ".hh", ".hpp", ".hxx", ".inc"}
    return [Path(name) for name in headers if Path(name).suffix.lower() in suffixes and Path(name).is_file()]


def _quote_rsp_arg(arg: str) -> str:
    escaped = arg.replace("\\", "/").replace('"', '\\"')
    return f'"{escaped}"'


def _run_tool(cmd: list[str], cwd: Path, check: bool = True) -> subprocess.CompletedProcess[str]:
    # Windows rejects a command line past 32767 characters. The chip include
    # list is that long, so the compiler reads it from a response file.
    if sum(len(part) + 1 for part in cmd) > 8000:
        rsp = cwd / "compiler_args.rsp"
        lines = [_quote_rsp_arg(part) for part in cmd[1:]]
        _write_lf(rsp, "\n".join(lines) + "\n")
        cmd = [cmd[0], f"@{rsp}"]
    result = subprocess.run(cmd, cwd=cwd, text=True, capture_output=True)
    if check and result.returncode != 0:
        sys.stderr.write(result.stdout)
        sys.stderr.write(result.stderr)
        raise RuntimeError(f"LP-core build command failed: {cmd[0]}")
    return result


def _linked_image_size(log: str, script: Path) -> int | None:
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
    return size if size > 0 else None


def _hp_address(addr: int, chip: str) -> int:
    if _base_chip(chip) == "esp32p4" and addr < P4_LP_BASE:
        return addr + P4_ALIAS
    return addr


_DIE_RE = re.compile(r"^\s*<\d+><([0-9a-f]+)>: Abbrev Number: \d+ \((DW_TAG_\w+)\)")
_NAME_RE = re.compile(r"DW_AT_name\s*:\s*(?:\(indirect (?:string|line string), offset: (?:0x)?[0-9a-f]+\):\s*)?(\S+)")
_TYPE_RE = re.compile(r"DW_AT_type\s*:\s*<0x([0-9a-f]+)>")
_SIZE_RE = re.compile(r"DW_AT_byte_size\s*:\s*(\d+)")
_ENCODING_RE = re.compile(r"DW_AT_encoding\s*:\s*(\d+)")
_WRAP_TAGS = {"DW_TAG_typedef", "DW_TAG_volatile_type", "DW_TAG_const_type", "DW_TAG_restrict_type"}
_SIGNED_BY_WIDTH = {1: "int8_t", 2: "int16_t", 4: "int32_t", 8: "int64_t"}
_UNSIGNED_BY_WIDTH = {1: "uint8_t", 2: "uint16_t", 4: "uint32_t", 8: "uint64_t"}
_FLOAT_BY_WIDTH = {4: "float", 8: "double"}
_ATE_BOOLEAN = 2
_ATE_FLOAT = 4
_ATE_SIGNED = 5
_ATE_SIGNED_CHAR = 6
_ATE_UNSIGNED = 7
_ATE_UNSIGNED_CHAR = 8


def _c_type(encoding: object, width: object) -> str | None:
    """C type for a DWARF base type. A pointer has no encoding and stays unsigned."""
    if not isinstance(width, int):
        return None
    if encoding in (_ATE_SIGNED, _ATE_SIGNED_CHAR):
        return _SIGNED_BY_WIDTH.get(width)
    if encoding in (_ATE_UNSIGNED, _ATE_UNSIGNED_CHAR):
        return _UNSIGNED_BY_WIDTH.get(width)
    if encoding == _ATE_FLOAT:
        return _FLOAT_BY_WIDTH.get(width)
    if encoding == _ATE_BOOLEAN and width == 1:
        return "bool"
    if encoding is None:
        return _UNSIGNED_BY_WIDTH.get(width)
    return None


def _dwarf_access(info: str) -> dict[str, tuple[str, str | None]]:
    """Map each external global to ('scalar'|'array'|'bytes', C element type)."""
    dies: dict[int, dict[str, object]] = {}
    current: dict[str, object] | None = None
    for line in info.splitlines():
        header = _DIE_RE.match(line)
        if header:
            current = {"tag": header.group(2)}
            dies[int(header.group(1), 16)] = current
            continue
        if current is None:
            continue
        name = _NAME_RE.search(line)
        if name:
            current["name"] = name.group(1)
        kind = _TYPE_RE.search(line)
        if kind:
            current["type"] = int(kind.group(1), 16)
        size = _SIZE_RE.search(line)
        if size:
            current["size"] = int(size.group(1))
        encoding = _ENCODING_RE.search(line)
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
        if tag in _WRAP_TAGS:
            return classify(die.get("type"), seen)
        if tag in ("DW_TAG_base_type", "DW_TAG_enumeration_type", "DW_TAG_pointer_type"):
            width = die.get("size", 4 if tag == "DW_TAG_pointer_type" else 0)
            encoding = None if tag == "DW_TAG_pointer_type" else die.get("encoding")
            ctype = _c_type(encoding, width)
            if ctype is None:
                return ("bytes", None)
            return ("scalar", ctype)
        if tag == "DW_TAG_array_type":
            element, ctype = classify(die.get("type"), seen)
            # uint32_t values[2][2] is an array of arrays. Keep the innermost scalar type.
            if element in ("scalar", "array") and ctype:
                return ("array", ctype)
            return ("bytes", None)
        return ("bytes", None)

    found: dict[str, tuple[str, str | None]] = {}
    for die in dies.values():
        if die["tag"] != "DW_TAG_variable" or not die.get("external") or "name" not in die:
            continue
        found[str(die["name"])] = classify(die.get("type"), set())
    return found


def _access_macro(name: str, addr: int, kind: str, ctype: str | None) -> str:
    if kind == "scalar" and ctype:
        return f"#define {name} (*(volatile {ctype} *)0x{addr:08x})"
    if kind == "array" and ctype:
        return f"#define {name} ((volatile {ctype} *)0x{addr:08x})"
    return f"#define {name} ((volatile uint8_t *)0x{addr:08x})"


def _write_header(readelf: Path, elf: Path, binary: Path, header: Path, chip: str) -> None:
    sym = subprocess.run([str(readelf), "-sW", str(elf)], text=True, capture_output=True, check=False)
    if sym.returncode != 0:
        sys.stderr.write(sym.stderr)
        raise RuntimeError("riscv32-esp-elf-readelf failed")
    debug = subprocess.run([str(readelf), "--debug-dump=info", str(elf)], text=True, capture_output=True, check=False)
    if debug.returncode != 0:
        sys.stderr.write(debug.stderr)
        raise RuntimeError("riscv32-esp-elf-readelf debug info failed")
    types = _dwarf_access(debug.stdout)
    macros = []
    for line in sym.stdout.splitlines():
        match = SYM_RE.match(line)
        if not match or int(match.group("size")) <= 0:
            continue
        addr = _hp_address(int(match.group("address"), 16), chip)
        kind, ctype = types.get(match.group("name"), ("bytes", None))
        macros.append(_access_macro("ulp_" + match.group("name"), addr, kind, ctype))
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
#define LP_CORE_IMAGE_DECLARE() static const uint8_t lp_core_image[] __attribute__((used, retain)) = {{ {body} }}; static const size_t lp_core_image_len __attribute__((used, retain)) = sizeof(lp_core_image); static void lp_core_hold_reserve_ctor(void) __attribute__((constructor)); static void lp_core_hold_reserve_ctor(void) {{ lp_core_hold_reserve(); }}
"""
    _write_lf(header, text)


def _write_stub(header: Path) -> None:
    header.parent.mkdir(parents=True, exist_ok=True)
    for name in ("ulp.elf", "ulp.bin", "ulp.d"):
        image = header.parent / name
        if image.is_file():
            image.unlink()
    _write_lf(
        header,
        """#pragma once
/* This sketch has no arduino_ulp_lp_code.h, so there is no LP-core image. */
#define LP_CORE_IMAGE_DECLARE() _Static_assert(0, "Add arduino_ulp_lp_code.h to the sketch folder before using LP_CORE_IMAGE_DECLARE().")
""",
    )


def _build_lp_image(env, platform, libs_dir: Path, chip: str, memory_type: str, source: Path, out_dir: Path) -> None:
    gcc = _find_riscv_tool(env, platform, "riscv32-esp-elf-gcc")
    objcopy = _find_riscv_tool(env, platform, "riscv32-esp-elf-objcopy")
    readelf = _find_riscv_tool(env, platform, "riscv32-esp-elf-readelf")
    if not gcc or not objcopy or not readelf:
        raise RuntimeError(
            "toolchain-riscv32-esp (riscv32-esp-elf-gcc/objcopy/readelf) was not found"
        )

    sdk_dir = _sdkconfig_dir(libs_dir, chip, memory_type)
    if sdk_dir is None:
        raise RuntimeError(f"sdkconfig.h was not found under {libs_dir / chip}")

    sdk_text = (sdk_dir / "sdkconfig.h").read_text(encoding="utf-8", errors="replace")
    reserve_text = _config_value(sdk_text, "CONFIG_ULP_COPROC_RESERVE_MEM")
    if reserve_text is None:
        raise RuntimeError("CONFIG_ULP_COPROC_RESERVE_MEM is not set in sdkconfig.h")
    reserve = int(reserve_text, 0)

    script = libs_dir / chip / "ld" / "lp_core_riscv.ld"
    archive = libs_dir / chip / "lib" / "libulp_lp_core.a"
    lp_headers = libs_dir / chip / "include" / "ulp" / "lp_core" / "lp_core" / "include"
    if not script.is_file():
        raise RuntimeError(f"LP linker script is missing: {script}")
    if not archive.is_file():
        raise RuntimeError(f"LP runtime archive is missing: {archive}")
    if not lp_headers.is_dir():
        raise RuntimeError(f"LP headers are missing: {lp_headers}")

    mcu = _base_chip(chip)
    peripherals = libs_dir / chip / "ld" / f"{mcu}.peripherals.ld"
    if not peripherals.is_file():
        raise RuntimeError(f"peripherals linker script is missing: {peripherals}")

    out_dir.mkdir(parents=True, exist_ok=True)
    includes = _include_dirs(libs_dir, chip, sdk_dir, source.parent)
    project_include = env.subst("$PROJECT_INCLUDE_DIR")
    if project_include and not project_include.startswith("$"):
        includes.append(Path(project_include).resolve())

    obj = out_dir / "obj" / (source.name + ".obj")
    obj.parent.mkdir(parents=True, exist_ok=True)
    lang = ["-x", "assembler-with-cpp"] if source.suffix.lower() == ".s" else ["-x", "c"]
    compile_cmd = [str(gcc), *lang, "-c", *CFLAGS]
    compile_cmd.extend(f"-I{inc}" for inc in includes)
    compile_cmd.extend(["-MMD", "-MF", str(out_dir / "ulp.d"), str(source), "-o", str(obj)])
    _run_tool(compile_cmd, out_dir)

    elf = out_dir / "ulp.elf"
    binary = out_dir / "ulp.bin"
    header = out_dir / "lp_core_image.h"

    # Whole-archive keeps the runtime startup and lets a strong sketch ISR replace a weak one.
    link_cmd = [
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
        str(obj),
        "-Wl,--whole-archive",
        str(archive),
        "-Wl,--no-whole-archive",
    ]
    if _config_enabled(sdk_text, "CONFIG_ESP_ROM_HAS_LP_ROM"):
        rom_dir = libs_dir / chip / "ld"
        for name in (
            f"{mcu}lp.rom.ld",
            f"{mcu}lp.rom.newlib.ld",
            f"{mcu}lp.rom.version.ld",
            f"{mcu}lp.rom.api.ld",
        ):
            rom_script = rom_dir / name
            if not rom_script.is_file():
                raise RuntimeError(f"LP ROM linker script is missing: {rom_script}")
            link_cmd.append(f"-Wl,-T,{rom_script}")

    result = _run_tool(link_cmd, out_dir, check=False)
    if result.returncode != 0:
        log = result.stdout + result.stderr
        sys.stderr.write(log)
        if elf.is_file():
            elf.unlink()
        size = _linked_image_size(log, script)
        if size is not None and size > reserve:
            raise RuntimeError(f"LP-core image is {size} bytes, larger than the {reserve} byte reserve")
        raise RuntimeError(f"LP-core link failed: {link_cmd[0]}")

    _run_tool([str(objcopy), "-O", "binary", str(elf), str(binary)], out_dir)
    size = binary.stat().st_size
    print(f"LP-core image: {size} bytes")
    if size > reserve:
        raise RuntimeError(f"LP-core image is {size} bytes, larger than the {reserve} byte reserve")
    _write_header(readelf, elf, binary, header, chip)


def configure_lp_core(env, chip_variant: str, framework_libs_dir: str | None) -> None:
    """Register SCons targets to build lp_core_image.h for the current PlatformIO environment."""
    platform = env.PioPlatform()
    board_config = env.BoardConfig()
    memory_type = board_config.get("build.arduino.memory_type", "")

    lp_out_dir = Path(env.subst("$BUILD_DIR")) / "lp_core"
    lp_header = str(lp_out_dir / "lp_core_image.h")
    env.AppendUnique(CPPPATH=[str(lp_out_dir)])

    lp_source = _find_lp_source(env)
    if lp_source is None:
        # Nothing depends on a SCons Command for the stub, so SCons would never
        # run it and a stale image from a previous build would survive. The stub
        # is a tiny file write, so do it directly at configure time: this also
        # removes stale ulp.elf/ulp.bin/ulp.d left by an earlier LP source.
        _write_stub(lp_out_dir / "lp_core_image.h")
        return

    if not framework_libs_dir:
        raise RuntimeError("framework-arduinoespressif32-libs package directory was not found")

    libs_dir = Path(framework_libs_dir)
    sdk_dir = _sdkconfig_dir(libs_dir, chip_variant, memory_type)
    if sdk_dir is not None:
        sdk_text = (sdk_dir / "sdkconfig.h").read_text(encoding="utf-8", errors="replace")
        # ESP32-S2 and ESP32-S3 ship a RISC-V ULP and use this same filename.
        # The ULP hook links that file, so this builder has to leave it alone.
        if not _config_enabled(sdk_text, "CONFIG_ULP_COPROC_TYPE_LP_CORE"):
            return

    inputs: list = [str(lp_source), str(Path(__file__).resolve()), env.Value(chip_variant)]
    build_dir = Path(env.subst("$BUILD_DIR"))
    for path in _local_header_inputs(lp_source.parent, build_dir):
        if path.resolve() != lp_source:
            inputs.append(str(path))

    if sdk_dir is not None:
        inputs.append(str(sdk_dir / "sdkconfig.h"))
    for extra in (
        libs_dir / chip_variant / "ld" / "lp_core_riscv.ld",
        libs_dir / chip_variant / "lib" / "libulp_lp_core.a",
        libs_dir / chip_variant / "ld" / f"{_base_chip(chip_variant)}.peripherals.ld",
        libs_dir / chip_variant / "ld" / f"{_base_chip(chip_variant)}lp.rom.ld",
        libs_dir / chip_variant / "ld" / f"{_base_chip(chip_variant)}lp.rom.newlib.ld",
        libs_dir / chip_variant / "ld" / f"{_base_chip(chip_variant)}lp.rom.version.ld",
        libs_dir / chip_variant / "ld" / f"{_base_chip(chip_variant)}lp.rom.api.ld",
    ):
        if extra.is_file():
            inputs.append(str(extra))
    for header in _depfile_headers(lp_out_dir / "ulp.d"):
        inputs.append(str(header))

    def _build_action(target, source, env):
        try:
            _build_lp_image(env, platform, libs_dir, chip_variant, memory_type, lp_source, lp_out_dir)
        except RuntimeError as exc:
            sys.stderr.write(f"Error: {exc}\n")
            return 1
        return 0

    lp_cmd = env.Command(
        [lp_header, str(lp_out_dir / "ulp.elf"), str(lp_out_dir / "ulp.bin")],
        inputs,
        env.Action(_build_action, "Building LP-core image $TARGET"),
    )
    env.Depends(join("$BUILD_DIR", "$PROGNAME$PROGSUFFIX"), lp_cmd)
    # Sketches include lp_core_image.h directly, so sketch compilation must wait
    # for the header too, not just the final link. Depending the src directory
    # orders every object built under it after lp_cmd (SCons builds parent Dir
    # nodes before the files inside them).
    env.Depends(join("$BUILD_DIR", "src"), lp_cmd)
