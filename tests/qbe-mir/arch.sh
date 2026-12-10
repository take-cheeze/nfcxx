# Sourced by tests/qbe-mir/*.sh (with root set): the target the tests run qbemir for (docs/notes/qbe-mir.md, "Targets").
#   QBEMIR_ARCH       the target (x86_64, aarch64): the host's by default; another one's build is build/qbe-mir-ARCH
#                     (QBEMIR_ARCH=ARCH scripts/setup-qbe-mir.sh), and its programs run under qemu-ARCH
#   QBEMIR_EMU        the emulator (default qemu-ARCH; QEMU_LD_PREFIX defaults to /usr/ARCH-linux-gnu)
# Sets: qmarch, qmdir (the build), qmemu (an array: the emulator, empty for the host's target), qmqbe (QBE's name of
# the target, as tests' "skip" lines say it), and CC and CXX for the target (exported: qbemir assembles inline asm
# with $CC).
qmhost=$(uname -m)
qmarch=${QBEMIR_ARCH:-$qmhost}
qmemu=()
if [ "$qmarch" = "$qmhost" ]; then
  qmdir=$root/build/qbe-mir
else
  qmdir=$root/build/qbe-mir-$qmarch
  read -r -a qmemu <<<"${QBEMIR_EMU:-qemu-$qmarch}"
  # qemu looks an absolute path up under QEMU_LD_PREFIX first: the target's libraries (/lib) and also its headers
  # (/usr/include), which c2mir reads for the C drivers
  if [ -z "${QEMU_LD_PREFIX:-}" ]; then
    QEMU_LD_PREFIX=$root/build/qemu-root-$qmarch
    mkdir -p "$QEMU_LD_PREFIX/usr"
    ln -sfn "/usr/$qmarch-linux-gnu/lib" "$QEMU_LD_PREFIX/lib"
    ln -sfn "/usr/$qmarch-linux-gnu/include" "$QEMU_LD_PREFIX/usr/include"
  fi
  export QEMU_LD_PREFIX
  export CC=${CC:-$qmarch-linux-gnu-gcc} CXX=${CXX:-$qmarch-linux-gnu-g++}
fi
case $qmarch in
  x86_64) qmqbe=amd64_sysv ;;
  aarch64) qmqbe=arm64 ;;
  riscv64) qmqbe=rv64 ;;
  *) qmqbe=$qmarch ;;
esac
