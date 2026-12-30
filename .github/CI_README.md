# ESP32 Arduino Core CI/CD System

This document explains how the Continuous Integration and Continuous Deployment (CI/CD) system works for the ESP32 Arduino Core project.

## Table of Contents

- [Overview](#overview)
- [Centralized SoC Configuration](#centralized-soc-configuration)
- [Workflows](#workflows)
  - [Compilation Tests](#compilation-tests-pushyml)
  - [Mock Upload Tests](#mock-upload-tests-upload-testsyml)
  - [Runtime Tests](#runtime-tests)
  - [Multi-Device (Multi-DUT) Tests](#multi-device-multi-dut-tests)
  - [IDF Component Build](#idf-component-build-build_componentyml)
  - [Board Validation](#board-validation-boardsyml)
  - [Library Tests](#library-tests-libyml)
  - [All Boards Test](#all-boards-test-allboardsyml)
  - [Documentation](#documentation-docs_buildyml-docs_deployyml)
  - [Release](#release-releaseyml)
  - [Size Reporting](#size-reporting-publishsizesyml)
  - [Pre-commit](#pre-commit-pre-commityml-pre-commit-statusyml)
  - [CodeQL Security](#codeql-security-codeqlyml)
  - [Build Python Tools](#build-python-tools-build_py_toolsyml)
  - [Backlog Bot](#backlog-bot-backlog-botyml)
- [Scripts](#scripts)
- [Adding a New SoC](#adding-a-new-soc)
- [Official Variants Filter](#official-variants-filter)
- [Testing](#testing)

---

## Overview

The CI/CD system is designed to:
- Build and test Arduino sketches across multiple ESP32 SoC variants
- Test on physical hardware, Wokwi simulator, and QEMU emulator
- Build ESP-IDF component examples
- Validate board definitions
- Test external libraries
- Generate documentation
- Publish releases

All SoC definitions are centralized in `.github/scripts/socs_config.sh` to ensure consistency and ease of maintenance.

---

## Centralized SoC Configuration

### Core Concept

All supported SoC lists and definitions are maintained in a single file: **`.github/scripts/socs_config.sh`**

This eliminates duplication and ensures consistency across all workflows and scripts.

### SoC Target Lists

The configuration defines several target lists for different purposes:

#### Platform-Specific Targets

- **`HW_TEST_TARGETS`** - Physical devices available in GitLab for hardware testing
- **`WOKWI_TEST_TARGETS`** - SoCs supported by Wokwi simulator
- **`QEMU_TEST_TARGETS`** - SoCs supported by QEMU emulator (currently disabled by default)
- **`BUILD_TEST_TARGETS`** - **Automatically computed** as the union of all test platform targets
  - This is the primary list used for builds and tests

**Note:** QEMU testing is disabled by default as Wokwi simulator can cover most of what QEMU does, with the added benefit of simulating more peripherals and providing a better testing experience.

#### IDF Version-Specific Targets

- **`IDF_V5_3_TARGETS`** - Supported by ESP-IDF v5.3
- **`IDF_V5_4_TARGETS`** - Supported by ESP-IDF v5.4
- **`IDF_V5_5_TARGETS`** - Supported by ESP-IDF v5.5
- **`IDF_COMPONENT_TARGETS`** - Default IDF targets (currently v5.5)

#### Special Lists

- **`ALL_SOCS`** - Complete list of all supported SoCs
- **`CORE_VARIANTS`** - SoC variants used for packaging/release flows (includes variant-specific entries)
- **`SKIP_LIB_BUILD_SOCS`** - SoCs without pre-built libraries (e.g., esp32c2, esp32c61)
- **`CORE_SOCS`** - Computed list of buildable SoCs (ALL_SOCS minus SKIP_LIB_BUILD_SOCS)

#### Exported CSV Helpers

For compatibility with scripts and workflows that consume CSV strings, the config exports:
- **`ALL_SOCS_CSV`**, **`CORE_SOCS_CSV`**, **`CORE_VARIANTS_CSV`**
- **`HW_TEST_TARGETS_CSV`**, **`WOKWI_TEST_TARGETS_CSV`**, **`QEMU_TEST_TARGETS_CSV`**
- **`BUILD_TEST_TARGETS_CSV`**, **`IDF_COMPONENT_TARGETS_CSV`**

### Helper Functions

The configuration provides utility functions for common operations:

#### SoC Properties
- **`get_arch`** - Returns the architecture (xtensa or riscv32) for a given SoC
- **`is_qemu_supported`** - Checks if a SoC is supported by QEMU emulator
- **`should_skip_lib_build`** - Checks if a SoC should skip library builds (no pre-built libs)

#### Array Conversion
- **`array_to_csv`** - Converts bash array to comma-separated string
- **`array_to_json`** - Converts bash array to JSON array string
- **`array_to_quoted_csv`** - Converts bash array to quoted comma-separated string

#### IDF Version Lookup
- **`get_targets_for_idf_version`** - Returns CSV list of targets supported by a specific IDF version

### Usage in Scripts

Scripts source the configuration file to access SoC lists and helper functions. The configuration provides arrays like `BUILD_TEST_TARGETS` that can be iterated over, and functions like `is_qemu_supported()` or `get_arch()` for runtime checks.

### Usage in Workflows

Workflows source the configuration in their setup steps and use the arrays to dynamically generate job matrices. This allows adding new SoCs without modifying workflow files - just update `socs_config.sh` and all workflows automatically include the new target.

---

## Workflows

### Compilation Tests (`push.yml`)

**Trigger:**
- Push to `master` or `release/*` branches
- Pull requests modifying:
  - `cores/**`
  - `libraries/**/*.cpp`
  - `libraries/**/*.c`
  - `libraries/**/*.h`
  - `libraries/**/*.ino`
  - `libraries/**/ci.yml`
  - `package/**`
  - `tools/get.*`
  - `package.json`
  - `platform.txt`
  - `programmers.txt`
  - `variants/**`
  - `.github/workflows/push.yml`
  - `.github/scripts/install-*`
  - `.github/scripts/on-push.sh`
  - `.github/scripts/sketch_utils.sh`
  - `.github/scripts/get_affected.py`
  - `.github/scripts/assign_chunks.py`
  - `.github/scripts/merge_sketch_costs.py`
  - `.github/scripts/ci_chunking/**`
  - `.github/scripts/ccache_key.py`
  - `.github/scripts/merge_ccache.py`
  - `.github/scripts/prune_caches.py`
  - `.github/scripts/socs_config.sh`
  - `!*.md`
  - `!*.txt`
  - `!*.properties`
- Schedule: Every Sunday at 2:00 UTC (verbose logging)
- Manual workflow dispatch (with configurable log level)

**Purpose:** Build Arduino sketches across all SoC variants to catch compilation errors early

**Jobs:**

#### 1. `gen-chunks`
**Runs on:** Ubuntu-latest

**Steps:**
1. Install universal-ctags for symbol parsing
2. Checkout repository (fetch-depth: 2 for diff)
3. Get changed files using `tj-actions/changed-files`
4. **Check Official Variants** - Calls `check_official_variants.sh` with `BUILD_TEST_TARGETS`
5. **Set Chunks** - Runs `get_affected.py` to:
   - Parse C/C++ dependencies using ctags
   - Build forward/reverse dependency graphs
   - Determine affected sketches from changed files
6. **Compute & lookup Linux ccache** - `.github/scripts/ccache_key.py` hashes only C/C++ compilation inputs (`esp32-arduino-libs` and `*-gcc`/`*-clang` entries in `package_esp32_index.template.json`, plus compile properties in `platform.txt`; non-compiler tools like `esptool_py`/`openocd`/`gdb`/`mkspiffs`/`mklittlefs`, upload/debug recipes, `package.json`, and `tools/get.py` are ignored). `actions/cache/restore` runs `lookup-only` on `ccache-linux-{ccache-hash}-`: hit → `--mode warm`; miss → `--mode cold`.
7. **Assign chunks** - `assign_chunks.py` packs the affected list with LPT. Costs come from `size_test/<branch>/sketch_costs.json` on gh-pages (in-repo `fallback_costs.json` if that file is missing) and are aggregated **per library family** (median per-target time of that family's sketches), not taken per sketch: a single measured sketch is dominated by whether it happened to be the first one built for its target in the run that sampled it, since that build pays for the family's static libraries. Family-level costs track the marginal work the packer actually controls. Per-sketch values are only used when a family has no samples. Writes `chunk_N.txt`.
8. Upload `affected_sketches.txt`, `chunk_*.txt`, and debug artifacts

**Outputs:**
- `should_run` - Whether workflow should proceed (based on variant check)
- `should_build` - Whether any sketches need building
- `chunk_count` - Number of parallel chunks needed
- `chunks` - JSON array of chunk indices

**SoC Config Usage:**
The script sources `socs_config.sh` and uses `BUILD_TEST_TARGETS` to determine which variants are considered official.

### Mock Upload Tests (`upload-tests.yml`)

**Trigger:**
- Push to `master` or `release/*` branches
- Pull requests modifying upload-related paths (`platform.txt`, `boards.txt`, `tools/flasher.py`, mock upload scripts, `find_boards.sh`, etc.); skipped on `pull_request` when the head branch is an in-repo `release/*` branch because the `push` trigger already covers `release/*`
- Manual workflow dispatch (optional `tool` and comma-separated `socs` inputs)

**Purpose:** Validate `upload.pattern` → `flasher.py` → esptool on every supported SoC, using a mock bootloader. `arduino-cli` uploads twice per SoC (second flash exercises `--diff-with` without recompiling). `arduino-builder` (headless IDE 1.x) uploads twice on the first SoC in each job to validate IDE 1.x `--diff-with` paths, and once on subsequent SoCs to avoid redundant cold JVM launches (set `MOCK_UPLOAD_BUILDER_TWICE=1` to force two builder uploads on every SoC).

| Tool | Underlying | Install script |
|------|------------|----------------|
| `cli` | `arduino-cli` | `install-arduino-cli.sh` |
| `builder` | arduino-nightly `processing.app.Base --upload` | `install-arduino-builder.sh` |

The checked-out core is installed via `install-arduino-core-esp32.sh` (symlink + `get.py`), not Board Manager. Only the tool(s) selected for the job are installed.

**Jobs:**

#### `should-run`
**Runs on:** Ubuntu-latest

**Conditions:** Skipped when `github.event_name == 'pull_request'` from an in-repo `release/*` branch (avoiding duplicate runs alongside `push`).

**Purpose:** Decide whether mock upload tests are needed and emit a sharded JSON `matrix` scoped to the affected `CORE_SOCS` via `.github/scripts/build_upload_matrix.py`.

**Logic:**
- Non-PR (`push`, `workflow_dispatch`): run all `CORE_SOCS` (or custom `inputs.socs` on `workflow_dispatch`)
- PR: `tj-actions/changed-files` with `files_yaml` categories `boards` / `upload`
  - `upload` matches `on.pull_request.paths` minus `boards.txt` (not `**`, so `variants/` and other companion files do not force a run)
  - run `find_boards.sh official` only when `boards_any_changed`
  - if `upload_any_changed`, test all `CORE_SOCS`; if only `boards.txt` changed (`FQBNS` non-empty), test only the changed `CORE_SOCS`; otherwise skip

#### `mock-upload`
**Conditions:** Only if `should-run.outputs.should_run == 'true'`

**Matrix (dynamic shards from `should-run`):**
- `ubuntu-latest` (`tool: all`, up to 2 SoC shards)
- `windows-latest` (`tool: all`, up to 3 SoC shards)
- `macos-26-intel` (`tool: all`, up to 4 SoC shards — Intel macOS required by Arduino IDE v1; total concurrent macOS runners stays ≤ 4, within GitHub's 5-runner macOS limit)

Each job loops its assigned SoCs: `start_mock_bootloader` → `cli` and/or `builder` → `stop_mock_bootloader`.

**Per-job setup:** Python 3.12 + pyserial + `esp32-mock-bootloader` ([PyPI package](https://pypi.org/project/esp32-mock-bootloader/)), `/etc/hosts` local hostname mapping on Intel macOS (prevents Java 8 mDNS timeouts), Linux libs cache (same key as `push.yml`), xvfb on Linux when running `builder`.

The mock listens on TCP and upload tools use `socket://127.0.0.1:9876` on every OS (same as `test_mock_bootloader.py`).

**CI entry script:** `.github/scripts/test-mock-upload.sh [cli|builder|all] [soc[,soc2,...] ...]` (sources `mock_upload_lib.sh`).

**Libraries:** `mock_upload_lib.sh` (bootloader, upload helpers) and `arduino_headless.sh` (headless IDE 1.x / arduino-nightly builder). Headless JVM noise (log4j StatusLogger, macOS launcher dumps, jmdns `dns[query]`/`dns[response]` spam on cloud hostnames) is suppressed via `arduino-headless-logging.properties` plus a line-buffered grep filter on all OSes (default on; set `ARDUINO_HEADLESS_LOG_FILTER=0` for raw IDE output).

**Local commands:**

```bash
# Install mock bootloader (see https://github.com/lucasssvaz/esp32-mock-bootloader):
pip install esp32-mock-bootloader

# flasher.py integration only (protocol tests live in esp32-mock-bootloader repo):
python3 .github/scripts/ci_testing/test_mock_bootloader.py

# Full upload pipeline locally:
bash .github/scripts/test-mock-upload.sh cli esp32

# Full matrix locally (all SoCs, cli + builder):
bash .github/scripts/test-mock-upload.sh

# Filter by tool and/or one or more SoCs:
bash .github/scripts/test-mock-upload.sh cli esp32c3,esp32c6
bash .github/scripts/test-mock-upload.sh builder esp32s3

# Thin local wrapper (not used by GHA):
bash .github/scripts/ci_testing/mock_upload_validation.sh
```

FQBNs are resolved at runtime via `default_upload_test_fqbn()` in `sketch_utils.sh` (compile CI defaults + `UploadSpeed=115200`).

**Note:** Scripts under `.github/scripts/ci_testing/` are for local validation only; GHA does not run them.

#### 2. `build-arduino-linux`
**Runs on:** Ubuntu-latest (matrix of chunks)

**Conditions:**
- `needs.gen-chunks.outputs.should_run == 'true'`
- `needs.gen-chunks.outputs.should_build == '1'`

**Matrix:** Chunks from gen-chunks job (up to 15 parallel jobs)

**Steps:**
1. Checkout repository
2. Setup Python 3.x
3. **Get libs cache** - Restores cached tools and libraries (`actions/cache/restore`; saved only by chunk `0` on `push` to `master`/`release/*` when `cache-hit != 'true'`, never saved on PRs)
   - Key: `libs-{os}-{arch}-{hash(package_esp32_index.template.json)}` (prefix fallback `libs-{os}-{arch}-`)
   - Includes: extracted `esp32-arduino-libs`, esptool, and toolchains (`tools/dist` archives are not cached)
   - On an exact or prefix restore (`cache-matched-key != ''`), CI sets `ESP32_LIBS_CACHE_HIT=1` so `get.py --skip-verify` skips download, hashing, and member checks for tools whose `.package_checksum` already matches, while downloading and member-checking only newly updated tools. Local/default runs still verify even when `.package_checksum` matches.
4. Install `ccache` and restore `${{ github.workspace }}/.ccache` (`ccache-linux-{ccache-hash}-{sha}`, prefix restore-key `ccache-linux-{ccache-hash}-`, plus a PR-only fallback `ccache-linux-` so incremental `esp32-arduino-libs` PRs still get hits on unchanged SoCs/TUs without polluting `master`'s store)
5. Set log level (none/error/warn/info/debug/verbose)
6. Download affected sketches list (`chunk_{n}.txt` is the pre-assigned membership)
7. **Build sketches** - Runs `on-push.sh` with `-f chunk_{n}.txt -i {n} -m 1` (`ccache -z` before, `ccache -sv` after). `-f` is the assigned set; `-i` names `cli_compile_{n}.json`.
8. On `push` to `master`/`release/*`, upload the job `.ccache` as `ccache_chunk_{n}` (1-day artifact; hidden files included)
9. Upload compile results JSON and per-sketch wall times (`sketch_times_{n}.jsonl`)

**SoC Config Usage:**
The build script sources `socs_config.sh` and iterates through `CORE_SOCS` (ALL_SOCS minus SKIP_LIB_BUILD_SOCS), building sketches for each supported SoC.

**Environment Variables:**
- `MAX_CHUNKS=15` - Maximum parallel build jobs

**Key Features:**
- **Intelligent chunking**: Only rebuilds affected sketches; Linux jobs are balanced by measured warm compile cost (LPT), not equal sketch count
- **Parallel execution**: Up to 15 simultaneous builds
- **Dependency tracking**: Uses ctags for accurate change detection
- **Size reports**: Generates JSON with sketch sizes for comparison
- **Caching**: Libraries and tools cached between runs. Linux compile jobs restore a 2 GB `ccache` (content-hashed, depend mode, no `CCACHE_BASEDIR` — Ninja runs in `~/.arduino/build.tmp`). On master/release, `merge-ccache` unions every chunk's store and saves one key. Merged-cache warm vs fill (fork runs 40210957855 / 40207997338): Linux wall 34.3 → 27.7 min (−19%), average 23.5 → 14.7 min (−37%), 100% hits, store 1.1 GB. Windows (~35 min) was the wall before Windows ccache.
- **Cache budget**: the repository has a 10 GB Actions cache quota and evicts least-recently-used entries above it. A warm run is ~2-4 min per chunk, a cold one ~25-50 min, so losing the merged `ccache-linux-*` entry costs an order of magnitude more than any chunking refinement. Keeping the ccache large matters more than bounding it: a 512 M cap measured in a fork gave 2% hits and 26 min average chunks, against 100% hits and 12 min with 2 G — and the cap is not even enforced on the merged union, which came back at 1.1-1.3 GB. Free quota by pruning, not by shrinking.

#### Cache pruning (inside `merge-ccache` and `merge-tests-ccache`)

Every push saves a new `ccache-<family>-<ccache-hash>-<sha>` generation (~1.3-1.9 GB), and tool updates save a new `libs-<os>-<arch>-<hash>` entry (~1.9 GB). Restore keys always resolve to the newest generation on a branch, and every generation is a complete build (pushes rebuild all sketches), so older generations — including ones from an earlier `<ccache-hash>` or `libs` checksum — are dead weight. GitHub only deletes caches unused for 7 days and, above 10 GB, evicts by last access — a branch that has been quiet for a few hours loses its newest generation to the churn (measured: master's 1.3 GB cache saved at 23:18 was gone by 02:36 while toolchain caches kept being written).

`merge-ccache` (and `merge-tests-ccache` on schedule/dispatch) therefore runs `.github/scripts/prune_caches.py` right after a successful save: it keeps exactly one generation per `(ref, family)` for `ccache-*` and `libs-*` and deletes superseded ones. The newest generation is never deleted, nothing younger than `--min-age-hours` (0 for this call), and no key outside `ccache-*` / `libs-*` is touched. Abandoned branches and legacy `test-*-bin` caches need no handling — the 7-day inactivity cleanup takes them. Run the script with `--dry-run` to inspect the plan; `GITHUB_TOKEN` needs `actions: write`.

#### 3. `build-arduino-win-mac`
**Runs on:** Windows-latest, macOS-latest

**Conditions:**
- `needs.gen-chunks.outputs.should_run == 'true'`
- `needs.gen-chunks.outputs.recompile_preset == '1'`

**Purpose:** Verify cross-platform compilation compatibility

**Steps:**
1. Checkout repository
2. Setup Python 3.x
3. Install yq and ccache (Windows only - macOS/Linux have yq by default)
4. Restore `${{ github.workspace }}/.ccache` on Windows (`ccache-windows-{ccache-hash}-{sha}`, prefix restore-key `ccache-windows-{ccache-hash}-`, plus PR-only fallback `ccache-windows-`)
5. **Build preset sketches** - Runs `on-push.sh` without parameters (`ccache -z` before, `ccache -sv` after on Windows)
   - Builds hardcoded list of representative sketches
   - Tests WiFiClientSecure, BLE Server, Camera, Insights examples
6. On `push` to `master`/`release/*`, save the Windows ccache (single job, no merge)

**Why Preset Sketches:**
- Windows/macOS builds are slower than Linux
- Full matrix would take too long
- Preset ensures cross-platform compatibility for critical examples

#### 4. `merge-ccache`
**Runs on:** Ubuntu-latest

**Conditions:**
- Push to `master` or `release/*` after Linux compile jobs finish (runs even if some chunks failed)
- `should_build == 1`

**Purpose:** Union per-chunk ccache directories into one GitHub Actions cache so the next run warms every slice, not only Matter.

**Steps:**
1. Download `ccache_chunk_*` artifacts
2. Run `merge_ccache.py` (hex buckets only; skip `tmp` / stats / `CACHEDIR.TAG`)
3. `ccache -c` with `CCACHE_MAXSIZE=2G`
4. Save `ccache-linux-{ccache-hash}-{sha}`

#### 5. `save-baseline-artifacts`
**Runs on:** Ubuntu-latest

**Conditions:**
- Only on push to `master` or `release/*` branches
- After `build-arduino-linux` completes

**Purpose:** Archive compile results as the size baseline for PRs targeting that branch, and merge per-sketch compile costs used to pack chunks.

**Steps:**
1. Load previous `size_test/<branch>/sketch_costs.json` from gh-pages (kept aside so a fill does not wipe warm times)
2. Download `pr_cli_compile_*` and `sketch_times_*`
3. `merge_sketch_costs.py` updates `warm_s` or `cold_s` from that run's ccache hit rate (~100% hits → warm, ~0% → cold) and stamps `last_updated`. Every run also stores its raw per-target sample as `last_s` and the run's `hit_ratio`: a mixed run (10–90% hits) must not bias either pure side, but its samples are still what a sketch introduced by a large merge has until a pure run happens, and assignment uses `last_s` when no pure sample exists
4. Replace `size_test/<branch>/` size JSON (`cli_compile_*.json`) and write sibling `sketch_costs.json` (`/` in the branch name becomes `_`)
5. Commit and push to gh-pages (rebases and retries if another branch pushed first)
6. Size comments read only `cli_compile_*.json`; chunk assignment reads `sketch_costs.json`

#### 6. `upload-pr-number`
**Runs on:** Ubuntu-latest

**Conditions:**
- Only on pull requests (not release branches)

**Purpose:** Store PR number for status reporting in later workflows

**Concurrency:**
- Group: `build-{pr_number or ref}`
- Cancel in progress: Yes (saves resources on force-pushes)

### Runtime Tests

The runtime test system is a multi-stage pipeline that builds test sketches once and then executes them across multiple platforms (QEMU emulator, physical hardware, and Wokwi simulator). The system uses GitHub Actions for orchestration and building, while actual hardware tests run in GitLab CI for access to the internal test lab.

**Trigger:**
- Pull requests that touch tests, cores, libraries, or CI scripts/workflows
- Daily schedule (00:00 UTC)
- Manual preview of a reviewed branch in `espressif/arduino-esp32`

**Purpose:**
Validate runtime behavior across all supported SoCs on three different platforms, catching issues that compilation testing cannot detect.

---

#### Test Flow Architecture

For scheduled and PR runs, GitHub Actions hands off the binaries to a
workflow with access to the simulator and internal lab. A scheduled run uses
the exact build SHA throughout; fork PRs use the PR head for firmware and a
verified base revision for the harness. Only the scheduled run publishes the
production dashboard.

```
tests.yml (Orchestrator - GitHub Actions)
    │
    ├─→ Calls: tests_build.yml
    │       Compiles test binaries for all SoCs
    │       Reuses the artifacts of a previous run at the same PR commit
    │       (label events re-run this workflow without recompiling; the
    │       lookup stops at the 30-day artifact retention boundary)
    │       Uploads artifacts to GitHub
    │
    └─→ Calls: tests_qemu.yml (disabled by default)
            QEMU tests currently disabled
            Wokwi covers most QEMU functionality with better peripheral support

        ↓ (workflow_run trigger on completion)

tests_hw_wokwi.yml (GitHub Actions)
    │   Requires access to the repository secrets
    │   Downloads test matrix and configuration
    │
    ├─→ Triggers: GitLab CI Pipeline
    │       Downloads test binaries from GitHub
    │       Dynamically generates jobs per chip/type
    │       Runs on physical hardware with runner tags
    │       Hardware tests use internal test lab
    │
    └─→ Triggers: Wokwi Tests
            Runs in GitHub Actions with Wokwi CLI
            Simulates hardware behavior

        ↓ (workflow_run trigger on completion)

tests_results.yml (GitHub Actions)
    Aggregates results from QEMU, hardware, and Wokwi
    Identifies missed tests
    Posts comprehensive report to PR
    ↓ (scheduled results only)
tests_publish_dashboard.yml
    Publishes the report and badge to gh-pages
```

**Why workflow_run?**
- `tests_hw_wokwi.yml` needs elevated permissions not available in PR context
- `tests_results.yml` must wait for all platforms to complete
- Separates permissions contexts for security

To test changes to runtime CI before merging, dispatch `Runtime Tests` on a
branch in `espressif/arduino-esp32` and supply the reviewed full commit SHA as
`expected_sha`. For example:

```sh
gh workflow run tests.yml --repo espressif/arduino-esp32 \
  --ref <candidate-branch> -f expected_sha=<reviewed-sha>
```

The branch must mirror to GitLab at the same SHA for hardware preview. The
dispatch calls the downstream workflow files at the candidate revision and
uploads a `reconciled-runtime-report` artifact without modifying `gh-pages`.
The normal Wokwi matrix runs `hello_world` on C5, which passed on the pinned
server. C5's I2C suite failed its Wi-Fi coexistence case there; its GPIO
interrupt, SPI and SD fixtures also failed on hosted Wokwi. Those cases are
not part of C5 simulator CI.

Pass `-f wokwi_beta_smoke=true` to run S31's boot/UART, GPIO, I2C, SPI and SD
fixtures. They all passed on the pinned server with explicit diagrams. S31
stays preview-only on Wokwi until its default board mapping is available in
Arduino's released pytest-embedded dependencies. The GitLab hardware matrix
includes S31 regardless of this flag and still requires matching runners.

---

#### Phase 1: Orchestration (`tests.yml`)

The main workflow coordinates the initial testing stages using GitHub Actions workflow_call feature.

**Key Responsibilities:**

1. **Event Handling**:
   - Verifies that a manual preview uses the requested same-repository branch and SHA
   - Resolves PR context from GitHub event and API metadata, not build artifacts

2. **Matrix Generation**:
   - Sources `socs_config.sh` to get platform-specific target lists
   - Builds only the chip/type pairs required by a runtime platform
   - Determines test types to run based on PR labels and event type
   - Generates `test_matrix.json` with complete configuration
   - Validation tests always run; performance tests require `perf_test` label or scheduled run

3. **Workflow Orchestration via workflow_call**:
   - **Calls `tests_build.yml`**: Matrix of chip × type combinations
   - **Calls `tests_qemu.yml`**: QEMU tests (disabled by default - Wokwi provides better coverage)
   - Runs in parallel for faster feedback
   - Both have access to PR context and can download artifacts
   - On schedule / workflow_dispatch, **Merge tests ccache** unions `ccache_tests_*` artifacts, saves `ccache-tests-linux-{ccache-hash}-{sha}` (2 GB), and runs `prune_caches.py`. PRs restore that key (with a PR-only `ccache-tests-linux-` fallback) and do not save.

4. **Triggers Downstream**:
   - Completion triggers `tests_hw_wokwi.yml` via workflow_run
   - Uploads artifacts that downstream workflows need

**Test Type Logic:**
- **PRs**: Only validation tests (fast feedback)
- **Scheduled runs**: Validation + performance builds (hardware-only execution)
- **PR with `perf_test` label**: Validation + performance builds (hardware-only execution)

**Platform Gates:**
- **Hardware tests** require `GITLAB_ACCESS_TOKEN`; on PRs they also require the `hil_test` label
- **Wokwi tests** require `WOKWI_CLI_TOKEN`

**Concurrency**: Cancels in-progress runs for same PR to save resources

---

#### Phase 2: Build (`tests_build.yml`)

Compiles test sketches once for reuse across all test platforms.

**Build Strategy:**
- Receives `chip` and `type` inputs from orchestrator
- Checks cache first - if binaries already exist from previous run, skip building
- Installs Arduino CLI and ESP32 core
- Compiles all test sketches for the specified chip and test type
- Stores binaries in standardized directory structure

**Output Artifacts:**
Each build produces binaries organized by chip and test type, including:
- Compiled `.bin` files (flashable binaries)
- `.elf` files (for debugging)
- Merged binaries (bootloader + partition table + app)
- `sdkconfig` (ESP-IDF configuration used)
- `ci.yml` (test requirements and configurations)

**Caching Strategy:**
- A PR run can reuse an unexpired binary artifact when its recorded firmware SHA matches exactly.
- When a compile does run, the job restores a tests-only `ccache` (`ccache-tests-linux-{ccache-hash}-{sha}`, prefix restore-key `ccache-tests-linux-{ccache-hash}-`, plus PR-only `ccache-tests-linux-` fallback, 2 GB, same `CCACHE_*` env as `push.yml`). It does not restore the Compilation Tests store: test argv includes `-I{sketch}` and `-include {per-test build_opt.h}`, so those hashes never match example sketches.
- Scheduled runs and manual previews upload each job `.ccache` as `ccache_tests_{chip}_{type}` (1-day artifact) and merge into one GHA key. PRs restore only. Seed with a dispatch (or wait for the nightly); the next Runtime Tests run then hits the same test TUs. `fqbn_append` and first-seen `.ino` files still miss until compiled once under this store.

---

#### Phase 3A: QEMU Testing (`tests_qemu.yml`)

Runs tests in QEMU emulator for quick feedback without hardware.

**Why QEMU:**
- Fast execution (seconds per test)
- No hardware bottlenecks
- Deterministic environment
- Good for basic functionality validation

**Process:**
1. Downloads QEMU from espressif/qemu releases (cached)
2. Fetches test binaries from build phase
3. Downloads and installs pytest-embedded framework
4. Uses `socs_config.sh` helper functions to determine correct QEMU architecture
5. Runs pytest with QEMU-specific configurations
6. Generates JUnit XML reports
7. Caches results to avoid re-running on retry

**Architecture Detection:**
The test runner calls `get_arch()` to dynamically determine whether to use xtensa or riscv32 QEMU binary, making it easy to add new SoCs without modifying the test logic.

---

#### Phase 3: Hardware & Wokwi Testing (`tests_hw_wokwi.yml`)

**Trigger**: `workflow_run` event when `tests.yml` completes (success or failure)

**Why workflow_run?**
- Requires elevated permissions (`actions: read`, `statuses: write`)
- PR workflows run with restricted permissions for security
- Cannot access organization secrets in PR context
- workflow_run provides isolated permission boundary

**Architecture**: Two separate testing paths

##### Part A: Hardware Tests (GitLab CI)

**Why GitLab CI:**
- Access to internal test lab with physical ESP32 hardware
- Secure credential management for test infrastructure
- Runner tags for specific hardware assignment
- Better resource scheduling for physical devices

**Workflow Steps:**

1. **GitHub Actions Stage** (`tests_hw_wokwi.yml`):
   - Recomputes the matrix from the verified harness SHA
   - Triggers the mirrored GitLab pipeline with separate firmware and harness SHAs

2. **GitLab CI Stage** (`.gitlab/workflows/hardware_tests_dynamic.yml`):

   **Job 1: `generate-hw-tests`**
   - Downloads test binaries from GitHub artifacts
   - Schedules the groups with usable builds and eligible online runners
   - Writes `child-hw-jobs.yml` and `runtime-hw-plan.json`, including missing and unavailable groups

   **Job 2: `trigger-hw-tests`**
   - Triggers child pipeline with generated jobs
   - Each job runs on hardware with matching tags (e.g., `esp32s3` runner)
   - Uses template from `.gitlab/workflows/hw_test_template.yml`

   **Job Template Execution** (per chip/type):
   - Runs on GitLab runner with physical hardware attached
   - Downloads test binaries for specific chip
   - Flashes binary to device via esptool
   - Executes `tests_run.sh` with hardware platform flag
   - Runs pytest with `--embedded-services esp,arduino`
   - Provides WiFi credentials from runner environment
   - Monitors serial output for test results
   - Generates JUnit XML reports

   **Job 3: `collect-hw-results`**
   - Waits for all hardware jobs to complete
   - Keeps JUnit files separate for each child job attempt
   - Uploads `runtime-hw-results.json` with diagnostics even when collection is incomplete

3. **GitHub Actions Completion**:
   - Monitors GitLab pipeline status
   - Reports final status to commit
   - Uploads results as GitHub artifacts

**Hardware Infrastructure:**
- Physical devices for all `HW_TEST_TARGETS` SoCs
- Runner tags match chip names for job assignment
- 5-hour timeout for long-running tests
- WiFi network access for connectivity tests

##### Part B: Wokwi Tests (GitHub Actions)

**Infrastructure:**
- Runs in GitHub Actions with Wokwi CLI token
- SoCs in `WOKWI_TEST_TARGETS` supported
- No physical hardware required

**Process:**
1. Downloads test binaries from `tests.yml` artifacts
2. Installs Wokwi CLI with organization token
3. Runs pytest with `--embedded-services arduino,wokwi`
4. Uses sketch's `diagram.{chip}.json` for hardware simulation
5. Simulates peripherals, sensors, displays
6. Generates JUnit XML reports

**Advantages:**
- More peripherals than QEMU (sensors, displays, buttons)
- No hardware availability bottlenecks
- Faster than physical hardware
- Deterministic behavior for debugging

---

#### Phase 4: Results Aggregation (`tests_results.yml`)

**Trigger**: `workflow_run` event when `tests_hw_wokwi.yml` completes

**Purpose:**
Aggregate results from all three test platforms (QEMU, hardware, Wokwi), identify any missed tests, and generate comprehensive report.

**Why After tests_hw_wokwi.yml:**
- Must wait for hardware tests to complete (longest running)
- Needs results from all platforms for complete picture
- Can access all artifacts once everything finishes

**Process:**

1. **Artifact Collection**:
   - Downloads artifacts from originating `tests.yml` run
   - Downloads artifacts from `tests_hw_wokwi.yml` run
   - Extracts test matrix configuration to know what was expected
   - Collects JUnit XML from:
     - QEMU tests (if enabled - currently disabled by default)
     - Hardware tests (from GitLab via tests_hw_wokwi.yml)
     - Wokwi tests (from tests_hw_wokwi.yml)

2. **Analysis Phase**:
   - Parses all JUnit XML files
   - Cross-references with expected test matrix
   - **Identifies missed tests**: Tests that should have run but didn't
   - Categorizes results by:
     - Platform (QEMU/hardware/Wokwi)
     - SoC variant
     - Test type (validation/performance)
   - Calculates pass/fail/skip/missing counts
   - Identifies patterns in failures

3. **Report Generation**:
   - Creates markdown summary table
   - Shows results matrix: platforms × SoCs × test types
   - **Highlights missed tests** with reasons (build failure, platform unavailable, etc.)
   - Lists failed tests with error excerpts
   - Includes links to:
     - Full logs in GitHub Actions
     - GitLab CI pipeline for hardware tests
     - Artifact downloads
   - Compares with previous runs (if available)

4. **PR Communication**:
   - Posts comprehensive comment to pull request
   - Updates commit status
   - Provides actionable information for developers

**Report Sections:**
- **Summary**: Overall statistics across all platforms
- **Per-Platform Results**: Breakdown by hardware/Wokwi (and QEMU if enabled)
- **Failed Tests**: Detailed information with logs
- **Missed Tests**: What didn't run and why
- **Performance Metrics**: If performance tests ran
- **Comparison**: Changes from previous test run

**Missing Test Detection:**
The report counts required FQBN configurations separately from Unity cases.
Only a confirmed lack of an eligible online runner can use a prior pass, and
only for the same configuration for less than seven days. The result is
degraded coverage, not a fresh pass. Build, download, collection and test
failures stay red. A successful retry is diagnostic and leaves the first
failure visible. To diagnose a missing group, start with `runtime-hw-plan.json`;
for failed or incomplete jobs, inspect `runtime-hw-results.json` and the
attempt-specific files in `hw-attempts/`.

---

#### Test Organization

Tests are organized in the repository under `tests/` directory:

- `tests/validation/` - Basic functionality tests (always run)
- `tests/performance/` - Performance benchmarks (conditional)
- `tests/local/` - Bench-only validation suites; build with `tests_build.sh --type local` and follow the suite README.

Each test directory contains:
- `{test_name}.ino` - Arduino sketch with test code (or subdirectories for multi-device tests)
- `test_{test_name}.py` - pytest test file
- `ci.yml` - Test requirements and configuration
- `diagram.{chip}.json` - Optional Wokwi hardware diagram
- `README.md` - Test documentation

#### Pytest Fixtures and Test Authoring

Tests use the [pytest-embedded](https://github.com/espressif/pytest-embedded) framework. Common fixtures are defined in `tests/conftest.py`:

| Fixture | Source | Description |
|---------|--------|-------------|
| `dut` | pytest-embedded | Device-Under-Test serial interface. For multi-DUT tests, `dut[0]` and `dut[1]` access individual devices. |
| `wifi_ssid` | `conftest.py` | WiFi SSID from `--wifi-ssid` CLI arg or `WIFI_SSID` env var |
| `wifi_pass` | `conftest.py` | WiFi password from `--wifi-pass` CLI arg or `WIFI_PASS` env var |
| `ci_job_id` | `conftest.py` | CI job identifier for unique naming |

**Common DUT methods:**
- `dut.expect_exact("string", timeout=N)` - Wait for exact serial output
- `dut.expect(r"regex_pattern", timeout=N)` - Wait for regex match (returns match object)
- `dut.write("command\n")` - Send data to device serial
- `dut.expect_unity_test_output(timeout=N)` - Wait for Unity test framework results

**Writing a new test:**
1. Create the `.ino` sketch with Unity test framework (`#include <unity.h>`)
2. Create `test_{name}.py` with a function `def test_{name}(dut):` (or `dut, wifi_ssid, wifi_pass` for WiFi tests)
3. Create `ci.yml` with platform/tag/requirement configuration
4. For multi-DUT: create subdirectories with separate sketches and add `multi_device` mapping to `ci.yml`

**Test Configuration (`ci.yml`):**
Defines test requirements and platform support:
- `targets: {chip: true/false}` - Which SoCs support this test
- `platforms: {platform: true/false}` - Which platforms can run it
- `tags: [tag1, tag2]` - Hardware runner tags applied to all targets (see below)
- `soc_tags: {chip: [tag1]}` - Per-SoC hardware runner tags (see below)
- `multi_device: {device0: sketchA, device1: sketchB}` - Multi-DUT test mapping
- `requires: [CONFIG_X=y]` - Required sdkconfig settings
- `requires_any: [CONFIG_A=y, CONFIG_B=y]` - Alternative requirements (at least one must match)
- `libs: [Library1, Library2]` - Required libraries
- `fqbn_append: Menu=value,...` - Menu options added to the default FQBN of every target
- `fqbn_append: {default: ..., chip: ...}` - Same, when the options differ per target
- `fqbn: {chip: [full FQBN, ...]}` - Replaces the default FQBN, one build per entry

**FQBN options (`fqbn_append`):**
Each menu key is kept only once, so a key set in `fqbn_append` replaces the default value for that key rather than being listed twice. This is how a test disables an option that is on by default, such as `PSRAM=disabled` on ESP32. Options are applied lowest priority first: the target default, then `fqbn_append`, then the per-device `fqbn_append` of a multi-device test, then the debug level passed with `-d`. On ESP32-P4, `CDCOnBoot` is then overwritten for the environment (Disabled in CI, Enabled locally), including for full `fqbn:` lists.

Use the map form when the options differ per target. The `default` entry applies to every target and the entry matching the target is merged on top of it, so only the difference has to be spelled out. This is required for menus that do not exist on every target — ESP32-C3, ESP32-C6 and ESP32-H2 have no PSRAM menu, and `arduino-cli` rejects the whole build with `invalid option 'PSRAM'` if they are given `PSRAM=disabled`:

```yaml
fqbn_append:
  default: PartitionScheme=huge_app
  esp32: PSRAM=disabled
  esp32s3: PSRAM=disabled
```

Use `fqbn` instead only when a test needs several builds per target (for example with and without PSRAM); it lists complete FQBNs and ignores `fqbn_append`.

Example:
```yaml
targets:
  esp32: true
  esp32c3: true
  esp32c6: false
  esp32h2: false
  esp32p4: false
  esp32s2: false
  esp32s3: true
platforms:
  qemu: false
  wokwi: true
  hardware: true
requires:
  - CONFIG_SOC_WIFI_SUPPORTED=y
```

#### Hardware Runner Tags

The `tags` field in `ci.yml` specifies which GitLab CI hardware runner a test requires. Tags only affect **hardware** tests — Wokwi and QEMU tests ignore them. When no `tags` field is present, the test runs on a default generic runner with a single device and serial access (no special peripherals).

| Tag | Description | Setup |
|---|---|---|
| `wifi_router` | Single device with WiFi router/AP access. For tests that need internet or LAN connectivity. | One ESP32 + WiFi network |
| `two_duts` | Two wirelessly-paired devices. For over-the-air multi-DUT tests (BLE, ESP-NOW, WiFi AP+STA, Zigbee, etc.). Coordinated by pytest via two serial ports. | Two ESP32s on the same runner, no wired connection between them |
| `generic_multi_device` | Two devices **physically wired together** (GPIO-to-GPIO). For peripheral loopback tests that need a direct electrical connection (I2S, analog DAC→ADC, etc.). | Two ESP32s with jumper wires between specific pins |
| `ethernet` | Single device with an Ethernet PHY/module (e.g. LAN8720) connected. | One ESP32 + Ethernet hardware |
| `psram` | Single device with SPI PSRAM. Used for targets where PSRAM is not standard. | One ESP32/S2/C5 board with PSRAM |
| `octal_psram` | Single device with **octal** SPI PSRAM (higher bandwidth). ESP32-S3 WROOM-1 modules use octal PSRAM. | One ESP32-S3 board with octal PSRAM |
| *(none)* | Default — generic runner with a single device and serial access. No special peripherals, WiFi, or multi-device setup. | One ESP32 + USB serial |

**`tags` vs `soc_tags`:**

There are two ways to assign runner tags in `ci.yml`:

- **`tags`** (list) — Applied to **every** target uniformly. Use when the runner requirement is the same for all SoCs (e.g., all need WiFi or all need two devices).

```yaml
tags:
  - wifi_router
```

- **`soc_tags`** (dict keyed by SoC) — Applied **per target**. Use when different SoCs need different runner capabilities. SoCs not listed get no extra tags (default runner).

```yaml
soc_tags:
  esp32:
    - psram
  esp32s3:
    - octal_psram
```

Both fields can coexist in the same `ci.yml`. The job generator (`gen_hw_jobs.py`) merges them into a single tag set per target — global `tags` are combined with any matching `soc_tags` entry for that SoC. For example, if a test has `tags: [wifi_router]` and `soc_tags: {esp32s3: [octal_psram]}`, then ESP32-S3 jobs get both `wifi_router` and `octal_psram` tags, while other SoCs get only `wifi_router`.

Notes:
- Set `ESPPORT` to the DUT's console port, preferably a stable device path such as `/dev/serial/by-id/...` where the runner exposes one. Single-device tests use `ESPPORT`, then `ESPPORT1`, then `/dev/ttyUSB0`. Erase, upload, and monitoring all use that port; a USB Serial/JTAG interface that can flash the board may not carry the sketch's UART output.
- Multi-device tests (`two_duts`, `generic_multi_device`) use `ESPPORT1` and `ESPPORT2` for the two distinct console ports. Without any port configuration, the defaults are `/dev/ttyUSB0` and `/dev/ttyUSB1`.
- If the same fixture repeatedly fails flash verification, check the board, USB cable, and power. Verify repeated writes with the runner's esptool and the job's binaries before returning the fixture to service. Flash verification stays enabled.
- The GitLab fetch job collects Python packages alongside `yq`; hardware jobs install the packages from that artifact without querying PyPI.

#### Performance test result format

Performance tests under `tests/performance/` write result JSON files that the report generator (in `tests_results.yml`) aggregates and displays. All result files must use this format so CPU, memory, LoRa, BLE, WiFi throughput, etc. can be shown in one report.

**Required format:** A single JSON object:

```json
{
  "test_name": "string",
  "runs": 123,
  "settings": "key1=value1,key2=value2",
  "metrics": [
    { "name": "metric_id", "value": 123.45, "unit": "Unit" }
  ]
}
```

| Field       | Required | Description |
|------------|----------|-------------|
| `test_name`| Yes      | Short identifier (e.g. `coremark`, `wifi_throughput`). |
| `runs`     | Yes      | Number of runs used to compute averages. |
| `settings` | No       | Optional. String encoding test configuration. Use `key=value` pairs separated by commas. Examples: `cores=2`, `digits=16384`, `copies=50000,max_test_size=65536`. No spaces. If omitted or empty, the report shows only "N runs:" under the chip. |
| `metrics`  | Yes      | Array of metric objects. Each has `name` (string), `value` (number). `unit` is optional (string, e.g. `points`, `KB/s`, `ms`, `Mbps`); default `""`. |

Pass/fail/error status is determined from the JUnit XML results (same as validation tests), not from the result JSON. The report shows :white_check_mark: (success), :x: (failure), or :fire: (error) next to each target. If a test fails before producing a result JSON, it still appears in the report with the appropriate failure/error symbol.

- **Simple tests** (one main number): one element in `metrics` (e.g. score or time).
- **Multi-metric tests** (e.g. memory bandwidth at several sizes): one element per (operation, size, variant); use a `name` like `memcpy_32_system_avg_rate` or `throughput_tx_1024_avg_rate`.

The report generator only accepts this format.

**File location and naming:** Result files must be named `result_<test_name><optional_index>.json` (e.g. `result_coremark0.json`, `result_ramspeed1.json`) and placed under a path that includes the **target** (e.g. `esp32`, `esp32c5`), e.g. `tests/performance/<test_name>/<target>/result_*.json`, so the report can group by target and test.

**Examples:** CoreMark → `{"test_name":"coremark","runs":3,"settings":"cores=2","metrics":[{"name":"avg_score","value":746.97}]}`. Memory tests → multiple metrics with `name`, `value`, and optional `unit` (e.g. `KB/s`, `ms`). The report generator aggregates multiple result files by target and test: it sums `runs` and computes the average of each metric.

### Multi-Device (Multi-DUT) Tests

Some tests require two physical devices (e.g., BLE server/client, WiFi AP/client). These are defined using the `multi_device` field in `ci.yml`, where each entry points to a sketch directory for that device.

> **Important:** Each DUT **must** have its own sketch in a separate subdirectory. The CI does not support multi-DUT tests with a single sketch. The `multi_device` mapping in `ci.yml` is mandatory and each value must correspond to a subdirectory containing `<name>/<name>.ino`. Without this, `build_multi_device_test` in `tests_build.sh` will fail. The `two_duts` or `generic_multi_device` tags alone only select a runner with two devices — they do NOT handle building or flashing firmware.

**Example `ci.yml` for a two-device test:**
```yaml
tags:
  - two_duts

multi_device:
  device0:
    sketch: coordinator
    fqbn_append: PartitionScheme=zigbee,ZigbeeMode=zigbee_zczr
  device1:
    sketch: end_device
    fqbn_append: PartitionScheme=zigbee,ZigbeeMode=zigbee_ed

platforms:
  wokwi: false
  qemu: false
```

This expects `coordinator/coordinator.ino` and `end_device/end_device.ino` to exist as subdirectories of the test.

**`multi_device` value format:**

Each device entry can be either:
- A **scalar** (just the sketch directory name): `device0: sender`
- A **map** with `sketch` (required) and `fqbn_append` (optional): useful when devices need different compile-time options (e.g., different Zigbee roles or partition schemes)

A per-device `fqbn_append` is merged on top of the test's top-level `fqbn_append` for that device's build only, so a device adds to the options shared by the whole test and overrides only the menu keys it sets itself. It takes the same forms as the top-level field, including the per-target map.

**How it works:**
- `tests_build.sh` builds each device sketch separately and stores artifacts under `~/.arduino/tests/<target>/<test>/<sketch>/build.tmp`.
- `tests_run.sh` assembles multiple build directories and ports using `|` separators, then runs pytest with `--count` and `--embedded-services` for each DUT.
- Only **2 devices** are supported currently.
- **Hardware only**: multi-device tests are blocked for Wokwi and QEMU.
- Set ports via `ESPPORT1` and `ESPPORT2` (single-device tests can use `ESPPORT`).

**Mixed-target multi-DUT (`-t a|b`):**

Pipe-separated `-t` assigns a different SoC to each DUT (device0|device1). Comma still means independent same-target jobs.

| `-t` value | Meaning |
|---|---|
| `esp32s31` | Same-target: both DUTs use esp32s31 |
| `esp32s31,esp32c6` | Two independent same-target jobs |
| `esp32s31\|esp32c6` | One mixed job: dut0=esp32s31, dut1=esp32c6 |

Binaries stay under the existing per-SoC paths — there is no new layout. Building with `-t esp32s31,esp32c6` or `-t esp32s31|esp32c6` both produce:

```
~/.arduino/tests/esp32s31/<test>/<sketch>/build.tmp
~/.arduino/tests/esp32c6/<test>/<sketch>/build.tmp
```

Running with `-t esp32s31|esp32c6` picks those artifacts and passes `--target esp32s31|esp32c6` to pytest-embedded. Pipe is only valid for multi-device tests.

#### Shared Test Support for 1-DUT and Multi-DUT Suites in `tests/conftest.py`

`tests/conftest.py` provides two shared mechanisms: automatic flash-once, which applies to every multi-DUT run that uses `dut` and to single-DUT selector tests, and fixtures for the suites that use the selector protocol in `tests/validation/common/test_selector.h`, with one DUT or with two DUTs (`bt_classic`, `ble_audio`, and `ble`).

##### Automatic Flash-Once

When flash-once applies, the DUTs of a suite are flashed for the first test only. Later tests with the same binaries skip flashing and rely on the reset done by the `dut` teardown and setup. Since `tests_run.sh` runs every `test_*.py` file of a suite in one pytest run, a suite split across several files is flashed once for the whole run.

- **When it applies:** the test must request the `dut` fixture and must not be marked `@pytest.mark.always_flash`. With `--count` greater than 1, this covers every multi-DUT test. With `--count 1`, it covers only selector tests, meaning tests that request `selector_dut` or `case`, and tests marked `@pytest.mark.flash_once`.
- **Single-DUT result:** with `--count 1`, `skip_autoflash` stays a scalar. A later test with a recorded key gets `True`, not a tuple.
- **Cache key:** the session records each flashed binary under `(suite directory, app_path, build_dir)`. A test whose key is already recorded skips flashing, while a different suite or a different binary is still flashed. A binary is recorded only after `dut` setup finished without error.
- **Explicit skip:** `--skip-autoflash y` is always honored. Flash-once never overrides it.
- **Opt out:** `@pytest.mark.always_flash` makes one test flash again.
- **Unaffected tests:** single-DUT tests that do not use the selector fixtures and are not marked `flash_once`, such as `hello_world`, keep the stock pytest-embedded `skip_autoflash` behavior and are flashed before every test. Host-only tests that do not request `dut` never touch a DUT.

##### Selector Fixtures

Selector suites drive one DUT (`--count 1`) or two DUTs (`--count 2`, as in the `bt_classic`, `ble_audio`, and `ble` suites) that speak the protocol in `tests/validation/common/test_selector.h`. Each DUT prints `BOOT_READY` at boot, then accepts newline terminated commands (`NAME`, `RESET`, `RUN`). A running case ends when the host sends `CASE_DONE`, after which the DUT prints `RESULT <case> PASS|FAIL|SKIP [reason]`.

A test in these suites requests the fixtures it needs as normal arguments:

| Fixture | Description |
|---|---|
| `selector_dut` | The single DUT of a 1-DUT selector test, already booted and reset. Only available with `--count 1` |
| `server` | The server DUT (`dut[0]`) of a 2-DUT selector test, already booted, named, and reset. Only available with `--count 2` |
| `client` | The client DUT (`dut[1]`) of a 2-DUT selector test, already booted, named, and reset. Only available with `--count 2` |
| `case` | The `CaseOutcome` of the running case, for 1-DUT and 2-DUT tests. A test that finds a feature unsupported sets `case.skipped = True` or calls `case.skip()` |

All four fixtures are lazy and share the internal `_active_case` fixture, which sets up `dut_pair` and prepares one case for the test. A 1-DUT test can also request the plain `dut` fixture together with `case`, as in `def test_foo(dut, case):`. Requesting `selector_dut` with a `--count` other than 1, or `server` or `client` with a `--count` other than 2, raises `pytest.UsageError`, and so does any `--count` other than 1 or 2 in `dut_pair`.

`NAME <prefix>_<suffix>` is sent to both DUTs of a 2-DUT suite. A 1-DUT suite does not receive `NAME` by default, and can opt in by setting `"send_name": True` in its suite settings in `tests/conftest.py`. The `BOOT_READY` check accepts empty `stack` and `addr` values, so non-BT sketches that pass empty strings to `testSelectorPrintReady()` match as well.

##### Case Lifecycle

The firmware case name is the test name without the `test_` prefix. The `pytest_runtest_call` hook wraps the test body and drives the case:

1. **Setup:** requesting `selector_dut`, `server`, `client`, or `case` runs `dut_pair`, which waits for `BOOT_READY`, sends `NAME` when enabled, sends `RESET`, and creates `_active_case`.
2. **Start:** the hook sends `RUN <case>` to every DUT and waits for `BEGIN <case>`.
3. **Body:** pytest runs the test body, which talks to the DUT or DUTs and may mark `case` as skipped.
4. **Done:** the hook always sends `CASE_DONE` to every DUT, also when the body raised.
5. **Verify:** when the body passed, the hook reads `RESULT <case>` from every DUT, checks the BLE stack error logs for the `ble` suite, applies the skip policy of the suite, and records `PASS`, `FAIL`, or `SKIP` as a JUnit property.

Because start, done, and verify all run inside the call phase, a firmware `FAIL` or a forbidden skip is reported as a test failure, not as a pytest teardown error.

`@pytest.mark.case(...)` accepts keyword options only:

| Option | Default | Description |
|---|---|---|
| `name` | Test name without `test_` | Run a different firmware case |
| `skip_reason` | `None` | Reason recorded when the test sets `case.skipped` |
| `result_timeout` | Suite default (30 s for `bt_classic`, 60 s otherwise) | Seconds to wait for each `RESULT` line |

Tests that request none of `selector_dut`, `server`, `client`, and `case` never create `_active_case`, so the hook passes them straight through. Plain single-DUT tests, such as `hello_world`, and other multi-DUT suites, such as `esp_now`, `wifi_ap`, or `ble_dual_role`, are therefore unaffected.

**Test Execution:**
The test runner (`tests_run.sh`) automatically:
- Checks requirements against built sdkconfig
- Skips tests that don't meet requirements
- Installs required libraries
- Configures platform-specific parameters
- Retries failed tests once
- Generates JUnit XML reports

---

#### Platform Comparison

| Platform | Speed | Coverage | Hardware | Use Case |
|----------|-------|----------|----------|----------|
| **QEMU** | Fastest | Basic | Emulated | Quick validation |
| **Wokwi** | Fast | Wide | Simulated | Peripheral testing |
| **Hardware** | Slower | Complete | Real | Final validation |

**Combined Strategy:**
All three platforms complement each other:
- QEMU provides quick feedback for basic issues
- Wokwi tests peripheral interactions without hardware constraints
- Physical hardware validates real-world behavior

This multi-platform approach ensures comprehensive testing while maintaining reasonable CI execution times.

### IDF Component Build (`build_component.yml`)

**Trigger:**
- Push to `master` or `release/*` branches
- Pull requests modifying:
  - `cores/**`
  - `libraries/**/*.cpp`
  - `libraries/**/*.c`
  - `libraries/**/*.h`
  - `idf_component_examples/**`
  - `idf_component.yml`
  - `Kconfig.projbuild`
  - `CMakeLists.txt`
  - `variants/**`
  - `.github/workflows/build_component.yml`
  - `.github/scripts/check-cmakelists.sh`
  - `.github/scripts/on-push-idf.sh`
  - `.github/scripts/sketch_utils.sh`
  - `.github/scripts/get_affected.py`
  - `.github/scripts/socs_config.sh`
  - `!*.md`
  - `!*.txt`
  - `!*.properties`
- Manual workflow dispatch with customizable IDF versions/targets

**Purpose:** Ensure Arduino core works correctly as an ESP-IDF component

**Inputs (Manual Dispatch):**
- `idf_ver`: Comma-separated IDF branches (default: "release-v5.5")
- `idf_targets`: Comma-separated targets (default: empty = use version-specific defaults)

**Default Matrix (PRs/Pushes):**
- Versions: `release-v5.3`, `release-v5.4`, `release-v5.5`
- Targets: derived from `get_targets_for_idf_version()` unless overridden

**Jobs:**

##### 1. `cmake-check`
**Runs on:** Ubuntu-latest

**Purpose:** Validate CMakeLists.txt completeness

**Steps:**
1. Checkout repository
2. **Run check script**:
   ```bash
   bash ./.github/scripts/check-cmakelists.sh
   ```

**Check Process:**
The script compares source files found in the repository against files listed in `CMakeLists.txt`. It uses cmake's trace feature to extract the source list, then diffs against actual files. Any mismatch causes the check to fail.

**Why Important:**
ESP-IDF's CMake-based build system requires explicit source file listing. Missing files won't compile, extra files indicate stale CMakeLists.txt. This check prevents both issues.

##### 2. `check-examples`
**Runs on:** Ubuntu-latest

**Purpose:** Ensure `idf_component_examples/` matches `idf_component.yml` declarations

**Steps:**
1. Checkout repository
2. Compare folders in `idf_component_examples/` with `idf_component.yml` entries

##### 3. `set-matrix`
**Runs on:** Ubuntu-latest

**Purpose:** Generate IDF version × target matrix

**Steps:**
1. Install universal-ctags
2. Checkout repository (fetch-depth: 2)
3. Get changed files
4. **Check official variants** - Calls `check_official_variants.sh` with `IDF_COMPONENT_TARGETS`
5. **Get affected examples** - Runs `get_affected.py --component`
6. Upload affected examples and debug artifacts
7. **Generate matrix combinations**:

**Matrix Generation Process:**
The script sources `socs_config.sh` and creates combinations of IDF versions and targets. It uses the centralized `get_targets_for_idf_version()` function to get version-specific target lists unless manual inputs override them. This generates a JSON matrix with entries like `{idf_ver: "release-v5.5", idf_target: "esp32c3"}`.

**Outputs:**
- `should_run` - Based on official variant check
- `matrix` - JSON with IDF version × target combinations
- `should_build` - Based on affected examples

The resulting matrix includes all combinations of supported IDF versions and their respective targets. For example, v5.3 might have 8 targets while v5.5 has 10 (including esp32c5 and esp32c61).

##### 4. `build-esp-idf-component`
**Runs on:** Ubuntu-latest

**Conditions:**
- `needs.set-matrix.outputs.should_run == 'true'`
- `needs.set-matrix.outputs.should_build == '1'`

**Container:** `espressif/idf:${{ matrix.idf_ver }}`

**Matrix:** From `set-matrix` output

**Steps:**
1. **Checkout as component**:
   - Path: `components/arduino-esp32`
   - With submodules: recursive

2. **Setup jq and yq**:
   - jq: For JSON parsing
   - yq: For YAML parsing (ci.yml files)

3. **Download affected examples**

4. **Build examples**:
   ```bash
   export IDF_TARGET=${{ matrix.idf_target }}
   ./components/arduino-esp32/.github/scripts/on-push-idf.sh affected_examples.txt
   ```

**Build Process:**
For each affected example, the script checks if the current target is supported (via ci.yml), applies target-specific sdkconfig defaults if available, then uses ESP-IDF's standard build commands (`idf.py set-target` and `idf.py build`).

5. **Upload sdkconfig files** (on failure):
   - Artifact: `sdkconfig-{idf_ver}-{idf_target}`
   - Helps debug configuration issues

**Why Multiple IDF Versions:**
- Ensures compatibility across ESP-IDF releases
- Catches breaking changes early
- Supports users on different IDF versions

**Concurrency:**
- Group: `build-component-{pr_number or ref}`
- Cancel in progress: Yes

### Board Validation (`boards.yml`)

**Trigger:**
- Pull requests modifying:
  - `boards.txt`
  - `libraries/ESP32/examples/CI/CIBoardsTest/CIBoardsTest.ino`
  - `.github/workflows/boards.yml`

**Purpose:** Validate new or modified board definitions

**Jobs:**

##### 1. `find-boards`
**Runs on:** Ubuntu-latest

**Purpose:** Identify boards that changed in the PR

**Steps:**
1. Checkout repository
2. **Get board name** from PR changes:
   ```bash
   bash .github/scripts/find_boards.sh new ${{ github.repository }} ${{ github.base_ref }} --output-format=matrix
   ```

**Detection Logic:**
The script fetches `boards.txt` from the base branch, diffs it against the PR `boards.txt`, and extracts board IDs from added/removed lines. Only boards that are new or have changed definitions are flagged for testing. Output format is selected with `--output-format` (`matrix` → `{"fqbn":[...]}` for the job matrix).

**Outputs:**
- `fqbns` - JSON matrix object of board FQBNs to test (`{"fqbn":[...]}`)

##### 2. `test-boards`
**Runs on:** Ubuntu-latest

**Conditions:** Only if `find-boards.outputs.fqbns != ''`

**Matrix:** FQBNs from find-boards job

**Steps:**
1. Checkout repository

2. **Validate board definition** using `validate_board.sh` script

**Validation Checks:**
- Required properties exist:
  - `{board}.name`
  - `{board}.upload.tool`
  - `{board}.upload.maximum_size`
  - `{board}.build.mcu`
  - `{board}.build.core`
  - `{board}.build.variant`
  - `{board}.build.board`
- Build options are valid
- Upload configurations are correct
- Memory sizes are reasonable
- Variant directory exists

3. **Get libs cache** (same as other workflows)

4. **Compile test sketch**:
   - Uses `P-R-O-C-H-Y/compile-sketches` action
   - Sketch: `libraries/ESP32/examples/CI/CIBoardsTest/CIBoardsTest.ino`
   - FQBN: `${{ matrix.fqbn }}`
   - Warnings: all

**Test Sketch Features:**
- Includes common libraries (WiFi, BLE, etc.)
- Tests board-specific features
- Validates pin definitions
- Checks variant configuration

### Library Tests (`lib.yml`)

**Trigger:**
- Pull requests with `lib_test` label
- Schedule: Weekly on Sunday at 4:00 AM UTC

**Purpose:** Test Arduino core compatibility with popular external libraries

**Jobs:**

##### 1. `gen-matrix`
**Runs on:** Ubuntu-latest

**Purpose:** Generate matrix of targets from centralized config

**Steps:**
1. Checkout repository
2. **Generate matrix** by sourcing `socs_config.sh` and creating JSON entries for each target in `BUILD_TEST_TARGETS`, pairing each SoC with its corresponding FQBN

**Outputs:**
- `matrix` - JSON with target and FQBN for each SoC

**Why All Targets:** External libraries should work on all supported SoCs

##### 2. `compile-sketch`
**Runs on:** Ubuntu-latest

**Matrix:** From gen-matrix output (one job per SoC)

**Steps:**
1. Checkout repository

2. **Compile external library sketches**:
   - Uses `P-R-O-C-H-Y/compile-sketches` action
   - Target: `${{ matrix.target }}`
   - FQBN: `${{ matrix.fqbn }}`
   - Library list: `.github/workflows/lib.json`
   - Enables delta reports (size comparison)
   - Enables warnings report

**lib.json Contents:**
The file lists popular Arduino libraries with their names, which examples to test (regex pattern or specific list), and version constraints. This ensures compatibility testing with commonly-used external libraries.

3. **Upload artifacts**:
   - Name: `libraries-report-{target}`
   - Contains: Compile results and size data

##### 3. `report-to-file`
**Runs on:** Ubuntu-latest

**Conditions:**
- Only on scheduled runs (not PRs)
- After compile-sketch completes

**Purpose:** Archive library test results to gh-pages

**Steps:**
1. Checkout gh-pages branch
2. Download all library report artifacts
3. **Generate report**:
   - Uses `P-R-O-C-H-Y/report-size-deltas` action
   - Input: All sketch reports
   - Output: `LIBRARIES_TEST.md`
4. Append GitHub Action link
5. Commit and push to gh-pages

**Report Contents:**
- Library compatibility status
- Sketch sizes per SoC
- Size changes over time
- Compilation warnings/errors

##### 4. `upload-pr-number`
**Conditions:** Only on PRs with `lib_test` label

**Purpose:** Store PR number for status updates

**Concurrency:**
- Group: `libs-{pr_number or ref}`
- Cancel in progress: Yes

### All Boards Test (`allboards.yml`)

**Trigger:** Repository dispatch event with type `test-boards`

**Purpose:** Test all board definitions (not just new ones)

**Use Case:** Manually triggered for comprehensive validation before release

**Jobs:**

##### 1. `find-boards`
**Steps:**
- Lists all boards from `boards.txt`
- Uses `find_boards.sh all --output-format=array`
- Skips boards in `SKIP_LIB_BUILD_SOCS`

##### 2. `setup-chunks`
**Purpose:** Divide boards into chunks for parallel testing
- Maximum 15 chunks
- Distributes boards evenly

##### 3. `test-boards`
**Matrix:** Chunks from setup-chunks
- Validates each board
- Compiles test sketch
- Same process as `boards.yml`

### Documentation (`docs_build.yml`, `docs_deploy.yml`)

**Trigger:**
- `docs_build.yml`:
  - Push to `master` or `release/v2.x` (docs or workflow file changes)
  - Pull requests modifying `docs/**` or the workflow file
- `docs_deploy.yml`:
  - `workflow_run` after **Release ESP32 Arduino package**
  - Push to `master` or `release/v2.x` when docs change

**Purpose:** Build and deploy Sphinx documentation to the production docs server

**Jobs:**

##### `docs_build.yml`
1. Setup Python with Sphinx
2. Install documentation dependencies
3. Build HTML from RST files
4. Check for warnings/errors
5. Upload built docs as an artifact

##### `docs_deploy.yml`
**Conditions:** Only runs in `espressif/arduino-esp32`

1. Build docs
2. Deploy to production server using `DOCS_*` secrets
3. Publishes to the configured docs URL

### Release (`release.yml`)

**Trigger:** `workflow_dispatch` only (manual)

**Inputs:**

| Input | Description | Default |
|-------|-------------|---------|
| `version` | Release version, bare semver (e.g. `3.3.10`, no `v` prefix) | required |
| `prerelease` | Mark release as prerelease | `false` |
| `ref` | Git branch to build and tag from (not a SHA or tag) | `master` |
| `dry-run` | Build, upload to a temporary draft release, run tests, then delete the draft; skip tag/publish/promote | `true` |

**Tag naming:** Git tags and GitHub `tag_name` use bare versions (`3.3.10`), not `v3.3.10`.

**Purpose:** Build packages, validate installs, then create tag + release and publish package JSONs.

#### Job graph

| Job | dry-run `true` | dry-run `false` |
|-----|----------------|-----------------|
| `build` | yes | yes |
| `create-draft-release` | yes (unique `VERSION-dry-run-RUN_ID` tag) | yes |
| `generate-test-json` | yes | yes |
| `test-pre-release` | yes (install from draft release when JSON has GitHub URLs) | yes |
| `cleanup-draft-release` | yes (always deletes draft) | only if pre-release tests fail |
| `publish-release` | no | yes |
| `upload-candidate-json` | no | yes (one gh-pages commit to `release-staging/`) |
| `test-post-release` | no | yes (install from `release-staging/`) |
| `promote-release` | no | yes (staging → root, hosted bins; one gh-pages commit) |
| `upload-idf-component` | no | yes (`workflow_call` after promote; checkout the version tag, verify tagged SHA) |
| `rollback-release` | no | only if post-release tests fail |
| `notify-discord` | no | yes (after promote) |

#### Pipeline (full release, `dry-run: false`)

1. **`build`** — `release/build-packages.sh`: core ZIP/XZ, per-SoC lib ZIPs, `manifest.json`, hosted bins → workflow artifacts
2. **`create-draft-release`** — `release/github-release.sh draft`: upload assets to a draft GitHub release
3. **`generate-test-json`** — `release/generate-package-json.sh` (`JSON_MODE=final`, merged index)
4. **`test-pre-release`** — matrix: install merged JSON from draft release + compile + mock upload (arduino-cli + IDE v1)
5. **`publish-release`** — `release/github-release.sh tag` + `publish` (creates git tag)
6. **`upload-candidate-json`** — regenerate final JSONs, `github-release.sh candidate` → one gh-pages commit to `release-staging/`
7. **`test-post-release`** — matrix: install-only from `release-staging/` gh-pages URLs
8. **`promote-release`** — `github-release.sh promote`: one gh-pages commit (root JSONs, remove `release-staging/`, new hosted bins)
9. **`upload-idf-component`** — `workflow_call` of `upload-idf-component.yml` after promote succeeds (tag is stable; checkout the version tag and verify it matches the tagged SHA). Manual `workflow_dispatch` can pass only `tag`.
10. **`notify-discord`** — post GitHub-style release card to Discord (`DISCORD_WEBHOOK_URL` secret, `/github` suffix)

On pre-release test failure, `cleanup-draft-release` deletes the draft release (no tag created). On post-release test failure, `rollback-release` deletes `release-staging/`, the published release, and the git tag.

#### Scripts (`.github/scripts/release/`)

| Script | Role |
|--------|------|
| `common.sh` | Shared helpers (version, merge, GitHub API, test utilities) |
| `build-packages.sh` | Build archives + `manifest.json` (no GitHub upload) |
| `generate-package-json.sh` | Package JSON (`JSON_MODE=test\|final`, `DRY_RUN`) |
| `github-release.sh` | Subcommands: `draft`, `publish`, `candidate`, `promote`, `rollback`, `delete` |
| `notify-discord.sh` | Post release notification to Discord after promote |
| `test-package-install.sh` | Subcommands: `pre`, `post` |

#### Local validation (one script)

Equivalent to workflow `dry-run: true`:

```bash
# Next patch after latest tag (e.g. 3.3.9 → 3.3.10)
bash .github/scripts/ci_testing/release_validation.sh

# Explicit version
bash .github/scripts/ci_testing/release_validation.sh 3.3.10
```

**Prerequisites:** git, python3, curl, zip, jq, arduino-cli (installed by script), network for lib-builder download.

#### Other manual test scripts

| Script | Purpose |
|--------|---------|
| `ci_testing/test_ide_v1_docker.sh` | IDE v1 install/compile via Docker (linux/windows containers) |
| `ci_testing/test_mock_bootloader.py` | flasher.py + socket:// integration (protocol tests in [esp32-mock-bootloader](https://github.com/espressif/esp32-mock-bootloader)) |
| `ci_testing/test_find_boards.py` | Local unit tests for `find_boards.sh` (all/new/official + formats) |
| `ci_testing/mock_upload_validation.sh` | Local wrapper for `test-mock-upload.sh` |
| `test-mock-upload.sh` | PR/push mock upload CI entry (cli + builder) |
| `mock_upload_lib.sh` | Mock upload helpers (bootloader, twice-upload, logging) |
| `arduino_headless.sh` | Headless arduino-nightly / IDE 1.x runner for CI |
| `install-arduino-builder.sh` | arduino-nightly tree for headless builder upload |
| [esp32-mock-bootloader](https://github.com/espressif/esp32-mock-bootloader) | PyPI package: mock ROM bootloader (`esp32-mock-bootloader` CLI) |

#### Failure handling

- **Dry-run:** draft release is always deleted after pre-release tests (pass or fail); no tag is created
- **Pre-release test fails (full release):** draft release deleted; no tag
- **Publish/promote fails:** manual cleanup of tag/release may be needed
- **Post-release test fails:** `rollback-release` deletes `release-staging/`, release, and tag; version-bump commit on `master` is not reverted

**Optional S3 Upload:** `ENABLE_S3=true` with `S3_BUCKET_*` vars (not wired in current workflow; libs go to GitHub release)

### Size Reporting (`publishsizes.yml`)

**Trigger:**
- `workflow_run` after **Compilation Tests** (PRs)
- Manual dispatch with inputs:
  - `pr_number` (required): uses the latest completed **Compilation Tests** run for the PR head commit
  - `baseline_branch` (optional): `master` or `release/*` (including `release/v2.x`) to compare against; empty uses the PR base branch. The report heading names that branch.
  - `update_comment` (optional, default `false`): if true, update the existing comment with that heading; if false, post a new comment. Automatic `workflow_run` jobs always update.

**Purpose:** Post compile size comparison comment to PR. Every `master` and `release/*` branch uses the same baseline path (`size_test/<branch>/` on gh-pages), saved automatically on push.

**Jobs:**
1. Resolve the PR base branch (`master` or `release/*`) and download its compile results from gh-pages (`size_test/<branch>/cli_compile_*.json`). Skipped if no baseline exists yet for that branch (created on the next push to that branch). `sketch_costs.json` in that folder is ignored.
2. Download compile results from PR
3. Compare sizes
4. Generate markdown table
5. Post comment to PR showing:
   - Size changes per sketch
   - Percentage changes
   - Memory usage trends

### Pre-commit (`pre-commit.yml`, `pre-commit-status.yml`)

**Trigger:**
- Push to `master`
- Pull requests (opened/reopened/synchronize/labeled)
- Manual workflow dispatch

**Purpose:** Run code quality checks

**pre-commit.yml:**
- Runs pre-commit hooks
- Checks code formatting
- Validates file structure
- Ensures style guidelines
- PRs only run when labeled `Status: Pending Merge` or `Re-trigger Pre-commit Hooks`

**pre-commit-status.yml:**
- Reports pre-commit status to PR
- Can block merge if checks fail

### CodeQL Security (`codeql.yml`)

**Trigger:**
- Manual workflow dispatch
- Push to `master`
- Pull requests that touch source or workflow files (`**/*.{c,cpp,h,ino,py}` and `.github/workflows/*`)

**Purpose:** Security vulnerability scanning

**Steps:**
1. Initialize CodeQL
2. Autobuild C/C++ code
3. Perform security analysis
4. Upload results to Security tab

---

### Build Python Tools (`build_py_tools.yml`)

**Trigger:**
- Pull requests modifying:
  - `.github/workflows/build_py_tools.yml`
  - `tools/get.py`
  - `tools/espota.py`
  - `tools/flasher.py`
  - `tools/gen_esp32part.py`
  - `tools/gen_insights_package.py`
  - `tools/bin_signing.py`
  - `tools/zb_ota_image.py`

**Purpose:**
Automatically build cross-platform executables for Python tools when they're modified in a PR. This ensures the pre-compiled binaries stay in sync with source code changes.

**Important:** PRs that modify Python tools **must** use branches on `espressif/arduino-esp32` repository (not from forks). This is required because:
- The CI needs to sign binaries using organization secrets (Azure Key Vault)
- Compiled binaries must be pushed back to the PR branch
- Fork-based PRs don't have write access or secret access for security reasons

The workflow will fail with a helpful message if attempted from a fork.

**Permissions:**
- `contents: write` - For pushing built binaries
- `pull-requests: read` - For accessing PR information

**Jobs:**

#### 1. `find-changed-tools`
**Runs on:** Ubuntu-latest

**Purpose:** Detect which Python tools have been modified

**Steps:**
1. **Checkout repository**:
   - Fetch depth: 2
   - Checks out PR branch
   - Fails with helpful message if using a fork (requires branch in main repo)

2. **Verify Python Tools Changed**:
   - Uses `tj-actions/changed-files@v46.0.1`
   - Checks for changes in specific tool files
   - Outputs: `any_changed`, `all_changed_files`

3. **List changed files** for visibility in logs

**Outputs:**
- `any_changed` - Boolean indicating if any tools changed
- `all_changed_files` - Space-separated list of changed tool paths

#### 2. `build-pytools-binaries`
**Runs on:** Multi-platform matrix

**Conditions:** Only if `find-changed-tools.outputs.any_changed == 'true'`

**Matrix Strategy:**
- **Platforms:**
  - `windows-latest` - Windows 64-bit
  - `macos-latest` - macOS (Intel/Apple Silicon universal)
  - `ubuntu-latest` - Linux AMD64
  - `ubuntu-24.04-arm` - Linux ARM64

**Platform-Specific Configuration:**
```
windows-latest:   TARGET: win64,      EXTEN: .exe,  SEPARATOR: ;
macos-latest:     TARGET: macos,      EXTEN: (none), SEPARATOR: :
ubuntu-latest:    TARGET: linux-amd64, EXTEN: (none), SEPARATOR: :
ubuntu-24.04-arm: TARGET: arm,        EXTEN: (none), SEPARATOR: :
```

**Environment:**
- `DISTPATH: pytools-{TARGET}` - Output directory for built binaries
- `PIP_EXTRA_INDEX_URL: https://dl.espressif.com/pypi` - ESP-specific packages

**Steps:**

1. **List changed tools**:
   - Parses `all_changed_files` from previous job
   - Extracts tool names (removes `tools/` prefix and `.py` extension)
   - Sets `CHANGED_TOOLS` environment variable

2. **Checkout repository**:
   - Uses `TOOLS_UPLOAD_PAT` token (for push permissions)
   - Checks out PR branch

3. **Set up Python 3.8**:
   - Uses older Python for maximum compatibility
   - Ensures binaries work on older systems

4. **Install dependencies**:
   - Upgrades pip
   - Installs: `pyinstaller`, `requests`, `cryptography`

5. **Build with PyInstaller**:
   - For each changed tool:
     - Runs: `pyinstaller --distpath ./{DISTPATH} -F --icon=.github/pytools/espressif.ico tools/{tool}.py`
     - `-F`: Single-file executable
     - `--icon`: Espressif icon for branding
   - Outputs to platform-specific directory

6. **Sign binaries** (Windows only):
   - Uses `espressif/release-sign` action
   - Azure Key Vault signing for Windows executables
   - Secrets required:
     - `AZURE_CLIENT_ID`
     - `AZURE_CLIENT_SECRET`
     - `AZURE_TENANT_ID`
     - `AZURE_KEYVAULT_URI`
     - `AZURE_KEYVAULT_CERT_NAME`
   - Ensures Windows SmartScreen doesn't flag binaries

7. **Test binaries**:
   - For each changed tool:
     - Runs: `./{DISTPATH}/{tool}{EXTEN} -h`
   - Verifies binary executes and shows help
   - Catches obvious build failures

8. **Push binary to tools** (Windows only):
   - Copies Windows executable to `tools/{tool}.exe`
   - Calls `upload_py_tools.sh` script
   - Commits and pushes to PR branch
   - Only Windows binaries are committed (Linux/macOS built on user machines)

**Windows Signing Notes:**
- Signing runs only on the Windows matrix job and uses Azure Key Vault credentials.
- Signed `.exe` artifacts are uploaded and the Windows binaries are committed back to the PR branch.

9. **Archive artifact**:
   - Uploads built binaries as GitHub Actions artifacts
   - Artifact name: `pytools-{TARGET}`
   - Available for download and testing

**Why Only Windows Binaries Committed:**
- Windows users typically don't have Python installed
- Linux/macOS users often have Python available
- Reduces repository size
- Windows binaries require signing (most complex)

**Fail-Fast:** False - All platforms build independently

**Use Case:**
When a developer modifies `tools/espota.py` and creates a PR, this workflow automatically:
1. Detects the change
2. Builds `espota.exe` for Windows (x64), macOS, and Linux (amd64, arm64)
3. Signs the Windows binary
4. Tests all binaries
5. Commits `espota.exe` to the PR
6. Uploads all platform binaries as artifacts

This ensures the pre-compiled tools stay in sync with source code, and Windows users get properly signed executables that won't trigger security warnings.

### Backlog Bot (`backlog-bot.yml`)

**Trigger:**
- Manual workflow dispatch (supports `dry-run` input)

**Purpose:** Manage stale issues and keep the backlog tidy

**Behavior (backlog-cleanup.js):**
- Processes **issues only** (pull requests are skipped)
- Skips issues with exempt labels
- Adds **Move to Discussion** label to `Type: Question`
- Closes issues with `Status: Awaiting Response` or no assignees after 90+ days of inactivity
- Posts a friendly reminder on stale assigned issues (at most once every 7 days)

**Permissions:** `issues: write`, `discussions: write`, `contents: read`

---

## Scripts

### Core Scripts

#### `socs_config.sh`
**Purpose:** Central configuration for all SoC definitions

**Contains:**
- All SoC target lists
- Helper functions for SoC operations
- IDF version mappings
- QEMU architecture mappings

**Usage:** Sourced by all other scripts and workflows

#### `check_official_variants.sh`
**Purpose:** Determine if workflow should run based on variant changes

**Usage:**
```bash
bash .github/scripts/check_official_variants.sh \
  "${{ github.event_name }}" \
  "BUILD_TEST_TARGETS" \
  ${{ steps.changed-files.outputs.all_changed_files }}
```

**Logic:**
- Always run if not a PR (including empty commits — no path diff)
- Check if any official variant files changed
- Check if any non-variant files changed
- Skip only if PR changes non-official variants exclusively, or a PR has no changed files

### Build Scripts

#### `on-push.sh`
**Purpose:** Build sketches for push workflow

**Features:**
- Builds all targets from `BUILD_TEST_TARGETS`
- Linux: consumes a pre-assigned `chunk_N.txt` (`-i N -m 1`) so `sketch_utils.sh chunk_build` does not re-slice by count. `-i` is the size-report index (`cli_compile_N.json`).
- Windows/macOS: still build the hardcoded preset sketches
- Generates compile size reports
- Uses `sketch_utils.sh` for actual compilation

#### `sketch_utils.sh`
**Purpose:** Core Arduino sketch compilation utilities

**Functions:**
- `build_sketch` - Build a single sketch
- `chunk_build` - Build sketches in chunks
- `count` - Count sketches for chunking
- `check_requirements` - Validate sketch requirements
- `install_libs` - Install library dependencies

**Default FQBNs:**

When no explicit FQBN is provided via `ci.yml`, the following per-SoC defaults are used:

| SoC | Default FQBN |
|-----|-------------|
| ESP32 | `espressif:esp32:esp32:PSRAM=enabled` |
| ESP32-S2 | `espressif:esp32:esp32s2:PSRAM=enabled` |
| ESP32-S3 | `espressif:esp32:esp32s3:PSRAM=opi,USBMode=default` |
| ESP32-C3 | `espressif:esp32:esp32c3` |
| ESP32-C6 | `espressif:esp32:esp32c6` |
| ESP32-H2 | `espressif:esp32:esp32h2` |
| ESP32-P4 | `espressif:esp32:esp32p4:PSRAM=enabled,USBMode=hwcdc,ChipVariant=postv3` |
| ESP32-C5 | `espressif:esp32:esp32c5:PSRAM=enabled` |
| ESP32-S31 | `espressif:esp32:esp32s31:USBMode=default` |

> **Note:** `CDCOnBoot` on ESP32-P4 is **not** taken from `ci.yml`. After the FQBN is fully
> resolved (defaults, `fqbn_append`, explicit `fqbn:`, or `-fqbn`), `apply_cdc_on_boot_opt`
> overwrites it:
> - `CI=true`: `CDCOnBoot=default` (Disabled) so `Serial` maps to UART0 for hardware runners
> - Local: `CDCOnBoot=cdc` (Enabled) so `Serial` maps to `HWCDCSerial` (USB Serial/JTAG)
>
> Do not set `CDCOnBoot` in `ci.yml`; the environment overlay always wins.

### Test Scripts

#### `tests_matrix.sh`
**Purpose:** Generate test matrices for workflows

**Uses:** Sources `socs_config.sh` to create JSON matrices of targets and types

#### `tests_build.sh`
**Purpose:** Build test sketches

**Features:**
- Sources `socs_config.sh` for targets
- Builds tests with `arduino_cmake.py` by default, or Arduino CLI with `--arduino-cli`
- Supports multiple test types

#### `tests_run.sh`
**Purpose:** Run compiled tests on different platforms

**Platforms:**
- **hardware** - Physical devices
- **wokwi** - Wokwi simulator
- **qemu** - QEMU emulator

**Features:**
- Auto-detects QEMU architecture using `get_arch()`
- Supports retry on failure
- Generates JUnit XML reports

### Board Scripts

#### `find_boards.sh`
**Purpose:** Unified board FQBN discovery for CI

**Subcommands:**
- `all` — list all boards with `.tarch=` (skips `SKIP_LIB_BUILD_SOCS`)
- `new <owner/repo> <base_ref>` — boards changed vs base-branch `boards.txt`
- `official <owner/repo> <base_ref>` — same as `new`, filtered to `CORE_SOCS` board IDs (used by `upload-tests.yml`)

**Output format** (required): `--output-format=array|matrix` (`--format` alias)
- `array` → `["espressif:esp32:…", …]` (for `allboards.yml` chunking)
- `matrix` → `{"fqbn":[…]}` (for `boards.yml` matrix)

Writes `FQBNS` (and `BOARD-COUNT`) to `$GITHUB_ENV` when set.

**Local testing:** `python3 .github/scripts/ci_testing/test_find_boards.py`
For offline `new`/`official` runs, set `FIND_BOARDS_BASE_FILE` to a local base `boards.txt` (skips curl).

#### `validate_board.sh`
**Purpose:** Validate board definition completeness

### Utility Scripts

#### `get_affected.py`
**Purpose:** Intelligent affected files detection

**Features:**
- Analyzes dependencies between files
- Uses ctags for symbol mapping
- Determines which sketches need rebuilding
- Supports both Arduino and IDF component modes
- Does not slice sketches into chunks; that is `assign_chunks.py`

#### `assign_chunks.py`
**Purpose:** Pack affected sketches into Compilation Tests chunks

**Features:**
- Longest-processing-time (LPT) assignment from measured `warm_s` or `cold_s`. `gen-chunks` chooses the side with a Linux ccache lookup: matching key → warm, no key → cold.
- Reads `size_test/<branch>/sketch_costs.json` from gh-pages when present
- Falls back to in-repo `ci_chunking/fallback_costs.json` prefix weights
- Fallback numbers are **per-sketch totals** (sum of SoC wall times), not per-SoC. Seeded from Compilation Tests fill 40243089597 (0% ccache hits) and warm 40246412066 (100% hits). If gh-pages has only `cold_s` (or only `warm_s`), assignment scales that side by the default cold/warm ratio instead of ignoring it. OpenThread/Zigbee/USB/BluetoothSerial sit below the default because they compile fewer SoCs. `MatterOnNetworkEthernet` is cheap when warm (~59 s) but a fill outlier (~648 s).
- Writes `chunk_N.txt` plus `chunk_count` / `chunks` on `GITHUB_OUTPUT`
- Logs per-chunk predicted load, library mix, cost-source counts, and the heaviest sketches
- One sketch per chunk when `n <= MAX_CHUNKS`

#### `merge_sketch_costs.py`
**Purpose:** Merge per-sketch wall times into the gh-pages sibling `sketch_costs.json`

**Features:**
- Writes a sketch database (`warm_s` / `cold_s` per sketch). `last_updated` is a stamp of which side the last merge wrote (`warm` / `cold` / `mixed`); assignment still picks the side at runtime from the Linux ccache lookup
- Classifies the incoming run from `ccache -s` dumps only to choose which field to update
- A fill does not wipe warm times; mixed hit rates leave both sides unchanged

#### `install-*.sh`
**Purpose:** Install Arduino CLI, IDE, and core

#### Release Scripts (`.github/scripts/release/`)
- **`common.sh`** - Shared helpers (version, merge, GitHub API, test utilities)
- **`build-packages.sh`** - Build archives and `manifest.json` (no GitHub upload)
- **`generate-package-json.sh`** - Generate test or final package JSONs
- **`github-release.sh`** - Draft/publish/candidate/promote/rollback/delete release subcommands
- **`notify-discord.sh`** - Discord release notification after promote
- **`test-package-install.sh`** - Pre/post release validation (`pre` / `post`)
- **`ci_testing/release_validation.sh`** - One-script local build + validate
- **`ci_testing/test_ide_v1_docker.sh`** - Docker-based IDE v1 multi-platform tests
- **`release_append_cn.py`** - Adds CN mirror metadata to package JSONs

---

## Adding a New SoC

For the complete guide on adding support for a new ESP32 SoC (both the Arduino core and the lib-builder), see [`docs/en/guides/adding_new_soc.rst`](../docs/en/guides/adding_new_soc.rst).

The CI-specific steps are summarized here: after following the full guide, all workflows and scripts will automatically include the new SoC in builds, test on appropriate platforms, generate correct matrices, and use the correct architecture — as long as `socs_config.sh` is updated correctly.

---

## Official Variants Filter

### Purpose

Prevent unnecessary CI runs when community members contribute custom board variants that aren't officially tested.

### How It Works

The script `.github/scripts/check_official_variants.sh` is called by workflows to determine if builds should run:

```yaml
- name: Check if official variants changed
  id: check-variants
  run: |
    bash .github/scripts/check_official_variants.sh \
      "${{ github.event_name }}" \
      "BUILD_TEST_TARGETS" \
      ${{ steps.changed-files.outputs.all_changed_files }}
```

### Logic

1. **Always run** if not a PR (push, schedule, manual)
2. **Check variants** if PR:
   - Extract variant name from path (e.g., `variants/esp32/...` → `esp32`)
   - Check if variant is in official targets list
   - If official variant found → run
3. **Check non-variant files**:
   - If any non-variant file changed → run
4. **Skip** if only non-official variants changed

### Example Scenarios

| Changes | Result | Reason |
|---------|--------|--------|
| `variants/esp32/pins.h` | ✅ Run | esp32 is official |
| `variants/custom_board/pins.h` | ❌ Skip | custom_board not official |
| `cores/esp32/Arduino.h` | ✅ Run | Non-variant file |
| `variants/esp32/...` + `variants/custom/...` | ✅ Run | Official variant included |
| Push to master | ✅ Run | Not a PR |

### Workflows Using Filter

- `push.yml` - Uses `BUILD_TEST_TARGETS`
- `build_component.yml` - Uses `IDF_COMPONENT_TARGETS`

---

## Testing

### Testing Configuration Changes

After modifying `socs_config.sh`:
1. Source the config file and verify arrays are populated correctly
2. Test helper functions return expected values
3. Check that functions like `get_arch` and `is_qemu_supported` work for all SoCs

### Testing Variant Filter

Test the official variant filter script with different scenarios:
- Official variant changes should return `true`
- Non-official variant changes should return `false`
- Push events should always return `true` regardless of changes

### Running Scripts Locally

Individual scripts can be tested locally:
- Build scripts can run with Arduino CLI installed
- Test scripts require Python **3.13+** and appropriate runtime environment (QEMU/hardware/Wokwi)
- Matrix generation scripts can be run to verify JSON output

Note: GitHub Actions workflows cannot run locally, but the bash scripts they call can be.

---

## DevKit GPIO Reference

This section documents the GPIO availability for each standard devkit board. Use this when writing tests that need specific pins (e.g., button input, LED output, ADC reads, touch reads, pulldown verification).

Strapping pins have external pull resistors that interfere with internal pull-up/pull-down tests and should be avoided for GPIO input testing.

Pins with aliases are listed in the form `alias`→`GPIO`. This means that, for example, calling `pinMode(A0, INPUT)` will set GPIO36 as an input pin.

### Pin Safety Categories

Not all "safe" pins are equally safe — it depends on which peripherals your test uses. Each board's safe pins are split into two categories:

- **Always safe**: Broken out on the devkit header with no default peripheral bus assignment. Free to use in any test regardless of which peripherals it exercises.
- **Peripheral-dependent**: Safe for general GPIO use, but serve as default pins for a specific peripheral bus (I2C, SPI, DAC, etc.). If your test initializes that peripheral with default settings, these pins are claimed by it — pick other safe pins for auxiliary GPIO needs.

Pins that are never safe (flash, UART serial monitor, USB-JTAG, strapping, input-only) are already excluded from both categories.

**Example:** On ESP32, GPIO 21 and 22 are the default I2C pins (`SDA` and `SCL`). If you are writing a GPIO test that just toggles pins high and low, you can include 21 and 22 in your pin list without any problem — no I2C driver is running, so the pins behave as regular GPIOs. Now imagine you are writing an I2C test instead. The test will call `Wire.begin()`, which takes over GPIO 21 and 22 for the I2C bus. If that same test also needs a couple of extra GPIOs for something else (say, to wire an interrupt line or a loopback), it must pick those extra pins from elsewhere in the safe list — 21 and 22 are no longer available because I2C is using them.

### ESP32 — `board-esp32-devkit-c-v4`

| Property | GPIOs |
|---|---|
| **Broken out** | 0–5, 12–19, 21–23, 25–27, 32–33, 34–36, 39 |
| **Strapping** | 0, 2, 5, 12, 15 |
| **SPI flash (do not use)** | 6–11 |
| **Input-only** | 34, 35, 36, 39 |
| **UART** | `TX`→1, `RX`→3 |
| **I2C** | `SDA`→21, `SCL`→22 |
| **SPI** | `SS`→5, `MOSI`→23, `MISO`→19, `SCK`→18 |
| **ADC1** [^adc1] | `A0`→36, `A3`→39, `A4`→32, `A5`→33, `A6`→34, `A7`→35 (input-only) |
| **ADC2** [^adc2] | `A10`→4, `A11`→0, `A12`→2, `A13`→15, `A14`→13, `A15`→12, `A16`→14, `A17`→27, `A18`→25, `A19`→26 |
| **Touch** [^touch] | `T0`→4, `T1`→0, `T2`→2, `T3`→15, `T4`→13, `T5`→12, `T6`→14, `T7`→27, `T8`→33, `T9`→32 |
| **DAC** | `DAC1`→25, `DAC2`→26 |
| **Always safe** | 16, 17 |
| **Peripheral-dependent** | 4, 13, 14, 27, 32, 33 (Touch) · 18, 19, 23 (SPI) · 21, 22 (I2C) · 25, 26 (DAC) |

[^adc1]: `analogContinuous()` accepts **ADC1 only**. Do not use ADC2 pins for continuous mode even though `analogRead()` works on them. `analogContinuous()` clears requested pins via periman but fails if ADC1 oneshot is still in use on *other* pins. On S2, S3, C3, C6, H2, C5, and P4 the ADC is a single unit and this split does not apply. ESP32-S31 has two units (ADC1 on GPIO42–49, ADC2 on GPIO50–57) and only one attenuation (`ADC_11db`). Ref: `cores/esp32/esp32-hal-adc.c`.

[^adc2]: `analogRead()` on ADC2 pins can fail or return incorrect values when the Wi-Fi radio is active. ADC2 pins **cannot** be used with `analogContinuous()`.

[^touch]: Prefer pins that are not touch pads (`T0`–`T9`) for `ledcAttach()`. Touch and LEDC on the same GPIO is unreliable — e.g. avoid GPIO4 (`T0` / `A10`); use GPIO 16 or 17 instead.

### ESP32-S2 — `board-esp32-s2-devkitm-1`

| Property | GPIOs |
|---|---|
| **Broken out** | 0–21, 33–46 |
| **Strapping** | 0, 45, 46 |
| **SPI flash (reserved)** | 26–32 |
| **Input-only** | 46 |
| **LED** | `LED_BUILTIN`→18 |
| **UART** | `TX`→43, `RX`→44 |
| **I2C** | `SDA`→8, `SCL`→9 |
| **SPI** | `SS`→34, `MOSI`→35, `MISO`→37, `SCK`→36 |
| **ADC** | `A0`→1 … `A19`→20 |
| **Touch** | `T1`→1 … `T14`→14 |
| **DAC** | `DAC1`→17, `DAC2`→18 |
| **Always safe** | 15, 16, 19, 20, 21, 33, 38–42 |
| **Peripheral-dependent** | 1–7, 10–14 (Touch) · 8, 9 (I2C, Touch) · 17 (DAC) · 18 (DAC, LED) · 34–37 (SPI) |

### ESP32-S3 — `board-esp32-s3-devkitc-1`

| Property | GPIOs |
|---|---|
| **Broken out** | 0–21, 35–48 |
| **Strapping** | 0, 3, 45, 46 |
| **Octal SPI flash (reserved on WROOM-1)** | 35–37 |
| **USB** | 19, 20 |
| **LED** | `LED_BUILTIN`→48 |
| **UART** | `TX`→43, `RX`→44 |
| **I2C** | `SDA`→8, `SCL`→9 |
| **SPI** | `SS`→10, `MOSI`→11, `MISO`→13, `SCK`→12 |
| **ADC** | `A0`→1 … `A19`→20 |
| **Touch** | `T1`→1 … `T14`→14 |
| **Always safe** | 15–18, 21, 38–42, 47 |
| **Peripheral-dependent** | 1, 2, 4–7, 14 (Touch) · 8, 9 (I2C, Touch) · 10–13 (SPI, Touch) |

### ESP32-C3 — `board-esp32-c3-devkitm-1`

| Property | GPIOs |
|---|---|
| **Broken out** | 0–10, 18–21 |
| **Strapping** | 2, 8, 9 |
| **USB** | 18, 19 |
| **LED** | `LED_BUILTIN`→8 |
| **UART** | `TX`→21, `RX`→20 |
| **I2C** | `SDA`→8, `SCL`→9 |
| **SPI** | `SS`→7, `MOSI`→6, `MISO`→5, `SCK`→4 |
| **ADC** | `A0`→0, `A1`→1, `A2`→2, `A3`→3, `A4`→4, `A5`→5 |
| **Always safe** | 0, 1, 3, 10 |
| **Peripheral-dependent** | 4–7 (SPI) |

### ESP32-C5 — `board-esp32-c5-devkitc-1`

| Property | GPIOs |
|---|---|
| **Broken out** | 0–14, 23–28 (15 only without PSRAM) |
| **Strapping** | 2, 3, 7, 25, 26, 27, 28 |
| **USB** | 13, 14 |
| **LED** | `LED_BUILTIN`→27 |
| **UART** | `TX`→11, `RX`→12 |
| **UART (LP)** | `LP_TX`→5, `LP_RX`→4 |
| **I2C** | `SDA`→0, `SCL`→1 |
| **I2C (LP)** | `LP_SDA`→2, `LP_SCL`→3 |
| **SPI** | `SS`→6, `MOSI`→8, `MISO`→9, `SCK`→10 |
| **ADC** | `A0`→1, `A1`→2, `A2`→3, `A3`→4, `A4`→5, `A5`→6 |
| **Always safe** | 23, 24 |
| **Peripheral-dependent** | 0, 1 (I2C) · 4, 5 (LP UART) · 6, 8, 9, 10 (SPI) |

### ESP32-C6 — `board-esp32-c6-devkitc-1`

| Property | GPIOs |
|---|---|
| **Broken out** | 0–23 |
| **Strapping** | 4, 5, 8, 9, 15 |
| **SPI flash (reserved)** | 24–30 |
| **LED** | `LED_BUILTIN`→8 |
| **USB-JTAG** | 12, 13 |
| **UART** | `TX`→16, `RX`→17 |
| **I2C** | `SDA`→23, `SCL`→22 |
| **I2C (Wire1)** | `SDA1`→6, `SCL1`→7 |
| **SPI** | `SS`→18, `MOSI`→19, `MISO`→20, `SCK`→21 |
| **ADC** | `A0`→0, `A1`→1, `A2`→2, `A3`→3, `A4`→4, `A5`→5, `A6`→6 |
| **Always safe** | 0, 1, 2, 3, 10, 11, 14 |
| **Peripheral-dependent** | 6, 7 (I2C Wire1) · 18–21 (SPI) · 22, 23 (I2C) |

### ESP32-H2 — `board-esp32-h2-devkitm-1`

| Property | GPIOs |
|---|---|
| **Broken out** | 0–5, 8–14, 22–27 |
| **Strapping** | 2, 3, 8, 9, 25 |
| **32K crystal** | 13, 14 |
| **USB** | 26, 27 |
| **LED** | `LED_BUILTIN`→8 |
| **UART** | `TX`→24, `RX`→23 |
| **I2C** | `SDA`→12, `SCL`→22 |
| **SPI** | `SS`→0, `MOSI`→25, `MISO`→11, `SCK`→10 |
| **ADC** | `A0`→1, `A1`→2, `A2`→3, `A3`→4, `A4`→5 |
| **Always safe** | 1, 4, 5 |
| **Peripheral-dependent** | 0, 10, 11 (SPI) · 12, 22 (I2C) |

### ESP32-P4 — `board-esp32-p4-function-ev`

| Property | GPIOs |
|---|---|
| **Broken out (J1 header)** | 2–8, 20–23, 32–33, 36–38, 46–48, 53–54 |
| **ESP-Hosted SDIO** | `CLK`→18, `CMD`→19, `D0`→14, `D1`→15, `D2`→16, `D3`→17, `RESET`→54 |
| **Ethernet (RMII)** | `MDC`→31, `MDIO`→52, `POWER`→51, `TX_EN`→49, `TX0`→34, `TX1`→35, `RX0`→29, `RX1_EN`→30, `CRS_DV`→28, `CLK`→50 |
| **SDMMC** | `POWER`→45 |
| **Strapping** | 34–38 |
| **Disabled by default** | 0, 1, 45 |
| **USB-JTAG** | 24, 25 |
| **UART** | `TX`→37, `RX`→38 |
| **I2C** | `SDA`→7, `SCL`→8 |
| **SPI** | `SS`→26, `MOSI`→32, `MISO`→33, `SCK`→36 |
| **ADC** | `A0`→16, `A1`→17, `A2`→18, `A3`→19, `A4`→20, `A5`→21, `A6`→22, `A7`→23, `A8`→49, `A9`→50, `A10`→51, `A11`→52, `A12`→53, `A13`→54 |
| **Touch** | `T0`→2, `T1`→3, `T2`→4, `T3`→5, `T4`→6, `T5`→7, `T6`→8, `T7`→9, `T8`→10, `T9`→11, `T10`→12, `T11`→13, `T12`→14, `T13`→15 |
| **Always safe** | 20–23, 27, 46–48, 53 |
| **Peripheral-dependent** | 2–6 (Touch) · 7, 8 (I2C, Touch) · 26, 32, 33 (SPI) · 54 (ESP-Hosted RESET) |

### ESP32-S31 — `esp32s31` Dev Module

Arduino pin aliases come from `variants/esp32s31/pins_arduino.h` (ESP32-S31 EV Function board). Strapping and flash pins come from the chip pin list.

| Property | GPIOs |
|---|---|
| **Strapping** | 36, 37, 60, 61 (`BOOT_PIN` is 61) |
| **SPI flash (do not use)** | 26–28, 30–32 |
| **UART** | `TX`→58, `RX`→59 |
| **I2C** | `SDA`→2, `SCL`→3 |
| **SPI** | `SS`→37, `MOSI`→38, `MISO`→39, `SCK`→40 |
| **ADC1** | `A0`→42 … `A7`→49 |
| **ADC2** | `A8`→50 … `A15`→57 |
| **Touch** | `T0`→6 … `T13`→19 |
| **Ethernet (RGMII)** | `IRQ`→4, `MDC`→5, `MDIO`→6, `POWER`→7, `TX0`–`TX3`→8–11, `TX_CTL`→12, `TX_CLK`→13, `RX_CLK`→14, `RX_CTL`→15, `RX3`–`RX0`→16–19 |
| **I2S** | `SCL1`→50, `SDA1`→51, `MCLK`→52, `SCLK`→53, `DOUT`→56, `LRCK`→55, `DIN`→54, `PA_CTRL`→57 |
| **RGB LED** | `LED_BUILTIN` / `RGB_BUILTIN`→60 (also a strapping pin) |
| **Peripheral-dependent** | 2, 3 (I2C) · 4–19 (Ethernet, and 6–19 are also Touch) · 37–40 (SPI; 37 is strapping) · 50–57 (I2S, and ADC2) |

### ESP32-H4 — `esp32h4` Dev Module

These are the pins used by the validation suites on the
[H4 bring-up board definition](https://github.com/espressif/arduino-esp32/pull/13202).

| Property | GPIOs |
|---|---|
| **UART** | `TX`→24, `RX`→23 |
| **SPI** | `SS`→39, `MOSI`→17, `MISO`→15, `SCK`→16 |
| **ADC1** | `A0`→28 … `A4`→32 |
| **Touch test** | `T4`→29 … `T8`→33 |
| **Peripheral-dependent** | 15–17 (SPI): ADC/PWM and I2S use these while SPI is idle |

### Quick Reference: Choosing Test Pins

When writing tests that need GPIO pins:

1. Start with the **Always safe** row for the target — these pins have no peripheral conflicts.
2. If you need more pins, use **Peripheral-dependent** pins that don't conflict with the peripherals your test uses.
3. Check the footnotes on the ESP32 pin table (ADC1/ADC2, LEDC+Touch) when the test calls `analogContinuous()`, DAC, LEDC, or other drivers — alias tables alone are not enough on ESP32.
4. There is no single GPIO that is safe across all targets — use per-target `#ifdef` in the sketch and per-target `diagram.{chip}.json` wiring.

---

## Best Practices

### For Contributors

1. **Adding SoCs**: Only edit `socs_config.sh` - all workflows update automatically
2. **Test Requirements**: Use `ci.yml` in test directories to specify requirements
3. **Library Dependencies**: List in `ci.yml` for automatic installation

### For Maintainers

1. **Keep config centralized**: Resist adding SoC lists elsewhere
2. **Document changes**: Update this README when adding workflows
3. **Test locally**: Verify scripts work before pushing
4. **Monitor CI costs**: Use official variant filter to reduce unnecessary runs

---

## Troubleshooting

### Common Issues

**Problem:** Workflow doesn't trigger
- Check `paths` in workflow file
- Verify `socs_config.sh` is in sparse-checkout if used

**Problem:** Build fails for new SoC
- Ensure SoC is in appropriate target lists
- Check if pre-built libs exist (add to `SKIP_LIB_BUILD_SOCS` if not)
- Verify IDF version support

**Problem:** QEMU tests fail
- Check `get_arch()` returns correct architecture
- Verify SoC is in `QEMU_TEST_TARGETS`
- Ensure QEMU version supports the SoC

**Problem:** Variant filter not working
- Verify variant name matches exactly (case-sensitive)
- Check changed files are being passed correctly
- Test script locally with actual file paths

### Getting Help

- **Issues**: Check existing GitHub issues
- **Discussions**: Use GitHub Discussions for questions
- **CI Logs**: Check workflow run logs for detailed errors
- **Scripts**: Most scripts have `--help` or `-h` flags

---

## Maintenance

### Regular Tasks

- **Update IDF versions**: Add new IDF releases to `socs_config.sh`
- **Review external libs**: Update `lib.json` with popular libraries
- **Monitor CI costs**: Review workflow usage and optimize
- **Update dependencies**: Keep actions versions current

### When ESP-IDF Updates

1. Add new version arrays to `socs_config.sh`
2. Update `get_targets_for_idf_version()` function
3. Test builds with new version
4. Update default `IDF_COMPONENT_TARGETS` if needed

### When New SoC Released

1. Follow [Adding a New SoC](#adding-a-new-soc) guide
2. Create board definitions in `variants/`
3. Add to appropriate test matrices
4. Verify all workflows pass

---

## Summary

The ESP32 Arduino Core CI/CD system is designed for:
- **Consistency**: Centralized configuration ensures all parts use the same SoC lists
- **Efficiency**: Official variant filter reduces unnecessary runs
- **Scalability**: Easy to add new SoCs without touching workflows
- **Maintainability**: Single source of truth for all SoC definitions
- **Comprehensiveness**: Tests on multiple platforms (hardware, QEMU, Wokwi)

All SoC management flows through **`.github/scripts/socs_config.sh`** - when in doubt, start there!
