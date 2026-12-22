#!/usr/bin/env bash
# Growth rates from runs at several sizes (tools/prof/complexity.c, docs/notes/profiler-model.md): the rules on a database
# written by hand, then tests/prof/scaling.c built with --profile-ir, run at six sizes and imported with prof2sql --size.
# Needs ./nfcxx with Path B. Not part of run.sh, as tests/prof/model.sh.
set -eu
cd "$(dirname "$0")/../.."
out=build/prof-complexity
mkdir -p "$out"
cc=${CC:-gcc}
$cc -std=c11 -O2 -Wall -Wextra -Werror tools/prof/prof2sql.c -lsqlite3 -o "$out/prof2sql"
$cc -std=c11 -O2 -Wall -Wextra -Werror tools/prof/complexity.c -lsqlite3 -lm -o "$out/complexity"
python3 tests/prof/complexity.py "$out/complexity" "$out/hand.db"
./nfcxx --profile-ir tests/prof/scaling.c -o "$out/scaling" > "$out/build.log" 2>&1
rm -f "$out/scaling.db"
for n in 1000 2000 4000 8000 16000 32000; do
  NFCXX_PROFILE_IR="$PWD/$out/$n.cg" NFCXX_PROFILE_IR_BYTES=1 "$out/scaling" $n > /dev/null
  "$out/prof2sql" "$out/$n.cg" "$out/scaling.db" --size $n
done
python3 tests/prof/complexity.py "$out/complexity" "$out/scaling.db" tests/prof/scaling.c
echo "PASS tests/prof complexity"
