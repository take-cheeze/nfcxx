export function w $between(l %a, l %b, l %p) {
@start
	%s =l add %a, %b
	%x =l xor %a, %s
	%y =l xor %b, %s
	%m =l and %x, %y
	%z =l mul %a, %b
	storel %z, %p
	%c =w csltl %m, 0
	jnz %c, @o, @n
@o
	ret 1
@n
	storel %s, %p
	ret 0
}
export function w $twice(l %a, l %b, l %p) {
@start
	%s =l add %a, %b
	%x =l xor %a, %s
	%y =l xor %b, %s
	%m =l and %x, %y
	%c =w csltl %m, 0
	jnz %c, @o, @n
@o
	storel %x, %p
	ret 1
@n
	storel %s, %p
	ret 0
}
export function w $third(l %a, l %b, l %p) {
@start
	%s =l add %a, %b
	%x =l xor %a, %s
	%y =l xor %p, %s
	%m =l and %x, %y
	%c =w csltl %m, 0
	jnz %c, @o, @n
@o
	ret 1
@n
	ret 0
}
export function w $carry(l %a, l %b, l %p) {
@start
	%s =l add %a, %b
	%c =w cultl %s, %a
	jnz %c, @o, @n
@o
	ret 1
@n
	storel %s, %p
	ret 0
}
export function w $wrongsub(l %a, l %b, l %p) {
@start
	%s =l sub %a, %b
	%x =l xor %b, %s
	%y =l xor %a, %b
	%m =l and %x, %y
	%c =w csltl %m, 0
	jnz %c, @o, @n
@o
	ret 1
@n
	storel %s, %p
	ret 0
}
export function w $other(l %a, l %b, l %p) {
@start
	%s =l add %a, %b
	%x =l xor %a, %s
	%y =l xor %b, %s
	%m =l and %x, %y
	%c =w csgtl %m, 0
	jnz %c, @o, @n
@o
	ret 1
@n
	storel %s, %p
	ret 0
}
