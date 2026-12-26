#!/bin/sh
# Exception handling: exceptions thrown through code that csky-outline.py
# merged, and through landing pads of the IL (csky/eh.ssa). tools/csky/
# outline-eh.cpp built by csky-elf-g++ (CSKY_CC sets the toolchain prefix
# through CSKY_PREFIX), with and without the merge, must print the same.
dir=`dirname "$0"`
P=${CSKY_PREFIX:-csky-elf-}
qemu=${CSKY_QEMU:-qemu-cskyv2}
tmp=`mktemp -d` || exit 1
trap 'rm -rf $tmp' EXIT
ulimit -c 0
cc="${P}g++ -mcpu=ck803"
f() { $cc -print-file-name=$1; }
# newlib's crt0 is privileged: ours, plus the gcc start files that
# register the unwind tables
sed '/^__start:/a\	bsr	__libc_init_array' $dir/csky/start.S >$tmp/start.S
link() {
	$cc -nostartfiles -nostdlib -Wl,-Ttext-segment=0x10000 -Wl,--no-warn-rwx-segments \
		$tmp/start.S -x c $dir/csky/sys.c -x none `f crti.o` `f crtbegin.o` $2 \
		-Wl,--start-group -lstdc++ -lm -lc -lnosys -lgcc -Wl,--end-group \
		`f crtend.o` `f crtn.o` -o $1
}
fail=0
for o in -Os -O2; do
	$cc $o -ffunction-sections -S $dir/csky/outline-eh.cpp -o $tmp/a.s || exit 1
	python3 -I $dir/../../../scripts/csky-outline.py --as "${P}as -mcpu=ck803" $tmp/a.s $tmp/b.s || exit 1
	grep -q 'bsr	__outlined' $tmp/b.s || { echo "nothing merged"; exit 1; }
	link $tmp/a $tmp/a.s 2>$tmp/err && link $tmp/b $tmp/b.s 2>$tmp/err || { cat $tmp/err; exit 1; }
	timeout 60 $qemu -cpu ck803 $tmp/a >$tmp/a.out 2>&1; ra=$?
	timeout 60 $qemu -cpu ck803 $tmp/b >$tmp/b.out 2>&1; rb=$?
	if test $ra = 0 && test $rb = 0 && cmp -s $tmp/a.out $tmp/b.out; then
		echo "outline eh $o [ok]"
	else
		echo "outline eh $o [fail: $ra $rb]"; fail=1
	fi
done
# landing pads of the IL (csky/eh.ssa), merged and not
case `$cc -dM -E -x c++ /dev/null` in *__USING_SJLJ_EXCEPTIONS__*)
	echo "landing pads [skip: this toolchain has setjmp's exceptions, no _Unwind_Resume]"; exit $fail ;;
esac
bin=${bin:-`ruby "$dir/../../../scripts/pathb-cg.rb"`}
$bin -t csky -o $tmp/q.s $dir/../csky/eh.ssa || exit 1
python3 -I $dir/../../../scripts/csky-outline.py --as "${P}as -mcpu=ck803" $tmp/q.s $tmp/qm.s || exit 1
grep -q 'bsr	__outlined' $tmp/qm.s || { echo "nothing merged in eh.ssa"; exit 1; }
$cc -Os -c $dir/csky/eh-driver.cpp -o $tmp/d.o || exit 1
link $tmp/a "$tmp/q.s $tmp/d.o" 2>$tmp/err && link $tmp/b "$tmp/qm.s $tmp/d.o" 2>$tmp/err || { cat $tmp/err; exit 1; }
timeout 60 $qemu -cpu ck803 $tmp/a >$tmp/a.out 2>&1; ra=$?
timeout 60 $qemu -cpu ck803 $tmp/b >$tmp/b.out 2>&1; rb=$?
if test $ra = 0 && test $rb = 0 && cmp -s $tmp/a.out $tmp/b.out && cmp -s $tmp/a.out $dir/csky/eh.out; then
	echo "landing pads [ok]"
else
	echo "landing pads [fail: $ra $rb]"; diff $dir/csky/eh.out $tmp/a.out | head; fail=1
fi
exit $fail
