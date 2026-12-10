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
    ${0} -c -type <test_type> <chunk_run_opts>
        Example: ${0} -c -type validation -t esp32 -i 0 -m 15

    Options:
        -e                 Erase flash before running
        --skip-autoflash   Do not flash (binaries already on the DUT)
        --esptool-baud <n> Flash baud rate passed to pytest-embedded (default: its built-in 921600)
        --no-retry         Do not rerun pytest when the first attempt fails
        --skip-rerun       Alias for --no-retry
        -type <type>       Test type directory under tests/ (e.g. validation)
        -wifi-ssid <ssid>
        -wifi-password <password>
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
        if [ "$fqbn_len" -ne 1 ]; then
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

            if [ ! -s "$build_dir/sdkconfig" ] || [ ! -s "$build_dir/$sketch_name.ino.merged.bin" ]; then
                printf "\033[93mSkipping configuration %s of %s: build not found for %s in %s\033[0m\n" "$fqbn_idx" "$test_name" "$device" "$build_dir"
                continue 2
            fi

            # Check if the build is for the correct target
            sdkconfig_path="$build_dir/sdkconfig"
            if [ -f "$sdkconfig_path" ]; then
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
        local pytest_cmd=(
            env -u ESPPORT pytest -s "$test_dir/test_$test_name.py"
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
    fi

    if [ "$len" -eq 1 ]; then
        # build_dir="$sketchdir/build"
        build_dir="$TEST_BINARIES_ROOT/$target/$sketchname/build.tmp"
        report_file="$sketchdir/$target/$sketchname.xml"
    fi

    for i in $(seq 0 $((len - 1))); do
        fqbn="Default"

        if [ "$len" -ne 1 ]; then
            fqbn=$(yq eval ".fqbn.${target} | sort | .[${i}]" "$sketchdir"/ci.yml 2>/dev/null)
        elif [ -f "$sketchdir"/ci.yml ]; then
            has_fqbn=$(yq eval ".fqbn.${target}" "$sketchdir"/ci.yml 2>/dev/null)
            if [ "$has_fqbn" != "null" ]; then
                fqbn=$(yq eval ".fqbn.${target} | .[0]" "$sketchdir"/ci.yml 2>/dev/null)
            fi
        fi

        printf "\033[95mRunning test: %s -- Config: %s\033[0m\n" "$sketchname" "$fqbn"
        if [ "$len" -ne 1 ]; then
            # build_dir="$sketchdir/build$i"
            build_dir="$TEST_BINARIES_ROOT/$target/$sketchname/build$i.tmp"
            report_file="$sketchdir/$target/$sketchname$i.xml"
        fi

        sdkconfig_path="$build_dir/sdkconfig"
        if [ ! -s "$sdkconfig_path" ] || [ ! -s "$build_dir/$sketchname.ino.merged.bin" ]; then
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
        local pytest_cmd=(
            pytest -s "$sketchdir/test_$sketchname.py"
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

SCRIPTS_DIR="./.github/scripts"
COUNT_SKETCHES="${SCRIPTS_DIR}/sketch_utils.sh count"

platform="hardware"
chunk_run=0
options=0
erase=0
skip_autoflash=0
skip_retry=0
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
    -c )
        chunk_run=1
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
    -i )
        shift
        chunk_index=$1
        ;;
    -m )
        shift
        chunk_max=$1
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
    --no-retry | --skip-rerun )
        skip_retry=1
        ;;
    -h )
        echo "$USAGE"
        exit 0
        ;;
    -type )
        shift
        test_type=$1
        ;;
    -wifi-ssid )
        shift
        wifi_ssid=$1
        ;;
    -wifi-password )
        shift
        wifi_password=$1
        ;;
    * )
        break
        ;;
    esac
    shift
done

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
