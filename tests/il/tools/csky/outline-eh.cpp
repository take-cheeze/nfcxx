// exceptions unwinding through outlined code: repeated call sequences inside and outside try
#include <cstdio>
#include <stdexcept>
#include <string>
static int dtors;
struct D { int v; D(int v) : v(v) {} ~D() { dtors += v; } };
__attribute__((noinline)) int thrower(int a, int b, int c) {
    if (a == c) throw std::runtime_error("x" + std::to_string(a + b));
    return a + b;
}
__attribute__((noinline)) int mid(int x) { D d(1); return thrower(x, 2, 3) + thrower(x, 4, 5) + d.v; }
#define BODY(N) \
    __attribute__((noinline)) int f##N(int x, int k) { \
        int s = N, saved1 = x * 3, saved2 = x ^ k; D d(N); \
        try { s += thrower(x, 7, k); s += thrower(x, 7, k + 1); s += mid(x + 10); D e(100); s += thrower(x, 9, k + 2); } \
        catch (const std::exception &ex) { std::printf("f%d caught %s\n", N, ex.what()); s -= 50; } \
        s += thrower(x, 7, k + 40); \
        return s + saved1 * 1000 + saved2; }
BODY(1) BODY(2) BODY(3) BODY(4) BODY(5)
int main() {
    long total = 0;
    int (*fs[])(int, int) = {f1, f2, f3, f4, f5};
    for (int k = -1; k < 8; ++k)
        for (int x = 0; x < 6; ++x)
            for (auto f : fs) {
                try { total = total * 31 + f(x, k); }
                catch (const std::exception &ex) { total = total * 31 + ex.what()[1]; }
                try { total += mid(x); } catch (const std::exception &) { total += 7; }
            }
    std::printf("total %ld dtors %d\n", total, dtors);
}
