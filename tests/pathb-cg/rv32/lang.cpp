// C++ for --target=rv32, rv32i: exceptions, 64-bit and floating-point arithmetic, packed structs and bit-fields, static
// initialization, virtual bases, switches, setjmp (cross.sh).
#include <cstdio>
#include <cstdint>
#include <cmath>
#include <csetjmp>
#include <cstring>
#include <map>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>
static int alive, gone;
struct Guard { Guard() { alive++; } ~Guard() { gone++; } };
struct __attribute__((packed)) P { char c; int32_t i; int64_t l; double d; uint16_t h; };
struct B { unsigned a : 3; int b : 11; uint64_t c : 40; };
struct Big { int v[20]; };
struct V { virtual int f() { return 1; } int x = 3; };
struct L : virtual V { int y = 4; };
struct R : virtual V { int z = 5; int f() override { return x + z; } };
struct D : L, R {};
static std::string glob = std::string("global-") + std::to_string(7);
volatile int vz = 0;
__attribute__((noinline)) void thrower(int n) { Guard g; if (n == 0) throw std::runtime_error("boom"); if (n == 1) throw 42; if (n == 2) throw 2.5; thrower(n - 3); }
__attribute__((noinline)) Big big(Big b, int k) { for (int &x : b.v) x = x * k + 1; return b; }
__attribute__((noinline)) int sw(int i) { switch (i) { case 0: return 7; case 1: return 11; case 2: return 13; case 3: return 17; case 4: return 19; case 5: return 23; case 7: return 29; default: return -1; } }
__attribute__((noinline)) int sw64(long long i) { switch (i) { case 10000000000LL: return 1; case 10000000001LL: return 2; case 10000000002LL: return 3; case 10000000003LL: return 4; case 10000000004LL: return 5; default: return 0; } }
static std::jmp_buf jb;
// long double is binary128 here: its literals are read and rounded as that (the arithmetic is not compiled on the 32-bit targets)
static_assert(__LDBL_MANT_DIG__ == 113 && 2.5L > 2 && 2.5L < 3, "literals");
static_assert(double(2.718281828459045235360287471352662498L) == 2.718281828459045, "rounding");

int main() {
  for (int i = 0; i < 9; i++) {
    try { thrower(i); }
    catch (const std::exception &x) { printf("e:%s ", x.what()); }
    catch (int x) { printf("i:%d ", x); }
    catch (double x) { printf("d:%d ", (int)(x * 10)); }
  }
  printf("| %d %d %s\n", alive, gone, glob.c_str());
  P p{'x', -5 + vz, -123456789012345LL, 3.25, 65535}; P q = p; q.i *= 3; q.l /= 7; q.d *= q.h;
  printf("%c %d %lld %lld %d %zu\n", q.c, (int)q.i, (long long)q.l, (long long)(q.l % 1000), (int)(q.d * 4), sizeof(P));
  B b{}; b.a = 7 + vz; b.b = -900; b.c = 0xffffffffffULL; b.c += 3; printf("%u %d %llu\n", b.a, b.b, (unsigned long long)b.c);
  Big g{}; for (int i = 0; i < 20; i++) g.v[i] = i + vz; g = big(big(g, 3), -5); int s = 0; for (int x : g.v) s += x; printf("%d\n", s);
  D d; V *vp = &d; printf("%d %d %d\n", vp->f(), static_cast<L &>(d).y, static_cast<R &>(d).z);
  for (int i = -1; i < 9; i++) printf("%d,", sw(i + vz)); for (long long i = 0; i < 6; i++) printf("%d", sw64(10000000000LL + i)); printf("\n");
  uint64_t u = 0xfedcba9876543210ULL + vz; int64_t n = -(int64_t)(u >> 3); printf("%llu %llu %lld %lld %llu %lld\n", (unsigned long long)(u / 12345), (unsigned long long)(u * u), (long long)(n / -97), (long long)(n % 1009), (unsigned long long)(u >> (33 + vz)), (long long)(n >> (41 + vz)));
  double a = 2.0 + vz; float f = 3.0f + vz; printf("%.6f %.6f %.6f %d %d %lld %.3f\n", std::sqrt(a), std::sin(f), std::pow(a, 10.5), a < f, std::isnan(a / vz - a / vz), (long long)(a * 1e15), (double)(u));
  std::map<std::string, int> m; for (auto w : {"a", "bb", "a", "ccc", "bb", "a"}) m[w]++; for (auto &kv : m) printf("%s=%d ", kv.first.c_str(), kv.second);
  std::function<int(int)> fn = [s](int x) { return x + s; }; printf("%d\n", fn(1));
  volatile int k = 0; if (setjmp(jb) < 3) { k = k + 1; std::longjmp(jb, k); } printf("jmp %d\n", (int)k);
  unsigned char raw[16]; for (int i = 0; i < 16; i++) raw[i] = i * 17; uint32_t w; memcpy(&w, raw + 1 + vz, 4); printf("%08x\n", (unsigned)w);
}
