.text
.globl g
.type g, @function
g:
 .cfi_startproc
 stp x29, x30, [sp, -16]!
 .cfi_def_cfa x29, 16
 .cfi_offset x29, -16
 bl g
 bl l
 bl .Lloc
 bl w
 bl u
 b g
 b l
 b w
 b l+8
 beq l
 beq g
 beq u
 cbz x0, g
.Lloc:
 adr x0, l
 adr x0, g
 adrp x0, l
 adrp x0, g
 adrp x0, dd
 adrp x0, dd+4
 add x0, x0, #:lo12:dd+4
 add x0, x0, #:lo12:dg
 add x0, x0, #:lo12:str
 ldr x0, [x0, #:lo12:dd]
 adrp x0, .LC0
 add x0, x0, #:lo12:.LC0
 adrp x0, .LC0+2
 adrp x0, :got:dd
 ldr x0, [x0, #:got_lo12:dd]
 add x0, x0, #:tprel_hi12:t, lsl #12
 add x0, x0, #:tprel_lo12_nc:t
 adrp x0, :gottprel:t
 ldr x0, [x0, #:gottprel_lo12:u2]
 bl l2
 ret
 .cfi_endproc
 .balign 16
.weak w
w: ret
l: ret
.section .text2,"ax",@progbits
l2: ret
bl l
.section .text3,"axG",@progbits,grp,comdat
lg: ret
.text
bl lg
.data
.balign 8
dd: .quad l
 .quad g
 .quad dd
 .quad dg
 .int l-.
 .int g-.
 .int dd-.
 .int .Lloc-l
 .quad .Lloc-l
.globl dg
dg: .int 3
.section .rodata.str,"aMS",@progbits,1
str:
.LC0: .string "abc"
.section .tdata,"awT",@progbits
t: .int 1
.bss
.balign 4
.zero 4
