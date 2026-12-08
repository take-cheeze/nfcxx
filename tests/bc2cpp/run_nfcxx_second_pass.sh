#!/usr/bin/env bash
# Native mrbbc world of the second pass's planner (the driver's compiled nfcxx-second-pass, registered in nfcxx-mrbbc.rb): every
# case must give the Ruby script's stdout bytes, stderr and status. found reads host symbols and unresolved kernel lists
# (names with regexp characters, a last line without its newline, missing files); host-symbols runs nm -C on an object g++
# made (and on a missing one), writing to /dev/stdout; plan goes through each part of its gate (and a host symbols file that
# cannot be written); rerun and run start a stub driver of a stub repository; the usage errors close the list.
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" - "$work" <<'RUBY'
require 'fileutils'
work = ARGV.fetch(0)
Dir.chdir(work)
FileUtils.mkdir_p(%w[stub/scripts tmp tmpbad/host.syms tmpnone])
File.write('stub/nfcxx', "#!/bin/sh\necho \"nfcxx: $* [$NFCXX_CUDA_HOST_SYMBOLS] [${NFCXX_CACHE-unset}] [${NFCXX_CACHE_REMOTE-unset}]\"\nexit ${STUB_RC:-0}\n")
File.chmod(0o755, 'stub/nfcxx')
File.write('stub/scripts/nfcxx.rb', "puts \"nfcxx.rb: \#{ARGV.inspect} \#{ENV['NFCXX_CUDA_HOST_SYMBOLS']}\"\nexit(ARGV.include?('-fail') ? 4 : 0)\n")
File.write('k.cpp', "namespace { template <class T> void hidden(T) {} }\ntemplate <class T> void kern(T) {}\n" \
                    "template void kern<int>(int);\nvoid use() { hidden(1); kern(2.0); }\nint g;\n")
system('g++', '-c', 'k.cpp', '-o', 'k.o') or abort 'g++ failed'
FileUtils.cp('k.o', 'out.o')
File.write('syms', "0000 T kern<int>(int)\n0000 T ns::other<float>(float)\n0000 T a.b<char>\n0000 T plainname\n")
File.write('unres', "kern\n")
File.write('unres_other', "nothere\nother\n")
File.write('unres_dot', "a.b\n")
File.write('unres_rx', "a\\.b\n.*\n")
File.write('unres_nonl', "kern")
File.write('unres_blank', "\n\nplainname\n")
File.write('tmp/k.dev.kernels.unresolved', "kern\n")
File.write('tmp/e.dev.kernels.unresolved', '')
File.write('tmp/n.dev.kernels.unresolved', "nothing_here\n")
File.write('tmpbad/k.dev.kernels.unresolved', "kern\n")
cases = [
  'found syms unres', 'found syms unres_other', 'found syms unres_dot', 'found syms unres_rx', 'found syms unres_nonl',
  'found syms unres_blank', 'found nosyms unres', 'found syms nounres', 'found syms', 'found',
  'host-symbols k.o /dev/stdout', 'host-symbols missing.o /dev/stdout', 'host-symbols k.o',
  "plan out.o tmp 1 dir/k.cu 0 '' -c dir/k.cu --cache=/c -o out.o \"it's\" '--cache='",
  "plan out.o tmp 1 n.cu 0 '' a b", "plan out.o tmp 1 e.cu 0 '' a", "plan out.o tmp 1 none.cu 0 '' a",
  "plan out.o tmp 2 k.cu 0 '' a", "plan out.o tmp 1 k.cu 1 '' a", "plan out.o tmp 1 k.cu 0 /h.syms a",
  "plan nothere.o tmp 1 k.cu 0 '' a", "plan out.o tmpbad 1 k.cu 0 '' a", "plan out.o tmp 1 k.cu 0", "plan out.o tmp 1 k.cu 0 ''",
  "rerun stub /h.syms 42 -c k.cu --cache=x", 'rerun stub /h.syms 42', 'rerun stub /h.syms', 'rerun missingroot /h 1 a',
  "run stub /h.syms -c 'a b'", 'run stub /h.syms -fail', 'run stub',
  'bogus', 'plan',
]
File.write('cases', cases.reject(&:empty?).join("\n") + "\n")
RUBY
"$ruby_bin" bc2cpp/tools/script_world/compiled_run.rb --backend mrbbc \
  --script scripts/nfcxx-second-pass-main.rb --reference-script scripts/nfcxx-second-pass.rb \
  --source scripts/host-sys.rb --source scripts/trace.rb --source scripts/nfcxx-second-pass.rb \
  --tail 'nfcxx_second_pass_main(ARGV)\n' --entry 'nfcxx_second_pass_main(ARGV)' \
  --cases "$work/cases" --bench "plan out.o tmp 1 k.cu 0 '' -c k.cu -o out.o" --repeat "${PATHB_BENCH_REPEAT:-3}" --chdir "$work"
echo 'PASS mrbbc nfcxx_second_pass'
