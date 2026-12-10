#!/usr/bin/env python3
"""Reconcile current test definitions, build metadata, and runtime attempts."""

import argparse
import hashlib
import json
import logging
import os
from collections import defaultdict
from datetime import datetime, timedelta, timezone
from pathlib import Path
from xml.etree import ElementTree as ET

from runtime_test_config import (
    build_sdkconfigs,
    config_built,
    discover_tests,
    fqbn_options,
    missing_hw_runner,
    platform_allowed,
    requirements_met,
    runner_tags,
)


def load_json(path, default=None):
    try:
        return json.loads(path.read_text())
    except (OSError, ValueError):
        return default


def required_runs(tests, builds, matrix, firmware_sha):
    definitions = {}
    for platform, key in (("hardware", "hw"), ("wokwi", "wokwi"), ("qemu", "qemu")):
        # Production configurations must still be reported when a required service
        # is misconfigured or a job fails before reaching the runtime script.
        if not (
            matrix.get(f"{key}_tests_enabled")
            or (
                matrix.get("event") in {"schedule", "workflow_dispatch"}
                and key != "qemu"
            )
        ):
            continue
        for test_type in matrix[f"{key}_types"]:
            if test_type not in definitions:
                definitions[test_type] = list(discover_tests(tests, test_type))
            for chip in matrix[f"{key}_targets"]:
                wokwi_sketches = matrix.get("wokwi_sketches", {}).get(chip)
                build = builds / f"test-build-info-{chip}-{test_type}"
                base = build / "sdkconfig.base"
                sha = build / "firmware-sha"
                sdkconfig = (
                    base.read_text()
                    if base.is_file()
                    and sha.is_file()
                    and sha.read_text().strip() == firmware_sha
                    else ""
                )
                for sketch, config in definitions[test_type]:
                    if (
                        platform == "wokwi"
                        and wokwi_sketches is not None
                        and sketch not in wokwi_sketches
                    ):
                        continue
                    if (
                        config.get("targets", {}).get(chip) is False
                        or not platform_allowed(config, platform, chip)
                    ):
                        continue
                    if config.get("multi_device") and platform != "hardware":
                        continue
                    options = fqbn_options(config, chip)
                    base_ok = not sdkconfig or requirements_met(config, sdkconfig, chip)
                    fqbn_texts = [
                        build_sdkconfigs(build, sketch, config, index, len(options))
                        if sdkconfig
                        else []
                        for index in range(len(options))
                    ]
                    any_built = any(fqbn_texts)
                    for index, option in enumerate(options):
                        # Judge each FQBN on the configuration it actually built.
                        # sdkconfig.base only describes the SDK default, so an
                        # FQBN that turns a required option on (PSRAM, USB mode,
                        # an OTA layout) would be dropped by a base-only check,
                        # while one that turns it off would be wrongly kept.
                        # When the whole sketch is skipped at base (no FQBN built),
                        # report it as an explicit skip; if at least one FQBN
                        # built, a missing/mismatched FQBN must fail as missing
                        # rather than falling back to sdkconfig.base.
                        texts = fqbn_texts[index]
                        built = bool(sdkconfig) and config_built(
                            build, sketch, config, index, len(options), chip
                        )
                        if built and texts:
                            unmet = not all(
                                requirements_met(config, text, chip) for text in texts
                            )
                        elif not texts and not any_built:
                            unmet = not base_ok
                        else:
                            unmet = False
                        if (
                            platform == "hardware"
                            and not unmet
                            and missing_hw_runner(config, chip)
                        ):
                            continue
                        tags = (
                            runner_tags(config, chip) if platform == "hardware" else []
                        )
                        identity = [
                            platform,
                            test_type,
                            chip,
                            sketch,
                            option,
                            index,
                            tags,
                            config,
                        ]
                        yield {
                            "key": hashlib.sha256(
                                json.dumps(identity, sort_keys=True).encode()
                            ).hexdigest(),
                            "platform": platform,
                            "type": test_type,
                            "chip": chip,
                            "sketch": sketch,
                            "index": index,
                            "tags": tags,
                            "xml": f"{sketch}{index if len(options) > 1 else ''}.xml",
                            "built": built,
                            "ineligible": unmet,
                        }


def junit_counts(path):
    counts = dict(cases=0, failed=0, errors=0, skipped=0)
    if not path.is_file():
        return None
    try:
        tree = ET.parse(path)
        if tree.getroot().tag not in {"testsuite", "testsuites"}:
            raise ValueError("Unknown JUnit root")
        for case in tree.iter("testcase"):
            counts["cases"] += 1
            for tag, name in (
                ("failure", "failed"),
                ("error", "errors"),
                ("skipped", "skipped"),
            ):
                counts[name] += int(case.find(tag) is not None)
    except (ValueError, OSError, ET.ParseError):
        counts["errors"] += 1
    return counts


def report_attempt(path, artifacts, exit_code, first):
    counts = junit_counts(path)
    if counts is None and exit_code is None:
        return None
    counts = counts or dict(cases=0, failed=0, errors=1, skipped=0)
    return {
        "path": path.relative_to(artifacts).as_posix(),
        "exit_code": exit_code,
        "first": first,
        **counts,
    }


