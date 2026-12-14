#!/usr/bin/env bash
set -euo pipefail
exec "$(dirname "$0")/build-instrumentation.sh" ethernet "$@"
