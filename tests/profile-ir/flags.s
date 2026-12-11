/* tests/profile-ir/run.sh: a block that starts by reading the flags; pathb-ircount.rb must leave the function alone */
.text
.balign 16
.globl reads_flags
reads_flags:
	endbr64
	cmpl $1, %edi
	jl .Lbb1
	jg .Lbb2
	movl $0, %eax
	ret
.Lbb1:
	movl $1, %eax
	ret
.Lbb2:
	movl $2, %eax
	ret
.type reads_flags, @function
.size reads_flags, .-reads_flags
/* end function reads_flags */
