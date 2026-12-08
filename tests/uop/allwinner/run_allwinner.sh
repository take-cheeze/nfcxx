#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
ruby "$ROOT/tests/uop/allwinner/test_allwinner.rb"
