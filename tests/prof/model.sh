#!/usr/bin/env bash
# The roofline proxy (tools/prof/model.c, docs/notes/profiler-model.md): a profile of tests/prof/cprog.c taken with the
# machine measurements (NFCXX_PROFILE_BENCH=1) and callgrind instruction counts is imported and modelled. Checks that
# the model reports the machine peak and bandwidth and one bound per site, and that a profile without the measurements
# says so. Needs valgrind (callgrind) and the driver (./nfcxx). Not part of run.sh: it is the modelling test.
set -eu
cd "$(dirname "$0")/../.."
out=build/prof-model
mkdir -p "$out"
cc=${CC:-gcc}
$cc -std=c11 -O2 -Wall -Wextra -Werror tools/prof/prof2sql.c -lsqlite3 -o "$out/prof2sql"
$cc -std=c11 -O2 -Wall -Wextra -Werror tools/prof/model.c -lsqlite3 -o "$out/model"
./nfcxx --profile tests/prof/cprog.c -o "$out/cprog" > "$out/build.log" 2>&1
rm -f "$out/bench.prof" "$out/plain.prof" "$out/cg.out"
NFCXX_PROFILE="$PWD/$out/bench.prof" NFCXX_PROFILE_BENCH=1 "$out/cprog" > /dev/null
NFCXX_PROFILE="$PWD/$out/plain.prof" "$out/cprog" > /dev/null
NFCXX_PROFILE="$PWD/$out/cg.prof" valgrind --tool=callgrind --dump-instr=yes \
  --callgrind-out-file="$out/cg.out" "$out/cprog" > /dev/null 2> "$out/valgrind.log"
rm -f "$out/model.db"
"$out/prof2sql" "$out/bench.prof" "$out/model.db" "$out/cg.out" 2> "$out/import.log"
"$out/model" "$out/model.db" > "$out/bench.model"
cat "$out/bench.model"
grep -q "PROXY roofline" "$out/bench.model"
grep -q "peak .* G instr/s (measured), DRAM bandwidth" "$out/bench.model"
grep -Eq "^main +[0-9]+ +[0-9]+ .* (compute|memory)$" "$out/bench.model"
grep -Eq "^\+0x[0-9a-f]+ +[0-9]+ +[0-9]+ .* (compute|memory)$" "$out/bench.model"
# a profile without the measurements says so, rather than inventing a peak
"$out/prof2sql" "$out/plain.prof" "$out/plain.db" > /dev/null 2>&1
"$out/model" "$out/plain.db" | grep -q "no clock or bandwidth"
# with a --profile-ir file that has the bytes, the rows are its functions: the rules on a database written by hand, then a
# real file added to a measured profile of the same program
python3 tests/prof/modellines.py "$out/model" "$out/hand.db"
./nfcxx --profile tests/profile-ir/bytes.c -o "$out/bytes_prof" >> "$out/build.log" 2>&1
./nfcxx --profile-ir tests/profile-ir/bytes.c -o "$out/bytes_ir" >> "$out/build.log" 2>&1
NFCXX_PROFILE="$PWD/$out/bytes.prof" NFCXX_PROFILE_BENCH=1 "$out/bytes_prof" > /dev/null
NFCXX_PROFILE_IR="$PWD/$out/bytes.cg" NFCXX_PROFILE_IR_BYTES=1 "$out/bytes_ir" > /dev/null
rm -f "$out/lines.db"
"$out/prof2sql" "$out/bytes.prof" "$out/lines.db" "$out/bytes.cg"
"$out/model" "$out/lines.db" > "$out/lines.model"
cat "$out/lines.model"
grep -q "roofline from --profile-ir" "$out/lines.model"
grep -q "peak .* G instr/s (measured); GB/s: L1 .*, L2 .*, DRAM" "$out/lines.model"
grep -Eq "^main +[0-9]+ +[0-9]+ .* [0-9.]+% (compute|memory|mem-if-L2|mem-if-L3|mem-if-DRAM) +(none|DRAM|L3|L2|L1|over)$" "$out/lines.model"
echo "PASS tests/prof model"
