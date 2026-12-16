# SPDX-License-Identifier: Apache-2.0
import subprocess
import sys
from pathlib import Path

import pytest


TOOLS = Path(__file__).resolve().parents[3] / "tools"
HOSTED = "-lespressif__esp_hosted"
WRAPPED = f"-Wl,--whole-archive {HOSTED} -Wl,--no-whole-archive"
OTHER_GROUP = "-Wl,--whole-archive -lother -Wl,--no-whole-archive"
LAZY = f"{HOSTED} -Wl,--wrap=esp_wifi_remote_init"


@pytest.mark.parametrize(
    "target,hosted_flags,has_matter,expected_hosted",
    [
        ("esp32p4", WRAPPED, False, LAZY),
        ("esp32p4_es", WRAPPED.replace(" ", "\t"), False, LAZY),
        ("esp32p4", HOSTED, False, HOSTED),
        ("esp32p4", WRAPPED.replace(HOSTED, f"{HOSTED} -lneighbor"), False, WRAPPED.replace(HOSTED, f"{HOSTED} -lneighbor")),
        ("esp32c5", WRAPPED, True, WRAPPED),
        ("esp32c5", HOSTED, False, HOSTED),
    ],
)
def test_link_flags(tmp_path, target, hosted_flags, has_matter, expected_hosted):
    root = tmp_path / "build owner's files"
    sdk = root / target
    flags = sdk / "flags"
    flags.mkdir(parents=True)
    original = f"{OTHER_GROUP} {hosted_flags} -lbt {HOSTED} "
    (flags / "ld_libs").write_text(original)

    build = root / "build"
    build.mkdir()
    if has_matter:
        (build / "libraries" / "Matter").mkdir(parents=True)
        (sdk / "lib").mkdir()
        (sdk / "lib" / "libbt.matter.a").touch()

    if sys.platform == "win32":
        command = ["cmd", "/d", "/c", "call", str(TOOLS / "configure_link_libs.cmd")]
    else:
        command = ["bash", str(TOOLS / "configure_link_libs.sh")]
    subprocess.run([*command, str(build), str(sdk)], check=True)

    bt = "-lbt.matter" if has_matter else "-lbt"
    assert (build / "link_libs.txt").read_text().split() == f"{OTHER_GROUP} {expected_hosted} {bt} {HOSTED}".split()
    assert (flags / "ld_libs").read_text() == original
