// EXPECT: 42
// X86-ONLY: x86 inline assembly in a loop (docs/notes/inline-asm.md)
// An asm statement in a loop must not grow the stack: its operand block was allocated at the statement, which QBE makes dynamic
// stack until the function returns. erts's emulator loop (process_main) runs asm statements (atomics) for the life of the
// process; 6,000,000 executions of 48 bytes are far past any stack. The statements below are the shapes of erts's ethread
// atomics: a read-write register with a memory operand, and a memory operand read back.
static long cell;
static long step(long n) {
	long acc = 0;
	for (long i = 0; i < n; i++) {
		long v = 1;
		__asm__ __volatile__("lock; xaddq %0, %1" : "+r"(v), "+m"(cell) : : "memory");
		acc += v & 1;
		long w;
		__asm__ __volatile__("movq %1, %0" : "=r"(w) : "m"(cell));
		acc += (w - i) & 0;
	}
	return acc;
}
int main(void) {
	long acc = step(6000000);
	if (cell != 6000000) return 1;
	if (acc != 3000000) return 2;   // v is the cell's old value 0, 1, 2, ...: odd half the time
	return 42;
}
