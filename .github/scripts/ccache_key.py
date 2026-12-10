#!/usr/bin/env python3
"""Compute the C/C++ compilation-environment hash for GitHub Actions ccache keys.

Hashing ``package/package_esp32_index.template.json``, ``platform.txt``,
``package.json``, and ``tools/get.py`` verbatim invalidates the 1.9 GB ccache
whenever non-compilation tools (``esptool_py``, ``openocd-esp32``, ``*-gdb``,
``mkspiffs``, ``mklittlefs``, ``dfu-util``), upload/debug recipes, release
version strings, or ``get.py`` logging change.

This script hashes only the inputs that affect ``.c`` / ``.cpp`` / ``.S`` -> ``.o``
compilation:
1. Compiler and SDK archives/versions in ``package_esp32_index.template.json``
   (``esp32-arduino-libs`` and ``*-gcc`` / ``*-clang`` toolchains).
2. Compilation properties in ``platform.txt`` (compiler/build flags, ``.o``
   recipes, core/build_opt/file_opts hooks, and compiler/SDK tool paths).
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]

PLATFORM_COMPILE_PREFIXES = (
    "compiler.",
    "build.",
    "file_opts.",
    "recipe.c.o.",
    "recipe.cpp.o.",
    "recipe.S.o.",
    "recipe.hooks.core.",
)

PLATFORM_NON_COMPILE_PREFIXES = (
    "compiler.c.elf.",
    "compiler.ar.",
    "compiler.size.",
    "compiler.objcopy.",
    "compiler.elf2hex.",
    "compiler.libraries.ldflags",
)


def is_compile_tool(name: str) -> bool:
    return name == "esp32-arduino-libs" or name.endswith(("-gcc", "-clang"))


def is_compile_platform_property(key: str, value: str) -> bool:
    if key.startswith(PLATFORM_NON_COMPILE_PREFIXES):
        return False
    if key.startswith(PLATFORM_COMPILE_PREFIXES):
        return True
    if key.startswith("tools."):
        parts = key.split(".")
        return len(parts) >= 2 and is_compile_tool(parts[1])
    if key.startswith("recipe.hooks.prebuild."):
        return "build_opt" in value or "file_opts" in value
    return False


def extract_platform_compile_lines(platform_txt: Path) -> list[str]:
    selected: list[str] = []
    for raw_line in platform_txt.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        key = key.strip()
        if is_compile_platform_property(key, value):
            selected.append(f"{key}={value}")
    return selected


def extract_package_compile_tools(package_index: Path) -> dict[str, list[dict]]:
    data = json.loads(package_index.read_text(encoding="utf-8"))
    packages = data.get("packages") or []
    pkg = packages[0] if packages else {}

    deps = [
        {"packager": dep.get("packager", ""), "name": dep.get("name", ""), "version": dep.get("version", "")}
        for platform in pkg.get("platforms") or []
        for dep in platform.get("toolsDependencies") or []
        if is_compile_tool(str(dep.get("name") or ""))
    ]
    deps.sort(key=lambda d: (d["packager"], d["name"], d["version"]))

    tools: list[dict] = []
    for tool in pkg.get("tools") or []:
        name = str(tool.get("name") or "")
        if not is_compile_tool(name):
            continue
        systems = sorted(
            (
                {
                    "host": str(sys_entry.get("host") or ""),
                    "archiveFileName": str(sys_entry.get("archiveFileName") or ""),
                    "checksum": str(sys_entry.get("checksum") or ""),
                    "url": str(sys_entry.get("url") or ""),
                }
                for sys_entry in tool.get("systems") or []
            ),
            key=lambda s: (s["host"], s["archiveFileName"], s["checksum"]),
        )
        tools.append({"name": name, "version": str(tool.get("version") or ""), "systems": systems})
    tools.sort(key=lambda t: (t["name"], t["version"]))

    return {"dependencies": deps, "tools": tools}


def compute_ccache_key(platform_txt: Path, package_index: Path) -> str:
    payload = {
        "platform": extract_platform_compile_lines(platform_txt),
        "package": extract_package_compile_tools(package_index),
    }
    encoded = json.dumps(payload, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(encoded).hexdigest()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--platform-txt",
        type=Path,
        default=REPO_ROOT / "platform.txt",
        help="Path to platform.txt",
    )
    parser.add_argument(
        "--package-index",
        type=Path,
        default=REPO_ROOT / "package" / "package_esp32_index.template.json",
        help="Path to package_esp32_index.template.json",
    )
    args = parser.parse_args(argv)
    print(compute_ccache_key(args.platform_txt, args.package_index))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
