#!/usr/bin/env bash
# nfcxx --target=csky on qemu-cskyv2 (user mode): the cases of tests/cases and tests/c, each built by nfcxx (nfcc for .c)
# and by csky-elf-g++, both run, their status against the case's `// EXPECT:`. `// SOURCES:` files are built the same
# way, a `// GCC:` file always by csky-elf-g++, and X86-ONLY cases are skipped, as in tests/run.sh. Needs CSKY_PREFIX (csky-elf-) and
# CSKY_QEMU (XuanTie's qemu-cskyv2); exits 0 when skipped. Usage: tests/csky/run.sh [-v] [FILE...]
# CSKY_CPU (ck803, ck803e, ck803ef, ...) and CSKY_FLOAT_ABI=softfp build both compilers' programs; CSKY_QEMU_CPU
# overrides the CPU qemu emulates
#
# A case is counted as
#   pass    nfcxx's program gives the expected status
#   both    neither compiler's does (the case needs another target): not held against nfcxx
#   FAIL    csky-elf-g++'s does and nfcxx's does not: compile, link or run
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
P=${CSKY_PREFIX:-csky-elf-}
Q=${CSKY_QEMU:-qemu-cskyv2}
if ! command -v "${P}g++" >/dev/null || ! "$Q" --version >/dev/null 2>&1; then
	echo "tests/csky: skipped (no ${P}g++ or $Q)"
	exit 0
fi
export CSKY_PREFIX=$P
CPU=${CSKY_CPU:-ck803}
MACHINE="-mcpu=$CPU${CSKY_FLOAT_ABI:+ -mfloat-abi=$CSKY_FLOAT_ABI}"
# ld refuses DSP objects beside the toolchain's libraries without this (they carry no DSP attribute)
case $CPU in *803e*) MISMATCH=-Wl,--no-warn-mismatch ;; *) MISMATCH= ;; esac
# (qemu runs the HI/LO multiplies on no ck803 model: CSKY_QEMU_CPU=ck807e runs a small program that uses them, but not
# every ck803 program, as a ck807 has no 8 bit lrw16 offsets)
QCPU=${CSKY_QEMU_CPU:-$CPU}
export CPU MACHINE MISMATCH QCPU
verbose=0
[ "${1:-}" = -v ] && { verbose=1; shift; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ulimit -c 0

# newlib's crt0 is privileged: tests/csky/start.S and sys.c, with the gcc start files that register the unwind tables
"${P}gcc" -mcpu=ck803 -c "$here/start.S" -o "$work/start.o" && "${P}gcc" -mcpu=ck803 -Os -c "$here/sys.c" -o "$work/sys.o" &&
	"${P}gcc" -mcpu=ck803 -Os -c "$here/lock.c" -o "$work/lock.o" || exit 1
f() { "${P}g++" -mcpu=ck803 -print-file-name="$1"; }
rt=$(ruby "$root/scripts/csky-rt.rb") || exit 1
export rt
link() { # link OUT OBJ...
	local out=$1
	shift
	"${P}g++" $MACHINE $MISMATCH -nostartfiles -nostdlib -Wl,-Ttext-segment=0x10000 -Wl,--no-warn-rwx-segments \
		"$work/start.o" "$work/sys.o" "$work/lock.o" "$(f crti.o)" "$(f crtbegin.o)" "$@" \
		-Wl,--start-group "$rt" -lstdc++ -lm -lc -lnosys -lgcc -Wl,--end-group "$(f crtend.o)" "$(f crtn.o)" -o "$out"
}
export -f f link
export P Q work root

# build OUT DRIVER SOURCE...: each source by DRIVER (nfcxx: by nfcxx or nfcc; gcc: by csky-elf-g++), the case's // GCC:
# file always by csky-elf-g++, then linked
build() {
	local out=$1 by=$2 src o i=0 objs=() std
	shift 2
	for src in "$@"; do
		i=$((i + 1))
		o=$out.$i.o
		case $src in
		*.c) std=(-std=gnu11 -x c) drv="$root/nfcc" ;;
		*) std=(-std=gnu++23) drv="$root/nfcxx" ;;
		esac
		stage=compile
		if [ "$by" = gcc ] || [ "$src" = "$companion" ]; then
			timeout 120 "${P}g++" $MACHINE -Os "${std[@]}" -c "$src" -o "$o" || return 1
		else
			timeout 300 "$drv" --target=csky $MACHINE -c "$src" -o "$o" || return 1
		fi
		objs+=("$o")
	done
	stage=link
	link "$out" "${objs[@]}" || return 1
	stage=run
}

one() {
	local src=$1 d expect n g stage drv dir names files=()
	d=$(mktemp -d -p "$work")
	expect=$(sed -n 's|^// EXPECT: *\([0-9]*\).*|\1|p' "$src" | head -1)
	[ -n "$expect" ] || { rm -rf "$d"; return; }
	if grep -qE '^// X86-ONLY(-pathb)?:' "$src"; then
		echo "skip $src"
		rm -rf "$d"
		return
	fi
	dir=$(dirname "$src")
	names=$(sed -n 's|^// SOURCES: *||p' "$src" | head -1)
	for x in ${names:-$(basename "$src")}; do files+=("$dir/$x"); done
	companion=$(sed -n 's|^// GCC: *\([^ ]*\).*|\1|p' "$src" | head -1)
	if [ -n "$companion" ]; then
		companion=$dir/$companion
		files+=("$companion")
	fi
	g=none
	if build "$d/g" gcc "${files[@]}" >"$d/g.err" 2>&1; then
		(cd "$d" && timeout 20 "$Q" -cpu "$QCPU" ./g >/dev/null 2>&1)
		g=$?
	fi
	n=none
	if build "$d/n" nfcxx "${files[@]}" >"$d/n.err" 2>&1; then
		(cd "$d" && timeout 20 "$Q" -cpu "$QCPU" ./n >/dev/null 2>&1)
		n=$?
	fi
	if [ "$n" = "$expect" ]; then
		echo "pass $src"
	elif [ "$g" != "$expect" ]; then
		echo "both $src $stage gcc=$g nfcxx=$n"
	else
		echo "FAIL $src $stage $n expect=$expect: $(grep -m1 -E 'error|refused|undefined|Error' "$d/n.err" | cut -c1-200)"
	fi
	rm -rf "$d"
}
export -f build
export -f one

if [ $# -eq 0 ]; then
	set -- "$root"/tests/cases/*.cpp "$root"/tests/cases/*.cc "$root"/tests/c/*.c "$here"/cases/*.c "$here"/cases/*.cpp
fi
log=$work/log
for x in "$@"; do [ -f "$x" ] && echo "$x"; done | xargs -P "${NFCXX_JOBS:-12}" -I{} bash -c 'one {}' >"$log"
grep ^FAIL "$log" | sed "s|$root/||" | sort
[ "$verbose" = 1 ] && grep ^both "$log" | sed "s|$root/||"
pass=$(grep -c ^pass "$log")
both=$(grep -c ^both "$log")
fail=$(grep -c ^FAIL "$log")
skip=$(grep -c ^skip "$log")
echo "csky: $pass passed, $fail failed, $both fail with csky-elf-g++ too, $skip x86-only skipped"
[ "$fail" = 0 ]
