#!/bin/bash

# Source centralized SoC configuration
SCRIPTS_DIR_CONFIG="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPTS_DIR_CONFIG/../.." && pwd)"
source "${SCRIPTS_DIR_CONFIG}/socs_config.sh"
TEST_BINARIES_ROOT="${ARDUINO_TEST_BINARIES_ROOT:-$HOME/.arduino/tests}"

# Activate virtual environment if it exists in tests/ or repo root (tests/ takes priority)
if [ -d "$REPO_ROOT/tests/.venv" ]; then
    source "$REPO_ROOT/tests/.venv/bin/activate"
    echo "Using virtual environment from $REPO_ROOT/tests/.venv"
elif [ -d "$REPO_ROOT/.venv" ]; then
    source "$REPO_ROOT/.venv/bin/activate"
    echo "Using virtual environment from $REPO_ROOT/.venv"
fi

USAGE="
USAGE:
    ${0} -s sketch_name <run_opts>
        Example: ${0} -s hello_world -t esp32
    ${0} -s sketch1,sketch2 -t target1,target2
        Example: ${0} -s hello_world,gpio -t esp32,esp32s3
    ${0} -s ble -t esp32s31|esp32s31
        Mixed-target multi-DUT: device0 and device1 for the listed SoCs.
        Requires ESPPORT1 and ESPPORT2.
    ${0} --chunk --type <test_type> <chunk_opts>
        Example: ${0} --chunk --type validation -t esp32 --chunk-index 0 --chunk-max 15

    Options:
        -e                 Erase flash before running
        -o <options>       FQBN board options to build with, e.g. \"PSRAM=disabled\".
                           REPLACES the FQBN options: target defaults and the
                           test's ci.yml fqbn_append are dropped.
                           Selects a single configuration, so the build and run
                           use build.tmp (same meaning as -o in tests_build.sh)
                           Multi-device: use | for per-DUT values, like -t:
                           -o \"PartitionScheme=zigbee_zczr,ZigbeeMode=zczr|PartitionScheme=zigbee,ZigbeeMode=ed\"
        --build [...build opts]
                           Rebuild the selected tests with tests_build.sh before
                           running. Everything after --build is forwarded to
                           tests_build.sh, so build options work directly:
                           --build -d verbose   --build -fa DebugLevel=none
                           May be followed by --pytest-args to pass pytest
                           arguments in the same command.
        --skip-autoflash   Do not flash (binaries already on the DUT)
        --esptool-baud <n> Flash baud rate passed to pytest-embedded (default: its built-in 921600)
        --no-retry         Do not rerun pytest when the first attempt fails
        --skip-rerun       Alias for --no-retry
        --chunk            Run all sketches in the test folder (chunk mode)
        --chunk-index <n>  0-based index of the chunk to run (default: 0)
        --chunk-max <n>    Number of chunks to split the sketches into (default: 1)
        --test-file <file[::node]>
                           Run only this test file or node, repeatable. A value
                           without / is resolved in the suite directory, and a
                           path containing / is passed to pytest as is.
        --pytest-args ...  Forward all remaining arguments to pytest verbatim.
                           Must come last.

    Pytest selection:
        A suite runs every top-level test_*.py file in its directory, in
        sorted order and in one pytest run. --test-file selects specific
        files or nodes instead, and pytest options such as -k go after
        --pytest-args.
        --type <type>      Test type directory under tests/ (e.g. validation)
        --wifi-ssid <ssid>
        --wifi-password <password>
        -h                 Show this help

    If no -t target is specified, runs for all TEST_TARGETS
    If no -s sketch is specified, runs all sketches (chunk mode)
"

# Check if a test is a multi-device test
function is_multi_device_test {
    local test_dir=$1
    local has_multi_device
    if [ -f "$test_dir/ci.yml" ]; then
        has_multi_device=$(yq eval '.multi_device' "$test_dir/ci.yml" 2>/dev/null)
        if [[ "$has_multi_device" != "null" && "$has_multi_device" != "" ]]; then
            echo "1"
            return
        fi
    fi
    echo "0"
}

