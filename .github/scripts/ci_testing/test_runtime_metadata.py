import os
import subprocess
import sys
import unittest
from pathlib import Path
from unittest.mock import Mock

import yaml

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from runtime_metadata import REPOSITORY, WORKFLOW, MetadataError, resolve

FIRMWARE = "a" * 40
BASE = "b" * 40
NEW_HEAD = "c" * 40
REPO = {"id": 70127218, "full_name": REPOSITORY, "default_branch": "master"}
FORK = {"id": 200, "full_name": "contributor/arduino-esp32"}
HEAD_BRANCH = "fix/branch"
PR_QUERY = f"repos/{REPOSITORY}/pulls?state=all&head=contributor%3Afix%2Fbranch&per_page=100"
PR_DETAILS = f"repos/{REPOSITORY}/pulls/123"


def compare_ahead(base):
    return {"status": "ahead", "merge_base_commit": {"sha": base}}


def workflow_jobs(*jobs):
    return [{"jobs": list(jobs)}]


def build_job(chip="esp32c3", test_type="validation", conclusion="success", status="completed"):
    return {
        "name": f"Build ({chip}, {test_type}) / Build {test_type} tests for {chip}",
        "status": status,
        "conclusion": conclusion,
    }


def pr(*, state="open", head=FIRMWARE, base=BASE, base_ref="master", head_repo=FORK, base_repo=REPO):
    return {
        "state": state,
        "number": 123,
        "head": {"repo": head_repo, "ref": HEAD_BRANCH, "sha": head},
        "base": {"repo": base_repo, "ref": base_ref, "sha": base},
        "labels": [{"name": "hil_test"}, {"name": "perf_test"}],
    }


def workflow_run(event="pull_request", *, head_repository=FORK, linked=(), head_branch=HEAD_BRANCH):
    return {
        "repository": REPO,
        "workflow_run": {
            "id": 456,
            "repository": REPO,
            "head_repository": head_repository,
            "head_branch": head_branch,
            "head_sha": FIRMWARE,
            "pull_requests": linked,
            "status": "completed",
            "conclusion": "success",
            "event": event,
            "path": WORKFLOW,
        },
    }


