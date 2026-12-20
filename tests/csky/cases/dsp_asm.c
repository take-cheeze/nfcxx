// EXPECT: 0
// 64 bit multiplies in inline assembly: HI/LO multiply-accumulate where the CPU has it (CSKY_CPU=ck803e or ck803ef),
// else the plain ck803's mul.s32
static volatile int va = 100000, vb = -70000;

int main(void) {
	int a = va, b = vb;
	long long want = 5 + (long long)a * b;
#ifdef __CSKY_DSP__
	int lo, hi;
	// (HI and LO are not named as clobbered: Path B's front end does not know them, and keeps nothing there)
	__asm__("mthi %2\n\tmtlo %3\n\tmulsa %4, %5\n\tmflo %0\n\tmfhi %1"
	        : "=r"(lo), "=r"(hi)
	        : "r"(0), "r"(5), "r"(a), "r"(b));
	return (unsigned)lo != (unsigned)want || hi != (int)(want >> 32);
#elif !defined(__CSKY_HARD_FLOAT__)
	// release 1's 32x32->64 multiply into a register pair, which a plain ck803 has
	int lo, hi;
	__asm__("mul.s32 r12, %2, %3\n\tmov %0, r12\n\tmov %1, r13" : "=r"(lo), "=r"(hi) : "r"(a), "r"(b));
	return (unsigned)lo != (unsigned)(want - 5) || hi != (int)((want - 5) >> 32);
#else
	return want != -6999999995LL;
#endif
}
