#!/bin/bash
# The host probes started ahead (scripts/nfcxx-host-probe.rb): an answer taken is what the command prints when it is run
# then, and it is given only to the caller that would run the same command in the same environment, once.
here=$(cd "$(dirname "$0")" && pwd -P); repo=$(cd "$here/../.." && pwd -P)
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
pass=0; fail=0
# the stand-in for the compiled host-sys: prints its argument and a variable of its environment, and counts its runs
printf '#!/bin/sh\necho "$1 of ${PROBE_HOST:-none}"\necho run >> "%s/runs"\n' "$work" > "$work/host-sys"; chmod +x "$work/host-sys"
check() {  # check NAME RUBY-CODE: the code prints ok
  local got
  : > "$work/runs"
  got=$(cd "$work" && PROBE_HOST=here ruby -r "$repo/scripts/nfcxx-host-probe.rb" -e "cmd = ['$work/host-sys']; $2" 2>&1)
  if [ "$got" = ok ]; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL $1: $got"; fi
}
check "the answer of the command" 'NfcxxHostProbe.start(cmd)
  got = NfcxxHostProbe::COMMANDS.map { |c| NfcxxHostProbe.take(cmd, c, ENV.to_h) }
  puts got == NfcxxHostProbe::COMMANDS.map { |c| "#{c} of here\n" } ? "ok" : got.inspect'
check "taken once" 'NfcxxHostProbe.start(cmd)
  a = NfcxxHostProbe.take(cmd, "host_dialect", ENV.to_h)
  b = NfcxxHostProbe.take(cmd, "host_dialect", ENV.to_h)
  puts a == "host_dialect of here\n" && b.nil? ? "ok" : [a, b].inspect'
check "another environment" 'NfcxxHostProbe.start(cmd)
  got = NfcxxHostProbe.take(cmd, "host_dialect", ENV.to_h.merge("PROBE_HOST" => "there"))
  puts got.nil? ? "ok" : got.inspect'
check "the environment changed after the start" 'NfcxxHostProbe.start(cmd)
  ENV["NFCXX_SYS_INCLUDES"] = "/x"
  got = NfcxxHostProbe.take(cmd, "host_sys_includes", ENV.to_h)
  puts got.nil? ? "ok" : got.inspect'
check "another command" 'NfcxxHostProbe.start(cmd)
  got = [NfcxxHostProbe.take(["ruby", cmd[0]], "host_dialect", ENV.to_h), NfcxxHostProbe.take(cmd, "host_qbe_target", ENV.to_h)]
  puts got == [nil, nil] ? "ok" : got.inspect'
check "not started under an interpreter" 'NfcxxHostProbe.start(["ruby", cmd[0]])
  got = NfcxxHostProbe.take(["ruby", cmd[0]], "host_dialect", ENV.to_h)
  puts got.nil? && File.read("runs").empty? ? "ok" : [got, File.read("runs")].inspect'
check "what nobody took is waited for" 'NfcxxHostProbe.start(cmd)
  NfcxxHostProbe.finish
  left = begin
    Process.wait
    true
  rescue Errno::ECHILD
    false
  end
  puts !left && NfcxxHostProbe.take(cmd, "host_dialect", ENV.to_h).nil? ? "ok" : "a process was left"'
check "a command that cannot start" 'NfcxxHostProbe.start(["/nonexistent/host-sys"])
  puts NfcxxHostProbe.take(["/nonexistent/host-sys"], "host_dialect", ENV.to_h).nil? ? "ok" : "an answer"'
echo "driver-host-probe: $pass passed, $fail failed"
[ "$fail" = 0 ]
