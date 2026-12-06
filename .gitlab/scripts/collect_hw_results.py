import json
import os
import stat
import sys
import tempfile
import zipfile
from pathlib import Path, PurePosixPath
from shutil import copyfileobj

from gitlab_api import GitLabAPI, GitLabError


def extract_results(archive, target, test_type, tests):
    seen = set()
    with zipfile.ZipFile(archive) as zip_file:
        for info in zip_file.infolist():
            path = PurePosixPath(info.filename)
            if (
                info.is_dir()
                or len(path.parts) != 5
                or path.parts[:2] != ("tests", test_type)
                or path.parts[2] not in tests
                or path.parts[3] != target
                or not (
                    path.suffix == ".xml"
                    or (path.suffix == ".json" and path.name.startswith("result_"))
                )
            ):
                continue
            if (
                path in seen
                or ".." in path.parts
                or stat.S_ISLNK(info.external_attr >> 16)
            ):
                raise ValueError(f"Invalid result path {path}")
            seen.add(path)
            file = Path(*path.parts)
            yield zip_file, info, file


def collect(api, project, parent, plan, out, summary):
    groups = {
        group["job"]: group for group in plan["groups"] if group["state"] == "scheduled"
    }
    fetch_jobs = {
        f"fetch-{group['chip']}-{group['type']}" for group in groups.values()
    }
    if groups:
        fetch_jobs.add("fetch-tools")
    fetch_statuses = {}
    pipelines = f"projects/{project}/pipelines"
    children = set()
    try:
        for bridge in api.pages(f"{pipelines}/{parent}/bridges"):
            if bridge.get("name") != "trigger-hw-tests":
                continue
            downstream = bridge.get("downstream_pipeline")
            if downstream is None:
                continue
            child = downstream.get("id") if isinstance(downstream, dict) else None
            if type(child) is int and child > 0:
                children.add(child)
            else:
                summary["errors"].append("Invalid downstream pipeline ID")
    except GitLabError as exc:
        summary["errors"].append(str(exc))
    if not children:
        summary["errors"].append("No hardware child pipeline started")

    def collect_job(child, job):
        name, jid, status = job["name"], job["id"], job["status"]
        if type(jid) is not int or jid < 1:
            raise GitLabError(f"Invalid job ID for {name}")
        if name == "no-op" and not groups:
            return
        if name in fetch_jobs:
            fetch_statuses.setdefault(name, []).append((jid, status))
            return
        if name not in groups:
            summary["errors"].append(f"Unexpected hardware job {name} ({jid})")
            return
        group = groups[name]
        attempt = {
            "id": jid,
            "child": child,
            "job": name,
            "status": status,
            "collected": False,
        }
        summary["attempts"].append(attempt)
        artifact = job.get("artifacts_file")
        if not isinstance(artifact, dict) or not artifact.get("filename"):
            summary["errors"].append(f"Job {name} ({jid}, {status}) has no artifact")
            return
        try:
            with tempfile.TemporaryDirectory(dir=out) as tmp:
                temp = Path(tmp)
                archive = temp / "artifact.zip"
                api.get(f"projects/{project}/jobs/{jid}/artifacts", archive)
                files = temp / "files"
                have_xml = False
                for zip_file, info, relative in extract_results(
                    archive,
                    group["chip"],
                    group["type"],
                    {Path(test).name for test in group["tests"]},
                ):
                    file = files / relative
                    file.parent.mkdir(parents=True, exist_ok=True)
                    with zip_file.open(info) as source, file.open("wb") as dest:
                        copyfileobj(source, dest)
                    have_xml |= file.suffix == ".xml"
                if not have_xml:
                    raise ValueError(
                        "archive has no JUnit results for the assigned tests"
                    )
                files.rename(out / str(jid))
                attempt["collected"] = True
        except (OSError, ValueError, RuntimeError, zipfile.BadZipFile) as exc:
            summary["errors"].append(f"Job {name} ({jid}): {exc}")

    seen = set()
    out.mkdir(parents=True, exist_ok=True)
    for child in sorted(children):
        try:
            for job in api.pages(f"{pipelines}/{child}/jobs", include_retried="true"):
                if job.get("id") in seen:
                    continue
                seen.add(job.get("id"))
                try:
                    collect_job(child, job)
                except (KeyError, TypeError, GitLabError) as exc:
                    summary["errors"].append(f"Malformed job in child {child}: {exc}")
        except GitLabError as exc:
            summary["errors"].append(f"Child {child}: {exc}")
    for fetch_name, attempts in sorted(fetch_statuses.items()):
        if not any(status == "success" for _, status in attempts):
            details = ", ".join(f"#{jid}: {status}" for jid, status in attempts)
            summary["errors"].append(f"Fetch job {fetch_name} failed ({details})")
    missing_jobs = groups.keys() - {attempt["job"] for attempt in summary["attempts"]}
    summary["errors"].extend(
        f"No job found for {name}" for name in sorted(missing_jobs)
    )


def main():
    summary = {"attempts": [], "errors": []}
    try:
        plan = json.loads(Path("runtime-hw-plan.json").read_text())
        summary["plan"] = plan
        if plan["missing_binaries"] or plan.get("error"):
            summary["errors"].append(
                "Hardware generation incomplete; see runtime-hw-plan.json"
            )
    except (OSError, ValueError, KeyError) as exc:
        plan = {"groups": []}
        summary["errors"].append(f"Could not read hardware plan: {exc}")
    try:
        collect(
            GitLabAPI(),
            os.environ["CI_PROJECT_ID"],
            os.environ["CI_PIPELINE_ID"],
            plan,
            Path("hw-attempts"),
            summary,
        )
    except (KeyError, TypeError, OSError, GitLabError) as exc:
        summary["errors"].append(f"Could not collect hardware results: {exc}")
    Path("runtime-hw-results.json").write_text(json.dumps(summary, indent=2) + "\n")
    for error in summary["errors"]:
        print(f"ERROR: {error}", file=sys.stderr)
    return int(bool(summary["errors"]))


if __name__ == "__main__":
    sys.exit(main())
