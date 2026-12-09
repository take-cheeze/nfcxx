// X86-ONLY: x86 target attributes and the LZCNT/TZCNT intrinsics of <immintrin.h>
// EXPECT: 0
// GCC's x86 "target" names the front end's multiversioning does not list (lzcnt, bmi, avx512bw, gfni, ...) are
// accepted; the intrinsics are expanded inline on Path B (clz and ctz, with the width for zero, as the instructions give).
#include <immintrin.h>
__attribute__((target("lzcnt"))) static inline unsigned l32(unsigned x) { return _lzcnt_u32(x); }
__attribute__((target("lzcnt"))) unsigned long long l64(unsigned long long x) { return _lzcnt_u64(x); }
__attribute__((target("bmi"))) unsigned t32(unsigned x) { return _tzcnt_u32(x); }
__attribute__((target("bmi"))) unsigned long long t64(unsigned long long x) { return _tzcnt_u64(x); }
__attribute__((target("avx512f,avx512bw,avx512dq,avx512vl"))) int wide(int x) { return x; }
__attribute__((target("gfni"))) int gf(int x) { return x; }
__attribute__((target("no-avx,arch=x86-64-v2"))) int v2(int x) { return x; }
int main(int argc, char**) {
  int bad = 0;
  unsigned one = (unsigned)argc;          // 1: not a constant the front end folds
  bad |= l32(0) != 32 || l32(one) != 31 || l32(one << 31) != 0 || l32(0x00f00000u * one) != 8;
  bad |= l64(0) != 64 || l64(one) != 63 || l64((unsigned long long)one << 40) != 23;
  bad |= t32(0) != 32 || t32(one) != 0 || t32(one << 20) != 20;
  bad |= t64(0) != 64 || t64((unsigned long long)one << 51) != 51;
  bad |= wide(1) + gf(1) + v2(1) != 3;
  return bad;
}