function run_multi_device_test {
    local target=$1
    local test_dir=$2
    local options=$3
    local erase_flash=$4
    local test_name
    local test_type
    local error=0
    local devices
    local dut_targets=()
    local is_mixed=0
    local report_target
    local pytest_target

    test_name=$(basename "$test_dir")
    test_type=$(basename "$(dirname "$test_dir")")

    IFS='|' read -ra dut_targets <<< "$target"
    if [ ${#dut_targets[@]} -gt 1 ]; then
        is_mixed=1
    fi

    # Filesystem-safe join for report paths / junit names (esp32s31_esp32c6)
    report_target="${target//|/_}"

    printf "\033[95mRunning multi-device test: %s\033[0m\n" "$test_name"

    # Honor ci.yml disables before the Wokwi/QEMU hard error. Those platforms
    # cannot run multi-DUT tests, but a test that opts out must be a skip.
    if [ -f "$test_dir/ci.yml" ]; then
        local selected_platform
        selected_platform=$(yq eval ".platforms.${platform}" "$test_dir/ci.yml" 2>/dev/null)
        if [[ $selected_platform == "false" ]]; then
            printf "\033[93mSkipping %s test for %s, platform: %s\033[0m\n" "$test_name" "$target" "$platform"
            printf "\n\n\n"
            return 0
        fi

        local soc
        for soc in "${dut_targets[@]}"; do
            local is_target
            local platform_target
            is_target=$(yq eval ".targets.${soc}" "$test_dir/ci.yml" 2>/dev/null)
            platform_target=$(yq eval ".platforms.${platform}.${soc}" "$test_dir/ci.yml" 2>/dev/null)
            if [[ $is_target == "false" ]] || [[ $platform_target == "false" ]]; then
                printf "\033[93mSkipping %s test for %s, platform: %s (disabled for %s)\033[0m\n" "$test_name" "$target" "$platform" "$soc"
                printf "\n\n\n"
                return 0
            fi
        done
    fi

    if [ $platform == "wokwi" ]; then
        echo "ERROR: Wokwi platform not supported for multi-device tests"
        return 1
    elif [ $platform == "qemu" ]; then
        echo "ERROR: QEMU platform not supported for multi-device tests"
        return 1
    fi

    # Get the list of devices from ci.yml
    devices=$(yq eval '.multi_device | keys | .[]' "$test_dir/ci.yml" 2>/dev/null | sort)

    if [[ -z "$devices" ]]; then
        echo "ERROR: No devices found in multi_device configuration for $test_name"
        return 1
    fi

    # Verify ports are set for multi-device tests
    local device_count=0
    for device in $devices; do
        device_count=$((device_count + 1))
    done

    if [ $device_count -lt 2 ]; then
        echo "ERROR: Multi-device test $test_name requires at least 2 devices, found $device_count"
        return 1
    fi

    if [ $device_count -eq 2 ]; then
        if [ -z "${ESPPORT1}" ] || [ -z "${ESPPORT2}" ]; then
            echo "ERROR: ESPPORT1 and ESPPORT2 must be set for 2-device tests"
            return 1
        fi
        if [[ "$ESPPORT1" = "$ESPPORT2" || "$ESPPORT1" -ef "$ESPPORT2" ]]; then
            echo "ERROR: ESPPORT1 and ESPPORT2 must refer to different devices"
            return 1
        fi
    else
        echo "ERROR: Only 2-device tests are currently supported"
        return 1
    fi

    if [ $is_mixed -eq 1 ] && [ ${#dut_targets[@]} -ne "$device_count" ]; then
        echo "ERROR: Mixed target '$target' has ${#dut_targets[@]} SoCs but $test_name has $device_count devices"
        return 1
    fi

    # Same-target: duplicate the single SoC for every device
    if [ $is_mixed -eq 0 ]; then
        local single="${dut_targets[0]}"
        dut_targets=()
        for ((i=0; i<device_count; i++)); do
            dut_targets+=("$single")
        done
    fi

    # Skip when any DUT does not meet the sketch requirements, exactly as the
    # build side does. Without this, a leftover build dir from an earlier run
    # would be executed even though the current build skipped the test.
    if [ -f "$test_dir/ci.yml" ]; then
        local req_soc req_skip=0
        for req_soc in "${dut_targets[@]}"; do
            local req_sdkconfig="${SDKCONFIG_DIR:-$REPO_ROOT/tools/esp32-arduino-libs}/$req_soc/sdkconfig"
            if [ "$("${SCRIPTS_DIR}/sketch_utils.sh" check_requirements "$test_dir" "$req_sdkconfig")" == "0" ]; then
                req_skip=1
                break
            fi
        done
        if [ $req_skip -eq 1 ]; then
            printf "\033[93mSkipping multi-device test %s: requirements not met\033[0m\n" "$test_name"
            return 0
        fi
    fi

    # FQBN matrix: same-target keeps multi-FQBN; mixed uses a single default config
    local fqbn_len=0
    local fqbn_lookup="${dut_targets[0]}"
    if [ $is_mixed -eq 0 ] && [ "$options" -eq 0 ] && [ -f "$test_dir/ci.yml" ]; then
        fqbn_len=$(yq eval ".fqbn.${fqbn_lookup} | length" "$test_dir/ci.yml" 2>/dev/null || echo 0)
    fi
    if [ "$fqbn_len" -eq 0 ]; then
        fqbn_len=1
    fi

    # Build embedded-services and pytest --target (pipe-separated per DUT)
    local services="esp,arduino"
    pytest_target="${dut_targets[0]}"
    for ((s=1; s<device_count; s++)); do
        services="$services|esp,arduino"
        pytest_target="$pytest_target|${dut_targets[$s]}"
    done
    local extra_args=("--embedded-services" "$services")

    local ports=("${ESPPORT1}" "${ESPPORT2}")

    # Loop over FQBN configurations (one run per FQBN; mixed always fqbn_len=1)
    for fqbn_idx in $(seq 0 $((fqbn_len - 1))); do
        local fqbn="Default"
        if [ "$options" -eq 1 ]; then
            # -o pins a single configuration. A pipe-separated value is already
            # reported per device below, so keep the banner readable.
            if [[ "$build_options" == *"|"* ]]; then
                fqbn="per-device -o"
            else
                fqbn="$build_options"
            fi
        elif [ "$fqbn_len" -ne 1 ]; then
            fqbn=$(yq eval ".fqbn.${fqbn_lookup} | sort | .[${fqbn_idx}]" "$test_dir/ci.yml" 2>/dev/null)
        elif [ -f "$test_dir/ci.yml" ]; then
            local has_fqbn
            has_fqbn=$(yq eval ".fqbn.${fqbn_lookup}" "$test_dir/ci.yml" 2>/dev/null)
            if [ "$has_fqbn" != "null" ]; then
                fqbn=$(yq eval ".fqbn.${fqbn_lookup} | .[0]" "$test_dir/ci.yml" 2>/dev/null)
            fi
        fi

        printf "\033[95mRunning multi-device test: %s -- Config: %s -- Targets: %s\033[0m\n" "$test_name" "$fqbn" "$pytest_target"

        # Build the build-dir argument for pytest-embedded (per-DUT SoC path)
        local build_dirs=""
        local dev_idx=0
        local sketch_name
        local build_dir
        local sdkconfig_path
        local compiled_target
        local device_target
        for device in $devices; do
            device_target="${dut_targets[$dev_idx]}"
            # multi_device values can be a scalar (sketch name) or a map with a "sketch" key
            local device_type
            device_type=$(yq eval ".multi_device.$device | type" "$test_dir/ci.yml" 2>/dev/null)
            if [ "$device_type" == "!!map" ]; then
                sketch_name=$(yq eval ".multi_device.$device.sketch" "$test_dir/ci.yml" 2>/dev/null)
            else
                sketch_name=$(yq eval ".multi_device.$device" "$test_dir/ci.yml" 2>/dev/null)
            fi
            if [ "$fqbn_len" -eq 1 ]; then
                build_dir="$TEST_BINARIES_ROOT/$device_target/${test_name}/${sketch_name}/build.tmp"
            else
                build_dir="$TEST_BINARIES_ROOT/$device_target/${test_name}/${sketch_name}/build${fqbn_idx}.tmp"
            fi

            sdkconfig_path="$build_dir/sdkconfig"
            if [ ! -s "$sdkconfig_path" ] || [ ! -s "$build_dir/$sketch_name.ino.merged.bin" ]; then
                # With -o there must be a complete build for the requested options.
                if [ "$options" -eq 1 ]; then
                    printf "\033[91mERROR: Multi-device test %s has no build for device %s in %s\033[0m\n" "$test_name" "$device" "$build_dir"
                    printf "\033[91m       -o requires a build made with -o; add --build or rebuild with -o\033[0m\n"
                    return 1
                fi
                printf "\033[93mSkipping configuration %s of %s: build not found for %s in %s\033[0m\n" "$fqbn_idx" "$test_name" "$device" "$build_dir"
                continue 2
            fi

            # Skip a configuration whose real build does not satisfy the
            # sketch's `requires`; reporting judges the same file, so it
            # shows up as an explicit skip instead of failing the job.
            local has_requirements
            has_requirements=$("${SCRIPTS_DIR_CONFIG}/sketch_utils.sh" check_requirements "$test_dir" "$sdkconfig_path")
            if [ "$has_requirements" == "0" ]; then
                printf "\033[93mSkipping configuration %s of %s: requirements not met for %s\033[0m\n" "$fqbn_idx" "$test_name" "$device"
                continue 2
            fi
            compiled_target=$(grep -E "CONFIG_IDF_TARGET=" "$sdkconfig_path" | cut -d'"' -f2)
            if [ "$compiled_target" != "$device_target" ]; then
                printf "\033[91mError: Device %s compiled for %s, expected %s\033[0m\n" "$device" "$compiled_target" "$device_target"
                return 1
            fi

            # -o without --build reuses an existing build; reject it when the
            # board options differ, or when the build records none at all.
            # A pipe-separated -o is resolved per device, matching the build.
            if [ "$options" -eq 1 ]; then
                local device_options md_reason md_rc
                device_options=$(per_device_option_value "$build_options" "$dev_idx" "$device_count") || device_options="$build_options"
                # Capture the status without tripping `set -e` (an earlier test
                # leaves it enabled), so the report below is actually printed.
                md_rc=0
                md_reason=$(check_build_options "$build_dir" "$device_options") || md_rc=$?
                if [ $md_rc -ne 0 ]; then
                    if [ $md_rc -eq 2 ]; then
                        printf "\033[91mERROR: Multi-device test %s build for device %s cannot be verified against -o\033[0m\n" "$test_name" "$device"
                    else
                        printf "\033[91mERROR: Multi-device test %s build for device %s does not match -o\033[0m\n" "$test_name" "$device"
                    fi
                    printf "\033[91m       -o asked for: %s\033[0m\n" "$device_options"
                    printf "\033[91m       %s\033[0m\n" "$md_reason"
                    printf "\033[91m       Rebuild with --build or with tests_build.sh -o to refresh it\033[0m\n"
                    return 1
                fi
            fi

            if [ $dev_idx -gt 0 ]; then
                build_dirs="$build_dirs|$build_dir"
            else
                build_dirs="$build_dir"
            fi
            dev_idx=$((dev_idx + 1))
        done

        if [ "$erase_flash" -eq 1 ]; then
            for ((e=0; e<device_count; e++)); do
                esptool -c "${dut_targets[$e]}" -p "${ports[$e]}" erase-flash || return $?
            done
        fi

        # Report file: for multi-FQBN use indexed name like regular tests
        local report_file
        if [ "$fqbn_len" -eq 1 ]; then
            report_file="$test_dir/$report_target/$test_name.xml"
        else
            report_file="$test_dir/$report_target/$test_name${fqbn_idx}.xml"
        fi
        mkdir -p "$(dirname "$report_file")"

        # pytest-embedded prioritizes ESPPORT over --port, including for multi-DUT.
        local suite="${test_type}_${platform}_${report_target}_${test_name}${fqbn_idx}"
        build_pytest_selection "$test_dir" || { error=1; continue; }
        local pytest_cmd=(
            env -u ESPPORT pytest -s "${pytest_selection[@]}"
            --count "$device_count"
            --build-dir "$build_dirs"
            --port "${ESPPORT1}|${ESPPORT2}"
            --target "$pytest_target"
            "${extra_args[@]}"
        )
        if [ -n "$wifi_ssid" ]; then
            pytest_cmd+=(--wifi-ssid "$wifi_ssid")
        fi
        if [ -n "$wifi_password" ]; then
            pytest_cmd+=(--wifi-password "$wifi_password")
        fi
        if [ "$skip_autoflash" -eq 1 ]; then
            pytest_cmd+=(--skip-autoflash y)
        fi
        if [ -n "$esptool_baud" ]; then
            pytest_cmd+=(--esptool-baud "$esptool_baud")
        fi

        run_pytest_attempts "$report_file" "$suite" "${pytest_cmd[@]}" || error=$?
    done

    return $error
}

# Fill pytest_selection for one suite directory: the pytest targets, followed
# by the arguments given after --pytest-args. Shared by the single-device and
# multi-device paths. Returns 1 when the suite has no test files to run.
#
# Targets are the --test-file values, or the top-level test_*.py files of the
# suite in sorted order when no --test-file is given. A --test-file value
# without / is resolved against the suite directory.
function build_pytest_selection {
    local suite_dir=$1
    local f
    local targets=()

    if [ ${#test_file_targets[@]} -gt 0 ]; then
        for f in "${test_file_targets[@]}"; do
            case "$f" in
                */*) targets+=("$f") ;;
                *)   targets+=("$suite_dir/$f") ;;
            esac
        done
    else
        while IFS= read -r f; do
            [ -n "$f" ] && targets+=("$f")
        done < <(for f in "$suite_dir"/test_*.py; do
                     [ -f "$f" ] && printf '%s\n' "$f"
                 done | LC_ALL=C sort)
        if [ ${#targets[@]} -eq 0 ]; then
            echo "ERROR: No test_*.py files found in $suite_dir"
            return 1
        fi
    fi

    pytest_selection=("${targets[@]}")
    if [ ${#pytest_forward_args[@]} -gt 0 ]; then
        pytest_selection+=("${pytest_forward_args[@]}")
    fi
    return 0
}

function run_pytest_attempts {
    local report=$1 suite=$2 first_rc=0 retry_rc
    shift 2
    local retry_report="${report%.xml}.retry.xml"
    local summary="$(dirname "$report")/result_$(basename "${report%.xml}").attempts.json"
    mkdir -p "$(dirname "$report")"
    rm -f -- "$report" "$retry_report" "$summary"
    "$@" --junit-xml="$report" -o "junit_suite_name=$suite" || first_rc=$?
    printf '{"first_exit":%d}\n' "$first_rc" > "$summary"
    if [ "$first_rc" -eq 0 ]; then
        return 0
    fi
    # pytest exit 5 means no tests were collected, for example a -k expression
    # that matches nothing. Retrying would collect nothing again.
    if [ "$first_rc" -eq 5 ]; then
        echo "Not retrying $suite: pytest collected no tests (exit 5)"
        return 5
    fi
    if [ "${skip_retry:-0}" -ne 1 ]; then
        if [ "$platform" = "wokwi" ]; then
            # Give the server time to recover before gathering retry diagnostics.
            sleep 10
        fi
        echo "Retrying $suite (first attempt exited $first_rc)"
        retry_rc=0
        "$@" --junit-xml="$retry_report" -o "junit_suite_name=${suite}_retry" || retry_rc=$?
        printf '{"first_exit":%d,"retry_exit":%d}\n' "$first_rc" "$retry_rc" > "$summary"
        if [ "$retry_rc" -eq 0 ]; then
            echo "$suite passed on retry; first attempt is still a failure."
        fi
    fi
    return "$first_rc"
}

function generate_wokwi_toml {
    local sketchdir=$1
    local build_dir=$2
    local sketchname=$3
    local toml_file="$sketchdir/wokwi.toml"

    local rel_build_dir
    rel_build_dir=$(python3 -c "import os.path; print(os.path.relpath('$build_dir', '$sketchdir'))")

    {
        echo "[wokwi]"
        echo "version = 1"
        echo "elf = '$rel_build_dir/$sketchname.ino.elf'"
        echo "firmware = '$rel_build_dir/$sketchname.ino.merged.bin'"
    } > "$toml_file"

    if [ -d "$sketchdir/chips" ]; then
        for chip_json in "$sketchdir/chips/"*.chip.json; do
            [ -f "$chip_json" ] || continue
            chip_name=$(basename "$chip_json" .chip.json)
            {
                echo ""
                echo "[[chip]]"
                echo "name = '$chip_name'"
                echo "binary = 'chips/$chip_name.chip.wasm'"
            } >> "$toml_file"
        done
    fi
}

function run_test {
    local target=$1
    local sketch=$2
    local options=$3
    local erase_flash=$4
    local sketchdir
    local sketchname
    local error=0
    local sdkconfig_path
    local extra_args
    local test_type
    local port="${ESPPORT:-${ESPPORT1:-/dev/ttyUSB0}}"

    sketchdir=$(dirname "$sketch")
    sketchname=$(basename "$sketchdir")
    test_type=$(basename "$(dirname "$sketchdir")")

    if [ "$options" -eq 0 ] && [ -f "$sketchdir"/ci.yml ]; then
        len=$(yq eval ".fqbn.${target} | length" "$sketchdir"/ci.yml 2>/dev/null || echo 0)
        if [ "$len" -eq 0 ]; then
            len=1
        fi
    else
        len=1
    fi

    if [ -f "$sketchdir"/ci.yml ]; then
        # If the target or platform is listed as false, skip the sketch. Otherwise, include it.
        is_target=$(yq eval ".targets.${target}" "$sketchdir"/ci.yml 2>/dev/null)
        selected_platform=$(yq eval ".platforms.${platform}" "$sketchdir"/ci.yml 2>/dev/null)
        platform_target=$(yq eval ".platforms.${platform}.${target}" "$sketchdir"/ci.yml 2>/dev/null)

        if [[ $is_target == "false" ]] || [[ $selected_platform == "false" ]] || [[ $platform_target == "false" ]]; then
            printf "\033[93mSkipping %s test for %s, platform: %s\033[0m\n" "$sketchname" "$target" "$platform"
            printf "\n\n\n"
            return 0
        fi

        # Skip when the target does not meet the sketch requirements, exactly as
        # the build side does. Without this, a leftover build dir from an earlier
        # run would be executed even though the current build skipped the sketch.
        local req_sdkconfig="${SDKCONFIG_DIR:-$REPO_ROOT/tools/esp32-arduino-libs}/$target/sdkconfig"
        if [ "$("${SCRIPTS_DIR}/sketch_utils.sh" check_requirements "$sketchdir" "$req_sdkconfig")" == "0" ]; then
            printf "\033[93mSkipping %s test for %s: requirements not met\033[0m\n" "$sketchname" "$target"
            printf "\n\n\n"
            return 0
        fi
    fi

    if [ "$len" -eq 1 ]; then
        # build_dir="$sketchdir/build"
        build_dir="$TEST_BINARIES_ROOT/$target/$sketchname/build.tmp"
        report_file="$sketchdir/$target/$sketchname.xml"
    fi

    for i in $(seq 0 $((len - 1))); do
        fqbn="Default"

        if [ "$options" -eq 1 ]; then
            # -o pins a single configuration; show the options actually built
            # instead of the ci.yml fqbn list that was not used.
            fqbn="$build_options"
        elif [ "$len" -ne 1 ]; then
            fqbn=$(yq eval ".fqbn.${target} | sort | .[${i}]" "$sketchdir"/ci.yml 2>/dev/null)
        elif [ -f "$sketchdir"/ci.yml ]; then
            has_fqbn=$(yq eval ".fqbn.${target}" "$sketchdir"/ci.yml 2>/dev/null)
            if [ "$has_fqbn" != "null" ]; then
                fqbn=$(yq eval ".fqbn.${target} | .[0]" "$sketchdir"/ci.yml 2>/dev/null)
            fi
        fi

        if [ "$len" -ne 1 ]; then
            # build_dir="$sketchdir/build$i"
            build_dir="$TEST_BINARIES_ROOT/$target/$sketchname/build$i.tmp"
            report_file="$sketchdir/$target/$sketchname$i.xml"
        fi

        sdkconfig_path="$build_dir/sdkconfig"
        if [ ! -s "$sdkconfig_path" ] || [ ! -s "$build_dir/$sketchname.ino.merged.bin" ]; then
            if [ "$options" -eq 1 ]; then
                printf "\033[91mERROR: Sketch %s has no build in %s\033[0m\n" "$sketchname" "$build_dir"
                printf "\033[91m       -o requires a build made with -o; add --build or rebuild with -o\033[0m\n"
                printf "\n\n\n"
                return 1
            fi
            printf "\033[93mSkipping %s configuration %s: build not found in %s\033[0m\n" "$sketchname" "$i" "$build_dir"
            continue
        fi
        # Skip a configuration whose real build does not satisfy the sketch's
        # `requires`. Reporting judges the same file, so the configuration shows
        # up as an explicit skip instead of running and failing the job.
        local has_requirements
        has_requirements=$("${SCRIPTS_DIR_CONFIG}/sketch_utils.sh" check_requirements "$sketchdir" "$sdkconfig_path")
        if [ "$has_requirements" == "0" ]; then
            printf "\033[93mSkipping %s configuration %s: requirements not met\033[0m\n" "$sketchname" "$i"
            continue
        fi
        local compiled_target
        compiled_target=$(grep -E "CONFIG_IDF_TARGET=" "$sdkconfig_path" | cut -d'"' -f2)
        if [ "$compiled_target" != "$target" ]; then
            printf "\033[91mError: Sketch %s compiled for %s, expected %s\033[0m\n" "$sketchname" "$compiled_target" "$target"
            error=1
            continue
        fi

        # -o without --build reuses whatever build.tmp is present. Refuse to run
        # when it was built with different board options, or when the build
        # carries no record of its options at all: either way the test would
        # flash and report against a configuration the caller did not verify.
        # Checked before the banner so a rejected run never looks like it started.
        if [ "$options" -eq 1 ]; then
            local options_reason options_rc
            # `check_build_options` returns non-zero on mismatch; capture it with
            # `|| rc=$?` so an earlier test having turned `set -e` back on does
            # not abort the script before the report is printed.
            options_rc=0
            options_reason=$(check_build_options "$build_dir" "$build_options") || options_rc=$?
            if [ $options_rc -ne 0 ]; then
                if [ $options_rc -eq 2 ]; then
                    printf "\033[91mERROR: Sketch %s build in %s cannot be verified against -o\033[0m\n" "$sketchname" "$build_dir"
                else
                    printf "\033[91mERROR: Sketch %s build in %s does not match -o\033[0m\n" "$sketchname" "$build_dir"
                fi
                printf "\033[91m       -o asked for: %s\033[0m\n" "$build_options"
                printf "\033[91m       %s\033[0m\n" "$options_reason"
                printf "\033[91m       Rebuild with --build or with tests_build.sh -o to refresh it\033[0m\n"
                printf "\n\n\n"
                return 1
            fi
        fi

        printf "\033[95mRunning test: %s -- Config: %s\033[0m\n" "$sketchname" "$fqbn"

        if [ $platform == "wokwi" ]; then
            # Check if target is supported by Wokwi
            if ! is_wokwi_supported "$target"; then
                printf "\033[93mSkipping %s: unsupported Wokwi target %s\033[0m\n" "$sketchname" "$target"
                printf "\n\n\n"
                return 0
            fi

            extra_args=("--target" "$target" "--embedded-services" "arduino,wokwi")
            if [[ -f "$sketchdir/diagram.$target.json" ]]; then
                extra_args+=("--wokwi-diagram" "$sketchdir/diagram.$target.json")
            fi
            if [[ "$target" == "esp32p4" ]] && [[ "${CI:-false}" != "true" ]]; then
                extra_args+=("--wokwi-usb-serial-jtag" "true")
            fi
            generate_wokwi_toml "$sketchdir" "$build_dir" "$sketchname"
        elif [ $platform == "qemu" ]; then
            PATH=$HOME/qemu/bin:$PATH
            extra_args=("--embedded-services" "qemu" "--qemu-image-path" "$build_dir/$sketchname.ino.merged.bin")

            # Check if target is supported by QEMU
            if ! is_qemu_supported "$target"; then
                printf "\033[91mUnsupported QEMU target: %s\033[0m\n" "$target"
                exit 1
            fi

            # Get QEMU architecture for target
            qemu_arch=$(get_arch "$target")
            if [ "$qemu_arch" == "xtensa" ]; then
                extra_args+=("--qemu-prog-path" "qemu-system-xtensa" "--qemu-cli-args=\"-machine $target -m 4M -nographic\"")
            elif [ "$qemu_arch" == "riscv32" ]; then
                extra_args+=("--qemu-prog-path" "qemu-system-riscv32" "--qemu-cli-args=\"-machine $target -icount 3 -nographic\"")
            else
                printf "\033[91mUnknown QEMU architecture for target: %s\033[0m\n" "$target"
                exit 1
            fi
        else
            # The USB download interface is not necessarily the sketch's UART.
            # Use the same explicit port for erase, upload, and monitoring.
            extra_args=("--embedded-services" "esp,arduino" "--port" "$port")
            if [ "$erase_flash" -eq 1 ]; then
                esptool -c "$target" -p "$port" erase-flash || return $?
            fi
        fi

        rm "$sketchdir"/diagram.json 2>/dev/null || true

        # Build pytest command as an array to properly handle arguments
        local suite="${test_type}_${platform}_${target}_${sketchname}${i}"
        build_pytest_selection "$sketchdir" || { error=1; continue; }
        local pytest_cmd=(
            pytest -s "${pytest_selection[@]}"
            --build-dir "$build_dir"
            "${extra_args[@]}"
        )

        if [ -n "$wifi_ssid" ]; then
            pytest_cmd+=(--wifi-ssid "$wifi_ssid")
        fi
        if [ -n "$wifi_password" ]; then
            pytest_cmd+=(--wifi-password "$wifi_password")
        fi
        if [ "$skip_autoflash" -eq 1 ]; then
            pytest_cmd+=(--skip-autoflash y)
        fi
        if [ -n "$esptool_baud" ]; then
            pytest_cmd+=(--esptool-baud "$esptool_baud")
        fi

        run_pytest_attempts "$report_file" "$suite" "${pytest_cmd[@]}" || error=$?
    done
    return $error
}

# Check a build directory against the -o board options the caller asked for.
# Prints the reason on failure, nothing on success.
#
# Returns:
#   0  the build matches the requested options
#   1  the build was made with different options (details printed)
#   2  the build cannot be verified (details printed)
#
# Only the keys the caller passed are compared: defaults and the ci.yml
# fqbn_append legitimately appear in the built FQBN without being on the command
# line. Key order and spacing are ignored.
function check_build_options {
    local build_dir=$1
    local expected=$2
    local options_file="$build_dir/build.options.json"

    # Without a recorded FQBN there is no evidence the build matches -o, so
    # treat it as a failure instead of running an arbitrary stale binary.
    if [ ! -f "$options_file" ]; then
        printf 'missing %s, so the build cannot be verified\n' "$options_file"
        return 2
    fi

    local built_fqbn
    built_fqbn=$(sed -n 's/.*"fqbn"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$options_file")
    if [ -z "$built_fqbn" ]; then
        printf 'no fqbn recorded in %s, so the build cannot be verified\n' "$options_file"
        return 2
    fi

    local drift
    # -o REPLACES the FQBN options, so a matching build must contain exactly the
    # requested keys. A subset check would let an older non--o build (which also
    # carries target defaults and fqbn_append) pass as if it were built with -o.
    drift=$(awk -v expected="$expected" -v built="${built_fqbn#*:*:*:}" -v board="$(echo "$built_fqbn" | cut -d':' -f3)" '
        BEGIN {
            # esp32p4 rewrites CDCOnBoot inside the build (apply_cdc_on_boot_opt),
            # so a matching -o can never be confirmed for that key there.
            # Other targets keep what the caller asked for, so keep checking it.
            if (board == "esp32p4") skip["CDCOnBoot"] = 1
            n = split(built, b, ",")
            for (i = 1; i <= n; i++) {
                gsub(/^[[:space:]]+|[[:space:]]+$/, "", b[i])
                if (b[i] == "") continue
                k = b[i]; sub(/=.*/, "", k)
                if (k in skip) continue
                builtmap[k] = b[i]
            }
            m = split(expected, e, ",")
            for (i = 1; i <= m; i++) {
                gsub(/^[[:space:]]+|[[:space:]]+$/, "", e[i])
                if (e[i] == "") continue
                k = e[i]; sub(/=.*/, "", k)
                if (k in skip) continue
                expectedmap[k] = e[i]
                if (!(k in builtmap)) printf "%s (not in build) ", e[i]
                else if (builtmap[k] != e[i]) printf "%s (built: %s) ", e[i], builtmap[k]
            }
            # Keys the build has but -o did not ask for mean it is not an -o build.
            for (k in builtmap) {
                if ((k in expectedmap) || (k in skip)) continue
                printf "%s (only in build) ", builtmap[k]
            }
        }')

    if [ -n "$drift" ]; then
        printf '%s\n' "$drift"
        return 1
    fi
    return 0
}

# Rebuild the tests selected on the command line before running them.
#
# Options given after --build are forwarded verbatim, so build-only flags
# (-d, -fa, -prefs=...) reach builders without this script having to know them.
# Those go LAST: build_sketch treats everything after the first flag it does not
# recognise as extra compiler arguments, so nothing may be appended behind them.
function rebuild_selected_tests {
    local build_script="${SCRIPTS_DIR_CONFIG}/tests_build.sh"
    local build_args=()
    local build_targets
    local build_sketches

    if [ ! -f "$build_script" ]; then
        printf "\033[91mERROR: Build script not found: %s\033[0m\n" "$build_script"
        return 1
    fi

    build_targets=$(IFS=','; echo "${targets_to_run[*]}")
    build_sketches=$(IFS=','; echo "${sketches_to_run[*]}")
    build_args+=("-t" "$build_targets")
    # In chunk mode the run picks its sketches by chunking the folder and ignores
    # an explicit -s, and the two sides count sketches differently (the run
    # ignores requirements, the build enforces them), so the chunk boundaries do
    # not line up. Build the whole set for these targets instead of trying to
    # mirror a chunk: it is a superset of any chunk the run will execute, and
    # sketches that still fail requirements are skipped by the run as well.
    if [ $chunk_run -eq 0 ] && [ -n "$build_sketches" ]; then
        build_args+=("-s" "$build_sketches")
    fi
    if [ -n "$test_type" ] && [ "$test_type" != "all" ]; then
        build_args+=("--type" "$test_type")
    fi
    # -o has the same meaning on both sides: FQBN board options, which select a
    # single configuration and land in build.tmp instead of the ci.yml fqbn list.
    # Skipped when it came in through --build, since it is already forwarded.
    if [ "$options" -eq 1 ] && [ "${build_o_forwarded:-0}" -eq 0 ]; then
        build_args+=("-o" "$build_options")
    fi

    # Forwarded options last, so anything build_sketch does not recognise lands
    # in its extra-args tail as the caller intended.
    build_args+=("${build_passthrough[@]}")

    printf "\033[95mRebuilding tests before running: %s %s\033[0m\n" "$build_script" "${build_args[*]}"

    local result=0
    "$build_script" "${build_args[@]}" || result=$?

    if [ $result -ne 0 ]; then
        printf "\033[91mERROR: Build failed with error code %s\033[0m\n" "$result"
        return $result
    fi
    return 0
}

SCRIPTS_DIR="./.github/scripts"
COUNT_SKETCHES="${SCRIPTS_DIR}/sketch_utils.sh count"

platform="hardware"
chunk_run=0
options=0
build_options=""
erase=0
rebuild=0
build_passthrough=()
skip_autoflash=0
skip_retry=0
# Pytest arguments given after --pytest-args, in order.
pytest_forward_args=()
# Test files or nodes selected with --test-file.
test_file_targets=()
wifi_ssid=""
wifi_password=""
# Flash baud passed to pytest-embedded (default: its built-in 921600, which
# some USB-serial bridges cannot sustain). Seed from ESPBAUD if set, and allow
# --esptool-baud to override on the command line.
esptool_baud="${ESPBAUD:-}"

# Keep the legacy default pair when the bench has no explicit port config.
if [ -z "${ESPPORT}${ESPPORT1}${ESPPORT2}" ]; then
  ESPPORT1="/dev/ttyUSB0"
  ESPPORT2="/dev/ttyUSB1"
fi

if [ -n "${WIFI_SSID}" ]; then
  wifi_ssid="${WIFI_SSID}"
elif [ -n "${RUNNER_WIFI_SSID}" ]; then
  wifi_ssid="${RUNNER_WIFI_SSID}"
fi

if [ -n "${WIFI_PASSWORD}" ]; then
  wifi_password="${WIFI_PASSWORD}"
elif [ -n "${RUNNER_WIFI_PASSWORD}" ]; then
  wifi_password="${RUNNER_WIFI_PASSWORD}"
fi

while [ -n "$1" ]; do
    case $1 in
    --chunk )
        chunk_run=1
        ;;
    -c | -i )
        # Removed chunk flags. Unknown options stop parsing silently, so fail
        # here instead of running with the wrong selection.
        echo "ERROR: $1 was removed, use --chunk, --chunk-index <n> and --chunk-max <n>"
        exit 1
        ;;
    -Q )
        if [ ! -d "$QEMU_PATH" ]; then
            echo "QEMU path $QEMU_PATH does not exist"
            exit 1
        fi
        platform="qemu"
        ;;
    -W )
        if [[ -z $WOKWI_CLI_TOKEN ]]; then
            echo "Wokwi CLI token is not set"
            exit 1
        fi
        platform="wokwi"
        ;;
    -o )
        shift
        build_options=$1
        if [ -z "$build_options" ]; then
            echo "ERROR: -o requires FQBN board options (e.g. -o \"PSRAM=disabled\")"
            exit 1
        fi
        # Passing board options pins a single configuration, so the ci.yml
        # fqbn list is not used and the build lands in build.tmp.
        options=1
        ;;
    -s )
        shift
        sketch=$1
        ;;
    -t )
        shift
        target=$1
        ;;
    --chunk-index | --chunk-max )
        chunk_opt=$1
        shift
        if [ $# -eq 0 ] || [ -z "$1" ]; then
            echo "ERROR: $chunk_opt requires a number"
            exit 1
        fi
        case "$1" in
            *[!0-9]*)
                echo "ERROR: $chunk_opt requires a number, got '$1'"
                exit 1
                ;;
        esac
        if [ "$chunk_opt" == "--chunk-index" ]; then
            chunk_index=$1
        else
            chunk_max=$1
        fi
        ;;
    -e )
        erase=1
        ;;
    --skip-autoflash )
        skip_autoflash=1
        ;;
    --esptool-baud )
        shift
        esptool_baud=$1
        ;;
    --build )
        # Arguments after --build are forwarded verbatim to tests_build.sh, so
        # build-only options (-d, -fa, ...) can be passed without
        # tests_run.sh needing to know about each one. A following
        # --pytest-args ends the build options and is handled below.
        rebuild=1
        shift
        while [ $# -gt 0 ] && [ "$1" != "--pytest-args" ]; do
            build_passthrough+=("$1")
            shift
        done
        # Leave --pytest-args in place for the next iteration.
        continue
        ;;
    --test-file )
        shift
        if [ $# -eq 0 ] || [ -z "$1" ]; then
            echo "ERROR: --test-file requires a test file or node"
            exit 1
        fi
        test_file_targets+=("$1")
        ;;
    --pytest-args )
        # Everything after --pytest-args goes to pytest verbatim.
        shift
        if [ $# -gt 0 ]; then
            pytest_forward_args=("$@")
        fi
        break
        ;;
    -k | -m | --pytest-arg | -- )
        # Removed pytest forwarding flags. Unknown options stop parsing
        # silently, so fail here instead of running with the wrong selection.
        echo "ERROR: $1 was removed, use --pytest-args or --test-file"
        exit 1
        ;;
    --no-retry | --skip-rerun )
        skip_retry=1
        ;;
    -h )
        echo "$USAGE"
        exit 0
        ;;
    --type )
        shift
        if [ $# -eq 0 ] || [ -z "$1" ]; then
            echo "ERROR: --type requires a test type (e.g. validation)"
            exit 1
        fi
        test_type=$1
        ;;
    --wifi-ssid )
        shift
        if [ $# -eq 0 ]; then
            echo "ERROR: --wifi-ssid requires an SSID"
            exit 1
        fi
        wifi_ssid=$1
        ;;
    --wifi-password )
        # An empty password is valid, so only a missing argument is an error.
        shift
        if [ $# -eq 0 ]; then
            echo "ERROR: --wifi-password requires a password"
            exit 1
        fi
        wifi_password=$1
        ;;
    -type | -wifi-ssid | -wifi-password )
        # Removed single-dash long flags. Unknown options stop parsing silently,
        # so fail here instead of running with the wrong selection.
        echo "ERROR: $1 was removed, use -${1}"
        exit 1
        ;;
    * )
        break
        ;;
    esac
    shift
