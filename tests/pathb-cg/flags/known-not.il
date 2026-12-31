export function w $changed(l %a, l %b, l %p) {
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
	%d =w cnel %a, 3
	storew %d, %f
	jmp @j
@j
	%c2 =w loadw %f
	jnz %c2, @x, @y
@x
	ret 1
@y
	ret 2
}
export function w $used(l %a, l %b, l %p, w %o) {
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
	jmp @l
@other
	%d =w cnel %a, 7
	storew %d, %g
	jmp @l
@l
	%c3 =w loadw %g
	jnz %c3, @x, @y
@x
	%r =w add %c3, 10
	ret %r
@y
	%q =w add %c3, 20
	ret %q
}
export function w $loop(l %a, l %n, l %p) {
@start
	%c =w csltl %a, 5
	jnz %c, @pre, @e
@pre
	jmp @h
@e
	jmp @h
@h
	%i =l phi @pre 0, @e 0, @body %j
	jnz %c, @body, @out
@body
	%j =l add %i, 1
	storel %j, %p
	%k =w csltl %j, %n
	jnz %k, @h, @out
@out
	%r =w copy %i
	ret %r
}
