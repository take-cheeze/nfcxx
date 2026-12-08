/* numpy.random's bit generators and the distributions the runtime offers, written from NumPy 2.5.5's algorithms so the
 * streams are NumPy's: the legacy RandomState (MT19937 seeded with init_genrand, the polar Gaussian with its cached
 * second value, masked rejection for bounded integers) and the Generator of default_rng (PCG64 XSL-RR 128/64 seeded through
 * SeedSequence, the 256-box ziggurat for the normal distribution, Lemire's method for bounded integers). pynp.c turns these
 * into numpy's functions and arrays. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "npzig.h"
#include "pyrt_int.h"

typedef unsigned __int128 u128;

/* ---- MT19937 ---- */

enum { MT_N = 624, MT_M = 397 };

static void mt_seed(NpRng *r, uint32_t seed) {
  for (int pos = 0; pos < MT_N; ++pos) {
    r->mt[pos] = seed;
    seed = 1812433253u * (seed ^ (seed >> 30)) + (uint32_t)pos + 1;
  }
  r->pos = MT_N;
}

static void mt_gen(NpRng *r) {
  uint32_t *mt = r->mt, y;
  int i;
  for (i = 0; i < MT_N - MT_M; ++i) {
    y = (mt[i] & 0x80000000u) | (mt[i + 1] & 0x7fffffffu);
    mt[i] = mt[i + MT_M] ^ (y >> 1) ^ (-(y & 1) & 0x9908b0dfu);
  }
  for (; i < MT_N - 1; ++i) {
    y = (mt[i] & 0x80000000u) | (mt[i + 1] & 0x7fffffffu);
    mt[i] = mt[i + (MT_M - MT_N)] ^ (y >> 1) ^ (-(y & 1) & 0x9908b0dfu);
  }
  y = (mt[MT_N - 1] & 0x80000000u) | (mt[0] & 0x7fffffffu);
  mt[MT_N - 1] = mt[MT_M - 1] ^ (y >> 1) ^ (-(y & 1) & 0x9908b0dfu);
  r->pos = 0;
}

static uint32_t mt_next(NpRng *r) {
  if (r->pos == MT_N) mt_gen(r);
  uint32_t y = r->mt[r->pos++];
  y ^= y >> 11;
  y ^= (y << 7) & 0x9d2c5680u;
  y ^= (y << 15) & 0xefc60000u;
  y ^= y >> 18;
  return y;
}

/* ---- PCG64 and SeedSequence ---- */

static const u128 kPcgMult = ((u128)2549297995355413924ULL << 64) | 4865540595714422341ULL;

static uint64_t pcg_next(NpRng *r) {
  u128 s = (u128)r->state_hi << 64 | r->state_lo;
  u128 inc = (u128)r->inc_hi << 64 | r->inc_lo;
  s = s * kPcgMult + inc;
  r->state_hi = (uint64_t)(s >> 64);
  r->state_lo = (uint64_t)s;
  uint64_t v = r->state_hi ^ r->state_lo;
  unsigned rot = (unsigned)(r->state_hi >> 58);
  return (v >> rot) | (v << ((-rot) & 63));
}

static uint32_t hashmix(uint32_t value, uint32_t *hash_const) {
  value ^= *hash_const;
  *hash_const *= 0x931e8875u;
  value *= *hash_const;
  value ^= value >> 16;
  return value;
}

static uint32_t mix(uint32_t x, uint32_t y) {
  uint32_t r = 0xca01f9ddu * x - 0x4973f715u * y;
  r ^= r >> 16;
  return r;
}