done

# --build forwards everything after it to tests_build.sh unchanged. The one
# option the run side must understand is -o: it changes the build dir layout
# (build.tmp instead of build0.tmp/...), so it is mirrored here. Anything else
# is left to fail in tests_build.sh rather than being validated twice.
_passthrough_idx=0
while [ $_passthrough_idx -lt ${#build_passthrough[@]} ]; do
    if [ "${build_passthrough[$_passthrough_idx]}" == "-o" ]; then
        build_options="${build_passthrough[$((_passthrough_idx + 1))]:-}"
        options=1
        # Already in the forwarded list; do not add it a second time.
        build_o_forwarded=1
        _passthrough_idx=$((_passthrough_idx + 1))
    fi
    _passthrough_idx=$((_passthrough_idx + 1))
done
unset _passthrough_idx

# Parse comma-separated targets
if [ -n "$target" ]; then
    IFS=',' read -ra targets_to_run <<< "$target"
fi

# Parse comma-separated sketches
if [ -n "$sketch" ]; then
    IFS=',' read -ra sketches_to_run <<< "$sketch"
fi

# Select the appropriate default target list based on platform
case "$platform" in
    wokwi)   default_targets=("${WOKWI_TEST_TARGETS[@]}") ;;
    qemu)    default_targets=("${QEMU_TEST_TARGETS[@]}") ;;
    *)       default_targets=("${BUILD_TEST_TARGETS[@]}") ;;
