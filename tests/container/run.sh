#!/usr/bin/env bash
# The socket relay of "nfcxx container" (scripts/nfcxx-container-mux.rb), with both of its ends on this machine; no VM.
set -u
cd "$(dirname "$0")/../.." || exit 1
exec "${RUBY:-ruby}" tests/container/mux.rb
