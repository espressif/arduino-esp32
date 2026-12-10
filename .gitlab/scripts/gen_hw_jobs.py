#!/usr/bin/env python3

import argparse
import copy
import json
import os
import sys
from collections import defaultdict
from pathlib import Path

import yaml

from gitlab_api import GitLabAPI, GitLabError

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / ".github/scripts"))
from runtime_test_config import (  # noqa: E402
    MISSING_HW_RUNNER_PAIRS,
    build_sdkconfigs,
    config_built,
    discover_tests,
    fqbn_options,
    missing_hw_runner,
    platform_allowed,
    requirements_met,
    runner_tags,
)

RUNNER_STATES = {"online", "offline", "stale", "never_contacted", "not_connected"}


def online_runner_tags(api, project, protected):
    def online(runner):
        if (
            runner.get("status") not in RUNNER_STATES
            or type(runner.get("paused")) is not bool
        ):
            raise GitLabError(
                f"Unknown status or pause state for runner #{runner.get('id')}"
            )
        return runner["status"] == "online" and not runner["paused"]

    tags = []
    for runner in api.pages(f"projects/{project}/runners"):
        if not online(runner):
            continue
        details = api.get(f"runners/{runner['id']}")
        if (
            not isinstance(details, dict)
            or not isinstance(details.get("tag_list"), list)
            or not all(isinstance(t, str) for t in details["tag_list"])
            or details.get("access_level") not in {"ref_protected", "not_protected"}
        ):
            raise GitLabError(f"Invalid details for runner #{runner['id']}")
        if online(details) and (
            details["access_level"] == "not_protected" or protected
        ):
            tags.append(set(details["tag_list"]))
    return tags


def discover_groups(chips, types, binaries, missing, dry_run):
    groups = defaultdict(list)
    for test_type in types:
        for sketch, config in discover_tests(ROOT / "tests", test_type):
            for chip in chips:
                if f"{chip}:{test_type}" in missing:
                    continue
                if (
                    config.get("targets", {}).get(chip) is False
                    or not platform_allowed(config, "hardware", chip)
                ):
                    continue
                if not dry_run:
                    pair = binaries / chip / test_type
                    base = pair / "sdkconfig.base"
                    if not base.is_file():
                        continue
                    count = len(fqbn_options(config, chip))
                    # Judge each FQBN on the configuration it actually built.
                    # sdkconfig.base is only the SDK default for the target, so
                    # a base-only check drops configurations whose FQBN enables
                    # a required option (PSRAM, USB mode, an OTA layout) and
                    # keeps ones that disable it. At least one FQBN must have
                    # been built and meet `requires`.
                    buildable = False
                    for idx in range(count):
                        texts = build_sdkconfigs(pair, sketch, config, idx, count)
                        if not texts or not all(
                            requirements_met(config, text, chip) for text in texts
                        ):
                            continue
                        if not config_built(pair, sketch, config, idx, count, chip):
                            continue
                        buildable = True
                        break
                    if not buildable:
                        continue
                if missing_hw_runner(config, chip):
                    continue
                tags = tuple(runner_tags(config, chip))
                groups[(chip, test_type, tags)].append(f"tests/{test_type}/{sketch}")
    return groups


