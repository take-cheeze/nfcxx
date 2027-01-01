export function w $pick(w %a, l %b) {
@start
	jnz %a, @one, @two
@one
	%r =w call $first(l %b, w 1)
	ret %r
@two
	%c =w ceql %b, 0
	jnz %c, @none, @other
@none
	ret 7
@other
	%q =w call $second(l %b)
	ret %q
}
export function $drop(l %b) {
@start
	call $third(l %b, w 0)
	ret
}
