#!/bin/bash
# -O* reaches the gcc backend's C compile (docs/notes/o3-gaps.md): the loop's optlvl, the eccp plan's --c_to_obj_option
# and the C-input gcc call. No EDG needed: the planner takes records on stdin, the loop prints its state.
#   bash tests/nfcxx-optlvl/run.sh
set -u
cd "$(dirname "$0")/../.."
pass=0; fail=0
check() { # NAME WANT GOT
  if [ "$2" = "$3" ]; then pass=$((pass + 1)); echo "ok   $1"; else fail=$((fail + 1)); echo "FAIL $1: want [$2] got [$3]"; fi
}

plan_opt() { # PLAN records on stdin -> the -O word after the first --c_to_obj_option
  printf 'keccp\0v/stub/eccp\0kstd\0v--c++23\0kdialect\0vgnu\0kout\0v/tmp/a.out\0kmoves\0v1\0' \
    | ruby scripts/nfcxx-eccp-plan.rb /tmp/keep 1 0 2>/dev/null | tr '\0' '\n' \
    | awk '/^a--c_to_obj_option/{getline; sub(/^a/, ""); print; exit}'
}

# the planner honours optlvl, and defaults to -O2 without one
check "eccp plan: optlvl -O3" "-O3" "$(printf 'koptlvl\0v-O3\0' | cat - <(printf 'keccp\0v/stub/eccp\0kstd\0v--c++23\0kdialect\0vgnu\0kout\0v/tmp/a.out\0kmoves\0v1\0') | ruby scripts/nfcxx-eccp-plan.rb /tmp/keep 1 0 2>/dev/null | tr '\0' '\n' | awk '/^a--c_to_obj_option/{getline; sub(/^a/, ""); print; exit}')"
check "eccp plan: no optlvl is -O2" "-O2" "$(plan_opt)"

# the loop records the level (last wins, -O is -O1) and keeps it in files, for the body to drop
check "loop: -O3 in files" "1" "$(ruby scripts/nfcxx-loop.rb -O3 -c a.cpp 2>&1 | grep -c '^files+=-O3$')"
check "loop: -O is -O1" "1" "$(ruby scripts/nfcxx-loop.rb -O -c a.cpp 2>&1 | grep -c '^files+=-O$')"
check "loop: -Ofast refused" "2" "$(ruby scripts/nfcxx-loop.rb -Ofast a.cpp 2>/dev/null; echo $?)"
check "loop: -O9 refused" "2" "$(ruby scripts/nfcxx-loop.rb -O9 a.cpp 2>/dev/null; echo $?)"

echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
