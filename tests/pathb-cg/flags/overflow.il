export function w $addo(l %a, l %b, l %p) {
@start
	%s =l add %a, %b
	%x =l xor %a, %s
	%y =l xor %b, %s
	%m =l and %x, %y
	%c =w csltl %m, 0
	jnz %c, @o, @n
@o
	ret 1
@n
	storel %s, %p
	ret 0
}
export function w $addn(l %a, l %b, l %p) {
@start
	%s =l add %b, %a
	%x =l xor %s, %b
	%y =l xor %s, %a
	%m =l and %x, %y
	%c =w csgel %m, 0
	jnz %c, @n, @o
@o
	ret 1
@n
	storel %s, %p
	ret 0
}
export function w $subo(l %a, l %b, l %p) {
@start
	%s =l sub %a, %b
	%x =l xor %a, %s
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
export function w $addw(w %a, w %b, l %p) {
@start
	%s =w add %a, %b
	%x =w xor %a, %s
	%y =w xor %b, %s
	%m =w and %x, %y
	%c =w csltw %m, 0
	jnz %c, @o, @n
@o
	ret 1
@n
	storew %s, %p
	ret 0
}
export function w $subw(w %a, w %b, l %p) {
@start
	%s =w sub %a, %b
	%x =w xor %s, %a
	%y =w xor %b, %a
	%m =w and %y, %x
	%c =w csltw %m, 0
	jnz %c, @o, @n
@o
	ret 1
@n
	storew %s, %p
	ret 0
}
export function w $addk(l %a, l %p) {
@start
	%s =l add %a, 4611686018427387904
	%x =l xor %a, %s
	%y =l xor %s, 4611686018427387904
	%m =l and %x, %y
	%c =w csltl %m, 0
	jnz %c, @o, @n
@o
	ret 1
@n
	storel %s, %p
	ret 0
}
export function w $subk(l %a, l %p) {
@start
	%s =l sub %a, 49152
	%x =l xor %a, %s
	%y =l xor %a, 49152
	%m =l and %x, %y
	%c =w csltl %m, 0
	jnz %c, @o, @n
@o
	ret 1
@n
	storel %s, %p
	ret 0
}