/* SeedSequence(entropy).generate_state(4, uint64) into PCG64's seed: entropy is the seed's 32-bit words, lowest first. */
static void pcg_seed(NpRng *r, const uint32_t *entropy, int n) {
  uint32_t pool[4], hc = 0x43b0d7e5u;
  for (int i = 0; i < 4; ++i) pool[i] = hashmix(i < n ? entropy[i] : 0, &hc);
  for (int s = 0; s < 4; ++s) {
    for (int d = 0; d < 4; ++d) {
      if (s != d) pool[d] = mix(pool[d], hashmix(pool[s], &hc));
    }
  }
  for (int s = 4; s < n; ++s) {
    for (int d = 0; d < 4; ++d) pool[d] = mix(pool[d], hashmix(entropy[s], &hc));
  }
  uint32_t words[8], hb = 0x8b51f9ddu;
  for (int i = 0; i < 8; ++i) {
    uint32_t v = pool[i % 4];
    v ^= hb;
    hb *= 0x58f38dedu;
    v *= hb;
    v ^= v >> 16;
    words[i] = v;
  }
  uint64_t v64[4];
  for (int i = 0; i < 4; ++i) v64[i] = (uint64_t)words[2 * i] | (uint64_t)words[2 * i + 1] << 32;
  u128 initstate = (u128)v64[0] << 64 | v64[1];
  u128 initseq = (u128)v64[2] << 64 | v64[3];
  u128 inc = (initseq << 1) | 1u, s = 0;
  s = s * kPcgMult + inc;
  s += initstate;
  s = s * kPcgMult + inc;
  r->state_hi = (uint64_t)(s >> 64);
  r->state_lo = (uint64_t)s;
  r->inc_hi = (uint64_t)(inc >> 64);
  r->inc_lo = (uint64_t)inc;
  r->has_uint32 = 0;
  r->uinteger = 0;
}

/* ---- the bit generator interface ---- */

void rng_seed_legacy(NpRng *r, uint32_t seed) {
  memset(r, 0, sizeof *r);
  r->kind = RNG_MT19937;
  mt_seed(r, seed);
}

void rng_seed_pcg(NpRng *r, const uint32_t *entropy, int n) {
  memset(r, 0, sizeof *r);
  r->kind = RNG_PCG64;
  pcg_seed(r, entropy, n);
}

void rng_seed_entropy(NpRng *r, int kind) {
  /* no seed: fresh entropy, as NumPy's (the program's output then differs from run to run, as it does in Python) */
  uint32_t e[4];
  uint64_t t = (uint64_t)time(NULL) ^ ((uint64_t)clock() << 32) ^ (uint64_t)(uintptr_t)r;
  for (int i = 0; i < 4; ++i) {
    t = t * 6364136223846793005ULL + 1442695040888963407ULL;
    e[i] = (uint32_t)(t >> 32);
  }
  if (kind == RNG_PCG64) rng_seed_pcg(r, e, 4);
  else rng_seed_legacy(r, e[0]);
}

uint32_t rng_next32(NpRng *r) {
  if (r->kind == RNG_MT19937) return mt_next(r);
  if (r->has_uint32) {
    r->has_uint32 = 0;
    return r->uinteger;
  }
  uint64_t next = pcg_next(r);
  r->has_uint32 = 1;
  r->uinteger = (uint32_t)(next >> 32);
  return (uint32_t)next;
}

uint64_t rng_next64(NpRng *r) {
  if (r->kind == RNG_MT19937) {
    uint64_t hi = mt_next(r);
    return hi << 32 | mt_next(r);
  }
  return pcg_next(r);
}

double rng_double(NpRng *r) {
  if (r->kind == RNG_MT19937) {
    int32_t a = (int32_t)(mt_next(r) >> 5), b = (int32_t)(mt_next(r) >> 6);
    return (a * 67108864.0 + b) / 9007199254740992.0;
  }
  return (double)(pcg_next(r) >> 11) * (1.0 / 9007199254740992.0);
}

/* ---- distributions ---- */

