#!/usr/bin/env bash
# Persists a profile to SQLite (tools/prof/prof2sql.c, docs/notes/profiler-model.md) and checks the stored rows.
# Uses the cprog program of tests/prof: a profile from the driver's --profile, imported twice; and the allocsites program
# (per-site allocation counts), imported once as the third run.
set -eu
cd "$(dirname "$0")/../.."
out=build/prof
mkdir -p "$out"
cc=${CC:-gcc}
$cc -std=c11 -O2 -Wall -Wextra -Werror tools/prof/prof2sql.c -lsqlite3 -o "$out/prof2sql"
$cc -std=c11 -O2 -Wall -Wextra -Werror tests/prof/dbcheck.c -lsqlite3 -o "$out/dbcheck"
./nfcxx --profile tests/prof/cprog.c -o "$out/cprog_db" > "$out/cprog_db.build.log" 2>&1
NFCXX_PROFILE="$PWD/$out/cprog_db.prof" "$out/cprog_db" > /dev/null
rm -f "$out/prof.db"
"$out/prof2sql" "$out/cprog_db.prof" "$out/prof.db"
"$out/prof2sql" "$out/cprog_db.prof" "$out/prof.db"
./nfcxx --profile tests/prof/allocsites.c -o "$out/allocsites" > "$out/allocsites.build.log" 2>&1
NFCXX_PROFILE="$PWD/$out/allocsites.prof" "$out/allocsites" | grep -q "^10$"
"$out/prof2sql" "$out/allocsites.prof" "$out/prof.db"
"$out/dbcheck" "$out/prof.db"
# The nfcast JIT's data (docs/notes/profile-format.md, "JIT instruction samples"): a site named by __nfcxx_prof_name and a
# samples chunk written by __nfcxx_prof_chunk, imported as a fourth run (tests/prof/jitchunk.c checks the rows).
$cc -std=c11 -O2 -Wall -Wextra -Werror -I lib/prof tests/prof/jitchunk.c lib/prof/nfcxx_prof.c lib/prof/nfcxx_machine.c -lsqlite3 -lpthread -ldl -o "$out/jitchunk"
NFCXX_PROFILE="$PWD/$out/jitchunk.prof" "$out/jitchunk" write
"$out/prof2sql" "$out/jitchunk.prof" "$out/prof.db"
"$out/jitchunk" check "$out/prof.db"
# --profile-ir's file by line (tests/prof/irlines.py checks the rows): as a run of its own, with and without the bytes, and
# added to the run of a --profile profile
./nfcxx --profile-ir tests/profile-ir/bytes.c -o "$out/irbytes" > "$out/irbytes.build.log" 2>&1
NFCXX_PROFILE_IR="$PWD/$out/irbytes.cg" NFCXX_PROFILE_IR_BYTES=1 "$out/irbytes" > /dev/null
NFCXX_PROFILE_IR="$PWD/$out/irplain.cg" "$out/irbytes" > /dev/null
rm -f "$out/ir.db"
"$out/prof2sql" "$out/irbytes.cg" "$out/ir.db"
"$out/prof2sql" "$out/irplain.cg" "$out/ir.db"
"$out/prof2sql" "$out/cprog_db.prof" "$out/ir.db" "$out/irbytes.cg"
python3 tests/prof/irlines.py "$out/ir.db" tests/profile-ir/bytes.c "$out/irbytes.cg" "$out/irplain.cg"
echo "PASS tests/prof sqlite"
