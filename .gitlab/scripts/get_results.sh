#!/bin/bash

set -euo pipefail
exec python3 "$(dirname "$0")/collect_hw_results.py"
