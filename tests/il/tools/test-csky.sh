#!/bin/sh
# Runs tests/il's *.ssa and csky/*.ssa on the csky target: the
# drivers are built by csky-elf-gcc (CSKY_CC) and the programs run
# under qemu-cskyv2 user mode (CSKY_QEMU, the XuanTie QEMU fork).
dir=`dirname "$0"`
bin=${bin:-`ruby "$dir/../../../scripts/pathb-cg.rb"`}
cc=${CSKY_CC:-csky-elf-gcc}
qemu=${CSKY_QEMU:-qemu-cskyv2}
if ! $cc -v >/dev/null 2>&1 || ! $qemu --version >/dev/null 2>&1; then
	echo "no csky compiler or qemu"
	exit 77
fi
tmp=`mktemp -d` || exit 1
trap 'rm -rf $tmp' EXIT
rt="-nostartfiles -I$dir/../i386 -Wl,-Ttext-segment=0x10000 -Wl,--no-warn-rwx-segments $dir/csky/start.S $dir/csky/sys.c $dir/csky/rt.c"

extract() {
	awk "/^# >>> $1/ {p=1; next} /^# <<</ {p=0} p" $2 \
	| sed -e 's/# //' -e 's/#$//'
}

# no core files from a crashing test
ulimit -c 0
# Without arguments: the csky tests, the portable 32-bit ones of
# i386, and the common ones that do not take 64-bit pointers
top="abi7 cmp1 copy cup double eucl flagsink fold1 fpcnv gvn1 gvn2 isel1 isel2 isel3 ivsr-down ivsr-giveup ivsr-outside ivsr-wadd jthread-and ldhoist loadfwd-const loop mandel max philv prime rega1 rotate spill1 vec-slp"
if test $# -eq 0; then
	set -- $dir/../csky/*.ssa
	for n in abi extern long mem ops; do set -- "$@" $dir/../i386/$n.ssa; done
	for n in $top; do set -- "$@" $dir/../$n.ssa; done
fi
pass=0 fail=0 skip=0
for t in "$@"; do
	printf "%-40s" "`basename $t`..."
	if sed -e 1q $t | grep "skip.* csky\( .*\)\?$" >/dev/null; then
		echo "[skip]"; skip=$((skip+1)); continue
	fi
	if ! $bin -t csky -o $tmp/t.s $t 2>$tmp/err; then
		echo "[compiler: `head -c 200 $tmp/err | head -1`]"
		fail=$((fail+1)); continue
	fi
	extract driver $t > $tmp/drv.c
	extract output $t > $tmp/out
	# OUTLINE=1: the module goes through csky-outline.py first
	if test -n "$OUTLINE"; then
		if ! python3 -I $dir/../../../scripts/csky-outline.py --as "${CSKY_AS:-csky-elf-as} -mcpu=ck803" \
			$tmp/t.s $tmp/o.s 2>$tmp/err; then
			echo "[outline: `tail -1 $tmp/err`]"; fail=$((fail+1)); continue
		fi
		mv $tmp/o.s $tmp/t.s
	fi
	src=$tmp/t.s
	test -s $tmp/drv.c && src="$tmp/drv.c $tmp/t.s"
	if ! $cc -O1 -fsigned-char -o $tmp/exe $rt $src -lm 2>$tmp/err; then
		echo "[cc fail]"; grep -v 'warning:\|in function' $tmp/err | head -5
		fail=$((fail+1)); continue
	fi
	if test -s $tmp/out; then
		timeout 60 $qemu -cpu ck803 $tmp/exe a b c >$tmp/got 2>&1
		diff -u $tmp/got $tmp/out >$tmp/diff
		ret=$?
		why=output
	else
		timeout 60 $qemu -cpu ck803 $tmp/exe a b c >$tmp/got 2>&1
		ret=$?
		why="returned $ret"
	fi
	if test $ret -ne 0; then
		echo "[$why fail]"; fail=$((fail+1))
	else
		echo "[ok]"; pass=$((pass+1))
	fi
done
echo
echo "csky: $pass passed, $fail failed, $skip skipped"
test $fail -eq 0
