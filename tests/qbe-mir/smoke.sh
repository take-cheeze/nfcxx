#!/usr/bin/env bash
# The JIT (qbemir) in about ten seconds: QBE's tests in both tiers, inline asm, and C++ exceptions from new code and from the
# code cache. The macOS job of ci.yml runs it; the other scripts here are the whole suite.
#   tests/qbe-mir/smoke.sh          build first: scripts/setup-qbe-mir.sh; needs a Path B nfcxx
set -u
cd "$(dirname "$0")"
fail=0
echo "MIR:"; ./run.sh || fail=1
echo "sljit tier:"; QBE_MIR_FLAGS=--sljit ./run.sh || fail=1
./asm.sh || fail=1
./eh-host.sh || fail=1
exit $fail
