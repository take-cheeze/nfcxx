#!/usr/bin/env bash
# Runs the real SDL window/input/title bridge under Xvfb; xdotool supplies the window title probe and the key presses.
set -u
bin=$1; out=$2
: > "$out.driver"
"$bin" >> "$out.driver" 2>&1 &
pid=$!
for _ in $(seq 1 200); do grep -q READY "$out.driver" && break; sleep 0.05; done
wid=$(xdotool search --name "xdotool probe" 2>/dev/null | head -1)
if [ -z "$wid" ]; then echo "xdotool: window titled 'xdotool probe' not found"; kill $pid 2>/dev/null; exit 1; fi
echo "xdotool: found window $wid named '$(xdotool getwindowname "$wid")'"
xdotool windowfocus --sync "$wid" && echo "xdotool: focused window"
sleep 0.3; xdotool key z; sleep 0.2; xdotool key Right; sleep 0.2; xdotool key x; sleep 0.2
wait $pid; rc=$?
cat "$out.driver"
echo "driver exit=$rc"
exit $rc
