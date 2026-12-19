// EXPECT: 42
// A dense switch on a 64-bit operand is a jump table behind one range test (scripts/pathb-ssa-qbe.rb, switch_jtab_lines with
// wide = true): the values below the lowest case, above the highest, and with a high bit set (which a 32-bit table index would
// lose) all go to the default. Also the label ids of a computed goto, which is a switch on a pointer-sized integer.
static long f(long x) {
	switch (x) {
	case 10: return 1;
	case 11: return 2;
	case 12: return 3;
	case 14: return 4;
	case 15: return 5;
	case 17: return 6;
	case 18: return 7;
	default: return 0;
	}
}
static long g(unsigned long x) {
	switch (x) {
	case 0: return 10; case 1: return 11; case 2: return 12; case 3: return 13; case 4: return 14;
	case 5: return 15; case 6: return 16; case 7: return 17; case 9: return 19;
	default: return -1;
	}
}
static int run(int n) {
	static void *tab[] = { &&a, &&b, &&c, &&d, &&e, &&f2 };
	int r = 0, i = 0;
	goto *tab[n];
a: r += 1; goto *tab[++i % 6 == 0 ? 5 : 1];
b: r += 10; goto *tab[2];
c: r += 100; goto *tab[3];
d: r += 1000; goto *tab[4];
e: r += 10000; goto *tab[5];
f2: return r;
}
int main(void) {
	static const struct { long x, want; } t[] = {
		{9, 0}, {10, 1}, {11, 2}, {12, 3}, {13, 0}, {14, 4}, {15, 5}, {16, 0}, {17, 6}, {18, 7}, {19, 0},
		{-1, 0}, {0, 0}, {0x10000000aL, 0}, {0x100000000L + 12, 0}, {-0x7fffffffffffffffL - 1 + 10, 0},
	};
	for (unsigned k = 0; k < sizeof t / sizeof t[0]; k++)
		if (f(t[k].x) != t[k].want) return 1 + k;
	if (g(3) != 13 || g(8) != -1 || g(9) != 19 || g(~0UL) != -1 || g(1UL << 32) != -1 || g((1UL << 32) + 3) != -1) return 30;
	if (run(0) != 11111 || run(2) != 11100) return 31;
	return 42;
}
