	.data
	.globl _t
	.weak_definition _t
	.no_dead_strip _t
_t:	.quad 1
_u:	.quad 1
	.globl _a
	.set _a, _t
	.globl _b
	.set _b, _u
	.weak_definition _b
	.set _c, _t
	.no_dead_strip _c
	.quad _a, _b
	.private_extern _e
	.globl _e
	.set _e, _u
