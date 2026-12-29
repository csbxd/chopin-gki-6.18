#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Give foreground tasks priority over a concurrent build. Keep the caller's
# CPU affinity and leave job count, cgroups and other processes untouched.
set -eu

if [ "$#" -eq 0 ]; then
    echo "Usage: sh chopin-build.sh COMMAND [ARG ...]" >&2
    exit 2
fi

# Probe with a separate command. Never retry a build that exits with an error.
if command -v chrt >/dev/null 2>&1 && chrt -i 0 sh -c ':' 2>/dev/null; then
    exec chrt -i 0 "$@"
fi
if command -v nice >/dev/null 2>&1; then
    exec nice -n 15 "$@"
fi

echo 'chopin-build: chrt and nice unavailable, keeping current priority' >&2
exec "$@"
