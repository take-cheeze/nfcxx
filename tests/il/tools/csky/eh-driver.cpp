// drives test/csky/eh.ssa
#include <cstdio>
#include <string>
#include <stdexcept>
extern "C" {
int catchrec(int, int, int);
int catchrec2(int, int, int);
long long many(int, long long, int);
long long many2(int, long long, int);
extern int live;
int thrower(int x) { if (x > 100) return x; throw x; }
void maybe(int which, int, int, int, int, int) {
	if (which == 1) throw 40;
	if (which == 2) throw "abc";
	if (which == 3) throw std::runtime_error("through");
}
}
struct D { ~D() { ++live; } };
int main() {
	for (int n = 0; n < 8; ++n)
		for (int k = 1; k <= n; ++k)
			std::printf("catchrec %d %d: %d\n", n, k, catchrec(n, 5, k));
	std::printf("catchrec2: %d %d\n", catchrec2(6, 5, 2), catchrec2(7, 5, 7));
	try { catchrec(4, 5, 9); } catch (int v) { std::printf("passed through: %d\n", v); }
	std::printf("no throw: %d\n", catchrec(3, 101, 1));
	for (int w = 0; w < 4; ++w) {
		try { D d; std::printf("many %d: %ld\n", w, (long)many(10, 1000000007LL, w)); }
		catch (const std::exception &e) { std::printf("many %d passed: %s\n", w, e.what()); }
	}
	for (int w = 0; w < 3; ++w)
		std::printf("many2 %d: %ld\n", w, (long)many2(20, 5, w));
	std::printf("live %d\n", live);
}
