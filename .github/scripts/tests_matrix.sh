#!/bin/bash

# Source centralized SoC configuration
SCRIPTS_DIR="$(dirname "${BASH_SOURCE[0]}")"
source "${SCRIPTS_DIR}/socs_config.sh"

# QEMU is disabled for now
qemu_enabled="false"

build_types=(validation)
hw_types=(validation)
wokwi_types=(validation)
qemu_types=(validation)

if [[ $IS_PR != 'true' ]] || [[ $PERFORMANCE_ENABLED == 'true' ]]; then
    build_types+=(performance)
    hw_types+=(performance)
fi

contains() {
    local needle=$1 item
    shift
    for item in "$@"; do
        [[ $item == "$needle" ]] && return 0
    done
    return 1
}

# The same explicit list controls targeted builds, execution, and reporting.
wokwi_sketch_lists=()
for chip in "${WOKWI_LIMITED_TARGETS[@]}"; do
    sketches=()
    while IFS= read -r sketch; do
        sketches+=("$sketch")
    done < <(wokwi_verified_sketches "$chip")
    wokwi_sketch_lists+=("\"$chip\":$(array_to_json "${sketches[@]}")")
done

# Build each chip/type pair once, and only if a runtime platform needs it.
build_pairs=()
for chip in "${BUILD_TEST_TARGETS[@]}"; do
    for type in "${build_types[@]}"; do
        if { contains "$chip" "${HW_TEST_TARGETS[@]}" && contains "$type" "${hw_types[@]}"; } ||
           { contains "$chip" "${WOKWI_TEST_TARGETS[@]}" && contains "$type" "${wokwi_types[@]}"; } ||
           { [[ $qemu_enabled == true ]] && contains "$chip" "${QEMU_TEST_TARGETS[@]}" && contains "$type" "${qemu_types[@]}"; }; then
            build_sketches=""
            if contains "$chip" "${WOKWI_LIMITED_TARGETS[@]}" && ! contains "$chip" "${HW_TEST_TARGETS[@]}"; then
                build_sketches=$(wokwi_verified_sketches "$chip" | paste -sd, -)
            fi
            build_pairs+=("{\"chip\":\"$chip\",\"type\":\"$type\",\"sketches\":\"$build_sketches\"}")
        fi
    done
done
build_matrix="[$(array_to_csv "${build_pairs[@]}")]"

build_targets=$(array_to_json "${BUILD_TEST_TARGETS[@]}")
build_types_json=$(array_to_json "${build_types[@]}")
hw_targets=$(array_to_json "${HW_TEST_TARGETS[@]}")
wokwi_targets=$(array_to_json "${WOKWI_TEST_TARGETS[@]}")
qemu_targets=$(array_to_json "${QEMU_TEST_TARGETS[@]}")
qemu_types_json=$(array_to_json "${qemu_types[@]}")

mkdir -p info

# Create a single JSON file with all test matrix information
cat > info/test_matrix.json <<EOF
{
    "performance_enabled": $PERFORMANCE_ENABLED,
    "qemu_enabled": $qemu_enabled,
    "build_targets": $build_targets,
    "build_types": $build_types_json,
    "build_matrix": $build_matrix,
    "hw_targets": $hw_targets,
    "hw_types": $(array_to_json "${hw_types[@]}"),
    "wokwi_targets": $wokwi_targets,
    "wokwi_sketches": {$(array_to_csv "${wokwi_sketch_lists[@]}")},
    "wokwi_types": $(array_to_json "${wokwi_types[@]}"),
    "qemu_targets": $qemu_targets,
    "qemu_types": $qemu_types_json
}
EOF

{
    echo "build-matrix=$build_matrix"
    echo "build-targets=$build_targets"
    echo "build-types=$build_types_json"
    echo "qemu-enabled=$qemu_enabled"
    echo "qemu-targets=$qemu_targets"
    echo "qemu-types=$qemu_types_json"
} >> "$GITHUB_OUTPUT"
