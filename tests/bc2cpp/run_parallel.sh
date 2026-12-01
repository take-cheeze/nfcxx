#!/usr/bin/env bash
# Runs each line of stdin as a shell command, $JOBS (default: nproc) at a time. A command's output goes to its own log,
# printed only when that command fails. Exit status 1 if any command fails; every command is run either way.
#   printf '%s\n' 'bundle exec ruby tests/a.rb' 'bash tests/b.sh' | tests/bc2cpp/run_parallel.sh
# Lines that are empty or start with # are skipped. Commands must not share build outputs: run the shared setup serially first.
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
seq 1 "$count" | xargs -P "$jobs" -I{} bash -c '
  cmd=$(sed -n "{}p" "$cmds")
  log="$dir/{}.log"
  if bash -c "$cmd" > "$log" 2>&1; then
    echo "PASS $cmd"
  else
    rc=$?
    echo "FAIL ($rc) $cmd"
    cat "$log"
    exit 1
  fi
'
status=$?
echo "run_parallel: $count commands, exit $status"
exit $status
