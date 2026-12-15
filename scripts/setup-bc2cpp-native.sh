#!/usr/bin/env bash
# Build the self-AOT native bc2cpp executable via mrbbc (build/bc2cpp-native/bc2cpp).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
exec ruby "$root/bc2cpp/tools/bc2cpp/native_build.rb" "$@"
