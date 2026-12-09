#!/usr/bin/env bash
# Native mrbbc world of the eccp planner (the driver's compiled nfcxx-eccp-plan, registered in nfcxx-mrbbc.rb): every case must give
# the Ruby script's stdout bytes, stderr and status. The cases run in a scratch directory with files and directories the
# planner makes absolute (moves=1), a stub repository whose cuda-cub.rb answers for -lcudart, and the record streams
# on stdin (the groups of the body's eccp_plan_input, bad streams and refused link options too).
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" - "$work" <<'RUBY'
require 'fileutils'
require 'shellwords'
work = ARGV.fetch(0)
Dir.chdir(work)
FileUtils.mkdir_p(%w[sub inc lib stub/scripts noread])
File.write('a.o', '')
File.write('sub/pre.h', '')
File.write('stub/scripts/cuda-cub.rb', "#!/bin/sh\necho /cub/libcub.a\necho\n")
File.chmod(0o755, 'stub/scripts/cuda-cub.rb')
def recs(groups) = groups.map { |name, values| "k#{name}\0" + values.map { |v| "v#{v}\0" }.join }.join
base = [['eccp', ['/opt/edg/bin/eccp']], ['std', ['--c++23']], ['dialect', ['gnu']], ['out', ['a.out']]]
full = base + %w[extra inst_opts modopts diag_opts sys_inc hosted_libs keep_static profile_opts eh_unwind cobjs cuda_opts shim
                 vlart rtlib].map { |g| [g, ["--#{g}-1", "#{g} two"]] } +
       [['picopts', ['--c_to_obj_option', '-fPIC', '--c_to_obj_option', '-Wl,-soname,libx.so.1', '--c_to_obj_option',
                     '-pthread', '-rdynamic']],
        ['pre_opts', ['--preinclude', 'old.h']]]
files = ['a.o', 'missing.o', '-Iinc', '-I', '-Llib', '-lm', '-l', '-Wl,-rpath,lib', '-Wl,-soname,x.so', '-Wl,-h,y',
         '-Wl,--dependency-file=sub/deps.d', '-Wl,-Map=nodir/x.map', '-Wl,--defsym=a=lib', '-Wl,lib/,sub,', 'sub', '-pthread']
streams = {
  'min' => recs(base),
  'full' => recs(full + [['inst_opts', ['--c_to_obj_option', '-Wl,-rpath,/r', '-fuse-ld=lld', '-x']],
                         ['eflist', ['--c_to_obj_option', '-rdynamic']]]),
  'moves' => recs(base + [['moves', ['1']], ['root', ["#{work}/stub"]], ['files', files], ['compile_only', ['0']],
                          ['preinc', ['sub/pre.h', 'missing.h', 'noread/x.h']]]),
  'moves0' => recs(base + [['moves', ['0']], ['root', ["#{work}/stub"]], ['files', files], ['preinc', ['sub/pre.h']]]),
  'cudart' => recs(base + [['root', ["#{work}/stub"]], ['files', ['-lcudart', 'x.o', '-lcudart']], ['compile_only', ['0']]]),
  'cudart_c' => recs(base + [['root', ["#{work}/stub"]], ['files', ['-lcudart']], ['compile_only', ['1']]]),
  'noasneeded' => recs(base + [['files', ['-Wl,--as-needed', '-Wl,--no-as-needed,-lfoo,-z,now,bar.o,', '-Wl,--no-as-needed']]]),
  'asneeded' => recs(base + [['files', ['-Wl,--as-needed', 'a.o']]]),
  'refused' => recs(base + [['files', ['a.o', '-Wl,--whole-archive', '-lz']]]),
  'refused2' => recs(base + [['files', ['-Wl,-Bstatic,-lz']]]),
  'emptyfiles' => recs(base + [['files', []]]),
  'binary' => recs([['eccp', ["/e\xffcp\n\n".b]], ['std', ['--c++20']], ['dialect', ["g\nnu"]], ['out', ["o\xfe ut\n".b]],
                    ['extra', ['', "\x01\x7f", "a\nb\n"]], ['moves', ['1']]]),
  'newline_moves' => recs(base.take(3) + [['out', ["sub/a.out\n\n"]], ['moves', ['1']]]),
  'empty' => '',
  'badrec' => "keccp\0v/e\0q\0",
  'valuefirst' => "v1\0keccp\0",
  'twoout' => recs(base + [['out', ['a', 'b']]]),
  'noout' => recs(base.take(3)),
  'nostd' => recs([base[0], base[2], base[3]]),
  'nolast' => recs(base).chomp("\0"),
  'many' => recs(base + [['files', Array.new(600) { |i| i.even? ? "-lx#{i}" : "f#{i}.o" }],
                         ['extra', Array.new(600) { |i| "--extra-#{i}" }]]),
}
streams.each { |name, data| File.binwrite("#{name}.rec", data) }
cases = []
streams.each_key do |name|
  cases << "<#{name}.rec '' 0 0"
end
%w[full moves].each { |name| cases << "<#{name}.rec /tmp/nfcxx.d 1 1" << "<#{name}.rec /tmp/nfcxx.d 0 1" << "<#{name}.rec '' 1 1" }
cases << '<min.rec' << '<min.rec a b' << '<min.rec a b c d' << "<min.rec 'dir with space' keep 1"
File.write('cases', cases.join("\n") + "\n")
RUBY
"$ruby_bin" bc2cpp/tools/script_world/compiled_run.rb --backend mrbbc \
  --script scripts/nfcxx-eccp-plan-main.rb --reference-script scripts/nfcxx-eccp-plan.rb \
  --source scripts/driver-state.rb --source scripts/host-sys.rb --source scripts/ecp-arg.rb --source scripts/nfcxx-linkargs.rb \
  --source scripts/nfcxx-eccp-plan.rb --tail 'nfcxx_eccp_plan_main(ARGV)\n' --entry 'nfcxx_eccp_plan_main(ARGV)' \
  --cases "$work/cases" --bench '<moves.rec /tmp/nfcxx.d 0 1' --repeat "${PATHB_BENCH_REPEAT:-3}" --chdir "$work"
echo 'PASS mrbbc nfcxx_eccp_plan'
