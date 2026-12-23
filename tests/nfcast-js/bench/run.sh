#!/usr/bin/env bash
# Times nfcast-js against Node.js (and any other engine named) on the programs of this directory, each in a different style
# of JavaScript (docs/notes/nfcast-js.md, "Speed"):
#   int_kernel.js    integer kernels over one typed array, as C compiled to JavaScript writes them
#   class_tables.js  hand-written numeric code: classes, typed arrays, small loops of table lookups
#   objects.js       small objects, prototype chains, closures and strings, allocating all the time
# Every engine must print the same lines; the time is the best of NFCAST_JS_BENCH_RUNS (default 3) runs of the whole process.
#   tests/nfcast-js/bench/run.sh [DRIVER]    DRIVER: a built tests/nfcast-js/driver.cpp (default: built here with -O2)
#   NFCAST_JS_BENCH_ENGINES="qjs=/path/to/qjs ..."   more engines, each run as COMMAND FILE.js
#   NFCAST_JS_BENCH_SCALE=N                           multiplies every program's amount of work (default 1)
cd "$(dirname "$0")/../../.."
CXX=${CXX:-c++}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
driver=${1:-}
if [ -z "$driver" ]; then
  read -ra extra <<< "${NFCAST_JS_FLAGS:-}"
  pids=()
  for f in lib/ast/js/*.cpp tests/nfcast-js/driver.cpp; do
    "$CXX" -std=c++17 -O2 -I lib/ast/js "${extra[@]}" -c "$f" -o "$tmp/$(basename "$f" .cpp).o" & pids+=($!)
  done
  for p in "${pids[@]}"; do wait "$p" || { echo "FAIL nfcast-js bench (build)"; exit 1; }; done
  "$CXX" -std=c++17 -O2 "$tmp"/*.o -o "$tmp/driver" || { echo "FAIL nfcast-js bench (link)"; exit 1; }
  driver=$tmp/driver
fi
engines=("nfcast-js=$driver")
command -v "${NODE:-node}" > /dev/null && engines+=("node=${NODE:-node}")
read -ra more <<< "${NFCAST_JS_BENCH_ENGINES:-}"; engines+=("${more[@]}")
exec python3 - "$tmp" "${NFCAST_JS_BENCH_RUNS:-3}" "${NFCAST_JS_BENCH_SCALE:-1}" "${engines[@]}" <<'PY'
import subprocess, sys, time
tmp, runs, scale, engines = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), [e.split("=", 1) for e in sys.argv[4:]]
programs = [("int_kernel", 10), ("class_tables", 20), ("objects", 10)]  # the work of each: about a second of nfcast-js
fail = False
print("%-14s" % "seconds" + "".join("%12s" % name for name, _ in engines) + "".join("%16s" % ("/ " + name) for name, _ in engines[1:]))
for prog, n in programs:
    path = "%s/%s.js" % (tmp, prog)
    with open(path, "w") as out:
        out.write("var BENCH_N = %d;\n" % (n * scale) + open("tests/nfcast-js/bench/%s.js" % prog).read())
    times, outputs = [], []
    for name, cmd in engines:
        best = None
        for _ in range(runs):
            t = time.perf_counter()
            r = subprocess.run(cmd.split() + [path], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            t = time.perf_counter() - t
            best = t if best is None or t < best else best
        if r.returncode != 0:
            print("FAIL %s on %s: %s" % (prog, name, r.stderr.decode(errors="replace")[:200]))
            fail = True
        times.append(best)
        outputs.append(r.stdout)
    for (name, _), o in zip(engines[1:], outputs[1:]):
        if o != outputs[0]:
            print("FAIL %s: nfcast-js and %s print different lines" % (prog, name))
            fail = True
    print("%-14s" % prog + "".join("%12.3f" % t for t in times) + "".join("%15.1fx" % (times[0] / t) for t in times[1:]))
sys.exit(1 if fail else 0)
PY
