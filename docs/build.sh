#!/usr/bin/env bash
# Build the full local documentation.
#
# Activates docs/.venv when present, then runs the same esp-docs build as CI.
# The API reference pages and Doxyfile are generated automatically by
# generate_api_docs.py through the Sphinx extension.
#
# The build directory is removed first: generated toctrees/index pages are not
# always picked up by Sphinx's incremental environment, which can leave the
# sidebar showing stale page relations.
#
# Usage:
#   ./build.sh                 # warnings are errors (same as CI)
#   SPHINXOPTS= ./build.sh     # keep going on warnings
#   ./build.sh --help          # pass options through to build-docs

set -euo pipefail

DOCS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "${DOCS_DIR}"

if [[ -d "${DOCS_DIR}/.venv" ]]; then
    # shellcheck disable=SC1091
    source "${DOCS_DIR}/.venv/bin/activate"
    echo "Using virtual environment: ${DOCS_DIR}/.venv"
fi

if ! command -v doxygen >/dev/null 2>&1; then
    echo "error: doxygen not found in PATH (install it before building the docs)" >&2
    exit 1
fi

if ! command -v build-docs >/dev/null 2>&1; then
    echo "error: build-docs not found (create docs/.venv and install requirements.txt)" >&2
    exit 1
fi

export SPHINXOPTS="${SPHINXOPTS--W}"
rm -rf "${DOCS_DIR}/_build/en"
build-docs -l en "$@"

echo
echo "Documentation built at: ${DOCS_DIR}/_build/en/generic/html/index.html"
