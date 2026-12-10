# Sourced by tests/qbe-mir/*.sh (with $root set): the target the tests run qbemir for (docs/notes/qbe-mir.md,
# "Targets").
#   QBEMIR_ARCH=riscv64 tests/qbe-mir/run.sh    # build/qbe-mir-riscv64 (CC=riscv64-linux-gnu-gcc scripts/setup-qbe-mir.sh)
# The host's target by default (build/qbe-mir). Another one runs under qemu-user (QBEMIR_EMU: qemu-<arch>), with the
# cross toolchain <arch>-linux-gnu-gcc/g++ as CC and CXX (for C hosts, inline asm and drivers) and a sysroot of its
# libraries and headers as QEMU_LD_PREFIX (build/qbe-mir-<arch>/sysroot, made here from /usr/<arch>-linux-gnu: c2mir
# reads /usr/include, the dynamic loader /lib). Sets:
#   qmarch       the target (x86_64, riscv64, ...); qmqbe: QBE's name for it (amd64_sysv, rv64, ...), for `# skip` lines
#   qmdir        its build directory
#   qmexec       the words that run one of its programs (empty for the host's, or the emulator)
#   CC, CXX      its compilers (exported)
#   qmexp        its list of tests not expected to pass (tests/qbe-mir/expected, or expected-<arch>)
#   qmpb, qmil   Path B's IL for it: env arguments for nfcxx (the first four words) and pathb-ssa-build, and the
#                latter's extra flags. Path B makes x86-64 IL; aarch64's is made for QBE's arm64 (PATHB_QBE_TARGET,
#                --il-only: nfcxx and pathb-ssa-build stay the host's, without the cross CC and CXX)
qmarch=${QBEMIR_ARCH:-$(uname -m)}
qmexec=()
if [ "$qmarch" = "$(uname -m)" ]; then
  qmdir=$root/build/qbe-mir
else
  qmdir=$root/build/qbe-mir-$qmarch
  export CC=${CC:-$qmarch-linux-gnu-gcc} CXX=${CXX:-$qmarch-linux-gnu-g++}
  sys=$qmdir/sysroot
  if [ ! -d "$sys/usr" ] && [ -d "/usr/$qmarch-linux-gnu" ]; then
    mkdir -p "$sys/usr"
    ln -sfn "/usr/$qmarch-linux-gnu/lib" "$sys/lib"
    ln -sfn "/usr/$qmarch-linux-gnu/lib" "$sys/lib64"
    ln -sfn "/usr/$qmarch-linux-gnu/lib" "$sys/usr/lib"
    ln -sfn "/usr/$qmarch-linux-gnu/include" "$sys/usr/include"
  fi
  export QEMU_LD_PREFIX=${QEMU_LD_PREFIX:-$sys}
  read -r -a qmexec <<<"${QBEMIR_EMU:-qemu-$qmarch}"
fi
case $qmarch in
x86_64) qmqbe=amd64_sysv ;;
riscv64) qmqbe=rv64 ;;
aarch64) qmqbe=arm64 ;;
*) qmqbe=$qmarch ;;
esac
qmpb=() qmil=()
[ "$qmarch" = aarch64 ] && qmpb=(-u CC -u CXX PATHB_QBE_TARGET=arm64) qmil=(--il-only)
qmexp=$root/tests/qbe-mir/expected
[ -f "$root/tests/qbe-mir/expected-$qmarch" ] && qmexp=$root/tests/qbe-mir/expected-$qmarch
# whether QBE test $1's first line skips this target (# skip arm64 rv64 ...)
qmskip() { sed -e 1q "$1" | grep -q "skip.* $qmqbe\( .*\)\?$"; }