/* RandomState's Gaussian: the polar method, which makes two values and keeps the second for the next call. */
double rng_legacy_gauss(NpRng *r) {
  if (r->has_gauss) {
    r->has_gauss = 0;
    double g = r->gauss;
    r->gauss = 0.0;
    return g;
  }
  double x1, x2, r2;
  do {
    x1 = 2.0 * rng_double(r) - 1.0;
    x2 = 2.0 * rng_double(r) - 1.0;
    r2 = x1 * x1 + x2 * x2;
  } while (r2 >= 1.0 || r2 == 0.0);
  double f = sqrt(-2.0 * log(r2) / r2);
  r->gauss = f * x1;
  r->has_gauss = 1;
  return f * x2;
}

/* Generator's standard normal: the ziggurat. */
double rng_standard_normal(NpRng *r) {
  for (;;) {
    uint64_t v = rng_next64(r);
    int idx = (int)(v & 0xff);
    v >>= 8;
    int sign = (int)(v & 1);
    uint64_t rabs = (v >> 1) & 0x000fffffffffffffULL;
    double x = (double)rabs * wi_double[idx];
    if (sign) x = -x;
    if (rabs < ki_double[idx]) return x;
    if (idx == 0) {
      for (;;) {
        double xx = -ziggurat_nor_inv_r * log1p(-rng_double(r));
        double yy = -log1p(-rng_double(r));
        if (yy + yy > xx * xx) return ((rabs >> 8) & 1) ? -(ziggurat_nor_r + xx) : ziggurat_nor_r + xx;
      }
    }
    if ((fi_double[idx - 1] - fi_double[idx]) * rng_double(r) + fi_double[idx] < exp(-0.5 * x * x)) return x;
  }
}

static uint64_t gen_mask(uint64_t m) {
  m |= m >> 1;
  m |= m >> 2;
  m |= m >> 4;
  m |= m >> 8;
  m |= m >> 16;
  m |= m >> 32;
  return m;
}

/* A value in [0, rng] (inclusive): masked rejection (RandomState) or Lemire's method (Generator), as NumPy's
 * random_bounded_uint64_fill draws it. */
uint64_t rng_bounded(NpRng *r, uint64_t rng, int use_masked) {
  if (rng == 0) return 0;
  if (rng <= 0xffffffffULL) {
    if (rng == 0xffffffffULL) return rng_next32(r);
    if (use_masked) {
      uint32_t mask = (uint32_t)gen_mask(rng), v;
      while ((v = rng_next32(r) & mask) > rng) {
      }
      return v;
    }
    uint32_t excl = (uint32_t)rng + 1;
    uint64_t m = (uint64_t)rng_next32(r) * excl;
    uint32_t left = (uint32_t)m;
    if (left < excl) {
      uint32_t threshold = (UINT32_MAX - (uint32_t)rng) % excl;
      while (left < threshold) {
        m = (uint64_t)rng_next32(r) * excl;
        left = (uint32_t)m;
      }
    }
    return m >> 32;
  }
  if (rng == UINT64_MAX) return rng_next64(r);
  if (use_masked) {
    uint64_t mask = gen_mask(rng), v;
    while ((v = rng_next64(r) & mask) > rng) {
    }
    return v;
  }
  uint64_t excl = rng + 1;
  u128 m = (u128)rng_next64(r) * excl;
  uint64_t left = (uint64_t)m;
  if (left < excl) {
    uint64_t threshold = (UINT64_MAX - rng) % excl;
    while (left < threshold) {
      m = (u128)rng_next64(r) * excl;
      left = (uint64_t)m;
    }
  }
  return (uint64_t)(m >> 64);
}

/* random_interval: a value in [0, max] by masked rejection (both shuffles use it). */
uint64_t rng_interval(NpRng *r, uint64_t max) {
  if (max == 0) return 0;
  uint64_t mask = gen_mask(max), v;
  if (max <= 0xffffffffULL) {
    while ((v = rng_next32(r) & mask) > max) {
    }
  } else {
    while ((v = rng_next64(r) & mask) > max) {
    }
  }
  return v;
}
