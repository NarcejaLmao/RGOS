#!/usr/bin/env bash
# Thin wrapper: the real build script is scripts/build.sh (the CI workflows use it too).
# Keeping a single copy stops the two from drifting apart (they did once: CI forced the
# experimental partition layouts that do not boot on the Smart Pro / Smart Pro S).
exec bash "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/scripts/build.sh" "$@"
