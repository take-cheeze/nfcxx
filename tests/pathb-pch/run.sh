#!/usr/bin/env bash
# Path B EDG native precompiled headers (docs/notes/pathb-edg-pch.md):
# verifies PCH creation (-x c++-header / -x c-header / --create-pch), cross-directory reuse
# (-include X auto-loading X.gch and explicit --use-pch), identical program output vs NFCXX_NO_PCH=1,
# dependency file generation (-MD -MF), and error rejection on invalid headers.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
cpfe=${PATHB_CPFE:-$root/build/pathb/cmake/bin/cpfe}
nfcxx=$root/nfcxx
nfcc=$root/nfcc
pathb_dump=$root/scripts/pathb-dump.rb
pathb_cc=$root/scripts/pathb-cc.rb

if [ ! -x "$cpfe" ]; then
  echo "pathb-pch: skipped ($cpfe not built; run scripts/setup-pathb.sh)"
  exit 0
fi
if ! grep -qa 'mmap_address' "$cpfe"; then
  echo "pathb-pch: skipped ($cpfe built without USE_FIXED_ADDRESS_FOR_MMAP=1)"
  exit 0
fi

tmp=$(mktemp -d "${TMPDIR:-/tmp}/pathb-pch.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

pass=0; fail=0
ok()  { pass=$((pass + 1)); echo "  ok: $1"; }
bad() { fail=$((fail + 1)); echo "  FAIL: $1${2:+ ($2)}" >&2; }

mkdir -p "$tmp/build" "$tmp/src/a" "$tmp/src/b"

cat > "$tmp/build/stl_pch.hpp" <<'EOF'
#pragma once
#include <vector>
#include <string>
#include <algorithm>
#include <iostream>
inline int pch_add(int a, int b) { return a + b; }
EOF

cat > "$tmp/src/a/main.cpp" <<'EOF'
int main() {
  std::vector<int> v = {3, 1, 4, 1, 5};
  std::sort(v.begin(), v.end());
  std::string s = "pch-ok";
  std::cout << s << " " << pch_add(v[0], v.back()) << "\n";
  return 0;
}
EOF

cat > "$tmp/src/b/other.cpp" <<'EOF'
int other_fn(int x) { return pch_add(x, 7); }
EOF

# 1. Create C++ PCH via nfcxx -x c++-header with -MD -MF
if "$nfcxx" -x c++-header -MD -MF "$tmp/build/stl_pch.d" -c "$tmp/build/stl_pch.hpp" -o "$tmp/build/stl_pch.hpp.gch" &&
   [ -s "$tmp/build/stl_pch.hpp.gch" ] &&
   head -c 18 "$tmp/build/stl_pch.hpp.gch" | grep -q '^EDG C/C++ version ' &&
   grep -q 'stl_pch.hpp' "$tmp/build/stl_pch.d"; then
  ok "nfcxx -x c++-header creates EDG PCH and depfile"
else
  bad "nfcxx -x c++-header creates EDG PCH and depfile"
fi

# 2. Verify cross-directory auto-use in pathb-dump.rb (--pch-verbose)
for f in "$tmp/src/a/main.cpp" "$tmp/src/b/other.cpp"; do
  err=$("$pathb_dump" --ir --pch-verbose -include "$tmp/build/stl_pch.hpp" "$f" 2>&1 >/dev/null)
  if grep -q 'using precompiled header file' <<<"$err" && ! grep -q 'Warning:' <<<"$err"; then
    ok "pathb-dump auto-uses PCH for $(basename "$f")"
  else
    bad "pathb-dump auto-uses PCH for $(basename "$f")" "$err"
  fi
done

# 3. Compile, link, and run with PCH vs NFCXX_NO_PCH=1 and compare output
if "$nfcxx" -include "$tmp/build/stl_pch.hpp" "$tmp/src/a/main.cpp" -o "$tmp/main_pch" 2>"$tmp/err_pch" &&
   NFCXX_NO_PCH=1 "$nfcxx" -include "$tmp/build/stl_pch.hpp" "$tmp/src/a/main.cpp" -o "$tmp/main_no" 2>"$tmp/err_no" &&
   out_pch=$("$tmp/main_pch") && out_no=$("$tmp/main_no") &&
   [ "$out_pch" = "pch-ok 6" ] && [ "$out_pch" = "$out_no" ] && [ ! -s "$tmp/err_pch" ]; then
  ok "nfcxx -include with PCH produces identical output and clean stderr"
else
  bad "nfcxx -include with PCH produces identical output and clean stderr" "pch='$out_pch' no='$out_no' err='$(cat "$tmp/err_pch")'"
fi

# 4. Explicit pathb-cc.rb --create-pch / --use-pch workflow
: > "$tmp/build/stub.cpp"
if "$pathb_cc" --create-pch="$tmp/build/explicit.pch" -include "$tmp/build/stl_pch.hpp" "$tmp/build/stub.cpp" &&
   [ -s "$tmp/build/explicit.pch" ] &&
   "$pathb_cc" --use-pch="$tmp/build/explicit.pch" -include "$tmp/build/stl_pch.hpp" "$tmp/src/b/other.cpp" -o "$tmp/other.o" &&
   [ -s "$tmp/other.o" ]; then
  ok "pathb-cc --create-pch and --use-pch"
else
  bad "pathb-cc --create-pch and --use-pch"
fi

# 5. C header PCH via nfcc -x c-header and nfcc -include
cat > "$tmp/build/cpre.h" <<'EOF'
#include <stdio.h>
static inline int c_twice(int x) { return x * 2; }
EOF
cat > "$tmp/src/a/cmain.c" <<'EOF'
int main(void) { printf("c=%d\n", c_twice(21)); return 0; }
EOF
if "$nfcc" -x c-header -c "$tmp/build/cpre.h" -o "$tmp/build/cpre.h.gch" &&
   head -c 18 "$tmp/build/cpre.h.gch" | grep -q '^EDG C/C++ version ' &&
   "$nfcc" -include "$tmp/build/cpre.h" "$tmp/src/a/cmain.c" -o "$tmp/cmain" 2>"$tmp/err_c" &&
   [ "$("$tmp/cmain")" = "c=42" ] && [ ! -s "$tmp/err_c" ]; then
  ok "nfcc -x c-header and -include C PCH"
else
  bad "nfcc -x c-header and -include C PCH" "$(cat "$tmp/err_c" 2>/dev/null)"
fi

# 6. Syntax error in header fails non-zero
printf 'int broken(\n' > "$tmp/build/bad.hpp"
if "$nfcxx" -x c++-header -c "$tmp/build/bad.hpp" -o "$tmp/build/bad.hpp.gch" >/dev/null 2>&1; then
  bad "invalid header rejected" "accepted"
else
  ok "invalid header rejected"
fi

echo "pathb-pch: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
