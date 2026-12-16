#!/bin/bash

#
# This script is used in the CI workflow. It checks all non-examples source files in libraries/ and cores/ are listed in
# CMakeLists.txt for the cmake-based IDF component
#
# If a source file is intentionally not part of the IDF component, list its
# repo-relative path in EXCLUDED_SRCS. Otherwise, update CMakeLists.txt.
#

set -e

EXCLUDED_SRCS=(
    # Used only by the prebuilt SDK link recipes.
    cores/esp32/esp32-hal-hosted-wrapper.c
)

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
cd "${ROOT}"

# pull all submodules
git submodule update --init --recursive

# Find repo source files expected to be listed in CMake. Do not filter the
# CMake list itself, so an excluded file added there still fails the check.
REPO_SRCS=$(
  find cores/esp32/ libraries/ -name 'examples' -prune -o -name '*.c' -print -o -name '*.cpp' -print \
    | grep -Fvx -f <(printf '%s\n' "${EXCLUDED_SRCS[@]}") \
    | sort
)

# find all source files named in CMakeLists.txt COMPONENT_SRCS
# file(GLOB ...) expands to absolute paths; normalize back to repo-relative paths
CMAKE_SRCS=$(
  cmake --trace-expand -P CMakeLists.txt 2>&1 \
    | grep 'set(srcs' \
    | cut -d'(' -f3 \
    | sed 's/ )$//' \
    | sed 's/^srcs //' \
    | tr ' ;' '\n' \
    | sed "s|^${ROOT}/||" \
    | grep -v '^$' \
    | sort -u
)

if ! diff -u0 --label "Repo Files" --label "srcs" <(echo "$REPO_SRCS") <(echo "$CMAKE_SRCS"); then
    echo "Source files in repo (-) and source files in CMakeLists.txt (+) don't match"
    echo "Edit CMakeLists.txt as appropriate to add/remove source files (or file(GLOB ...) patterns) from COMPONENT_SRCS"
    exit 1
fi

echo "CMakeLists.txt and repo source files match"
exit 0
