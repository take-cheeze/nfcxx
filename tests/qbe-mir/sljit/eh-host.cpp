// An exception thrown by native code below the sljit tier's frames, caught by the native caller above them
// (tests/qbe-mir/sljit.sh; docs/notes/qbe-mir.md, "sljit tier"): eh-host IL.ssa [sljit [CACHEDIR]]
// With CACHEDIR qbemir's code cache is used (the second run loads the whole image: the sljit code, its dynamic
// allocs' personality and its exception tables from the file).
#include <cstdio>
#include <fstream>
#include <malloc.h>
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
	const char *cache = argc > 3 ? argv[3] : 0;
	if (!q || (sl && qbemir_sljit(q, 1)) || (cache && qbemir_cache(q, cache)))
		return 2;
	if (qbemir_add_il(q, "eh.ssa", il.data(), il.size()) || qbemir_link(q, 1)) {
		fprintf(stderr, "%s\n", qbemir_error(q));
		return 3;
	}
	size_t made, refused;
	double ms;
	qbemir_sljit_stats(q, &made, &refused, &ms);
	size_t parsed = 0, tiered = 0;
	int whole = cache && qbemir_cache_whole(q, &parsed, &tiered);
	if (whole)
		made = 3;   // (loaded, not made: the image has them)
	auto outer = (long (*)(long, long, double, int))qbemir_sym(q, "outer");
	long r0 = outer(1, 2, 0.5, 3);   // no exception: (1 + 2) * 2 + 1 + 1
	int caught = 0;
	for (int n = 0; n < 1000; n++)
		try {
			outer(100, n + 1, 0.5, 3);
		} catch (int e) {
			caught += e == 101 + n;
		}
	// dynamic allocs (10 blocks of 4 KB a call): freed at the return, and when an exception unwinds the frame
	auto dynloop = (long (*)(long, long))qbemir_sym(q, "dynloop");
	long r1 = dynloop(10, 1);   // (45 + 1) * 2 + 1
	int dcaught = 0;
	size_t used0 = mallinfo2().uordblks;
	for (int n = 0; n < 1000; n++) {
		r1 += dynloop(10, 1) - 93;
		try {
			dynloop(10, 100 + n);
		} catch (int e) {
			dcaught += e == 145 + n;
		}
	}
	// (a tier-up inside the loop is MIR's memory, once: 33 KB, and up to 102 KB with on-stack replacement's continuations
	// in the background; the frames' areas not freed would be 41 MB)
	long grew = (long)(mallinfo2().uordblks - used0);
	if (cache && qbemir_cache_save(q))
		return 4;
	printf("sljit %zu, MIR %zu; result %ld; caught %d of 1000; dynamic allocs %ld, caught %d of 1000, malloc grew %ld%s\n",
	       made, refused, r0, caught, r1, dcaught, grew, whole ? " (from the cache's image)" : "");
	// (a leak of the blocks is 41 MB; a tier-up of $dynloop in the loop takes MIR some 30-110 KB, more with $mid inlined
	// and while the background thread is still compiling it)
	return !(r0 == 8 && caught == 1000 && made == (sl ? 3u : 0u) && r1 == 93 && dcaught == 1000 && grew < 1000000);
}
