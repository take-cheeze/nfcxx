#!/bin/sh
# board_low_latency.sh [--cpu N] [--iface IF] [--undo]: run as root on the board, after onnx-remote-hexagon-worker starts.
#
# Keeps one CPU awake for the worker. On the Radxa Dragon Q8B every FastRPC call to the cDSP cost about 2.5 ms more than the
# DSP's own time. Most of that was the Arm side waking from its deep idle state (cpu-sleep-0-0, 1.26 ms exit latency): while a
# 20 ms program runs, the worker thread sleeps in the FastRPC ioctl and its CPU goes to deep idle. The cDSP's reply comes in
# through the IPCC interrupt, by default on CPU 4, so CPU 4 woke up first and then woke the worker's CPU.
#
# The script puts on CPU N (default 7):
#   - the IPCC interrupt (ipcc_0, which carries the cDSP's glink replies);
#   - the network interface's interrupts (--iface, default eth1; the Q8B already routes them to CPU 7);
#   - the worker process.
# It then turns off the deep idle states of CPU N only. The other CPUs keep theirs: with deep idle off on all eight CPUs, the
# DSP's own time rose by about 3 ms a pass. --undo turns those idle states back on, unpins the worker and restores the
# IPCC interrupt to CPUs 4-7.
#
# Measured on PLaMo 3, four chained programs a pass (tools/hexagon-llm/plamo3/README.md): FastRPC overhead 11 -> 3.5 ms a pass.
set -eu
cpu=7
iface=eth1
undo=0
while [ $# -gt 0 ]; do
  case "$1" in
    --cpu) cpu=$2; shift 2 ;;
    --iface) iface=$2; shift 2 ;;
    --undo) undo=1; shift ;;
    *) echo "usage: $0 [--cpu N] [--iface IF] [--undo]" >&2; exit 2 ;;
  esac
done
[ "$(id -u)" = 0 ] || { echo "$0: run as root" >&2; exit 1; }

ipcc=$(awk '$NF == "ipcc_0" { sub(":", "", $1); print $1 }' /proc/interrupts)
pids=$(pgrep -x onnx-remote-hex || true)  # the comm name is cut to 15 characters
if [ "$undo" = 1 ]; then
  for s in /sys/devices/system/cpu/cpu"$cpu"/cpuidle/state[1-9]; do [ -e "$s/disable" ] && echo 0 > "$s/disable"; done
  [ -n "$ipcc" ] && echo 4-7 > /proc/irq/"$ipcc"/smp_affinity_list
  for p in $pids; do taskset -apc 0-"$(($(nproc) - 1))" "$p" > /dev/null; done
  echo "deep idle back on for CPU $cpu; worker unpinned; ipcc_0 on 4-7"
  exit 0
fi
[ -n "$ipcc" ] && echo "$cpu" > /proc/irq/"$ipcc"/smp_affinity_list || echo "no ipcc_0 interrupt: skipped" >&2
for irq in $(awk -v ifc="$iface:" 'index($NF, ifc) == 1 { sub(":", "", $1); print $1 }' /proc/interrupts); do
  echo "$cpu" > /proc/irq/"$irq"/smp_affinity_list 2> /dev/null || true
done
for s in /sys/devices/system/cpu/cpu"$cpu"/cpuidle/state[1-9]; do [ -e "$s/disable" ] && echo 1 > "$s/disable"; done
[ -n "$pids" ] || echo "no onnx-remote-hexagon-worker running: start it, then run this again to pin it" >&2
for p in $pids; do taskset -apc "$cpu" "$p" > /dev/null; done
echo "CPU $cpu: deep idle off, ipcc_0 ($ipcc) and $iface interrupts, worker ${pids:-none}"
