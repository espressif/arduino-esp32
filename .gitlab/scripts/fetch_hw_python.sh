#!/usr/bin/env bash
set -euo pipefail

# Fetch once on the internet-enabled builder. The HIL image uses CPython 3.12
# and Debian Bookworm (glibc 2.36) on x86_64, aarch64, or armv7l.
dest=${1:?usage: fetch_hw_python.sh WHEELHOUSE}
seed=$(mktemp -d)
trap 'rm -rf -- "$seed"' EXIT
mkdir -p "$dest"

pip=(python3 -m pip --disable-pip-version-check --timeout 60)
# esptool is published as an sdist. Build its portable wheel on the fetch
# runner, and resolve transitive dependencies once for the whole HIL run.
"${pip[@]}" wheel --wheel-dir "$seed" -r tests/requirements.txt PyYAML==6.0.1 \
    setuptools==80.9.0 wheel==0.45.1 'Cython==0.29.37'

locked=()
for file in "$seed"/*.whl; do
    dist=${file##*/}
    version=${dist#*-}
    locked+=("${dist%%-*}==${version%%-*}")
done

for arch in x86_64 aarch64 armv7l; do
    platforms=()
    for ((minor=36; minor>=17; minor--)); do
        platforms+=(--platform "manylinux_2_${minor}_$arch")
    done
    platforms+=(--platform "manylinux2014_$arch")
    binary=--only-binary=:all:
    if [[ "$arch" = armv7l ]]; then
        # Some projects publish no 32-bit ARM wheel. Ship their sdists along
        # with the locked build backends so isolated builds also stay offline.
        binary=--only-binary=cryptography
    fi
    "${pip[@]}" download --dest "$dest" --find-links "$seed" --no-deps "$binary" \
        --python-version 3.12 --implementation cp --abi cp312 \
        "${platforms[@]}" "${locked[@]}"
done
