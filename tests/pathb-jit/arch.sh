# Sourced by the tests here, with $root set: the machine that they compile for.
# (macOS on arm64: macOS's bash 3.2 takes an empty array for an unset one, so each is written ${name[@]+"${name[@]}"})
#   PATHB_JIT_ARCH=aarch64 (or riscv64): with the cross compilers MACHINE-linux-gnu-gcc and -g++ and qemu-MACHINE (PATHB_JIT_EMU)
#   PATHB_JIT_ARCH=aarch64 PATHB_JIT_MACHO=1: the objects and the calling convention of macOS, on Linux (apple.c, for what of the C library they
#   call differently)
# Sets:
#   jitos             Darwin, Linux, or Apple (PATHB_JIT_MACHO=1)
#   jitarch, jitqbe   its name, and the IL's (of the tests' `# skip` lines)
#   jit               the directory of the build, which is made here when it is not up to date
#   jitexec           what runs a program of it (empty for the host's)
#   CC, CXX           its compilers (exported)
#   jitenv            env's arguments for nfcxx and pathb-ssa-build, which make its IL
#   tmp               a temporary directory, removed at the end
jithost=$(uname -m)
[ "$jithost" != arm64 ] || jithost=aarch64   # (macOS's name of it)
jitarch=${PATHB_JIT_ARCH:-$jithost} jitos=$(uname -s)
jitexec=() jitenv=()
if [ "$jitarch" = "$jithost" ]; then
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
[ "$jitos" != Darwin ] || jitqbe=arm64_apple
[ "$jitarch" = "$jithost" ] || jitenv=(-u CC -u CXX PATHB_QBE_TARGET=$jitqbe)
jit=$(ruby "$root/scripts/pathb-jit.rb") || exit 2
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
jitlib=()   # libraries that all programs need
if [ "${PATHB_JIT_MACHO:-}" = 1 ]; then
  jitos=Apple jitqbe=arm64_apple
  $CC -O1 -w -fPIC -shared -o "$tmp/libapple.so" "$root/tests/pathb-jit/apple.c" || exit 2
  jitlib=(-l "$tmp/libapple.so")
  # C is clang's then, with the headers of Linux
  printf '#!/bin/sh\nexec clang -target arm64-apple-macos13 -U__nonnull -isystem /usr/aarch64-linux-gnu/include "$@"\n' > "$tmp/apple-cc"
  chmod +x "$tmp/apple-cc"
  export CC=$tmp/apple-cc
fi
# what macOS has not
command -v nproc > /dev/null || nproc() { sysctl -n hw.ncpu; }
command -v timeout > /dev/null || timeout() { perl -e 'alarm shift; exec @ARGV or exit 127' "$@"; }
b64() { base64 | tr -d '\n'; }
export -f b64
! declare -F timeout > /dev/null || export -f timeout
