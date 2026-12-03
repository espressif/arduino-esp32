#!/bin/bash
set -euo pipefail

: "${GITHUB_DOWNLOAD_PAT:?GITHUB_DOWNLOAD_PAT is required in GitLab}"
artifact="test-bin-${TEST_CHIP:?}-${TEST_TYPE:?}"
api="https://api.github.com/repos/${GITHUB_REPOSITORY:?}/actions"
echo "Looking for $artifact in GitHub build run ${BINARIES_RUN_ID:?}"

github_curl() {
    curl --silent --show-error --fail --http1.1 --retry 4 --retry-connrefused \
        --connect-timeout 30 -H "Authorization: Bearer $GITHUB_DOWNLOAD_PAT" \
        -H 'Accept: application/vnd.github+json' "$@"
}

# Filter by exact name at the API and still page through the results, for
# example if older attempts of the same run have left expired artifacts.
page=1
per_page=100
while :; do
    response=$(github_curl --max-time 60 --get \
        --data-urlencode "name=$artifact" --data "per_page=$per_page" --data "page=$page" \
        "$api/runs/$BINARIES_RUN_ID/artifacts")
    if ! jq -e '(.artifacts | type == "array")' <<< "$response" >/dev/null; then
        echo "ERROR: Invalid GitHub artifact list for run $BINARIES_RUN_ID" >&2
        exit 1
    fi
    artifact_id=$(jq -r --arg name "$artifact" '
        [.artifacts[] | select(.name == $name and .expired == false and (.id | type == "number"))]
        | first | .id // empty
    ' <<< "$response")
    if [[ -n "$artifact_id" ]]; then
        break
    fi
    if (( $(jq '.artifacts | length' <<< "$response") < per_page )); then
        echo "ERROR: No live artifact '$artifact' in GitHub run $BINARIES_RUN_ID" >&2
        exit 1
    fi
    ((page += 1))
done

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
    if [[ ! -s "$tmp/binaries/sdkconfig.base" || ! -f "$tmp/binaries/firmware-sha" ||
          "$(cat "$tmp/binaries/firmware-sha")" != "$GITHUB_FIRMWARE_SHA" ]]; then
        echo "ERROR: '$artifact' is missing build provenance or does not match the requested firmware SHA" >&2
        exit 1
    fi
fi
destination=${ARTIFACT_DEST:-"$HOME/.arduino/tests/$TEST_CHIP"}
mkdir -p "$destination"
cp -a "$tmp/binaries/." "$destination/"
echo "Downloaded and extracted $artifact (artifact $artifact_id)"
