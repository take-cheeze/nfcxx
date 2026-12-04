#!/usr/bin/env bash
# Regression for scripts/egraph-prune.rb (arXiv:2612.04180), docs/notes/egraph-semantic-prune.md. Exits nonzero on failure.
cd "$(dirname "$0")/../.." || exit 1
ruby tests/egraph-prune/check.rb "${1:-400}" "${2:-20261204}"
