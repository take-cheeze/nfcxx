#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
ruby "$ROOT/tests/uop/web_targets/test_web_targets.rb"
