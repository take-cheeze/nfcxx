#!/usr/bin/env bash
# Runs each line of stdin as a shell command, $JOBS (default: nproc) at a time. A command's output goes to its own log,
# printed only when that command fails. Exit status 1 if any command fails; every command is run either way.
#   printf '%s\n' 'bundle exec ruby tests/a.rb' 'bash tests/b.sh' | tests/bc2cpp/run_parallel.sh
# Lines that are empty or start with # are skipped. Commands must not share build outputs: run the shared setup serially first.
# Each PASS/FAIL line carries the command's wall time. A command may also leave a short summary for the job log, passed or
# not: it writes it to the file $RUN_PARALLEL_SUMMARY (its own, one per command; run_worlds.rb writes its per-world timings
# there), and the summary is printed under the command's PASS/FAIL line. So are the lines of a passed command's log that start with
# SKIP: what a suite left out must be seen.
set -u
jobs=${JOBS:-$(nproc 2>/dev/null || echo 2)}
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
cmds=$dir/commands
while IFS= read -r line; do
  case $line in ''|'#'*) continue ;; esac
  printf '%s\n' "$line" >> "$cmds"
done
[ -s "$cmds" ] || { echo "run_parallel: no commands"; exit 1; }
count=$(wc -l < "$cmds")
export cmds dir
started=$SECONDS
seq 1 "$count" | xargs -P "$jobs" -I{} bash -c '
  cmd=$(sed -n "{}p" "$cmds")
  log="$dir/{}.log"
  export RUN_PARALLEL_SUMMARY="$dir/{}.summary"
  start=$SECONDS
  if bash -c "$cmd" > "$log" 2>&1; then
    rc=0
    head="PASS ($((SECONDS - start)) s) $cmd"
  else
    rc=$?
    head="FAIL ($rc, $((SECONDS - start)) s) $cmd"
  fi
  # the status line and the summary in one write, so another command'"'"'s line cannot land inside them
  summary=$(cat "$RUN_PARALLEL_SUMMARY" 2>/dev/null)
  skips=
  [ "$rc" != 0 ] || skips=$(grep -aiE "^ *(\[[^]]*\] *)?skip\b" "$log" | head -n 40)
  printf "%s\n%s%s" "$head" "${summary:+$summary$'"'"'\n'"'"'}" "${skips:+$skips$'"'"'\n'"'"'}"
  [ "$rc" = 0 ] || { cat "$log"; exit 1; }
'
status=$?
echo "run_parallel: $count commands, exit $status, $((SECONDS - started)) s"
exit $status