esac

# Handle default target and sketch logic
if [ -z "$target" ] && [ -z "$sketch" ]; then
    # No target or sketch specified - run all sketches for all targets
    echo "No target or sketch specified, running all sketches for all targets"
    chunk_run=1
    # Set defaults for chunk mode when auto-enabled
    if [ -z "$chunk_index" ]; then
        chunk_index=0
    fi
    if [ -z "$chunk_max" ]; then
        chunk_max=1
    fi
    targets_to_run=("${default_targets[@]}")
    sketches_to_run=()
elif [ -z "$target" ]; then
    # No target specified, but sketch(es) specified - run sketches for all targets
    echo "No target specified, running sketch(es) '${sketches_to_run[*]}' for all targets"
    targets_to_run=("${default_targets[@]}")
elif [ -z "$sketch" ]; then
    # No sketch specified, but target(s) specified - run all sketches for targets
    echo "No sketch specified, running all sketches for target(s) '${targets_to_run[*]}'"
    chunk_run=1
    # Set defaults for chunk mode when auto-enabled
    if [ -z "$chunk_index" ]; then
        chunk_index=0
    fi
    if [ -z "$chunk_max" ]; then
        chunk_max=1
    fi
    sketches_to_run=()
fi

source "${SCRIPTS_DIR}/tests_utils.sh"

