#!/usr/bin/env bash
# Native mrbbc world of the eccp call (the driver's compiled nfcxx-eccp-run, registered in nfcxx-mrbbc.rb): every case must give the
# Ruby script's stdout bytes, stderr and status. The commands are small shell programs that print their directory, the
# variables the call gives them, their argv and their stdin, and end with a status or a signal; the refusals (an unknown
# option, no command, a missing directory, a command that is missing or not executable) are cases too.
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
FileUtils.mkdir_p(['sub dir', 'bin'])
File.write('input', "line 1\nline 2\n")
File.write('notexec', "#!/bin/sh\necho no\n")
File.write('bin/show', <<~SH)
  #!/bin/sh
  printf 'cwd=%s\\n' "$(pwd)"
  printf 'argv0=%s\\n' "$0"
  for a in "$@"; do printf 'arg=[%s]\\n' "$a"; done
  printf 'FOO=[%s] BAR=[%s] EMPTY=[%s]\\n' "${FOO-unset}" "${BAR-unset}" "${EMPTY-unset}"
  echo to-stderr >&2
  exit "${RC:-0}"
SH
File.chmod(0o755, 'bin/show')
show = File.join(work, 'bin/show')
cases = [
  "-- #{show} a 'b c' ''",
  "--cd=sub\\ dir -- #{show}",
  "--cd= -- #{show} x",
  "--cd=/ --cd=#{work}/sub\\ dir -- #{show}",
  "--env=FOO=1 --env=BAR=a=b --env=EMPTY= -- #{show}",
  "--env=FOO --env==x -- #{show}",
  "--env=RC=3 -- #{show}",
  "--env=RC=255 --cd=sub\\ dir -- #{show} y",
  "-- sh -c 'kill -9 $$'",
  "-- sh -c 'kill -TERM $$'",
  "-- sh -c 'exit 1'",
  "-- sh -c 'echo $0' zero",
  "<input -- sh -c 'cat; echo done'",
  "<input -- cat",
  "-- true",
  "-- false",
  "-- /nonexistent/cmd a",
  "-- ./notexec",
  "-- no-such-command-nfcxx",
  "--cd=/nonexistent -- true",
  "--cd=input -- true",
  "--bogus -- true",
  "--cd",
  "",
  "--",
  "--cd=. --env=X=1",
  "-- -- #{show} --",
  "-- #{show} --cd=x --env=Y=2",
]
File.write('cases', cases.join("\n") + "\n")
RUBY
"$ruby_bin" bc2cpp/tools/script_world/compiled_run.rb --backend mrbbc \
  --script scripts/nfcxx-eccp-run-main.rb --reference-script scripts/nfcxx-eccp-run.rb \
  --source scripts/nfcxx-eccp-run.rb --tail 'nfcxx_eccp_run_main(ARGV)\n' --entry 'nfcxx_eccp_run_main(ARGV)' \
  --cases "$work/cases" --bench '-- true' --repeat "${PATHB_BENCH_REPEAT:-3}" --chdir "$work"
echo 'PASS mrbbc nfcxx_eccp_run'
