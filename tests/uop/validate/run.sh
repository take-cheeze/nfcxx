#!/usr/bin/env bash
# uopgen's translation validator and auditor (docs/notes/uop-validate.md). UOPFUZZ_SEEDS=N fuzzes more graphs (default 15);
# UOPFUZZ_EXEC=1 also runs each program against the scalar one (needs cc). With lake (Lean 4), the instance traces go through
# the verified checker too (lean/NfcxxIR/Poly.lean); tests/antt/run.sh runs them through its AnTT port as well.
set -euo pipefail
cd "$(dirname "$0")/../../.."
ruby tests/uop/validate/test_validate.rb
ruby scripts/uopgen/fuzz.rb --seeds="${UOPFUZZ_SEEDS:-15}" ${UOPFUZZ_EXEC:+--exec}
