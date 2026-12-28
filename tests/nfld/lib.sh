# What run.sh, options.sh, gnu.sh and script.sh share: a directory to work in, the helpers and the counts (sourced: $here and $repo are set)
work=$(mktemp -d "${TMPDIR:-/tmp}/nfld.XXXXXX"); trap 'rm -rf "$work"' EXIT
cd "$work" || exit 1
pass=0; fail=0
ok() { pass=$((pass + 1)); }
bad() { fail=$((fail + 1)); echo "FAIL $*"; }
export NFCXX_NFLD_BACKEND=ruby
nfld=(-B "$repo/scripts/nfld-bin")
# NFLD_REQUIRE_TOOLS: compilers whose absence is a failure rather than fewer tests (CI)
for tool in ${NFLD_REQUIRE_TOOLS:-}; do command -v "$tool" > /dev/null || bad "$tool is not on PATH"; done
echo 'int main(void) { return 0; }' > probe.c
gcc -static -o probe probe.c 2> /dev/null || { [ -z "${NFLD_REQUIRE_TOOLS:-}" ] || { echo "FAIL no static C library"; exit 1; }; echo "nfld: skipped (no static C library)"; exit 0; }

# same NAME DRIVER MODE OBJECTS...: linked twice, run twice
same() {
  local name="$1 $3" driver=$2; shift 2
  "$driver" -o ref "$@" || { bad "$name: the system's linker"; return; }
  "$driver" "${nfld[@]}" -o new "$@" || { bad "$name: nfld"; return; }
  timeout 60 ./ref > ref.out 2>&1; local want=$?
  timeout 60 ./new > new.out 2>&1; local got=$?
  if [ "$want" = "$got" ] && cmp -s ref.out new.out; then ok; else bad "$name: exit $got, expected $want"; diff ref.out new.out | head -5; fi
}

# says NAME EXPECTED COMMAND...: a command's output
says() {
  local name=$1 want=$2 got; shift 2
  got=$("$@" 2>&1); if [ "$got" = "$want" ]; then ok; else bad "$name: [$got], expected [$want]"; fi
}

# refuses MESSAGE ARGS...: an error with this text, exit 1, and no output file. leaves: the same with exit 3, which is for what
# another linker may do (scripts/nfld-or-ld/ld)
refuses() { fails 1 "$@"; }
leaves() { fails 3 "$@"; }
fails() {
  local status=$1 want=$2; shift 2
  rm -f e; ruby "$repo/scripts/nfld.rb" -o e "$@" > err 2>&1; local rc=$?
  if [ "$rc" = "$status" ] && [ ! -e e ] && grep -qF -- "$want" err; then ok; else bad "nfld $*: exit $rc, expected $status: $want"; head -3 err; fi
}

# same_bytes ARGS...: the native build, when it is fresh, writes what Ruby does
. "$repo/scripts/nfcxx-mrbbc-fresh.sh"
native=""; nfcxx_mrbbc_fresh "$repo" "$repo/build/mrbbc-scripts/nfld" && native=1
same_bytes() {
  if [ -z "$native" ]; then
    [ -z "${NFLD_REQUIRE_NATIVE:-}" ] || bad "no fresh native build (bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=nfld)"
    return
  fi
  g++ "${nfld[@]}" -o out "$@" && mv out ruby.out
  NFCXX_NFLD_BACKEND=mrbbc g++ "${nfld[@]}" -o out "$@"
  if cmp ruby.out out; then ok; else bad "the native build writes other bytes ($*)"; fi
}

arch=$(uname -m)
libs=/usr/lib/$arch-linux-gnu # (where the C library is)
case $arch in # the machine's name in messages; a code model whose addresses are whole ones; gcc's names of the ways to thread-local variables
aarch64) machine=AArch64; model=large; dialects="desc trad" ;;
*) machine=x86-64; model=medium; dialects="gnu2 gnu" ;;
esac
