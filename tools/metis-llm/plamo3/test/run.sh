#!/usr/bin/env bash
# plamo3_serve without the card or the SDK (fake_card.cpp, a small model): a request a prompt, whole batches, few slots and
# several clients all give the same tokens; bad requests are refused and the worker goes on. First the card's programs as the
# Ruby builder makes them (taskstream.rb). Needs AVX2, F16C, Ruby and unzip.
#   SANITIZE=-fsanitize=thread (or address,undefined) test/run.sh
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$here/..
transport=$src/../../../3rd/onnx-remote-transport
d=$(mktemp -d)
worker=
trap '[ -z "$worker" ] || kill $worker 2>/dev/null || true; rm -rf "$d"' EXIT
fail() { echo "FAIL $*"; exit 1; }
ruby "$here/taskstream.rb" > "$d/taskstream" || fail "$(tail -1 "$d/taskstream")"
echo "ok   the card's task streams are alto's ($(grep -c ^ok "$d/taskstream") checks)"
ruby "$here/model.rb" "$d"
cxx=(${CXX:-g++} -O2 -g -std=c++17 -Wall -Wextra ${SANITIZE:-} -mavx2 -mfma -mf16c -pthread -I "$here/stub" -isystem "$transport")
"${cxx[@]}" -c "$transport/remote_transport.cpp" -w -o "$d/transport.o" &
"${cxx[@]}" -c "$src/host_kernels.cpp" -o "$d/host.o" &
"${cxx[@]}" -c "$here/fake_card.cpp" -o "$d/card.o" &
"${cxx[@]}" -c "$src/card_dma.cpp" -o "$d/dma.o" &   # (only that it compiles)
"${cxx[@]}" -c "$src/plamo3_serve.cpp" -o "$d/serve.o"
for job in $(jobs -p); do wait "$job"; done
"${cxx[@]}" "$d"/{serve,host,card,transport}.o -o "$d/serve"
echo "ok   compiles against test/stub"

port=$((20000 + $$ % 20000))
"$d/serve" serve "$d/packed" "$d/m.axm" --slots 7 --ctx 64 --port $port 2> "$d/log" &
worker=$!
for _ in $(seq 100); do grep -q listening "$d/log" && break; kill -0 $worker || fail "$(cat "$d/log")"; sleep 0.1; done
ask() { "$d/serve" ask 127.0.0.1:$port "$@"; }
# a request a prompt: nothing shared, sequences only meet in the passes
ask "$d/eval.jsonl" --clients 40 --dump "$d/want.json" > /dev/null
ruby -rjson -e '
  outs = JSON.parse(File.read(ARGV[0])); evals = File.readlines(ARGV[1]).map { |l| JSON.parse(l) }
  outs.zip(evals) do |o, e|
    n = o.index { |t| [1, 16].include?(t) } || o.size - 1
    want = [e["ref"].size, 64 - e["ids"].size].min
    abort "FAIL #{o.size} tokens, not #{want}" unless n == o.size - 1 && (o.size == want || [1, 16].include?(o.last))
  end
  abort "FAIL the model repeats itself" if outs.flatten.uniq.size < 50' "$d/want.json" "$d/eval.jsonl"
echo "ok   every prompt ends at a stop token, its limit or the end of the cache"
for how in "--slots 1" "--slots 2" "--slots 7" "--slots 16 --workers 0" "--slots 64"; do
  "$d/serve" run "$d/packed" "$d/m.axm" "$d/eval.jsonl" --ctx 64 $how --dump "$d/got.json" > /dev/null 2>&1 || fail "run $how"
  cmp -s "$d/want.json" "$d/got.json" || fail "run $how: other tokens"
done
for n in 1 3; do
  ask "$d/eval.jsonl" --clients $n --dump "$d/got.json" > /dev/null
  cmp -s "$d/want.json" "$d/got.json" || fail "ask --clients $n: other tokens"
done
echo "ok   the same tokens however the prompts are batched"

refused() {  # MESSAGE LINE
  echo "$2" > "$d/bad.jsonl"
  if ask "$d/bad.jsonl" > "$d/out" 2>&1; then fail "accepted: $2"; fi
  grep -q "$1" "$d/out" || fail "$2: $(cat "$d/out")"
}
refused "do not fit" '{"ids": [], "ref": [0]}'
refused "64 tokens" "{\"ids\": [$(seq -s, 100 163)], \"ref\": [0]}"
refused "vocabulary" '{"ids": [512], "ref": [0]}'
refused "vocabulary" '{"ids": [-1], "ref": [0]}'
refused "limit" '{"ids": [100], "ref": []}'
ask "$d/eval.jsonl" --dump "$d/got.json" > /dev/null
cmp -s "$d/want.json" "$d/got.json" || fail "other tokens after the bad requests"
kill $worker; wait $worker || fail "the worker's exit: $(cat "$d/log")"
worker=
echo "ok   bad requests are refused, the worker goes on and ends on SIGTERM"
