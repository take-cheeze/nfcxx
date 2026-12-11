#!/usr/bin/env bash
# Build the non-mruby bytecode producers used by scripts/bc2cpp. The lowerers compile at once, one compiler each, and are
# installed in the order given; a failed one fails the script after the others are installed.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
work=$root/build/slot-bytecode
if [ "$#" -eq 0 ]; then
  set -- lua54 squirrel mpy quickjs yarv
fi
for format in "$@"; do
  case "$format" in
    lua54|squirrel|mpy|quickjs|yarv) ;;
    *)
      echo "usage: $0 [lua54|squirrel|mpy|quickjs|yarv ...]" >&2
      exit 2
      ;;
  esac
done

mkdir -p "$work"
outputs=()
names=()
pids=()
trap 'rm -f "${outputs[@]}"' EXIT
cd "$root/tools"

for format in "$@"; do
  case "$format" in
    lua54)
      name=lua54_lower
      sources=(lua54bc/lua54_{chunk,lower,lower_main}.cpp)
      ;;
    squirrel)
      name=sq_lower
      sources=(squirrelbc/sq_{chunk,lower,lower_main}.cpp)
      ;;
    mpy)
      name=mpy_lower
      sources=(mpy/mpy_{reader,lower,lower_main}.cpp common/stack_slots.cpp)
      ;;
    quickjs)
      name=qjs_lower
      sources=(quickjs/qjs_{bc,insn,lower,lower_main}.cpp)
      ;;
    yarv)
      name=yarvbc_lower
      sources=(yarvbc/yarv_{ibf,lower}.cpp yarvbc/yarvbc_lower_main.cpp common/stack_slots.cpp)
      ;;
  esac

  output=$(mktemp "$work/lower.XXXXXX")
  outputs+=("$output")
  names+=("$name")
  "${CXX:-c++}" -std=c++17 -O2 -Wall -Wextra "${sources[@]}" -o "$output" &
  pids+=($!)
done

status=0
for i in "${!pids[@]}"; do
  if wait "${pids[$i]}"; then
    mv "${outputs[$i]}" "$work/${names[$i]}"
    echo "built: $work/${names[$i]}"
  else
    echo "setup-slot-bytecode: building ${names[$i]} failed" >&2
    status=1
  fi
done
exit $status