class TestRuntimeMetadata(unittest.TestCase):
    def setUp(self):
        self.workflow_run_env = {
            "GITHUB_REPOSITORY": REPOSITORY,
            "GITHUB_EVENT_NAME": "workflow_run",
            "GITHUB_SHA": NEW_HEAD,
        }
        self.dispatch_env = {
            **self.workflow_run_env,
            "GITHUB_EVENT_NAME": "workflow_dispatch",
            "GITHUB_REF": "refs/heads/candidate",
            "GITHUB_SHA": FIRMWARE,
            "GITHUB_RUN_ID": "789",
            "BUILD_RESULT": "failure",
        }

    def test_schedule_pins_to_the_build_not_the_downstream_ref(self):
        api = Mock(side_effect=[compare_ahead(FIRMWARE), workflow_jobs(build_job())])
        info, _ = resolve(
            workflow_run("schedule", head_repository=REPO, head_branch="master"), self.workflow_run_env, api
        )
        self.assertEqual(info["firmware_sha"], FIRMWARE)
        self.assertEqual(info["harness_sha"], FIRMWARE)
        self.assertEqual(info["status_sha"], FIRMWARE)
        self.assertTrue(info["publish_results"])
        api.assert_any_call(f"repos/{REPOSITORY}/compare/{FIRMWARE}...master")
        api.assert_called_with(f"repos/{REPOSITORY}/actions/runs/456/jobs?per_page=100", paginate=True)

    def test_workflow_run_uses_build_jobs_conclusion_not_non_build_jobs(self):
        event = workflow_run("schedule", head_repository=REPO, head_branch="master")
        event["workflow_run"]["conclusion"] = "failure"
        jobs = workflow_jobs(
            {"name": "Generate matrix", "status": "completed", "conclusion": "success"},
            build_job("esp32c3", "validation", "success"),
            {"name": "Merge tests ccache", "status": "completed", "conclusion": "failure"},
        )
        info, _ = resolve(event, self.workflow_run_env, Mock(side_effect=[compare_ahead(FIRMWARE), jobs]))
        self.assertEqual(info["conclusion"], "success")

    def test_workflow_run_reports_failed_build_job_conclusion(self):
        event = workflow_run("schedule", head_repository=REPO, head_branch="master")
        event["workflow_run"]["conclusion"] = "failure"
        jobs = workflow_jobs(
            build_job("esp32c3", "validation", "success"),
            build_job("esp32s31", "validation", "failure"),
        )
        info, _ = resolve(event, self.workflow_run_env, Mock(side_effect=[compare_ahead(FIRMWARE), jobs]))
        self.assertEqual(info["conclusion"], "failure")

    def test_workflow_run_reports_matrix_generation_failure_when_no_build_jobs_exist(self):
        event = workflow_run("schedule", head_repository=REPO, head_branch="master")
        event["workflow_run"]["conclusion"] = "failure"
        jobs = workflow_jobs({"name": "Generate matrix", "status": "completed", "conclusion": "failure"})
        info, _ = resolve(event, self.workflow_run_env, Mock(side_effect=[compare_ahead(FIRMWARE), jobs]))
        self.assertEqual(info["conclusion"], "failure")

    def test_schedule_rejects_non_default_branch(self):
        event = workflow_run("schedule", head_repository=REPO, head_branch="candidate")
        with self.assertRaisesRegex(MetadataError, "default branch"):
            resolve(event, self.workflow_run_env, Mock())

    def test_candidate_uses_the_caller_revision_but_cannot_publish(self):
        api = Mock()
        event = {"repository": REPO, "inputs": {"expected_sha": FIRMWARE, "publish_results": "true"}}
        info, _ = resolve(event, self.dispatch_env, api)
        self.assertEqual(info["run_id"], "789")
        self.assertEqual(info["conclusion"], "failure")
        self.assertEqual(info["firmware_sha"], FIRMWARE)
        self.assertEqual(info["harness_sha"], FIRMWARE)
        self.assertEqual(info["gitlab_ref"], "candidate")
        self.assertTrue(info["preview"])
        self.assertFalse(info["publish_results"])
        api.assert_not_called()

    def test_candidate_rejects_tag_fork_and_moved_branch(self):
        for overrides in (
            {"GITHUB_REF": "refs/tags/candidate"},
            {"GITHUB_REPOSITORY": FORK["full_name"]},
            {"GITHUB_SHA": NEW_HEAD},
        ):
            with self.subTest(overrides=overrides), self.assertRaises(MetadataError):
                resolve({"repository": REPO, "inputs": {"expected_sha": FIRMWARE}}, self.dispatch_env | overrides)

    def test_workflow_run_duplicate_from_preview_is_an_explicit_skip(self):
        event = workflow_run("workflow_dispatch", head_repository=REPO)
        info, _ = resolve(event, self.workflow_run_env, Mock())
        self.assertTrue(info["skip"])
        self.assertEqual(info["skip_reason"], "preview_runs_in_caller")
        self.assertFalse(info["publish_results"])
        self.assertFalse(info["hw_tests_enabled"])
        self.assertFalse(info["wokwi_tests_enabled"])

    def test_fork_pr_only_uses_trusted_base_for_harness_and_status(self):
        candidate = pr()
        # Ignore an association from a different target repo and find the
        # correct fork through a later page of the all-state PR lookup.
        event = workflow_run(linked=[pr(base_repo=FORK)])
        api = Mock(side_effect=[[[], [candidate]], candidate, compare_ahead(BASE), workflow_jobs(build_job())])
        info, publisher_event = resolve(event, self.workflow_run_env, api)
        api.assert_any_call(PR_QUERY, paginate=True)
        api.assert_any_call(PR_DETAILS)
        api.assert_any_call(f"repos/{REPOSITORY}/compare/{BASE}...master")
        api.assert_called_with(f"repos/{REPOSITORY}/actions/runs/456/jobs?per_page=100", paginate=True)
        self.assertEqual(info["firmware_sha"], FIRMWARE)
        self.assertEqual(info["harness_sha"], BASE)
        self.assertEqual(info["status_sha"], FIRMWARE)
        self.assertEqual(info["ref"], "123")
        self.assertTrue(info["hw_tests_enabled"])
        self.assertTrue(info["performance_enabled"])
        self.assertFalse(info["publish_results"])
        self.assertEqual(publisher_event["pull_request"]["number"], 123)

    def test_linked_pr_uses_the_recorded_base_when_branch_advances(self):
        candidate = pr(head_repo=REPO)
        event = workflow_run(head_repository=REPO, linked=[candidate])
        api = Mock(side_effect=[pr(base=NEW_HEAD, head_repo=REPO), compare_ahead(BASE), workflow_jobs(build_job())])
        info, _ = resolve(event, self.workflow_run_env, api)
        api.assert_any_call(PR_DETAILS)
        self.assertEqual(info["harness_sha"], BASE)

    def test_fork_pr_rejects_a_harness_not_on_the_verified_base_branch(self):
        candidate = pr()
        api = Mock(side_effect=[candidate, compare_ahead(NEW_HEAD)])
        with self.assertRaisesRegex(MetadataError, "not on the verified repository branch"):
            resolve(workflow_run(linked=[candidate]), self.workflow_run_env, api)

    def test_closed_or_changed_pr_skips_without_status(self):
        for changed, expected_reason in (
            (pr(state="closed"), "pr_closed"),
            (pr(head=NEW_HEAD), "pr_head_changed"),
            (pr(base_ref="release"), "pr_base_changed"),
        ):
            with self.subTest(reason=expected_reason):
                # GitHub frequently omits workflow_run.pull_requests for a
                # closed fork PR. A linked PR can also have been retargeted.
                linked = [pr()] if expected_reason == "pr_base_changed" else []
                responses = [changed] if linked else [[[changed]], changed]
                info, _ = resolve(workflow_run(linked=linked), self.workflow_run_env, Mock(side_effect=responses))
                self.assertEqual(info["skip_reason"], expected_reason)
                self.assertTrue(info["skip"])
                self.assertEqual(info["status_sha"], "")
                self.assertFalse(info["hw_tests_enabled"])
                self.assertFalse(info["wokwi_tests_enabled"])

    def test_api_error_fails_closed_even_after_discovery(self):
        error = subprocess.CalledProcessError(1, ["gh", "api"])
        api = Mock(side_effect=[[[pr()]], error])
        with self.assertRaises(subprocess.CalledProcessError):
            resolve(workflow_run(), self.workflow_run_env, api)

    def test_ambiguous_or_missing_pr_metadata_fails_closed(self):
        for pages in ([[]], [[pr(), pr()]], [[pr(head_repo=REPO)]]):
            with self.subTest(pages=pages), self.assertRaises(MetadataError):
                resolve(workflow_run(), self.workflow_run_env, Mock(return_value=pages))

    def test_invalid_workflow_path_never_resolves_pr(self):
        event = workflow_run()
        event["workflow_run"]["path"] = ".github/workflows/other.yml"
        api = Mock()
        with self.assertRaises(MetadataError):
            resolve(event, self.workflow_run_env, api)
        api.assert_not_called()

    def test_ref_with_newline_fails_before_emitting_any_metadata(self):
        event = workflow_run("schedule", head_repository=REPO, head_branch="master\nharness_sha=spoof")
        with self.assertRaises(MetadataError):
            resolve(event, self.workflow_run_env, Mock())


