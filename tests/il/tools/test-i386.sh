#!/bin/sh
# Runs the i386 tests (tests/il/i386/*.ssa) for the i386 and
# i386_regparm3 targets: each test's driver (the "# >>> driver"
# section, C) is compiled by gcc -m32 (with -mregparm=3 for the
# regparm target), linked with the output and the
# freestanding runtime tests/il/i386/rt.c (no 32-bit libc needed),
# and run; it must exit with 0 and print the "# >>> output"
# section if there is one.  A 64-bit Linux kernel runs the
# static i386 binaries natively.

dir=`dirname "$0"`
bin=${bin:-`ruby "$dir/../../../scripts/pathb-cg.rb"`}
tdir=$dir/../i386
tmp=${TMPDIR:-/tmp}/qbe.i386.$$
cc="${CC32:-gcc} -m32 -O1 -ffreestanding -fno-builtin -nostdlib -static -fno-pic -no-pie -fno-stack-protector -I$tdir"

extract() {
	awk "
		/^# >>> $1/ { p = 1; next }
		/^# <<</ { p = 0 }
		p
	" $2 | sed -e 's/# //' -e 's/#$//'
}

once() {
	t=$1 tgt=$2
	case $tgt in
	i386_regparm3) rp=-mregparm=3 ;;
	*) rp= ;;
	esac
	printf "%-14s %-35s" "$tgt" "$(basename $t)..."
	if ! $bin -t $tgt -o $tmp.s $t; then
		echo "[compiler fail]"
		return 1
	fi
	extract driver $t > $tmp.c
	extract output $t > $tmp.out
	if ! $cc $rp -o $tmp.exe $tmp.c $tdir/rt.c $tmp.s; then
		echo "[cc fail]"
		return 1
	fi
	if test -s $tmp.out; then
		$tmp.exe | diff -u - $tmp.out
		ret=$?
		reason=output
	else
		$tmp.exe
		ret=$?
		reason="returned $ret"
	fi
	if test $ret -ne 0; then
		echo "[$reason fail]"
		return 1
	fi
	echo "[ok]"
}

if ! ${CC32:-gcc} -m32 -c -x c -o /dev/null /dev/null 2>/dev/null; then
	echo "no gcc -m32, i386 tests skipped"
	exit 77
fi

# err-*.ssa: the compiler must refuse the test with the error of its
# first line ("# error: <text>")
refuse() {
	t=$1 tgt=$2
	printf "%-14s %-35s" "$tgt" "$(basename $t)..."
	want=`sed -n -e '1s/^# error: //p' $t`
	if $bin -t $tgt -o $tmp.s $t 2>$tmp.err; then
		echo "[not refused]"
		return 1
	fi
	if ! grep -F -e "$want" $tmp.err >/dev/null; then
		echo "[wrong error]"
		cat $tmp.err
		return 1
	fi
	echo "[ok]"
}

# m16-*.ssa: test() in real mode, compiled with -m16 and run by a
# boot sector (m16start.S) under qemu-system-i386, must return what
# it returns natively in 32-bit mode
m16() {
	t=$1 tgt=$2
	printf "%-14s %-35s" "$tgt -m16" "$(basename $t)..."
	if ! $bin -t $tgt -o $tmp.s $t || ! $bin -m16 -t $tgt -o $tmp.16.s $t; then
		echo "[compiler fail]"
		return 1
	fi
	echo '#include "rt.h"
		int test(void);
		int main(void) { rt_putd(test()); return 0; }' > $tmp.c
	if ! $cc $rp -o $tmp.exe $tmp.c $tdir/rt.c $tmp.s \
	|| ! ${CC32:-gcc} -m16 -c -o $tmp.16.o $tmp.16.s \
	|| ! ${CC32:-gcc} -m16 -c -o $tmp.st.o $tdir/m16start.S \
	|| ! ld -m elf_i386 -T $tdir/m16.ld --oformat binary -o $tmp.img $tmp.st.o $tmp.16.o; then
		echo "[cc fail]"
		return 1
	fi
	if test `wc -c < $tmp.img` -gt 8704; then
		echo "[too large]"
		return 1
	fi
	truncate -s 1474560 $tmp.img
	rm -f $tmp.ser
	timeout 60 $qemu -display none -serial file:$tmp.ser \
		-device isa-debug-exit,iobase=0xf4,iosize=1 \
		-drive format=raw,file=$tmp.img,if=floppy -boot a
	got=`od -A n -t d4 $tmp.ser 2>/dev/null | tr -d ' '`
	want=`$tmp.exe`
	if test "$got" != "$want"; then
		echo "[real mode: $got, 32-bit: $want]"
		return 1
	fi
	echo "[ok]"
}

qemu=${QEMU:-qemu-system-i386}
fail=0
count=0
test $# -eq 0 && set -- $tdir/*.ssa
for t in "$@"; do
	case `basename $t` in
	err-*)
		refuse $t i386
		fail=`expr $fail + $?`
		count=`expr $count + 1`
		continue
		;;
	m16-*)
		if ! $qemu -version >/dev/null 2>&1; then
			echo "no $qemu: `basename $t` skipped"
			continue
		fi
		for tgt in i386 i386_regparm3; do
			case $tgt in
			i386_regparm3) rp=-mregparm=3 ;;
			*) rp= ;;
			esac
			m16 $t $tgt
			fail=`expr $fail + $?`
			count=`expr $count + 1`
		done
		continue
		;;
	esac
	for tgt in i386 i386_regparm3; do
		if sed -e 1q $t | grep "skip.* $tgt\( .*\)\?$" >/dev/null; then
			continue
		fi
		once $t $tgt
		fail=`expr $fail + $?`
		count=`expr $count + 1`
	done
done
rm -f $tmp.s $tmp.c $tmp.out $tmp.exe $tmp.err $tmp.16.s $tmp.16.o $tmp.st.o $tmp.img $tmp.ser
if test $fail -ge 1; then
	echo
	echo "$fail of $count tests failed!"
else
	echo
	echo "All is fine!"
fi
exit $fail
