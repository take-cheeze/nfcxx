// EXPECT: 42
// X86-ONLY-qbe: cproc takes __builtin_extract_return_addr only where it is the identity (x86-64)
// __builtin_extract_return_addr of a return address (the kernel's vsprintf, %pS) is that address on x86-64
static void *seen;
__attribute__((noinline)) static void *whoami(void) { return __builtin_extract_return_addr(__builtin_return_address(0)); }
__attribute__((noinline)) static void caller(void) { seen = whoami(); __asm__ volatile("" ::: "memory"); }
int main(void) {
	caller();
	char *ra = seen;
	/* In qbemir (tests/qbe-mir/cases.sh defines NFCXX_QBEMIR) a function's address is its MIR thunk, not its code
	   (docs/notes/qbe-mir.md, "Frame and return addresses"), so the return address is checked by its call site instead
	   (one call site in a loop: MIR may inline caller, which has no noinline in the IL) */
#ifndef NFCXX_QBEMIR
	if (ra <= (char *)caller || ra > (char *)caller + 64) return 1;
#else
	char *r[2];
	for (int i = 0; i < 2; i++) { caller(); r[i] = seen; }
	if (!ra || r[0] != r[1]) return 1;   /* one call site (MIR may inline caller), one address */
#endif
	return __builtin_extract_return_addr(&seen) == &seen ? 42 : 2;
}
