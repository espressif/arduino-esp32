#!/bin/bash
set -euo pipefail

: "${GITHUB_DOWNLOAD_PAT:?GITHUB_DOWNLOAD_PAT is required in GitLab}"
prefix=${ARTIFACT_PREFIX:-test-bin}
case "$prefix" in
    test-bin|test-build-info) ;;
    *)
        echo "ERROR: Unsupported ARTIFACT_PREFIX '$prefix'" >&2
        exit 1
        ;;
esac
artifact="${prefix}-${TEST_CHIP:?}-${TEST_TYPE:?}"
api="https://api.github.com/repos/${GITHUB_REPOSITORY:?}/actions"

github_curl() {
    curl --silent --show-error --fail --http1.1 --retry 4 --retry-connrefused \
        --connect-timeout 30 -H "Authorization: Bearer $GITHUB_DOWNLOAD_PAT" \
        -H 'Accept: application/vnd.github+json' "$@"
}

# Filter by exact name at the API and still page through the results, for
# example if older attempts of the same run have left expired artifacts.
find_artifact_id() {
    local name=$1 page=1 per_page=100 response id
    while :; do
        response=$(github_curl --max-time 60 --get \
            --data-urlencode "name=$name" --data "per_page=$per_page" --data "page=$page" \
            "$api/runs/$BINARIES_RUN_ID/artifacts")
        if ! jq -e '(.artifacts | type == "array")' <<< "$response" >/dev/null; then
            echo "ERROR: Invalid GitHub artifact list for run $BINARIES_RUN_ID" >&2
            return 1
        fi
        id=$(jq -r --arg name "$name" '
            [.artifacts[] | select(.name == $name and .expired == false and (.id | type == "number"))]
            | first | .id // empty
        ' <<< "$response")
        if [[ -n "$id" ]]; then
            printf '%s\n' "$id"
            return 0
        fi
        if (( $(jq '.artifacts | length' <<< "$response") < per_page )); then
            echo "ERROR: No live artifact '$name' in GitHub run $BINARIES_RUN_ID" >&2
            return 1
        fi
        page=$((page + 1))
    done
}

if [[ "$prefix" == "test-build-info" ]]; then
    bin_artifact="test-bin-${TEST_CHIP}-${TEST_TYPE}"
    echo "Verifying $bin_artifact exists in GitHub build run ${BINARIES_RUN_ID:?}"
    find_artifact_id "$bin_artifact" >/dev/null
fi

echo "Looking for $artifact in GitHub build run ${BINARIES_RUN_ID:?}"
artifact_id=$(find_artifact_id "$artifact")

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
# Request the signed ZIP URL from GitHub; curl does not forward the
# Authorization header to a different host on redirect.
github_curl --location --max-time 1200 --output "$tmp/binaries.zip" \
    "$api/artifacts/$artifact_id/zip"
if ! unzip -q "$tmp/binaries.zip" -d "$tmp/binaries"; then
    echo "ERROR: Could not extract '$artifact' (artifact $artifact_id)" >&2
    exit 1
fi
if [[ -n "${GITHUB_FIRMWARE_SHA:-}" ]]; then
    sha_file="$tmp/binaries/firmware-sha"
    if [[ ! -s "$tmp/binaries/sdkconfig.base" || ! -f "$sha_file" || "$(cat "$sha_file")" != "$GITHUB_FIRMWARE_SHA" ]]; then
        echo "ERROR: '$artifact' is missing build provenance or does not match the requested firmware SHA" >&2
        exit 1
    fi
fi
destination=${ARTIFACT_DEST:-"$HOME/.arduino/tests/$TEST_CHIP"}
mkdir -p "$destination"
cp -a "$tmp/binaries/." "$destination/"
echo "Downloaded and extracted $artifact (artifact $artifact_id)"
