#!/usr/bin/env python3
"""Resolve the source of a runtime test hand-off without trusting build artifacts."""

import json
import os
import re
import subprocess
from pathlib import Path
from urllib.parse import quote, urlencode

REPOSITORY = "espressif/arduino-esp32"
WORKFLOW = ".github/workflows/tests.yml"
BUILD_CONCLUSIONS = {
    "success",
    "failure",
    "timed_out",
    "skipped",
    "cancelled",
    "neutral",
    "action_required",
    "stale",
    "startup_failure",
}


class MetadataError(ValueError):
    pass


def sha(value: str) -> str:
    if not isinstance(value, str) or not re.fullmatch(r"[a-f0-9]{40}", value):
        raise MetadataError("Expected a full commit SHA")
    return value


def branch(value: str) -> str:
    if not isinstance(value, str) or not value or value.startswith("-"):
        raise MetadataError("Missing or invalid branch name")
    if subprocess.run(["git", "check-ref-format", f"refs/heads/{value}"], check=False).returncode:
        raise MetadataError("Invalid branch name")
    return value


def positive_int(value: int) -> int:
    if type(value) is not int or value <= 0:
        raise MetadataError("Expected a positive numeric GitHub ID")
    return value


def api(endpoint: str, *, paginate: bool = False) -> dict | list:
    args = ["gh", "api", endpoint]
    if paginate:
        args += ["--paginate", "--slurp"]
    # Keep gh's diagnostic on stderr and fail on any page's API error.
    return json.loads(subprocess.check_output(args))


def verify_harness_on_branch(harness_sha: str, ref: str, get=api) -> None:
    comparison = get(f"repos/{REPOSITORY}/compare/{harness_sha}...{quote(ref, safe='')}")
    if (
        comparison["status"] not in {"identical", "ahead"}
        or comparison["merge_base_commit"]["sha"] != harness_sha
    ):
        raise MetadataError("Harness SHA is not on the verified repository branch")


def build_conclusion(run_id: int, fallback: str, get=api) -> str:
    """Resolve the build-matrix conclusion without conflating cache/QEMU jobs."""
    pages = get(f"repos/{REPOSITORY}/actions/runs/{run_id}/jobs?per_page=100", paginate=True)
    if not isinstance(pages, list) or not all(
        isinstance(page, dict) and isinstance(page.get("jobs"), list) for page in pages
    ):
        raise MetadataError("Unexpected response from the workflow jobs API")
    jobs = [job for page in pages for job in page["jobs"]]
    build_jobs = [
        job
        for job in jobs
        if re.fullmatch(r"Build \(.+\) / Build .+ tests for .+", job.get("name", ""))
    ]
    if not build_jobs:
        gen_matrix = next((job for job in jobs if job.get("name") == "Generate matrix"), None)
        if gen_matrix and gen_matrix.get("conclusion") not in {None, "success"}:
            return gen_matrix["conclusion"]
        return fallback
    conclusions = [
        (job.get("conclusion") or "failure") if job.get("status") == "completed" else "failure"
        for job in build_jobs
    ]
    if all(conclusion == "success" for conclusion in conclusions):
        return "success"
    for bad in (
        "failure",
        "timed_out",
        "startup_failure",
        "action_required",
        "cancelled",
        "stale",
        "neutral",
        "skipped",
    ):
        if bad in conclusions:
            return bad
    return fallback


def resolve_pr(run: dict, repository_id: int, get=api) -> tuple[dict, str, str]:
    """Return the verified PR, its trusted base SHA, and any reason to skip."""
    head_branch = branch(run["head_branch"])
    head_repository = run["head_repository"]
    head_id = positive_int(head_repository["id"])
    head_repo_name = head_repository["full_name"]
    if not re.fullmatch(r"[A-Za-z0-9-]+/[A-Za-z0-9_.-]+", head_repo_name):
        raise MetadataError("Invalid head repository name in workflow run")
    firmware_sha = sha(run["head_sha"])

    def matches(pr: dict) -> bool:
        return (
            pr["base"]["repo"]["id"] == repository_id
            and (pr["head"]["repo"] or {}).get("id") == head_id
            and pr["head"]["ref"] == head_branch
        )

    # The association can be empty for fork/closed PRs or contain PRs targeting
    # other repositories. Match the repository IDs, branch, and triggering SHA.
    linked = [pr for pr in run["pull_requests"] if matches(pr) and pr["head"]["sha"] == firmware_sha]
    if len(linked) > 1:
        raise MetadataError("Ambiguous PR association in workflow run")
    snapshot = linked[0] if linked else None
    if snapshot:
        number = positive_int(snapshot["number"])
    else:
        owner = head_repo_name.split("/", 1)[0]
        query = urlencode({"state": "all", "head": f"{owner}:{head_branch}", "per_page": 100})
        pages = get(f"repos/{REPOSITORY}/pulls?{query}", paginate=True)
        if not isinstance(pages, list) or not all(isinstance(page, list) for page in pages):
            raise MetadataError("Unexpected response from the pull request list API")
        candidates = [pr for page in pages for pr in page if matches(pr)]
        exact = [pr for pr in candidates if pr["head"]["sha"] == firmware_sha]
        candidates = exact or candidates
        if len(candidates) != 1:
            raise MetadataError("No unique PR found for the workflow run's head repository and branch")
        number = positive_int(candidates[0]["number"])

    pr = get(f"repos/{REPOSITORY}/pulls/{number}")
    if pr["number"] != number or pr["base"]["repo"]["id"] != repository_id:
        raise MetadataError("Resolved PR does not target the expected repository")
    if pr["state"] not in {"open", "closed"}:
        raise MetadataError("Unknown PR state")
    if pr["state"] == "closed":
        return pr, "", "pr_closed"
    if not matches(pr) or sha(pr["head"]["sha"]) != firmware_sha:
        return pr, "", "pr_head_changed"
    if snapshot and snapshot["base"]["ref"] != pr["base"]["ref"]:
        return pr, "", "pr_base_changed"
    # Use the API's historical association when present. For a fork, the
    # details API may be the first authoritative source of its base SHA.
    return pr, sha((snapshot or pr)["base"]["sha"]), ""


