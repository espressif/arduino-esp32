#!/usr/bin/env python3
"""Render the dashboard from the same coverage decisions as the runtime check."""

import argparse
import json
import os
from collections import defaultdict
from datetime import datetime, timezone
from pathlib import Path


SYMBOL = {
    "passed": ":white_check_mark:",
    "failed": ":x:",
    "error": ":fire:",
    "maintenance": ":warning:",
    "ineligible": ":fast_forward:",
}


def display_chip(chip):
    return (
        chip.upper() if chip == "esp32" else chip.upper().replace("ESP32", "ESP32-", 1)
    )


def aggregate_performance(reports):
    """Keep distinct settings separate; reports contain averages over their samples."""
    data = defaultdict(list)
    for report in reports:
        data[report["settings"]].append(report)
    for settings, samples in sorted(data.items()):
        by_metric = defaultdict(list)
        for sample in samples:
            for metric in sample["metrics"]:
                by_metric[metric["name"], metric.get("unit", "")].append(
                    (sample["runs"], metric["value"])
                )
        metrics = []
        for (name, unit), values in sorted(by_metric.items()):
            avg = sum(size * value for size, value in values) / sum(
                size for size, _ in values
            )
            metrics.append((name, round(avg, 2), unit))
        yield settings, sum(sample["runs"] for sample in samples), metrics


def cell(runs):
    if not runs:
        return "—"
    # An ineligible configuration is deliberately not run, so it must not count
    # against the ratio. It only becomes the cell state when nothing ran at all.
    considered = [r for r in runs if r["status"] != "ineligible"]
    if not considered:
        messages = sorted({r["message"] for r in runs if r["message"]})
        detail = f" — {'; '.join(messages)}" if messages else ""
        return f"0/0 {SYMBOL['ineligible']}{detail}"
    passed = sum(r["status"] == "passed" for r in considered)
    state = next(
        state
        for state in ("error", "failed", "maintenance", "passed")
        if any(r["status"] == state for r in considered)
    )
    notes = sorted({r["message"] for r in considered if r["message"]})
    skipped = len(runs) - len(considered)
    if skipped:
        notes.append(f"{skipped} configuration(s) skipped: requirements not met")
    detail = f" — {'; '.join(notes)}" if notes else ""
    return f"{passed}/{len(considered)} {SYMBOL[state]}{detail}"


def render(coverage, info):
    lines = ["## Runtime Test Results", ""]
    if coverage["failed"]:
        lines += [":x: **Runtime tests failed.**", ""]
    elif coverage["degraded"]:
        lines += [
            ":warning: **Degraded coverage: runner maintenance.** Cached passes are not current passes.",
            "",
        ]
    else:
        required = [r for r in coverage["runs"] if r["status"] != "ineligible"]
        if required:
            lines += [
                ":white_check_mark: **All required runtime configurations passed.**",
                "",
            ]
    skipped = [run for run in coverage["runs"] if run["status"] == "ineligible"]
    if skipped:
        lines += [
            f":fast_forward: **{len(skipped)} configuration(s) skipped:** the built "
            "configuration does not meet the sketch's `requires`.",
            "",
        ]
    # Ineligible configurations are deliberately not run, so they are excluded
    # from the fresh count rather than counted as failures.
    required = [run for run in coverage["runs"] if run["status"] != "ineligible"]
    total = len(required)
    fresh = sum(run["status"] == "passed" for run in required)
    lines += [
        f"Fresh configurations: **{fresh}/{total}**. Each configuration may run multiple test cases.",
        "",
    ]
    for error in coverage["errors"]:
        lines.append(f"- {error}")
    lines += ["", "### Validation Tests"]
    groups = defaultdict(list)
    for run in coverage["runs"]:
        groups[(run["platform"], run["type"], run["sketch"], run["chip"])].append(run)

    for platform in sorted({key[0] for key in groups if key[1] == "validation"}):
        sketches = sorted(
            {key[2] for key in groups if key[:2] == (platform, "validation")}
        )
        chips = sorted(
            {key[3] for key in groups if key[:2] == (platform, "validation")}
        )
        lines += [
            "",
            f"#### {platform.capitalize()}",
            "",
            "Test|" + "|".join(map(display_chip, chips)),
            "---|" + "|".join([":-:"] * len(chips)),
        ]
        for sketch in sketches:
            lines.append(
                sketch
                + "|"
                + "|".join(
                    cell(groups.get((platform, "validation", sketch, chip)))
                    for chip in chips
                )
            )

    performance = [
        (key, runs) for key, runs in sorted(groups.items()) if key[1] == "performance"
    ]
    if performance:
        lines += ["", "### Performance Tests", ""]
        for (_, _, sketch, chip), runs in performance:
            lines.append(f"- **{sketch}** ({display_chip(chip)}) — {cell(runs)}")
            reports = (metric for run in runs for metric in run.get("metrics", []))
            for settings, samples, metrics in aggregate_performance(reports):
                prefix = f"{settings} — " if settings else ""
                lines.append(f"  - {prefix}{samples} samples")
                for name, avg, unit in metrics:
                    lines.append(f"    - {name}: {avg} {unit}".rstrip())

    repo = os.environ.get("GITHUB_REPOSITORY", "espressif/arduino-esp32")
    base = f"https://github.com/{repo}"
    firmware, harness = coverage["firmware_sha"], coverage["harness_sha"]
    lines += [
        "",
        f"Firmware: [`{firmware}`]({base}/commit/{firmware})  ",
        f"Harness: [`{harness}`]({base}/commit/{harness})",
    ]
    for label, run_id in (
        ("Build", info.get("run_id")),
        ("Hardware and Wokwi", os.environ.get("WOKWI_RUN_ID")),
        ("Results", os.environ.get("GITHUB_RUN_ID")),
    ):
        if run_id:
            lines.append(f"- [{label} run]({base}/actions/runs/{run_id})")
    lines += [
        "",
        f"Generated on {datetime.now(timezone.utc).isoformat(timespec='seconds')}",
    ]
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--coverage", type=Path, required=True)
    parser.add_argument("--workflow", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    coverage = json.loads(args.coverage.read_text())
    info = json.loads(args.workflow.read_text())
    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / "RUNTIME_TEST_RESULTS.md").write_text(render(coverage, info) + "\n")
    coverage["build_run_id"] = info["run_id"]
    coverage["commit_sha"] = coverage["firmware_sha"]
    coverage["tests_failed"] = coverage["failed"]
    (args.output / "test_results.json").write_text(
        json.dumps(coverage, indent=2) + "\n"
    )


if __name__ == "__main__":
    main()
