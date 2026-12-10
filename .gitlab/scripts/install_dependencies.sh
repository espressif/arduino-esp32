#!/usr/bin/env bash

set -euo pipefail

export DEBIAN_FRONTEND=noninteractive

PREFETCHED_TOOLS_DIR=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --prefetched-tools)
            PREFETCHED_TOOLS_DIR="${2:?--prefetched-tools requires a directory}"
            shift 2
            ;;
        *)
            echo "ERROR: Unknown argument: $1" >&2
            exit 1
            ;;
    esac
done

if [[ -z "$PREFETCHED_TOOLS_DIR" ]]; then
    echo "[deps] Updating apt indexes"
    apt-get update -y

    echo "[deps] Installing base packages"
    apt-get install -y jq unzip curl wget

    echo "[deps] Installing PyYAML"
    # Pin PyYAML: newer isolated builds fail intermittently on some ARM runners.
    python3 -m pip install PyYAML==6.0.1
else
    echo "[deps] Using pre-fetched tools from $PREFETCHED_TOOLS_DIR (skipping apt-get)"
fi

echo "[deps] Installing yq (mikefarah/yq) for current architecture"
YQ_VERSION="v4.48.1"
ARCH="$(uname -m)"
case "$ARCH" in
    x86_64) YQ_BINARY=yq_linux_amd64 ;;
    aarch64|arm64) YQ_BINARY=yq_linux_arm64 ;;
    armv7l|armv6l|armhf|arm) YQ_BINARY=yq_linux_arm ;;
    i386|i686) YQ_BINARY=yq_linux_386 ;;
    *) echo "Unsupported architecture: $ARCH"; exit 1 ;;
esac

YQ_INSTALL_PATH="${YQ_INSTALL_PATH:-/usr/bin/yq}"
if [[ -n "$PREFETCHED_TOOLS_DIR" ]]; then
    if [[ ! -f "$PREFETCHED_TOOLS_DIR/$YQ_BINARY" ]]; then
        echo "ERROR: Missing pre-fetched yq binary '$PREFETCHED_TOOLS_DIR/$YQ_BINARY'" >&2
        exit 1
    fi
    echo "[deps] Installing pre-fetched mikefarah/yq ($YQ_BINARY)"
    cp "$PREFETCHED_TOOLS_DIR/$YQ_BINARY" "$YQ_INSTALL_PATH"
else
    echo "[deps] Downloading mikefarah/yq $YQ_VERSION ($YQ_BINARY)"
    wget -q "https://github.com/mikefarah/yq/releases/download/${YQ_VERSION}/${YQ_BINARY}" -O "$YQ_INSTALL_PATH"
fi
chmod +x "$YQ_INSTALL_PATH"
"$YQ_INSTALL_PATH" --version

echo "[deps] Dependencies installed successfully"
