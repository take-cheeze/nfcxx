#!/usr/bin/env bash
# bc2cpp world: scripts/llvm-to-pathb.rb, nfcxx's LLVM IR text (.ll) to Path B IR translator, compiled by bc2cpp as a
# closed world (the script-world build kind, bc2cpp/tools/script_world/) on the mruby fork of the pinned rpg-maker-clone
# (tests/bc2cpp/fetch.sh). The inputs are the .ll files of tests/llvm-pathb/cases (clang-18 -O0, or -O1 with `// OPT: 1`)
# and of tools/wasm-explorer/examples, each plain and with --wasm; the refusal and malformed-input paths; the usage paths;
# and an uncaught exception (a missing file). For every case the sealed executable's stdout, stderr and exit status are
# byte-identical to the mruby interpreter's on the same script (the uncaught case compares its report without the
# backtrace: compiled code has no line table). Prints the best-of-N wall time of the interpreter, the compiled build and
# CRuby on the benchmark input, and the speedup of the compiled build.
#   LLVM_PATHB_BENCH_REPEAT=N    runs per runtime, best kept (default 3)
#   LLVM_PATHB_WORLD_DUMP=1      compile from the entry (docs/notes/mrbbc-world-dump.md): the runner takes the world dump of the
#                                script's boot (scripts/mrbbc-world-dump.rb, in nfcast-rb, up to ScriptWorld.run) and bc2cpp
#                                compiles only what the entry and the boot reach (BC2CPP_WORLD_DUMP). Also fails unless main-root
#                                reachability then retains fewer instruction sequences than there are, keeping no "retain all".
#                                nfcast-rb, which runs the boot, needs libuv (pkg-config libuv)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
#   CLANG=clang-18               the clang that compiles the cases to .ll (default clang-18)
# The benchmark is a generated C file of 1500 small functions (about 4.5 MB of .ll, 4.1 MB of IR): the largest input the
# translator accepts that the repository has no file for. Needs Ruby 4.0 with the prism and rbs gems, rake, clang-18, a
# C/C++ compiler, bison and make. Without them it prints a skip.
cd "$(dirname "$0")/../.."
root=$PWD
# The cases, one command line each (both backends: world_cases > FILE). A line starting with ! is an uncaught exception.
world_cases() {
  # The inputs, generated from the repository's C cases the way tests/llvm-pathb/run.sh compiles them.
  dir=build/bc2cpp/llvm_to_pathb
  rm -rf "$dir"; mkdir -p "$dir/bad"
  for c in tests/llvm-pathb/cases/*.c; do
    n=$(basename "$c" .c)
    opt=-O0; grep -q '^// OPT: *1' "$c" && opt=-O1
    "$clang" "$opt" -w -S -emit-llvm -fno-discard-value-names -o "$dir/$n.ll" "$c" ||
      { echo "FAIL bc2cpp llvm-to-pathb: $clang rejected $c"; exit 1; }
  done
  # Malformed and refused variants of one case: a function that is not closed, a 32-bit triple, module asm, a top-level
  # line the translator does not know, and an empty file.
  head -n 30 "$dir/arith.ll" > "$dir/bad/unclosed.ll"
  sed 's/^target triple.*/target triple = "i386-unknown-linux-gnu"/' "$dir/arith.ll" > "$dir/bad/triple32.ll"
  { printf 'module asm "nop"\n'; cat "$dir/arith.ll"; } > "$dir/bad/asm.ll"
  { cat "$dir/arith.ll"; echo 'frobnicate'; } > "$dir/bad/toplevel.ll"
  : > "$dir/bad/empty.ll"
  # The benchmark: 1500 small functions with loops, arrays and branches, in the subset the translator covers.
  "${RUBY:-ruby}" - 1500 > "$dir/bench.c" <<'RUBY'
n = Integer(ARGV[0])
out = ["static long tab[64];"]
(1..n).each do |i|
  out << "static long g#{i}[16];"
  out << "long f#{i}(long a, long b) {"
  out << "  long s = #{i};"
  out << "  for (int k = 0; k < 16; k++) { g#{i}[k] = a * k + b + #{i}; s += g#{i}[k] ^ (s >> 3); }"
  out << "  if (s > #{i * 7}) s -= b; else s += a << 2;"
  out << "  tab[#{i % 64}] = s + (long)(unsigned char)(s & 255);"
  out << "  return s;"
  out << "}"
end
out << "int main(void) {"
out << "  long t = 0;"
(1..n).each { |i| out << "  t += f#{i}(#{i % 13}, #{i % 7});" }
out << "  return (int)(t & 127);"
out << "}"
puts out
RUBY
  "$clang" -O0 -w -S -emit-llvm -fno-discard-value-names -o "$dir/bench.ll" "$dir/bench.c" ||
    { echo "FAIL bc2cpp llvm-to-pathb: $clang rejected the benchmark source"; exit 1; }

  # The cases, one command line each. A line starting with `!` is an uncaught exception (a missing file).
  for ll in $(find "$dir" -maxdepth 1 -name '*.ll' ! -name bench.ll | LC_ALL=C sort) tools/wasm-explorer/examples/*.ll; do
    echo "$ll"
    echo "--wasm $ll"
  done
  for ll in $(find "$dir/bad" -name '*.ll' | LC_ALL=C sort); do
    echo "$ll"
  done
  echo "--wasm"                                       # no file: the usage line (a blank line would be skipped)
  echo "--wasm $dir/arith.ll $dir/arith.ll"           # two files: the usage line
  echo "$dir/arith.ll --wasm $dir/arith.ll"           # the usage line again, with the flag between
  echo "!$dir/no_such_file.ll"                       # an uncaught exception: the report without its backtrace
}
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "FAIL mrbbc llvm_to_pathb: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
clang=${CLANG:-clang-18}
command -v "$clang" >/dev/null || { echo "FAIL mrbbc llvm_to_pathb: $clang not installed"; exit 1; }
mkdir -p build/bc2cpp
cases=build/bc2cpp/llvm_to_pathb.mrbbc.cases
RUBY=$ruby_bin world_cases > "$cases"
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --script scripts/llvm-to-pathb.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "build/bc2cpp/llvm_to_pathb/bench.ll" --bench-status 0 --repeat 1 --chdir "$root" || { echo "FAIL mrbbc llvm_to_pathb: the cases differ"; exit 1; }
echo "PASS mrbbc llvm_to_pathb"
