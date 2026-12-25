#!/bin/bash
# Runs a program of psp-cc.rb under PPSSPP's headless emulator (PSP_EMU, ppsspp-headless): its arguments, what it writes and its status go
# through files beside it (psp/main.c). A program that ends without a status (a fault, a timeout) gives 139.
#   psp-run.sh PROGRAM [ARGUMENT...]
p=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
shift
rm -f "$p.stdout" "$p.stderr" "$p.status"
: > "$p.args"
for a in "$@"; do printf '%s\n' "$a" >> "$p.args"; done
ln -f "$p" "$p.elf"   # (the emulator goes by the name)
${PSP_EMU:-ppsspp-headless} --graphics=software --timeout=${PSP_TIMEOUT:-30} -r "$(dirname "$p")" "$p.elf" > "$p.log" 2>&1
[ -f "$p.stdout" ] && cat "$p.stdout"
[ -f "$p.stderr" ] && cat "$p.stderr" >&2
st=139
[ -s "$p.status" ] && st=$(cat "$p.status")
rm -f "$p.stdout" "$p.stderr" "$p.status" "$p.args" "$p.log" "$p.elf"
exit "$st"
