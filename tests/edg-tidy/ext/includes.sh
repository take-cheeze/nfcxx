# misc-header-include-cycle. Expected lines are clang-tidy 23's.
echo "=== includes: header include cycles ==="

D="$TMP/includes"
mkdir -p "$D/inc"
printf '#ifndef A_H\n#define A_H\n#include "b.h"\n#endif\n' > "$D/a.h"
printf '#ifndef B_H\n#define B_H\n  #  include "a.h"\n#endif\n' > "$D/b.h"
printf '#pragma once\n#include "self.h"\n' > "$D/self.h"
# Includes in a skipped region are not read; one through a macro is.
printf '#ifndef C_H\n#define C_H\n#if 0\n#include "c.h"\n#endif\n#define H "c.h"\n#include H\n#endif\n' > "$D/c.h"
printf '#ifndef D_H\n#define D_H\n#include "inc/e.h"\n#endif\n' > "$D/d.h"
printf '#ifndef E_H\n#define E_H\n#include "../d.h"\n#endif\n' > "$D/inc/e.h"
printf '#include "a.h"\n#include "self.h"\n#include "c.h"\n#include "d.h"\n#include "b.h"\nint x;\n' > "$D/m.cc"

C='-*,misc-header-include-cycle'
circular() { echo "warning: circular header file dependency detected while including '$1', please check the include path [misc-header-include-cycle]"; }
out=$("$BIN" --checks="$C" "$D/m.cc" -- -I"$D" 2>&1) || true
assert_contains "includes: cycle of two" "$out" "b.h:3:14: $(circular a.h)"
assert_contains "includes: direct, through a macro" "$out" "c.h:7:10: warning: direct self-inclusion of header file 'c.h' [misc-header-include-cycle]"
assert_contains "includes: name without its directory" "$out" "e.h:3:10: $(circular d.h)"
assert_contains "includes: pragma once" "$out" "self.h:2:10: warning: direct self-inclusion of header file 'self.h'"
assert_eq "includes: no other reports" "$(echo "$out" | grep -c 'warning:')" 4

# With no header filter, only the cycles of files that the main file includes.
out=$("$BIN" --checks="$C" --header-filter= "$D/m.cc" -- -I"$D" 2>&1) || true
assert_contains "includes: unfiltered cycle from the main file" "$out" "b.h:3:14: $(circular a.h)"
assert_not_contains "includes: self-inclusion filtered" "$out" "self-inclusion"

out=$("$BIN" --config="{Checks: '$C', CheckOptions: {misc-header-include-cycle.IgnoredFilesList: 'a\.h;d\.h'}}" \
  "$D/m.cc" -- -I"$D" 2>&1) || true
assert_not_contains "includes: ignored files" "$out" "circular"
assert_contains "includes: others stay" "$out" "c.h:7:10: warning: direct self-inclusion"
