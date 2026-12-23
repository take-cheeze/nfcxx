# macros and conditionals, with nothing of one architecture
	.data
.macro two a, b=7
	.byte \a, \b	/* a comment */
.endm
	two 1, 2
	two 3
	two b=4, a=5
	two 0, 6+1
	TWO 1 2
	two (1+2)*3, "8"
.macro	name n:req, rest:vararg
\n\()_x:	.long \n\()_x - \n\()_x
	.ifnb \rest
	.4byte \rest
	.else
	.byte 99
	.endif
.endm
	name foo
	name bar, 1, 2, 3
	name "baz", foo_x-bar_x
.macro count n
	.byte \n
	.if \n > 0
	count "(\n-1)"
	.endif
.endm
	count 4
.macro number
	.byte \@
.Lm\@:
.endm
	number
	number
	.rept 3
	.byte 1; .byte 2
	number
	.endr
	.irp r, 1, 2, "3", 4+5
	.byte \r
	.irpc c, 012
	.byte 1\c
	.endr
	.endr
	.irp empty
	.ascii "[\empty]"
	.endr
.macro leave n
	.byte 1
	.if \n
	.exitm
	.endif
	.byte 2
.endm
	leave 0
	leave 1
.macro outer
	.macro inner x
	.ascii "in \x"
	.endm
.endm
	outer
	inner a
	.purgem inner
	outer
	inner "b c"
.macro amp x
	.ascii "&x& & &y \\"
.endm
	amp hey
.macro one_line a; .byte \a; .short \a; .endm; one_line 9
.macro strings s
	.ascii "\s"
	.ifc "\s","ab"
	.byte 1
	.endif
	.ifnc \s,ab
	.byte 2
	.endif
.endm
	strings ab
	strings "cd,"

# conditionals
	n = 3
	.if n == 3 && n != 4
	.byte 1
	.elseif 1
	.byte 2
	.else
	.byte 3
	.endif
	.if 0
	.byte 1 ; nonsense $$$ ; .if 1 ; .else ; .endif
	.elseif n < 4
	.byte 20
	.elseif 1
	.byte 21
	.else
	.byte 22
	.endif
	.ifdef n; .byte 30; .endif
	.ifndef n; .byte 31; .else; .byte 32; .endif
	.ifdef later; .byte 33; .endif
later:
	.ifdef later; .byte 34; .endif
	.ifeq n-3; .byte 35; .endif
	.ifne n; .byte 36; .endif
	.iflt n-4; .byte 37; .endif
	.ifle n-3; .byte 38; .endif
	.ifgt n; .byte 39; .endif
	.ifge n; .byte 40; .endif
	.byte 7 / 2, -7 / 2, 7 % 4, !n, !0, n <> 3, (n >= 3) & 5, n || 0, n <= 2, 1 + 2 == 3, 1 | 2 == 3
	i = 0
	.rept 5
	.byte i
	i = i + 1
	.set j, i * i
	.long j
	.endr
	.rept 0
	.error "no"
	.endr
