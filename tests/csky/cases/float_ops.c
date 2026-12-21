// EXPECT: 0
// float arithmetic, comparisons (with NaN) and conversions on volatile inputs against the values the compiler folds,
// run by libgcc by default and by the FPU with CSKY_CPU=ck803ef
static volatile float a = 7.5f, b = -2.25f, z = 0.0f, big = 3.0e9f;
static volatile int n = -12345;
static volatile unsigned u = 4000000000u;

static int compare(float x, float y) {
	return (x < y) + 2 * (x > y) + 4 * (x == y) + 8 * (x != y) + 16 * (x <= y) + 32 * (x >= y);
}

int main(void) {
	float nan = z / z;
	int fail = 0;
	if (a + b != 7.5f + -2.25f) fail |= 1;
	if (a - b != 7.5f - -2.25f || a * b != 7.5f * -2.25f || a / b != 7.5f / -2.25f) fail |= 2;
	if (-a != -7.5f || a / z <= 3.0e38f) fail |= 4;
	if (compare(a, b) != 2 + 8 + 32 || compare(b, a) != 1 + 8 + 16 || compare(a, a) != 4 + 16 + 32) fail |= 8;
	if (compare(nan, a) != 8 || compare(a, nan) != 8 || compare(nan, nan) != 8) fail |= 16;
	if ((int)a != 7 || (int)b != -2 || (unsigned)big != 3000000000u || (short)b != -2) fail |= 32;
	if ((float)n != -12345.0f || (float)u != 4.0e9f) fail |= 64;
	// (a product and a sum, each rounded: no fused multiply-add)
	float p = a * a, s = p + b;
	if (s != 56.25f + -2.25f) fail |= 128;
	return fail;
}
