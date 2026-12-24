#!/usr/bin/env bash
# nfcxx --target=csky on qemu-cskyv2 (user mode): the cases of tests/cases and tests/c, each built by nfcxx (nfcc for .c)
# and by csky-elf-g++, both run, their status against the case's `// EXPECT:`. `// SOURCES:` files are built the same
# way, a `// GCC:` file always by csky-elf-g++, and X86-ONLY cases are skipped, as in tests/run.sh. Needs CSKY_PREFIX (csky-elf-) and
# CSKY_QEMU (XuanTie's qemu-cskyv2); exits 0 when skipped (1 with CSKY_REQUIRED set). Usage: tests/csky/run.sh [-v] [FILE...]
# CSKY_CPU (ck803, ck803e, ck803ef, ...) and CSKY_FLOAT_ABI=softfp build both compilers' programs; CSKY_QEMU_CPU
# overrides the CPU qemu emulates
#
# CSKY_LTO=full|parts|thin|slim: nfcxx's programs by link-time optimization (docs/notes/pathb-lto.md), each with one more unit
# so that a program of one unit is merged too; one whose units were not merged fails
#
# A case is counted as
#   pass    nfcxx's program gives the expected status
#   both    neither compiler's does (the case needs another target): not held against nfcxx
#   no-eh   the program needs the unwinder's tables, and the toolchain is one with setjmp/longjmp exceptions
#           (--enable-sjlj-exceptions: its libraries have no _Unwind_Resume and no __gxx_personality_v0)
#   FAIL    csky-elf-g++'s does and nfcxx's does not: compile, link or run
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
P=${CSKY_PREFIX:-csky-elf-}
Q=${CSKY_QEMU:-qemu-cskyv2}
if ! command -v "${P}g++" >/dev/null || ! "$Q" --version >/dev/null 2>&1; then
	echo "tests/csky: skipped (no ${P}g++ or $Q)"
	[ -z "${CSKY_REQUIRED:-}" ] # CI: not having them is a failure
	exit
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
LTO=${CSKY_LTO:-}
case $LTO in "" | full | parts | thin | slim) ;; *) echo "tests/csky: CSKY_LTO=$LTO: full, parts, thin or slim" >&2; exit 2 ;; esac
sjlj=0
case $("${P}g++" -dM -E -x c++ /dev/null) in *__USING_SJLJ_EXCEPTIONS__*) sjlj=1 ;; esac
export LTO sjlj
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
link() { # link OUT OBJ... (with $by = nfcxx and $LTO: through the link-time step)
	local out=$1 ld=("${P}g++")
	shift
	if [ -n "$LTO" ] && [ "${by:-}" = nfcxx ]; then
		ld=(env NFCXX_LTO_VERBOSE=1 NFCXX_LTO_PARTITIONS=0)
		[ "$LTO" = parts ] && ld+=(NFCXX_LTO_JOBS=4 NFCXX_LTO_PARTITIONS=3 NFCXX_LTO_PART_MIN=1)
		[ "$LTO" = thin ] && ld+=(NFCXX_LTO_MODE=thin)
		ld+=(ruby "$root/scripts/pathb-lto.rb" --run -- "${P}g++")
	fi
	"${ld[@]}" $MACHINE $MISMATCH -nostartfiles -nostdlib -Wl,-Ttext-segment=0x10000 -Wl,--no-warn-rwx-segments \
		"$work/start.o" "$work/sys.o" "$work/lock.o" "$(f crti.o)" "$(f crtbegin.o)" "$@" \
		-Wl,--start-group "$rt" -lstdc++ -lm -lc -lnosys -lgcc -Wl,--end-group "$(f crtend.o)" "$(f crtn.o)" -o "$out"
}
export -f f link
export P Q work root

# build OUT DRIVER SOURCE...: each source by DRIVER (nfcxx: by nfcxx or nfcc; gcc: by csky-elf-g++), the case's // GCC:
# file always by csky-elf-g++, then linked
build() {
	local out=$1 by=$2 src o i=0 objs=() std lto=()
	shift 2
	if [ -n "$LTO" ] && [ "$by" = nfcxx ]; then
		lto=(-flto)
		[ "$LTO" = slim ] && lto+=(-fno-fat-lto-objects)
		printf 'extern "C" int nfcxx_lto_other(int x) { return x + 1; }\n' >"$out.other.cpp"
		set -- "$@" "$out.other.cpp"
	fi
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
			timeout 300 "$drv" --target=csky $MACHINE ${lto[@]+"${lto[@]}"} -c "$src" -o "$o" || return 1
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
	if [ -n "$LTO" ] && [ "$n" != none ] && { grep -qE 'did not compile|not done|failed' "$d/n.err" ||
		! grep -qE ': (merged|compiled with its imports)$|left as it is \((a file-scope asm|an ifunc)' "$d/n.err"; }; then
		echo "FAIL $src not merged: $(grep -m1 -E 'did not compile|not done|failed|left as' "$d/n.err" | cut -c1-200)"
	elif [ "$n" = "$expect" ]; then
		echo "pass $src"
	elif [ "$g" != "$expect" ]; then
		echo "both $src $stage gcc=$g nfcxx=$n"
	elif [ $sjlj = 1 ] && [ $stage = link ] && grep -qE "undefined reference to \`(_Unwind_Resume|__gxx_personality_v0)'" "$d/n.err" &&
		[ -z "$(grep 'undefined reference' "$d/n.err" | grep -vE "\`(_Unwind_[A-Za-z]+|__gxx_personality_v0)'")" ]; then
		echo "no-eh $src"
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
noeh=$(grep -c ^no-eh "$log")
echo "csky: $pass passed, $fail failed, $both fail with csky-elf-g++ too, $skip x86-only skipped, $noeh need another toolchain's exceptions"
[ "$fail" = 0 ]
