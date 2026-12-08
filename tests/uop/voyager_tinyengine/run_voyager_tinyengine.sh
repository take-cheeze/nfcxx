#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
ruby "$ROOT/tests/uop/voyager_tinyengine/test_voyager_tinyengine.rb"
