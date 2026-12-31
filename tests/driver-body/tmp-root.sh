#!/bin/bash
# B6: the Ruby driver owns the temporary root (scripts/nfcxx.rb). After a compile, a refusal and a value option given last, no
# directory the driver made is left under the root (the bash traps remove theirs; the Ruby side removes what they miss).
#   bash tests/driver-body/tmp-root.sh
here=$(cd "$(dirname "$0")" && pwd -P); repo=$(cd "$here/../.." && pwd -P)
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
mkdir -p "$t/tmp" "$t/src"; printf 'int main(){return 0;}\n' > "$t/src/m.cpp"
pass=0; fail=0
check() {   # check NAME STATUS WANT: the status, and no nfcxx-tmp directory left in the isolated TMPDIR
  local left; left=$(find "$t/tmp" -mindepth 1 -maxdepth 1 | wc -l)
  if [ "$2" = "$3" ] && [ "$left" = 0 ]; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL $1: status $2 (want $3), $left left"; fi
}
(cd "$t/src" && NFCXX_RUBY_DRIVER=1 TMPDIR="$t/tmp" "$repo/nfcxx" -c m.cpp -o x.o >/dev/null 2>&1); check "compile" $? 0
(cd "$t/src" && NFCXX_RUBY_DRIVER=1 TMPDIR="$t/tmp" "$repo/nfcxx" --instantiate=bogus -c m.cpp -o y.o >/dev/null 2>&1); check "refusal" $? 2
(cd "$t/src" && NFCXX_RUBY_DRIVER=1 TMPDIR="$t/tmp" "$repo/nfcxx" -c m.cpp -o >/dev/null 2>&1); check "value option last" $? 1
# a SIGTERM during the run (the bash has no chance to remove its directories): the Ruby side still removes the root
(cd "$t/src" && NFCXX_RUBY_DRIVER=1 TMPDIR="$t/tmp" timeout -s TERM 0.2 "$repo/nfcxx" -c m.cpp -o z.o >/dev/null 2>&1); check "SIGTERM mid-run" 124 124
# a second SIGTERM while the root is being removed (`timeout` signals its child, then the process group) does not cut the removal
# short: the removal is held for a second, and the signal sent during it
cat > "$t/slow-rm.rb" <<'RUBY'
require "fileutils"
FileUtils.singleton_class.prepend(Module.new do
  def rm_rf(path, **options)
    if File.basename(path.to_s).start_with?("nfcxx-tmp.")
      File.write(ENV.fetch("SLOW_RM_MARK"), "")
      sleep 1
    end
    super
  end
end)
RUBY
(cd "$t/src" && NFCXX_RUBY_DRIVER=1 TMPDIR="$t/tmp" SLOW_RM_MARK="$t/mark" RUBYOPT="-r$t/slow-rm.rb" exec "$repo/nfcxx" -c m.cpp -o s.o >/dev/null 2>&1) &
pid=$!
for _ in $(seq 600); do [ -e "$t/mark" ] && break; sleep 0.1; done
[ -e "$t/mark" ] || echo "the removal of the root was never reached"
kill -TERM "$pid" 2>/dev/null; wait "$pid"; status=$?
check "SIGTERM during the removal" "$status" 0
# --keep-intermediates: a directory made under the root survives the run (the bash keeps its eccp directory this way)
(cd "$t/src" && NFCXX_RUBY_DRIVER=1 NFCXX_KEEP_INTERMEDIATES=1 TMPDIR="$t/tmp" "$repo/nfcxx" -c m.cpp -o k.o >/dev/null 2>&1)
kept=$(find "$t/tmp" -mindepth 1 -maxdepth 1 | wc -l)
if [ "$kept" -ge 1 ]; then pass=$((pass + 1)); else fail=$((fail + 1)); echo "FAIL keep-intermediates: the root was removed"; fi
echo "driver-body tmp-root: $pass passed, $fail failed"
[ $fail = 0 ]