def attempt_failed(attempt):
    return bool(attempt["failed"] or attempt["errors"] or attempt["exit_code"] != 0)


def fresh_date(entry, now):
    try:
        timestamp = datetime.fromisoformat(entry["timestamp"])
        if timedelta(0) <= now - timestamp < timedelta(days=7):
            return timestamp.date().isoformat()
    except (KeyError, ValueError, TypeError):
        if entry is not None:
            logging.warning("Ignoring invalid timestamp in cached runtime coverage")
    return None


def performance_reports(directory):
    results = []
    for path in sorted(directory.glob("result_*.json")):
        data = load_json(path, {})
        if not isinstance(data, dict):
            continue
        metrics = data.get("metrics")
        if (
            type(data.get("runs")) is not int
            or data["runs"] <= 0
            or not isinstance(metrics, list)
            or not metrics
            or not all(
                isinstance(m, dict)
                and isinstance(m.get("name"), str)
                and type(m.get("value")) in (int, float)
                for m in metrics
            )
        ):
            continue
        results.append(
            {
                "runs": data["runs"],
                "settings": data.get("settings", ""),
                "metrics": metrics,
            }
        )
    return results


def write_status_xml(out, run, skipped=False):
    label = "_".join(
        str(run[key]) for key in ("type", "platform", "chip", "sketch", "index")
    )
    kind = "skipped" if skipped else "error"
    suite = ET.Element(
        "testsuite",
        name=f"coverage_{label}",
        tests="1",
        errors=str(int(not skipped)),
        skipped=str(int(skipped)),
    )
    case = ET.SubElement(
        suite, "testcase", classname=f"coverage.{label}", name="required-configuration"
    )
    ET.SubElement(case, kind, message=run["message"])
    ET.ElementTree(suite).write(
        out / f"{label}.xml", encoding="utf-8", xml_declaration=True
    )


