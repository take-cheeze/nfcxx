#!/usr/bin/env bash
# Options that mold takes: each changes the output as it says, and what the program prints stays.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
nfld=$here/../../scripts/nfld-bin
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
passed=0 failed=0
check() { if eval "$2" > /dev/null 2>&1; then passed=$((passed + 1)); else failed=$((failed + 1)); echo "FAIL $1"; fi }
cat > a.c <<'C'
#include <stdio.h>
__attribute__((section("mysec"), used)) static int item = 7;
extern int __start_mysec[], __stop_mysec[];
static int helper(int x) { return x + __start_mysec[0]; }
int main(void) { printf("%d %d\n", helper(1), (int)(__stop_mysec - __start_mysec)); return 0; }
C
gcc -c -O0 -ffunction-sections a.c -o a.o || exit 1
link() { gcc -B "$nfld" a.o -o p "$@" 2> err && [ "$(./p)" = "8 1" ]; }
check "a plain link" 'link && readelf -sW p | grep -q " LOCAL .* helper$"'
check "-x drops local symbols" 'link -Wl,-x && ! readelf -sW p | grep -q " helper$" && readelf -sW p | grep -q " main$"'
check "--discard-all" 'link -Wl,--discard-all && ! readelf -sW p | grep -q " helper$"'
check "--hash-style=none" 'link -Wl,--hash-style=none && ! readelf -SW p | grep -q "\.gnu\.hash\|\.hash "'
check "--spare-program-headers" 'link -Wl,--spare-program-headers=3 && [ "$(readelf -lW p | grep -c "^  NULL")" -ge 3 ]'
check "--section-align" 'link -Wl,--section-align=.text=0x10000 && readelf -SW p | grep "\.text " | grep -q " 65536$"'
check "--section-align, no power of two" '! link -Wl,--section-align=.text=3'
check "-z start-stop-visibility=hidden" 'link -Wl,-z,start-stop-visibility=hidden && readelf -sW p | grep "__start_mysec" | grep -q HIDDEN'
check "-z start-stop-visibility=protected is refused" '! link -Wl,-z,start-stop-visibility=protected'
for opt in --mmap-output-file --no-mmap-output-file --ignore-data-address-equality --error-rwx-segments -z,execstack-if-needed -z,separate-loadable-segments; do
  check "$opt" "link -Wl,$opt"
done
printf 'void _start(void) { for (;;); }\n' > s.c
gcc -c -ffreestanding s.c -o s.o
check "-N links" 'gcc -B "$nfld" -nostdlib -static s.o -o s -Wl,-N'
check "--error-rwx-segments with -N" '! gcc -B "$nfld" -nostdlib -static s.o -o s -Wl,-N,--error-rwx-segments 2> err && grep -q "writable and executable" err'
printf 'int f(void); int main(void) { return 0; } int (*p)(void) = f;\n' > u.c
gcc -c u.c -o u.o
check "--noinhibit-exec writes the output despite an undefined name" 'gcc -B "$nfld" u.o -o u -Wl,--noinhibit-exec && ./u'
echo "nfld mold options: $passed passed, $failed failed"
[ "$failed" = 0 ]
