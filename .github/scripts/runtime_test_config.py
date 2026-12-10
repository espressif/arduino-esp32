"""Shared test discovery and build layout for scheduling and reporting."""

import subprocess
from pathlib import Path

import yaml


def discover_tests(root, test_type):
    for folder in sorted((root / test_type).glob("*")):
        if not folder.is_dir():
            continue
        path = folder / "ci.yml"
        config = (yaml.safe_load(path.read_text()) or {}) if path.is_file() else {}
        if not isinstance(config, dict):
            raise ValueError(f"{path}: expected a mapping")
        if (folder / f"{folder.name}.ino").is_file() or config.get("multi_device"):
            yield folder.name, config


def platform_allowed(config, platform, chip):
    flag = config.get("platforms", {}).get(platform)
    return flag is not False and not (
        isinstance(flag, dict) and flag.get(chip) is False
    )


def requirements_met(config, sdkconfig, chip):
    def matches(pattern):
        # Match sketch_utils.sh, including POSIX ERE syntax.
        result = subprocess.run(
            ["grep", "-E", "-q", "--", "^" + pattern], input=sdkconfig, text=True
        )
        if result.returncode not in (0, 1):
            raise ValueError(f"Invalid requires pattern {pattern!r}")
        return result.returncode == 0

    required = [req.strip() for req in config.get("requires", []) if req.strip()]
    alternatives = [
        req.strip() for req in config.get("requires_any", []) if req.strip()
    ]
    return all(
        (chip == "esp32c5" and req == "CONFIG_ENABLE_MATTER_OVER_THREAD=y")
        or matches(req)
        for req in required
    ) and (not alternatives or any(matches(req) for req in alternatives))


# Hardware (chip, tag) runner pairs that do not exist in the lab.
# CI tests (`test_missing_hw_runner_pairs_are_not_used`) evaluate `requires`
# first and fail if any eligible test's ci.yml enables one of these pairs
# without disabling `platforms.hardware.<chip>: false` or `targets.<chip>: false`.
# Runtime scheduling and reconciliation also evaluate `requires` first and then
# exclude these pairs as a safeguard; `gen_hw_jobs.py` warns if one comes online.
MISSING_HW_RUNNER_PAIRS = {
    ("esp32h2", "wifi_router"),
    ("esp32p4", "two_duts"),
    ("esp32p4", "wifi_router"),
    ("esp32s31", "wifi_router"),
    ("esp32c3", "psram"),
    ("esp32c6", "psram"),
    ("esp32h2", "psram"),
    ("esp32s3", "psram"),
    ("esp32", "octal_psram"),
    ("esp32c3", "octal_psram"),
    ("esp32c5", "octal_psram"),
    ("esp32c6", "octal_psram"),
    ("esp32h2", "octal_psram"),
    ("esp32p4", "octal_psram"),
    ("esp32s2", "octal_psram"),
    ("esp32s31", "octal_psram"),
    ("esp32c3", "eth_ip101"),
    ("esp32c5", "eth_ip101"),
    ("esp32c6", "eth_ip101"),
    ("esp32h2", "eth_ip101"),
    ("esp32s2", "eth_ip101"),
    ("esp32s3", "eth_ip101"),
    ("esp32s31", "eth_ip101"),
    ("esp32", "eth_yt8531"),
    ("esp32c3", "eth_yt8531"),
    ("esp32c5", "eth_yt8531"),
    ("esp32c6", "eth_yt8531"),
    ("esp32h2", "eth_yt8531"),
    ("esp32p4", "eth_yt8531"),
    ("esp32s2", "eth_yt8531"),
    ("esp32s3", "eth_yt8531"),
}


def runner_tags(config, chip):
    tags = {chip, *config.get("tags", []), *config.get("soc_tags", {}).get(chip, [])}
    return sorted(tags if len(tags) > 1 else tags | {"generic"})


def missing_hw_runner(config, chip):
    tags = set(runner_tags(config, chip))
    return any(
        pair_chip == chip and pair_tag in tags
        for pair_chip, pair_tag in MISSING_HW_RUNNER_PAIRS
    )


def fqbn_options(config, chip):
    options = config.get("fqbn", {}).get(chip)
    return sorted(options) if isinstance(options, list) and options else [options or ""]


def build_paths(sketch, config, index, count):
    """Return one build dir per DUT for the given FQBN index."""
    devices = config.get("multi_device") or {}
    suffix = "build.tmp" if count == 1 else f"build{index}.tmp"
    if not devices:
        return {sketch: Path(sketch, suffix)}
    return {
        part["sketch"] if isinstance(part, dict) else part: Path(
            sketch, part["sketch"] if isinstance(part, dict) else part, suffix
        )
        for part in devices.values()
    }


def build_sdkconfigs(directory, sketch, config, index, count):
    """Return the sdkconfig text of every DUT built for one FQBN ([] if unbuilt).

    An FQBN can add or remove Kconfig options (PSRAM, USB mode, OTA slot
    layout), so a build's real configuration can differ from the SDK's
    per-target default in `sdkconfig.base`. Callers judge `requires` against
    these instead of the default whenever the build exists.
    """
    texts = []
    for _device, path in build_paths(sketch, config, index, count).items():
        sdk = directory / path / "sdkconfig"
        if not sdk.is_file():
            return []
        texts.append(sdk.read_text())
    return texts


def config_built(directory, sketch, config, index, count, chip, binaries=False):
    for device, path in build_paths(sketch, config, index, count).items():
        build = directory / path
        sdk = build / "sdkconfig"
        if (
            not sdk.is_file()
            or f'CONFIG_IDF_TARGET="{chip}"' not in sdk.read_text().splitlines()
        ):
            return False
        if binaries and not (build / f"{device}.ino.merged.bin").is_file():
            return False
    return True
