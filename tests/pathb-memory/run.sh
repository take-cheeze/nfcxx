#!/usr/bin/env bash
# The memory of the Path B front end (docs/notes/pathb-memory.md): what a large unit may take, and that its output does not depend
# on where its memory comes from: from a mapped file (NFCXX_IL_FILE_MB), or from malloc with anything in it.
#   tests/pathb-memory/run.sh
set -u
cd "$(dirname "$0")/../.." || exit 2
t=tests/pathb-memory
export PATHB_REAL=${PATHB_CPFE:-$PWD/build/pathb/cmake/bin/cpfe}
[ -x "$PATHB_REAL" ] || { echo "pathb-memory: no Path B harness (scripts/setup-pathb.sh)" >&2; exit 2; }
w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
fail=0
ok() { echo "ok $1"; }
bad() { echo "FAIL $*"; fail=1; }
unset NFCXX_IL_FILE_MB MALLOC_PERTURB_

for f in library members functions; do [ $f = library ] && cp $t/library.cpp "$w/" || ruby $t/gen.rb $f > "$w/$f.cpp"; done
ir() { scripts/pathb-dump.rb --ir "$w/$1.cpp" > "$w/$2.ir" 2> "$w/$2.err"; }

# 1. the same output each way
for f in library members functions; do
  ir $f $f || { bad "$f: $(tail -2 "$w/$f.err")"; continue; }
  NFCXX_IL_FILE_MB=1 ir $f $f.file && cmp -s "$w/$f.ir" "$w/$f.file.ir" && ok "$f file" || bad "$f: other output with NFCXX_IL_FILE_MB=1"
  for fill in 1 85 170; do
    MALLOC_PERTURB_=$fill ir $f $f.$fill && cmp -s "$w/$f.ir" "$w/$f.$fill.ir" && ok "$f fill-$fill" || bad "$f: other output with MALLOC_PERTURB_=$fill"
  done
done

# 2. the memory they take. `functions` needs the text of a function to go when it is printed (215 MB without; now 77), `members` the tokens of
# the member templates to be shared by the instances of their class (380 MB without; now 127). The limits are of address space
if [ "$(uname -s)" = Linux ]; then
  cat > "$w/limited" <<'S'
#!/bin/bash
ulimit -v "$PATHB_LIMIT_KB" && exec "$PATHB_REAL" "$@"
S
  chmod +x "$w/limited"
  within() { # NAME MB
    if PATHB_LIMIT_KB=$(($2 * 1024)) PATHB_CPFE="$w/limited" ir $1 $1.limit && cmp -s "$w/$1.ir" "$w/$1.limit.ir"; then ok "$1 within $2 MB"
    else bad "$1 does not fit in $2 MB: $(tail -2 "$w/$1.limit.err")"; fi
  }
  within functions 150
  within members 230
fi
exit $fail
