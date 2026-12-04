#!/usr/bin/env bash
# The Arduino binding and the run status on the Wio route: builds each tests/mrbbc/wio/arduino/NAME.rb with
# build.sh --arduino --elf (the binding mrbbc_arduino.c, and arduino_stubs.c as the board's core and the sketch: stubs that
# print each call, and a setup()/loop() main that runs the program with mrbbc_run_status three times), runs it on qemu
# (qemu.sh), and compares its stdout with arduino/NAME.expected; the run must exit 0 with nothing on stderr (no uncaught
# error is printed, and none ends the run).
#
#   tests/mrbbc/wio/arduino_test.sh
# MRBBC_VALUE is the value layout (4, the default, 8 or 16). Exit 77 (skip) without arm-none-eabi-gcc or qemu-system-arm.
set -u
here=$(cd "$(dirname "$0")" && pwd)
for tool in arm-none-eabi-gcc qemu-system-arm; do
  if ! command -v "$tool" > /dev/null; then
    echo "wio-arduino: skipped (needs $tool)"
    exit 77
  fi
done
work=$(mktemp -d "${TMPDIR:-/tmp}/wio-arduino.XXXXXX")
trap 'rm -rf "$work"' EXIT
pass=0
fail=0
for rb in "$here"/arduino/*.rb; do
  name=$(basename "$rb" .rb)
  if ! "$here/build.sh" --arduino --elf "$rb" "$work/$name" > "$work/$name.build" 2>&1; then
    cat "$work/$name.build" >&2
    echo "FAIL $name (build)"
    fail=$((fail + 1))
    continue
  fi
  "$here/qemu.sh" "$work/$name/$name.elf" > "$work/$name.out" 2> "$work/$name.err"
  status=$?
  if [ "$status" -ne 0 ] || [ -s "$work/$name.err" ]; then
    cat "$work/$name.err" >&2
    echo "FAIL $name (exit status $status)"
    fail=$((fail + 1))
  elif ! diff -u "$here/arduino/$name.expected" "$work/$name.out"; then
    echo "FAIL $name (output)"
    fail=$((fail + 1))
  else
    pass=$((pass + 1))
  fi
done
echo "wio-arduino: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