def plan_jobs(
    groups,
    runners,
    template,
    lookup_failed=False,
    fetch_template=None,
    tools_template=None,
):
    has_fetch = fetch_template is not None or tools_template is not None
    jobs = {"stages": ["fetch", "test"] if has_fetch else ["test"]}
    plan = []
    fetch_jobs = {}
    hw_jobs = {}
    for (chip, test_type, tags), tests in sorted(groups.items()):
        tagset = set(tags)
        name = f"hw-{chip}-{test_type}-{'-'.join(t for t in tags if t != chip)}"
        if len(name) > 255 or any(group["job"] == name for group in plan):
            raise ValueError(f"Invalid or duplicate hardware job name: {name}")
        state = "runner_lookup_failed" if lookup_failed else "no_runner"
        if any(tagset <= runner for runner in runners):
            eco_tags = tagset | {"eco_default"}
            job = copy.deepcopy(template)
            job["tags"] = sorted(
                eco_tags if any(eco_tags <= runner for runner in runners) else tagset
            )
            job["variables"].update(
                TEST_CHIP=chip, TEST_TYPE=test_type, TEST_LIST="\n".join(sorted(tests))
            )
            needs = []
            if fetch_template is not None:
                fetch_name = f"fetch-{chip}-{test_type}"
                if fetch_name not in fetch_jobs:
                    fetch_job = copy.deepcopy(fetch_template)
                    fetch_job.setdefault("variables", {}).update(
                        TEST_CHIP=chip, TEST_TYPE=test_type
                    )
                    fetch_jobs[fetch_name] = fetch_job
                needs.append({"job": fetch_name, "artifacts": True})
                job["variables"]["FETCHED_BINARIES_DIR"] = (
                    f"hw-binaries/{chip}/{test_type}"
                )
            if tools_template is not None:
                if "fetch-tools" not in fetch_jobs:
                    fetch_jobs["fetch-tools"] = copy.deepcopy(tools_template)
                needs.append({"job": "fetch-tools", "artifacts": True})
                job["variables"]["FETCHED_TOOLS_DIR"] = "hw-tools"
            if needs:
                job["needs"] = needs
            hw_jobs[name] = job
            state = "scheduled"
        print(f"{name}: {state} ({len(tests)} tests)")
        plan.append(
            dict(
                chip=chip,
                type=test_type,
                job=name,
                tags=list(tags),
                tests=sorted(tests),
                state=state,
            )
        )
    if hw_jobs:
        jobs.update(fetch_jobs)
        jobs.update(hw_jobs)
    else:
        jobs = {
            "stages": ["test"],
            "no-op": {
                "stage": "test",
                "image": "python:3.12-bookworm",
                "tags": ["brno", "internet", "build_brno"],
                "script": ["echo No schedulable hardware jobs; see scheduling manifest"],
            },
        }
    return jobs, plan


def parse_items(value):
    if value.startswith("["):
        return json.loads(value)
    return [item.strip() for item in value.split(",") if item.strip()]


def main():
    parser = argparse.ArgumentParser(
        description="Generate the hardware child pipeline and scheduling manifest."
    )
    parser.add_argument("--chips", required=True, type=parse_items)
    parser.add_argument("--types", default="validation", type=parse_items)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--plan", default=Path("runtime-hw-plan.json"), type=Path)
    parser.add_argument(
        "--missing-binaries", action="append", default=[], metavar="CHIP:TYPE"
    )
    parser.add_argument("--binaries", type=Path)
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Show candidate groups without reading artifacts or the runner API",
    )
    args = parser.parse_args()
    missing = set(args.missing_binaries)
    if not args.dry_run:
        if not args.binaries:
            parser.error("--binaries is required unless using --dry-run")
        for chip in args.chips:
            for test_type in args.types:
                if not (args.binaries / chip / test_type / "sdkconfig.base").is_file():
                    missing.add(f"{chip}:{test_type}")
    groups = discover_groups(
        args.chips, args.types, args.binaries, missing, args.dry_run
    )
    manifest = {"missing_binaries": sorted(missing)}
    try:
        if args.dry_run:
            runners = [set(tags) for _, _, tags in groups]
        elif groups:
            runners = online_runner_tags(
                GitLabAPI(),
                os.environ["CI_PROJECT_ID"],
                os.environ.get("CI_COMMIT_REF_PROTECTED") == "true",
            )
            for chip, tag in sorted(MISSING_HW_RUNNER_PAIRS):
                if chip in args.chips and any({chip, tag} <= runner for runner in runners):
                    print(
                        f"NOTE: Runner pair ({chip}, {tag}) is now online; consider removing it from MISSING_HW_RUNNER_PAIRS",
                        file=sys.stderr,
                    )
        else:
            runners = []
    except (GitLabError, KeyError) as exc:
        manifest["error"] = f"Could not enumerate eligible GitLab runners: {exc}"
        print(f"ERROR: {manifest['error']}", file=sys.stderr)
        runners = []
    templates = yaml.safe_load(
        (ROOT / ".gitlab/workflows/hw_test_template.yml").read_text()
    )
    jobs, manifest["groups"] = plan_jobs(
        groups,
        runners,
        templates["hw-test-template"],
        lookup_failed="error" in manifest,
        fetch_template=templates["hw-fetch-template"],
        tools_template=templates["hw-fetch-tools-template"],
    )
    if args.dry_run:
        print(json.dumps(manifest, indent=2))
    else:
        args.plan.write_text(json.dumps(manifest, indent=2) + "\n")
        args.out.write_text(yaml.safe_dump(jobs, sort_keys=False, width=4096))


if __name__ == "__main__":
    main()
