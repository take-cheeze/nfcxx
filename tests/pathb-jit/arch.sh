# Sourced by the tests here, with $root set: the machine that they compile for.
#   PATHB_JIT_ARCH=aarch64 (or riscv64): with the cross compilers MACHINE-linux-gnu-gcc and -g++ and qemu-MACHINE (PATHB_JIT_EMU)
# Sets:
#   jitarch, jitqbe   its name, and the IL's (of the tests' `# skip` lines)
#   jit               the directory of the build, which is made here when it is not up to date
#   jitexec           what runs a program of it (empty for the host's)
#   CC, CXX           its compilers (exported)
#   jitenv            env's arguments for nfcxx and pathb-ssa-build, which make its IL
#   tmp               a temporary directory, removed at the end
jitarch=${PATHB_JIT_ARCH:-$(uname -m)}
jitexec=() jitenv=()
if [ "$jitarch" = "$(uname -m)" ]; then
  export CC=${CC:-cc} CXX=${CXX:-c++}
else
  export CC=$jitarch-linux-gnu-gcc CXX=$jitarch-linux-gnu-g++ QEMU_LD_PREFIX=${QEMU_LD_PREFIX:-/usr/$jitarch-linux-gnu}
  read -r -a jitexec <<< "${PATHB_JIT_EMU:-qemu-$jitarch}"
fi
case $jitarch in
  x86_64) jitqbe=amd64_sysv ;;
  aarch64) jitqbe=arm64 ;;
  riscv64) jitqbe=rv64 ;;
  *) echo "pathb-jit: no $jitarch" >&2; exit 2 ;;
esac
[ "$jitarch" = "$(uname -m)" ] || jitenv=(-u CC -u CXX PATHB_QBE_TARGET=$jitqbe)
jit=$(ruby "$root/scripts/pathb-jit.rb") || exit 2
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
