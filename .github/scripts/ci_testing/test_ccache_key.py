#!/usr/bin/env python3

from __future__ import annotations

import json
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = SCRIPT_DIR.parents[1]
sys.path.insert(0, str(SCRIPT_DIR))

from ccache_key import compute_ccache_key, main  # noqa: E402


def _write_fixture(tmp_path: Path) -> tuple[Path, Path]:
    platform_txt = tmp_path / "platform.txt"
    platform_txt.write_text((REPO_ROOT / "platform.txt").read_text(encoding="utf-8"), encoding="utf-8")
    package_index = tmp_path / "package_esp32_index.template.json"
    package_index.write_text(
        (REPO_ROOT / "package" / "package_esp32_index.template.json").read_text(encoding="utf-8"),
        encoding="utf-8",
    )
    return platform_txt, package_index


def _bump_tool(package_index: Path, tool_name: str, new_version: str, new_sha: str) -> None:
    data = json.loads(package_index.read_text(encoding="utf-8"))
    pkg = data["packages"][0]
    for dep in pkg["platforms"][0]["toolsDependencies"]:
        if dep["name"] == tool_name:
            dep["version"] = new_version
    for tool in pkg["tools"]:
        if tool["name"] == tool_name:
            tool["version"] = new_version
            for sys_entry in tool["systems"]:
                sys_entry["checksum"] = f"SHA-256:{new_sha}"
                sys_entry["archiveFileName"] = f"{tool_name}-{new_version}.tar.gz"
                sys_entry["url"] = f"https://example.com/{tool_name}-{new_version}.tar.gz"
    package_index.write_text(json.dumps(data, indent=2), encoding="utf-8")


def test_repo_defaults_produce_sha256_hex(capsys) -> None:
    assert main([]) == 0
    digest = capsys.readouterr().out.strip()
    assert len(digest) == 64
    assert all(ch in "0123456789abcdef" for ch in digest)


def test_non_compile_tool_bumps_do_not_change_key(tmp_path: Path) -> None:
    platform_txt, package_index = _write_fixture(tmp_path)
    baseline = compute_ccache_key(platform_txt, package_index)

    for tool_name in (
        "esptool_py",
        "openocd-esp32",
        "xtensa-esp-elf-gdb",
        "riscv32-esp-elf-gdb",
        "mkspiffs",
        "mklittlefs",
        "dfu-util",
    ):
        _bump_tool(package_index, tool_name, "99.0.0", "f" * 64)
        assert compute_ccache_key(platform_txt, package_index) == baseline


def test_compile_tool_bumps_change_key(tmp_path: Path) -> None:
    for tool_name in ("esp32-arduino-libs", "xtensa-esp-elf-gcc", "riscv32-esp-elf-gcc"):
        sub = tmp_path / tool_name
        sub.mkdir()
        platform_txt, package_index = _write_fixture(sub)
        baseline = compute_ccache_key(platform_txt, package_index)
        _bump_tool(package_index, tool_name, "99.0.0", "a" * 64)
        assert compute_ccache_key(platform_txt, package_index) != baseline


def test_non_compile_platform_edits_do_not_change_key(tmp_path: Path) -> None:
    platform_txt, package_index = _write_fixture(tmp_path)
    baseline = compute_ccache_key(platform_txt, package_index)

    text = platform_txt.read_text(encoding="utf-8")
    text = text.replace("version=4.0.0", "version=4.9.9", 1)
    text += "\ntools.esptool_py.upload.pattern_args=--chip {build.mcu} --after no-reset\n"
    text += "debug_config.esp32.cortex-debug.custom.name=Changed\n"
    text += "compiler.c.elf.extra_flags=-Wl,--print-memory-usage\n"
    text += "recipe.objcopy.bin.pattern=changed\n"
    text += "recipe.hooks.savehex.postsavehex.9.pattern=echo hi\n"
    platform_txt.write_text(text, encoding="utf-8")

    assert compute_ccache_key(platform_txt, package_index) == baseline


def test_compile_platform_edits_change_key(tmp_path: Path) -> None:
    for extra_line in (
        "compiler.cpp.extra_flags=-fno-rtti",
        "build.extra_flags.esp32s3=-DFOO=1",
        "recipe.cpp.o.pattern=custom",
        "recipe.hooks.prebuild.5.pattern=cp build_opt.h out",
        "recipe.hooks.core.prebuild.1.pattern=echo -DCORE > file_opts",
        "tools.xtensa-esp-elf-gcc.path=/opt/xtensa",
    ):
        sub = tmp_path / str(abs(hash(extra_line)))
        sub.mkdir(exist_ok=True)
        platform_txt, package_index = _write_fixture(sub)
        baseline = compute_ccache_key(platform_txt, package_index)
        platform_txt.write_text(platform_txt.read_text(encoding="utf-8") + f"\n{extra_line}\n", encoding="utf-8")
        assert compute_ccache_key(platform_txt, package_index) != baseline
