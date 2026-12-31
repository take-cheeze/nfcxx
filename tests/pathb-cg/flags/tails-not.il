export function w $more(w %a, l %b) {
@start
	%r =w call $first(l %b, w 1)
	%s =w add %r, %a
	ret %s
}
export function w $held(l %b) {
@start
	%m =l alloc8 8
	storel %b, %m
	%r =w call $second(l %m)
	ret %r
}
export function w $many(l %b) {
@start
	%r =w call $seven(l %b, l 1, l 2, l 3, l 4, l 5, l 6)
	ret %r
}
export function w $mixed(w %a, l %b) {
@start
	%r =w call $second(l %b)
	jnz %a, @one, @two
@one
	%q =w call $first(l %b, w %r)
	ret %q
@two
	ret %r
}