# ci.yml parsing relies on mikefarah/yq (yq-go); fail early with a clear message.
require_yq_go || exit 1

# If sketch is provided and test type is not, test type is inferred from the sketch path
if [[ $test_type == "all" ]] || [[ -z $test_type ]]; then
    if [ ${#sketches_to_run[@]} -eq 1 ]; then
        detect_test_type_and_folder "$sketch" || exit 1
    else
        test_folder="$PWD/tests"
    fi
else
    test_folder="$PWD/tests/$test_type"
fi

# Rebuild the selected tests before running them, when --build was passed.
# The run's own chunk bounds are never forwarded: in chunk mode the whole test
# folder is rebuilt for these targets, which covers whatever chunk the run
# loop picks (see rebuild_selected_tests).
if [ "$rebuild" -eq 1 ]; then
    rebuild_selected_tests || exit $?
fi

# Loop through all targets to run (each entry may be a SoC or a pipe-separated mixed pair)
error_code=0
for current_target in "${targets_to_run[@]}"; do
    echo "Running for target: $current_target"
    is_mixed_target=0
    if [[ "$current_target" == *"|"* ]]; then
        is_mixed_target=1
    fi

    if [ $chunk_run -eq 0 ]; then
        # Run specific sketches
        for current_sketch in "${sketches_to_run[@]}"; do
            echo "  Running sketch: $current_sketch"

            # Find test folder for this sketch if needed
            if [[ $test_type == "all" ]] || [[ -z $test_type ]]; then
                if ! detect_test_type_and_folder "$current_sketch"; then
                    continue
                fi
                sketch_test_folder="$test_folder"
            else
                sketch_test_folder="$test_folder"
            fi

            # Check if this is a multi-device test
            test_dir="$sketch_test_folder/$current_sketch"
            if [ -d "$test_dir" ] && [ "$(is_multi_device_test "$test_dir")" -eq 1 ]; then
                run_multi_device_test "$current_target" "$test_dir" $options $erase
                current_exit_code=$?
            elif [ $is_mixed_target -eq 1 ]; then
                echo "ERROR: Mixed target '$current_target' is only valid for multi-device tests (got: $current_sketch)"
                current_exit_code=1
            else
                run_test "$current_target" "$sketch_test_folder"/"$current_sketch"/"$current_sketch".ino $options $erase
                current_exit_code=$?
            fi
            if [ $current_exit_code -ne 0 ]; then
                error_code=$current_exit_code
            fi
        done
    else
        if [ $is_mixed_target -eq 1 ]; then
            # Mixed-target chunk mode: only multi-device tests
            target_error=0
            if [ -d "$test_folder" ]; then
                for test_dir in "$test_folder"/*; do
                    if [ -d "$test_dir" ] && [ "$(is_multi_device_test "$test_dir")" -eq 1 ]; then
                        exit_code=0
                        run_multi_device_test "$current_target" "$test_dir" $options $erase || exit_code=$?
                        if [ $exit_code -ne 0 ]; then
                            target_error=$exit_code
                        fi
                    fi
                done
            fi
            if [ $target_error -ne 0 ]; then
                error_code=$target_error
            fi
            continue
        fi

        if [ "$chunk_max" -le 0 ]; then
            echo "ERROR: Chunks count must be positive number"
            exit 1
        fi

        if [ "$chunk_index" -ge "$chunk_max" ] && [ "$chunk_max" -ge 2 ]; then
            echo "ERROR: Chunk index must be less than chunks count"
            exit 1
        fi

        set +e
        # Ignore requirements as we don't have the libs. The requirements will be checked in the run_test function
        sketchcount=$(${COUNT_SKETCHES} "$test_folder" "$current_target" "1")
        set -e
        sketches=$(cat sketches.txt)
        rm -rf sketches.txt

        if [[ "$platform" == wokwi ]]; then
            limited_sketches=$(wokwi_verified_sketches "$current_target")
            if [[ -n "$limited_sketches" ]]; then
                selected=()
                for sketch in $sketches; do
                    name=${sketch##*/}
                    if [[ $'\n'"$limited_sketches"$'\n' == *$'\n'"${name%.ino}"$'\n'* ]]; then
                        selected+=("$sketch")
                    fi
                done
                sketches="${selected[*]}"
                sketchcount=${#selected[@]}
            fi
        fi

        chunk_size=$(( sketchcount / chunk_max ))
        all_chunks=$(( chunk_max * chunk_size ))
        if [ "$all_chunks" -lt "$sketchcount" ]; then
            chunk_size=$(( chunk_size + 1 ))
        fi

        start_index=0
        end_index=0
        if [ "$chunk_index" -ge "$chunk_max" ]; then
            start_index=$chunk_index
            end_index=$sketchcount
        else
            start_index=$(( chunk_index * chunk_size ))
            if [ "$sketchcount" -le "$start_index" ]; then
                continue
            fi

            end_index=$(( $(( chunk_index + 1 )) * chunk_size ))
            if [ "$end_index" -gt "$sketchcount" ]; then
                end_index=$sketchcount
            fi
        fi

        sketchnum=0
        target_error=0

        # First, run all multi-device tests in the test folder
        if [ -d "$test_folder" ]; then
            for test_dir in "$test_folder"/*; do
                if [ -d "$test_dir" ] && [ "$(is_multi_device_test "$test_dir")" -eq 1 ]; then
                    exit_code=0
                    run_multi_device_test "$current_target" "$test_dir" $options $erase || exit_code=$?
                    if [ $exit_code -ne 0 ]; then
                        target_error=$exit_code
                    fi
                fi
            done
        fi

        # Then run regular tests
        for sketch in $sketches; do

            sketchnum=$((sketchnum + 1))
            if [ "$sketchnum" -le "$start_index" ] \
            || [ "$sketchnum" -gt "$end_index" ]; then
                continue
            fi

            printf "\033[95mSketch Index %s\033[0m\n" "$((sketchnum - 1))"

            exit_code=0
            run_test "$current_target" "$sketch" $options $erase || exit_code=$?
            if [ $exit_code -ne 0 ]; then
                target_error=$exit_code
            fi
        done
        if [ $target_error -ne 0 ]; then
            error_code=$target_error
        fi
    fi
done
exit $error_code
