#!/usr/bin/env bash
# The x1 probe on a real loop: nfcxx's (Path B) code for `o[i] = (float)(i % 97) * 0.5f` (docs/notes/probes.md, "Scan of nfcxx
# output"), instruction for instruction, with and without a `xorps %xmm0, %xmm0` before the cvtsi2ss. Same output, one
# instruction apart. Usage: tools/probes/cases/fill-ab.sh [runs]   (x86-64 Linux, a C++ compiler as c++)
set -euo pipefail
cd "$(dirname "$0")"
runs=${1:-5}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
mk() {
cat <<ASM
	.text
	.globl fill
fill:
	mov	\$0, %eax
	cmp	%esi, %eax
	jge	2f
	.p2align 4
1:	movslq	%eax, %rcx
	mov	\$0xa8e83f58, %edx
	imul	%rdx, %rcx
	sar	\$0x26, %rcx
	mov	%eax, %edx
	sar	\$0x1f, %edx
	sub	%edx, %ecx
	imul	\$0x61, %ecx, %ecx
	neg	%ecx
	add	%eax, %ecx
	$1
	cvtsi2ss	%ecx, %xmm0
	mulss	half(%rip), %xmm0
	movss	%xmm0, (%rdi)
	add	\$1, %eax
	add	\$4, %rdi
	cmp	%esi, %eax
	jl	1b
2:	ret
	.section .rodata
half:	.float 0.5
	.section .note.GNU-stack,"",@progbits
ASM
}
mk "" > "$tmp/a.s"; mk "xorps	%xmm0, %xmm0" > "$tmp/b.s"
c++ -O2 fill_main.cpp "$tmp/a.s" -o "$tmp/a"; c++ -O2 fill_main.cpp "$tmp/b.s" -o "$tmp/b"
[ "$("$tmp/a" 2>/dev/null)" = "$("$tmp/b" 2>/dev/null)" ] || { echo "the two variants print different sums: the comparison is void"; exit 1; }
for _ in $(seq "$runs"); do echo "A (as nfcxx) $("$tmp/a" 2>&1 >/dev/null)   B (+xorps) $("$tmp/b" 2>&1 >/dev/null)"; done
