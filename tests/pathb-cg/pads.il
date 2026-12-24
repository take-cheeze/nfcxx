# Forms of the exception tables that the emitter does not write; pads.cpp has what throws, and what is expected.
type :text = align 8 { l 4 }

# a phi without operands, the exception and the selector read behind a call, a typeinfo in quotes, and a definition of another class
export function l $late(w %n) {
@start
	ehtype 1 $"_ZTIi"
	ehtype 2 $_ZTIl
	ehunwind @pad
	call $thrower(w %n)
	ret 0
@pad
	%none =l phi
	ehpad 1 1 2
	call $note(w 1)
	%x =l ehptr
	%s =l ehsel
	%s =l ehsel
	%s =w add %s, 0
	%p =l call $__cxa_begin_catch(l %x)
	%v =w loadw %p
	call $__cxa_end_catch()
	%r =l extsw %v
	%t =l extsw %s
	%t =l mul %t, 1000
	%r =l add %r, %t
	ret %r
}

# cproc's landing pad: of each call outside of it
export function w $old(w %n) {
@start
	%p =l alloc8 8
	storew 5, %p
	call $thrower(w 0)
	jnz %n, @throw, @end
@throw
	storew %n, %p
	call $thrower(w %n)
@end
	%r =w loadw %p
	ret %r
@eh.lp
	%x =l ehptr
	%v =w loadw %p
	call $note(w %v)
	call $_Unwind_Resume(l %x)
	hlt
}
# and one that a jump leads to as well
export function w $shared(w %n) {
@start
	%v =w add %n, 7
	call $thrower(w %n)
	jmp @eh.lp
@eh.lp
	call $note(w %v)
	jnz %n, @resume, @end
@resume
	call $give_up()
	hlt
@end
	ret 3
}
