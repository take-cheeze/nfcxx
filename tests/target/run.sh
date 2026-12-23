#!/usr/bin/env bash
# Freestanding cross targets (docs/notes/freestanding.md, "Targets"). For each tests/target/*.cpp:
#   1. nfcxx --freestanding --target=<EDG target> --emit-c: EDG accepts the file, so its static_asserts hold for the
#      target's tables (sizes, char signedness, predefined macros);
#   2. clang --target=<triple> compiles the generated C to an object: the C is valid for the target's compiler;
#   3. the same file is refused without --target when `// HOST-REJECTS: yes` (the host's layout differs).
# Header line: `// TARGET: <EDG target> <clang triple>`. Then the refusals: --target without --freestanding, without --emit-c,
# and an unknown target name must each exit non-zero.
cd "$(dirname "$0")/../.."
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
command -v clang >/dev/null || { echo "skip: clang not found (needed to compile the generated C for the target)"; exit 0; }
# Ubuntu's wine64 package without wine has no command on PATH
wine=; for w in wine wine64 /usr/lib/wine/wine64; do [ -n "$wine" ] || ! command -v "$w" >/dev/null || wine=$w; done
# The EDG base has the tables of its own host only: the Linux base has linux_* and win*, the macOS base has macos_arm64.
# A target without its table is skipped, not failed (nfcxx would refuse it: "no EDG target").
have_target() { [ -d "${EDG_BASE:-build/edg-base}/lib_$1" ]; }
for f in tests/target/*.cpp; do
  name=$(basename "$f" .cpp)
  read -r _ target triple < <(sed -n 's,^// TARGET: *,TARGET ,p' "$f" | head -1)
  if [ -z "${target:-}" ]; then echo "FAIL  $name: no '// TARGET:' line"; fail=1; continue; fi
  if ! have_target "$target"; then echo "skip  $name: no $target table in this EDG base"; continue; fi
  if grep -q '^// NEEDS: mingw' "$f" && ! command -v x86_64-w64-mingw32-gcc >/dev/null; then
    echo "skip  $name: needs MinGW-w64 (x86_64-w64-mingw32-gcc) at EDG setup for the win64 table"; continue
  fi
  if ./nfcxx --freestanding --emit-c --target="$target" "$f" > "$tmp/$name.c" 2> "$tmp/$name.err"; then
    if clang --target="$triple" -ffreestanding -w -std=gnu11 -c "$tmp/$name.c" -o "$tmp/$name.o" 2> "$tmp/$name.cc"; then
      echo "ok    $name ($target, $triple)"
    else
      echo "FAIL  $name: clang --target=$triple rejected the generated C"; head -4 "$tmp/$name.cc"; fail=1
    fi
    # `// RUN-QEMU: N`: the generated C built by the target's cross gcc (static, so no sysroot is needed) and run under
    # qemu-user must exit N. Skipped when the cross compiler or qemu is missing.
    if want=$(sed -n 's,^// RUN-QEMU: *,,p' "$f" | head -1) && [ -n "$want" ]; then
      case $target in
        linux_aarch64) cross=aarch64-linux-gnu-gcc; qemu=qemu-aarch64 ;;
        linux_armv7) cross=arm-linux-gnueabihf-gcc; qemu=qemu-arm ;;
        linux_riscv64) cross=riscv64-linux-gnu-gcc; qemu=qemu-riscv64 ;;
        *) cross=""; qemu="" ;;
      esac
      if [ -n "$cross" ] && command -v "$cross" >/dev/null && command -v "$qemu" >/dev/null; then
        if "$cross" -O2 -fwrapv -fno-strict-aliasing -w -static "$tmp/$name.c" -o "$tmp/$name.qemu" 2> "$tmp/$name.ld" &&
           timeout 300 "$qemu" "$tmp/$name.qemu" > /dev/null 2>&1; then got=0; else got=$?; fi
        if [ "$got" -eq "$want" ]; then echo "ok    $name: $qemu exit $got"
        else echo "FAIL  $name: $qemu exit $got, want $want"; head -4 "$tmp/$name.ld"; fail=1; fi
      else
        echo "skip  $name: running needs $cross and $qemu"
      fi
    fi
    # `// RUN-WINE: N`: the generated C built by MinGW-w64's gcc and run under wine must exit N. Wine gets a minimal
    # environment: see tests/poly/win32.sh.
    if want=$(sed -n 's,^// RUN-WINE: *,,p' "$f" | head -1) && [ -n "$want" ]; then
      if command -v x86_64-w64-mingw32-gcc >/dev/null && [ -n "$wine" ]; then
        if x86_64-w64-mingw32-gcc -O2 -fwrapv -fno-strict-aliasing -w "$tmp/$name.c" -o "$tmp/$name.exe" 2> "$tmp/$name.ld" &&
           env -i PATH=/usr/local/bin:/usr/bin:/bin HOME="$tmp" WINEPREFIX="${WINEPREFIX:-$tmp/wineprefix}" WINEDEBUG=-all timeout 300 "$wine" "$tmp/$name.exe" > /dev/null 2>&1; then got=0; else got=$?; fi
        if [ "$got" -eq "$want" ]; then echo "ok    $name: wine exit $got"
        else echo "FAIL  $name: wine exit $got, want $want"; head -4 "$tmp/$name.ld"; fail=1; fi
      else
        echo "skip  $name: running needs x86_64-w64-mingw32-gcc and wine"
      fi
    fi
  else
    echo "FAIL  $name: EDG refused it for $target"; head -4 "$tmp/$name.err"; fail=1
  fi
  # A host that already is the target's architecture (an aarch64 runner for linux_aarch64) accepts the facts by design:
  # the refusal check only says something about a different host.
  host_arch=$(uname -m)
  case "$target:$host_arch" in
    linux_aarch64:aarch64|linux_aarch64:arm64|linux_armv7:armv7l|linux_armv7:armv8l|linux_riscv64:riscv64) same_host=1 ;;
    *) same_host=0 ;;
  esac
  if grep -q '^// HOST-REJECTS: yes' "$f" && [ "$same_host" = 1 ]; then
    echo "skip  $name: the host is the $target architecture, the refusal check does not apply"
  elif grep -q '^// HOST-REJECTS: yes' "$f"; then
    if ./nfcxx --freestanding --emit-c "$f" > /dev/null 2> "$tmp/$name.host"; then
      echo "FAIL  $name: the host target accepted the $target facts (the test proves nothing)"; fail=1
    else
      echo "ok    $name: the host target refuses the $target facts"
    fi
  fi
done
# The freestanding library tests (tests/lib) through each target: EDG emits the C, clang compiles it for the triple.
# This is the library's own coverage on the other ABIs, not only the layout probes above.
for tt in "linux_aarch64 aarch64-linux-gnu" "linux_riscv64 riscv64-linux-gnu" "linux_armv7 arm-linux-gnueabihf"; do
  read -r target triple <<< "$tt"; n=0; bad=""
  if ! have_target "$target"; then echo "skip  tests/lib through $target: no $target table in this EDG base"; continue; fi
  for f in tests/lib/*.cpp; do
    name=$(basename "$f" .cpp)
    if ./nfcxx --freestanding --emit-c --target="$target" "$f" > "$tmp/lib-$target-$name.c" 2> "$tmp/lib-$target-$name.err" &&
       clang --target="$triple" -ffreestanding -w -std=gnu11 -c "$tmp/lib-$target-$name.c" -o "$tmp/lib-$target-$name.o" 2> "$tmp/lib-$target-$name.cc"; then
      n=$((n + 1))
    else
      bad="$bad $name"
    fi
  done
  if [ -z "$bad" ]; then echo "ok    tests/lib through $target: $n programs emitted and compiled by clang"
  else echo "FAIL  tests/lib through $target:$bad"; fail=1; fi
done
expect_refused() {  # expect_refused LABEL CMD...: the command must exit non-zero
  local label=$1; shift
  if "$@" > /dev/null 2> "$tmp/refuse.err"; then echo "FAIL  refuse $label: accepted"; fail=1
  else echo "ok    refuse $label: $(head -1 "$tmp/refuse.err")"; fi
}
probe=tests/target/aarch64_layout.cpp
expect_refused "without --freestanding" ./nfcxx --emit-c --target=linux_aarch64 "$probe"
expect_refused "without --emit-c" ./nfcxx --freestanding --target=linux_aarch64 -c "$probe" -o "$tmp/x.o"
expect_refused "unknown target" ./nfcxx --freestanding --emit-c --target=bogus "$probe"
exit $fail
