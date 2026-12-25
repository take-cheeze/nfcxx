// On-stack replacement from the sljit tier into MIR's code, and the continuation functions it is made of
// (tests/qbe-mir/osr.sh; docs/notes/qbe-mir.md, "On-stack replacement"). The count is QBEMIR_TIERUP's and the switch
// QBEMIR_OSR's, as the environment gives them:
//   - each function of OSR.ssa is called once, in a context of the sljit tier, and its result compared with a context of
//     MIR's code alone: all four result classes and none, parameters beyond sljit's own, a stack slot, dynamic allocs
//     (freed: malloc's use does not grow), IL that is not SSA, a jump table, landing pads that catch in the loop, an
//     exception that leaves through both frames (its cleanup once), and the functions that are refused;
//   - four threads enter one function's loop at once (the tier-up and the continuation's making race);
//   - CONT.ssa: a specialized function whose guard fails part-way through its loop leaves for the generic function's
//     continuation (qbecont_exit, by the unit's directives) and gives the generic function's result;
//   - a continuation directive on a function that has none is an error of the unit.
// The last line says how many continuations were made, refused and entered; osr.sh checks it against the switch.
//   osr-host OSR.ssa CONT.ssa
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <malloc.h>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include "qbemir.h"

static std::atomic<long> steps{0}, notes{0};

extern "C" long osr_step(long x)
{
	steps++;
	return x * 3 + 1;
}

extern "C" void osr_note(void)
{
	notes++;
}

// throws on some iterations (an int the pad's clause catches)
extern "C" long osr_throw(long i)
{
	if (i % 997 == 5)
		throw (int)(i % 1000);
	return i;
}

// throws on iteration k
extern "C" long osr_throwk(long i, long k)
{
	if (i == k)
		throw (int)k;
	return i ^ k;
}

