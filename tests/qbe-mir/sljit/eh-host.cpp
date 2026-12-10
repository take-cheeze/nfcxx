// An exception thrown by native code below the sljit tier's frames, caught by the native caller above them
// (tests/qbe-mir/sljit.sh; docs/notes/qbe-mir.md, "sljit tier"): eh-host IL.ssa [sljit]
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include "qbemir.h"

extern "C" long thrower(long c)
{
	if (c > 100)
		throw (int)c;
	return c * 2;
}

int main(int argc, char **argv)
{
	if (argc < 2)
		return 2;
	std::ifstream f(argv[1]);
	std::stringstream ss;
	ss << f.rdbuf();
	std::string il = ss.str();
	QbeMir *q = qbemir_new(2);
	int sl = argc > 2;
	if (!q || (sl && qbemir_sljit(q, 1)))
		return 2;
	if (qbemir_add_il(q, "eh.ssa", il.data(), il.size()) || qbemir_link(q, 1)) {
		fprintf(stderr, "%s\n", qbemir_error(q));
		return 3;
	}
	size_t made, refused;
	double ms;
	qbemir_sljit_stats(q, &made, &refused, &ms);
	auto outer = (long (*)(long, long, double, int))qbemir_sym(q, "outer");
	long r0 = outer(1, 2, 0.5, 3);   // no exception: (1 + 2) * 2 + 1 + 1
	int caught = 0;
	for (int n = 0; n < 1000; n++)
		try {
			outer(100, n + 1, 0.5, 3);
		} catch (int e) {
			caught += e == 101 + n;
		}
	printf("sljit %zu, MIR %zu; result %ld; caught %d of 1000\n", made, refused, r0, caught);
	return !(r0 == 8 && caught == 1000 && made == (sl ? 2u : 0u));
}
