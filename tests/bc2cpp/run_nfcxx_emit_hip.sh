#!/usr/bin/env bash
# Native mrbbc script world: all cases must match the Ruby CLI, including stderr and process status.
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" - "$work" <<'RUBY'
require 'base64'
require 'json'
work = ARGV.fetch(0)
cases = [["--bogus"], ["plan"], ["plan", "", "-I", "-D", "-U"],
         ["plan", "-O2", "-DA=1", "-isystem", "headers", "-I/a b", "-UX", "-std=c++20"],
         ["plan", "-I/a\nb", "-DX=1\n-I", "x\n-I", "*", "-I*", "-d", "-u"],
         ["plan", "-I/\xff\xfe".b, "-DX=\xff".b, "\xff-I".b],
         ["plan", *Array.new(512) { |i| i.even? ? "-DVALUE#{i}=#{i}" : "-O2" }]]
File.open(File.join(work, 'cases'), 'wb') do |file|
  file.puts JSON.generate([])
  cases.each { |args| file.puts JSON.generate(args.map { |arg| Base64.strict_encode64(arg) }) }
end
RUBY
"$ruby_bin" bc2cpp/tools/script_world/compiled_run.rb --backend mrbbc \
  --script scripts/nfcxx-emit-hip-main.rb --reference-script scripts/nfcxx-emit-hip.rb \
  --source scripts/nfcxx-emit-hip-core.rb --tail 'NfcxxHipOptions.new.run(ARGV)\n' --entry 'NfcxxHipOptions.new.run(ARGV)' \
  --cases-format base64-json --cases "$work/cases" --bench 'plan -O2 -DVALUE=1 -I/include -UOLD' --repeat "${PATHB_BENCH_REPEAT:-3}" --chdir "$root"
echo 'PASS mrbbc nfcxx_emit_hip'