def reconcile(tests, builds, artifacts, matrix, previous, now):
    result = {"runs": [], "errors": [], "last_passes": {}, "wokwi_runtime": {}}
    old_passes = previous.get("last_passes", {}) if isinstance(previous, dict) else {}
    if not isinstance(old_passes, dict):
        old_passes = {}
    if matrix.get("conclusion") != "success":
        result["errors"].append(
            f"Build workflow: {matrix.get('conclusion', 'unknown')}"
        )
    hw = artifacts / "test-results-hw"
    collection = load_json(hw / "runtime-hw-results.json", {})
    if matrix.get("hw_tests_enabled") or matrix.get("event") in {
        "schedule",
        "workflow_dispatch",
    }:
        if not collection or not collection.get("plan"):
            result["errors"].append("No hardware collection manifest")
        result["errors"].extend(collection.get("errors", []))
    groups = {}
    for group in collection.get("plan", {}).get("groups", []):
        for test in group["tests"]:
            groups[
                (group["chip"], group["type"], Path(test).name, tuple(group["tags"]))
            ] = group
    attempts = defaultdict(list)
    for attempt in collection.get("attempts", []):
        attempts[attempt["job"]].append(attempt)
        if attempt["status"] != "success":
            result["errors"].append(
                f'Hardware job {attempt["job"]} #{attempt["id"]}: {attempt["status"]}'
            )
    qemu = artifacts / "parent-artifacts" / "results" / "qemu"
    result_time = matrix.get("run_started_at") or now.isoformat()
    performance = defaultdict(list)
    for run in required_runs(tests, builds, matrix, matrix["firmware_sha"]):
        plat, chip, typ, sketch, filename = (
            run[k] for k in ("platform", "chip", "type", "sketch", "xml")
        )
        base = Path(typ, sketch, chip)
        group = (
            groups.get((chip, typ, sketch, tuple(run["tags"])))
            if plat == "hardware"
            else None
        )
        if plat == "hardware":
            job_attempts = (
                sorted(attempts[group["job"]], key=lambda item: item["id"])
                if group
                else []
            )
            paths = [
                hw / "hw-attempts" / str(a["id"]) / "tests" / base / filename
                for a in job_attempts
            ]
        elif plat == "wokwi":
            wokwi = artifacts / f"test-results-wokwi-{chip}-{typ}"
            runtime_key = f"{chip}-{typ}"
            if runtime_key not in result["wokwi_runtime"]:
                result["wokwi_runtime"][runtime_key] = load_json(
                    wokwi / "wokwi-runtime.json"
                )
            # The root also contains wokwi-runtime.json, so upload-artifact
            # preserves the leading tests directory.
            paths = [wokwi / "tests" / base / filename]
        else:
            paths = [qemu / base / filename]

        status, message = "error", "Expected runtime result missing"
        previous_pass = old_passes.get(run["key"])
        run["attempts"] = []
        run["counts"] = dict(cases=0, failed=0, errors=0, skipped=0)
        first = None
        for idx, path in enumerate(paths):
            codes = load_json(path.with_name(f"result_{path.stem}.attempts.json"), {})
            for attempt_path, key in (
                (path, "first_exit"),
                (path.with_suffix(".retry.xml"), "retry_exit"),
            ):
                initial = idx == 0 and key == "first_exit"
                attempt = report_attempt(
                    attempt_path, artifacts, codes.get(key), initial
                )
                if attempt:
                    run["attempts"].append(attempt)
                    if initial:
                        first = attempt
                        run["counts"] = {key: first[key] for key in run["counts"]}

        if run.get("ineligible"):
            # The configuration does not meet the sketch's `requires`: the
            # runner skips it, so any attempt recorded against it is stale.
            # Report it as an explicit skip so it stays visible in the table.
            status, message = (
                "ineligible",
                "Requirements not met for this configuration",
            )
        elif not run["built"]:
            message = "Build artifact missing or mismatched"
        elif run["attempts"]:
            counts = run["counts"]
            if any(attempt_failed(a) for a in run["attempts"]):
                status, message = "failed", "A test attempt failed"
                if first and attempt_failed(first):
                    if any(
                        a["cases"] > a["skipped"] and not attempt_failed(a)
                        for a in run["attempts"]
                        if not a["first"]
                    ):
                        message = "Passed only on retry; first attempt failed"
            elif counts["cases"] > counts["skipped"]:
                status, message = "passed", ""
            else:
                message = "Missing first attempt or no test cases ran"
        elif (
            group
            and group["state"] == "no_runner"
            and not collection.get("errors")
            and not job_attempts
        ):
            date = fresh_date(previous_pass, now)
            if date:
                status, message = (
                    "maintenance",
                    f"Runner unavailable — last passed on {date}",
                )
            else:
                message = "Runner unavailable — no passing result within seven days"
        run.update(status=status, message=message)
        result["runs"].append(run)
        if status == "passed":
            result["last_passes"][run["key"]] = {
                "timestamp": result_time,
                "sha": matrix["firmware_sha"],
            }
        elif status not in {"failed", "ineligible"} and previous_pass:
            # Keep the last pass only for outcomes that did not run the tests
            # (missing artifact, unavailable runner). A real failure clears it,
            # so a later no_runner cannot fall back to the grace window and be
            # reported as maintenance instead of failed. An ineligible
            # configuration did not run either, but its cached pass is not
            # evidence for a configuration that is now skipped.
            result["last_passes"][run["key"]] = previous_pass
        if typ == "performance" and status == "passed":
            performance[paths[0].parent].append(run)
    for directory, runs in performance.items():
        metrics = performance_reports(directory)
        if len(metrics) < len(runs):
            for run in runs:
                run.update(status="error", message="Missing performance metrics")
                result["last_passes"].pop(run["key"], None)
                if run["key"] in old_passes:
                    result["last_passes"][run["key"]] = old_passes[run["key"]]
        else:
            runs[0]["metrics"] = metrics
    if not result["runs"]:
        result["errors"].append("No required runtime configurations")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_artifacts_dir", type=Path)
    parser.add_argument("test_results_dir", type=Path)
    parser.add_argument("output_junit_dir", type=Path)
    parser.add_argument("--tests", type=Path, required=True)
    parser.add_argument("--workflow", type=Path, required=True)
    parser.add_argument("--previous-results", type=Path)
    parser.add_argument("--upstream-conclusion", default="success")
    args = parser.parse_args()
    matrix = json.loads(args.workflow.read_text())
    now = datetime.now(timezone.utc)
    previous = load_json(args.previous_results, {}) if args.previous_results else {}
    result = reconcile(
        args.tests,
        args.build_artifacts_dir,
        args.test_results_dir,
        matrix,
        previous or {},
        now,
    )
    if args.upstream_conclusion != "success":
        result["errors"].append(
            f"Hardware and Wokwi workflow: {args.upstream_conclusion}"
        )
    for error in result["errors"]:
        print(f"ERROR: {error}")
    args.output_junit_dir.mkdir(parents=True, exist_ok=True)
    for run in result["runs"]:
        if run["status"] != "passed":
            write_status_xml(
                args.output_junit_dir,
                run,
                skipped=run["status"] in {"maintenance", "ineligible"},
            )
    for index, error in enumerate(result["errors"]):
        write_status_xml(
            args.output_junit_dir,
            dict(
                type="pipeline",
                platform="ci",
                chip="all",
                sketch="infrastructure",
                index=index,
                message=error,
            ),
        )
    result["failed"] = bool(result["errors"]) or any(
        run["status"] in {"error", "failed"} for run in result["runs"]
    )
    result["degraded"] = any(run["status"] == "maintenance" for run in result["runs"])
    result["firmware_sha"] = matrix["firmware_sha"]
    result["harness_sha"] = matrix["harness_sha"]
    if os.environ.get("GITHUB_OUTPUT"):
        with open(os.environ["GITHUB_OUTPUT"], "a") as out:
            out.write(
                f"failed={str(result['failed']).lower()}\ndegraded={str(result['degraded']).lower()}\n"
            )
    (args.output_junit_dir / "runtime-coverage.json").write_text(
        json.dumps(result, indent=2) + "\n"
    )


if __name__ == "__main__":
    main()