class TestPreviewWorkflow(unittest.TestCase):
    repo = Path(__file__).resolve().parents[3]

    def workflow(self, path):
        return yaml.safe_load((self.repo / path).read_text())

    def test_preview_calls_candidate_workflows_in_order_without_publish_permission(self):
        jobs = self.workflow(".github/workflows/tests.yml")["jobs"]
        hardware = jobs["preview-hardware-and-wokwi"]
        results = jobs["preview-results"]
        self.assertIn("call-build-tests", hardware["needs"])
        self.assertIn("preview-hardware-and-wokwi", results["needs"])
        self.assertEqual(hardware["uses"], "./.github/workflows/tests_hw_wokwi.yml")
        self.assertEqual(results["uses"], "./.github/workflows/tests_results.yml")
        self.assertNotIn("publish_results", results.get("with", {}))
        self.assertEqual(results["permissions"]["contents"], "read")

    def test_gitlab_rejects_moved_preview_before_fetching_harness(self):
        parent = self.workflow(".gitlab/workflows/hardware_tests_dynamic.yml")
        child = self.workflow(".gitlab/workflows/hw_test_template.yml")
        for job in (
            "generate-hw-tests",
            "collect-hw-results",
            "hw-fetch-template",
            "hw-fetch-tools-template",
            "hw-test-template",
        ):
            with self.subTest(job=job):
                steps = (parent | child)[job]["before_script"]
                checkout = next(step for step in steps if "git checkout" in step)
                env = {
                    **os.environ,
                    "CI_PROJECT_URL": "https://gitlab.espressif.cn:6688/idf/arduino-esp32",
                    "CI_COMMIT_SHA": NEW_HEAD,
                    "GITHUB_REPOSITORY": REPOSITORY,
                    "GITHUB_RUNTIME_PREVIEW": "true",
                    "GITHUB_HARNESS_SHA": FIRMWARE,
                }
                result = subprocess.run(
                    ["bash", "-ec", 'git() { echo "unexpected git command"; return 1; }\n' + checkout],
                    env=env,
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(result.returncode, 1)
                self.assertIn("Preview pipeline YAML must be loaded at", result.stderr)
                self.assertNotIn("unexpected git command", result.stdout)


if __name__ == "__main__":
    unittest.main()
