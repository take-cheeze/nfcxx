#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
ruby tests/uop/hexagon_vision/test_vision.rb