static std::string slurp(const char *path)
{
	std::ifstream f(path);
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

static QbeMir *context(const std::string &il, bool sl)
{
	QbeMir *q = qbemir_new(2);
	if (!q || (sl && qbemir_sljit(q, 1)) || qbemir_add_il(q, "unit", il.data(), il.size()) || qbemir_link(q, 1)) {
		fprintf(stderr, "osr-host: %s\n", q ? qbemir_error(q) : "no context");
		exit(3);
	}
	return q;
}

static int bad;

static void check(const char *what, bool ok)
{
	if (!ok) {
		printf("FAIL: %s\n", what);
		bad++;
	}
}

struct Pair { long a, b; };

// every function of OSR.ssa once in q; the results, and the host's counters, as text
static std::string runall(QbeMir *q, long n)
{
	char b[256];
	std::string r;
#define SYM(T, name) ((T)qbemir_sym(q, name))
#define OUT(...) (snprintf(b, sizeof b, __VA_ARGS__), r += b)
	steps = notes = 0;
	OUT("omix %ld;", SYM(long (*)(long, long), "omix")(n, 12345));
	OUT(" steps %ld;", (long)steps);
	OUT(" ofloat %.17g;", SYM(double (*)(long), "ofloat")(n / 50 + 3));
	OUT(" osingle %.9g;", (double)SYM(float (*)(long), "osingle")(n));
	long out = 0;
	SYM(void (*)(long, long *), "ovoid")(n, &out);
	OUT(" ovoid %ld;", out);
	OUT(" oword %d;", SYM(int (*)(int), "oword")((int)n));
	OUT(" obyte %d;", (int)SYM(signed char (*)(long), "obyte")(n));
	OUT(" omany %ld;", SYM(long (*)(long, long, long, long, long, long, long, double), "omany")(n, 3, 5, 7, 11, 13, 17, 0.25));
	struct mallinfo2 m0 = mallinfo2();
	OUT(" odyn %ld;", SYM(long (*)(long), "odyn")(n < 1500 ? n : 1500));
	struct mallinfo2 m1 = mallinfo2();
	// (the dynamic area of 1500 blocks of 4 KB is 6 MB when the frame's is all of them; a tier-up's own memory is far less)
	check("odyn's dynamic allocs are freed", (long)m1.uordblks - (long)m0.uordblks < 2000000);
	OUT(" onossa %ld;", SYM(long (*)(long), "onossa")(n));
	OUT(" otab %ld;", SYM(long (*)(long), "otab")(n));
	OUT(" oeh %ld;", SYM(long (*)(long), "oeh")(n));
	OUT(" catches %ld;", (long)notes);
	notes = 0;
	long thrown = -1;
	m0 = mallinfo2();
	try {
		SYM(long (*)(long, long), "oehthru")(n, n < 1200 ? n - 2 : 1200);
	} catch (int x) {
		thrown = x;
	}
	m1 = mallinfo2();
	check("oehthru's dynamic allocs are freed by the unwinding", (long)m1.uordblks - (long)m0.uordblks < 2000000);
	OUT(" oehthru threw %ld, cleanups %ld;", thrown, (long)notes);
	OUT(" ovar %ld;", SYM(long (*)(long, ...), "ovar")(n, 1000L));
	Pair p = SYM(Pair (*)(long), "oagg")(n);
	OUT(" oagg %ld %ld;", p.a, p.b);
	OUT(" osp %ld;", SYM(long (*)(long), "osp")(n));
	OUT(" ocatch %ld", SYM(long (*)(long), "ocatch")(n));
#undef OUT
#undef SYM
	return r;
}

int main(int argc, char **argv)
{
	if (argc < 3)
		return 2;
	std::string il = slurp(argv[1]), cil = slurp(argv[2]);
	const long n = 3000;
	QbeMir *ref = context(il, false), *q = context(il, true);
	std::string want = runall(ref, n), got = runall(q, n);
	if (want != got) {
		printf("FAIL: results differ\n  MIR alone: %s\n  sljit:     %s\n", want.c_str(), got.c_str());
		bad++;
	}
	check("oehthru ran its cleanup once", got.find("cleanups 1;") != std::string::npos);
	size_t made, refused, entered, smade, srefused;
	double ms;
	qbemir_osr_stats(q, &made, &refused, &entered, &ms);
	qbemir_sljit_stats(q, &smade, &srefused, &ms);
	printf("functions: %s; %zu sljit functions\n", want == got ? "as MIR's code alone" : "differ", smade);

	// four threads in one function's loop at once, each in its first call of it
	QbeMir *tq = context(il, true);
	auto omix = (long (*)(long, long))qbemir_sym(tq, "omix");
	long mwant = ((long (*)(long, long))qbemir_sym(ref, "omix"))(20000, 99);
	auto ofl = (double (*)(long))qbemir_sym(tq, "ofloat");
	double fwant = ((double (*)(long))qbemir_sym(ref, "ofloat"))(700);
	std::atomic<int> tbad{0}, go{0};
	std::vector<std::thread> th;
	for (int t = 0; t < 4; t++)
		th.emplace_back([&] {
			while (!go)
				;
			for (int r = 0; r < 3; r++)
				tbad += omix(20000, 99) != mwant || ofl(700) != fwant;
		});
	go = 1;
	for (auto &x : th)
		x.join();
	size_t tmade, trefused, tentered;
	qbemir_osr_stats(tq, &tmade, &trefused, &tentered, &ms);
	printf("threads: %d of 12 wrong; %zu continuations made, entered %zu times\n", (int)tbad, tmade, tentered);
	bad += tbad != 0;

	// the mid-function exit: in MIR's code alone, and in the sljit tier's
	std::vector<long> v(1000);
	for (int i = 0; i < 1000; i++)
		v[i] = i < 600 ? i % 100 : 100 + i;
	for (int sl = 0; sl < 2; sl++) {
		QbeMir *c = context(cil, sl);
		auto gen = (long (*)(long *, long))qbemir_sym(c, "csum");
		auto spec = (long (*)(long *, long))qbemir_sym(c, "csum_spec");
		steps = 0;
		long g = gen(v.data(), 1000), gs = steps;
		steps = 0;
		long s = spec(v.data(), 1000), ss = steps;
		steps = 0;
		long s2 = spec(v.data(), 600), ss2 = steps;   // (the guard never fails)
		long g2 = gen(v.data(), 600);
		printf("exit (%s): generic %ld in %ld steps, specialized %ld with %ld steps in the continuation\n",
		       sl ? "sljit" : "MIR", g, gs, s, ss);
		check("the specialized function gives the generic result", g == s && s2 == g2);
		check("the generic code ran from the failing element on", gs == 1000 && ss == 400 && ss2 == 0);
		check("the continuation is a function of the unit", qbemir_sym(c, "csum.cont.body") != 0);
	}

	// a function that has no continuation: the directive is the unit's error
	static const char var[] = "function l $v(l %n, ...) {\n@start\n@loop\n\t%i =l phi @start 0, @loop %i1\n\t%i1 =l add %i, 1\n"
	                          "\t%c =w csltl %i1, %n\n\tjnz %c, @loop, @done\n@done\n\tret %i1\n}\n# qbemir-cont $v @loop $v.c\n";
	QbeMir *e = qbemir_new(2);
	int rc = qbemir_add_il(e, "unit", var, sizeof var - 1);
	check("a continuation of a variadic function is refused", rc != 0 && strstr(qbemir_error(e), "variadic") != 0);
	printf("refused directive: %s\n", rc ? qbemir_error(e) : "(accepted)");

	printf("osr: %zu made, %zu refused, entered %zu\n", made, refused, entered);
	return bad != 0;
}