def resolve(event: dict, env: dict, get=api) -> tuple[dict, dict]:
    repository = event["repository"]
    if env["GITHUB_REPOSITORY"] != REPOSITORY or repository["full_name"] != REPOSITORY:
        raise MetadataError(f"Runtime hand-offs are restricted to {REPOSITORY}")
    repository_id = positive_int(repository["id"])
    preview = env["GITHUB_EVENT_NAME"] == "workflow_dispatch"
    pr = None
    skip_reason = ""

    if preview:
        github_ref = env["GITHUB_REF"]
        if not github_ref.startswith("refs/heads/"):
            raise MetadataError("A preview must target a branch in the canonical repository")
        ref = branch(github_ref.removeprefix("refs/heads/"))
        firmware_sha = harness_sha = sha(env["GITHUB_SHA"])
        if sha(event["inputs"]["expected_sha"]) != firmware_sha:
            raise MetadataError("Dispatch SHA does not match the reviewed SHA")
        run_id = int(env["GITHUB_RUN_ID"])
        conclusion = env["BUILD_RESULT"]
        original_event = "workflow_dispatch"
    elif env["GITHUB_EVENT_NAME"] == "workflow_run":
        run = event["workflow_run"]
        if run["repository"]["id"] != repository_id or run["path"] != WORKFLOW or run["status"] != "completed":
            raise MetadataError("Not a completed run of the canonical Runtime Tests workflow")
        run_id = positive_int(run["id"])
        original_event = run["event"]
        firmware_sha = sha(run["head_sha"])
        conclusion = run["conclusion"]
        if original_event == "pull_request":
            pr, harness_sha, skip_reason = resolve_pr(run, repository_id, get=get)
            ref = str(positive_int(pr["number"]))
        elif original_event in {"schedule", "workflow_dispatch"} and run["head_repository"]["id"] == repository_id:
            ref = branch(run["head_branch"])
            if original_event == "workflow_dispatch":
                preview = True
                # GitHub also emits workflow_run for a preview's outer workflow.
                # Leave explicit skip metadata for its downstream reporting run.
                harness_sha = ""
                skip_reason = "preview_runs_in_caller"
            else:
                harness_sha = firmware_sha
                if ref != repository["default_branch"]:
                    raise MetadataError("Scheduled firmware must come from the default branch")
        else:
            raise MetadataError("Unsupported triggering run")
    else:
        raise MetadataError("Unsupported runtime workflow event")

    gitlab_ref = "" if skip_reason else branch(pr["base"]["ref"]) if pr else ref
    if not preview and not skip_reason:
        verify_harness_on_branch(harness_sha, gitlab_ref, get=get)
        conclusion = build_conclusion(run_id, conclusion, get=get)
    if conclusion not in BUILD_CONCLUSIONS:
        raise MetadataError("Invalid build conclusion")
    labels = {label["name"] for label in pr["labels"]} if pr and not skip_reason else set()
    action = "closed" if skip_reason == "pr_closed" else ""
    metadata = {
        "event": original_event,
        "action": action,
        "ref": ref,
        "sha": firmware_sha,
        "firmware_sha": firmware_sha,
        "harness_sha": harness_sha,
        "status_sha": "" if skip_reason else firmware_sha,
        "gitlab_ref": gitlab_ref,
        "run_id": str(positive_int(run_id)),
        "conclusion": conclusion,
        "preview": preview,
        "skip": bool(skip_reason),
        "skip_reason": skip_reason,
        "publish_results": original_event == "schedule",
        "performance_enabled": "perf_test" in labels,
        "hw_tests_enabled": not skip_reason and (not pr or "hil_test" in labels),
        "wokwi_tests_enabled": not skip_reason,
    }

    # The check publisher can use PR context without reading a fork's artifact.
    publisher_event = {"action": action, "repository": repository}
    if pr:
        publisher_event.update(
            number=pr["number"], pull_request={key: pr[key] for key in ("number", "state", "base", "head")}
        )
    return metadata, publisher_event


def write_outputs(outputs: dict) -> None:
    with Path(os.environ["GITHUB_OUTPUT"]).open("a", encoding="utf-8") as file:
        for key, value in outputs.items():
            if not isinstance(value, str):
                value = json.dumps(value, separators=(",", ":"))
            if "\n" in value or "\r" in value:
                raise MetadataError(f"Invalid multiline output: {key}")
            print(f"{key}={value}", file=file)


def write_metadata() -> None:
    event = json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_text(encoding="utf-8"))
    metadata, publisher_event = resolve(event, os.environ)
    if metadata["skip_reason"]:
        print(f"Skipping runtime hand-off ({metadata['ref']}): {metadata['skip_reason']}")

    artifacts = Path("artifacts")
    (artifacts / "event_file").mkdir(parents=True, exist_ok=True)
    (artifacts / "event_file/event.json").write_text(json.dumps(publisher_event) + "\n", encoding="utf-8")
    (artifacts / "workflow_info.json").write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
    write_outputs(metadata)


if __name__ == "__main__":
    try:
        write_metadata()
    except (ValueError, KeyError, TypeError, subprocess.SubprocessError) as error:
        raise SystemExit(f"Cannot resolve runtime test provenance: {error}") from None
