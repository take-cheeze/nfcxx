export function w $known(l %a, l %b, l %p) {
@start
	%f =l alloc4 4
	%c =w csltl %a, %b
	storew %c, %f
	%c1 =w loadw %f
	jnz %c1, @t, @e
@t
	storel 20, %p
	jmp @j
@e
	storel 0, %p
	jmp @j
@j
	%c2 =w loadw %f
	jnz %c2, @x, @y
@x
	ret 1
@y
	ret 2
}
export function w $passed(l %a, l %b, l %p, w %o) {
@start
	%f =l alloc4 4
	%g =l alloc4 4
	jnz %o, @cmp, @other
@cmp
	%c =w csltl %a, %b
	storew %c, %f
	%c1 =w loadw %f
	jnz %c1, @t, @e
@t
	storel 20, %p
	jmp @j
@e
	storel 0, %p
	jmp @j
@j
	%c2 =w loadw %f
	storew %c2, %g
	jmp @m
@other
	%d =w cnel %a, 7
	storew %d, %g
	jmp @m
@m
	jmp @l
@l
	%c3 =w loadw %g
	jnz %c3, @x, @y
@x
	ret 1
@y
	ret 2
}
export function w $cleared(l %a, l %b, l %p) {
@start
	%f =l alloc4 4
	storew 1, %f
	%c1 =w ceql %a, 0
	jnz %c1, @z1, @n1
@z1
	storew 0, %f
	jmp @j
@n1
	%c2 =w ceql %b, 0
	jnz %c2, @z2, @n2
@z2
	storew 0, %f
	jmp @j
@n2
	storel %b, %p
	jmp @j
@j
	%v =w loadw %f
	jnz %v, @x, @y
@x
	ret 1
@y
	ret 2
}
export function w $again(l %a, l %p, w %o) {
@start
	%c =w csltl %a, 5
	jnz %o, @t, @e
@t
	storel 1, %p
	jmp @j
@e
	storel 2, %p
	jmp @j
@j
	jnz %c, @x, @y
@x
	ret 1
@y
	ret 2
}
