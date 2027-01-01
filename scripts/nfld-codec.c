/* The compiled nfld's way to the system's zlib and zstd (NfldCodec, scripts/nfld-deflate.rb; docs/notes/nfld.md): the calls
 * of nfld-codec.natives. The libraries are opened when first asked for, so that a build needs neither them nor their headers;
 * each call gives nil when its library is not there, and nfld then compresses by itself. scripts/nfld-codec-ruby.rb does the
 * same calls under CRuby, so both linkers write the same bytes. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* (truncate, off_t) */
#endif
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "mrbrt.h"
#if defined(__GNUC__) && defined(__x86_64__) && !defined(__TINYC__)
#include <cpuid.h>
#include <immintrin.h>
#define ZCK_VECTORS 1
#if defined(__clang__) ? __clang_major__ >= 10 : __GNUC__ >= 9
#define ZCK_WIDE 1 /* (the 512-bit intrinsics and __builtin_cpu_supports("vpclmulqdq")) */
#endif
#endif

/* zlib's z_stream (its ABI has been this since 1.0) */
typedef struct {
  const unsigned char *next_in;
  unsigned avail_in;
  unsigned long total_in;
  unsigned char *next_out;
  unsigned avail_out;
  unsigned long total_out;
  const char *msg;
  void *state, *zalloc, *zfree, *opaque;
  int data_type;
  unsigned long adler, reserved;
} ZStream;

static const char *(*z_version)(void);
static unsigned long (*z_bound)(unsigned long);
static unsigned long (*z_adler32)(unsigned long, const unsigned char *, unsigned);
static int (*z_init)(ZStream *, int, int, int, int, int, const char *, int);
static int (*z_deflate)(ZStream *, int);
static int (*z_end)(ZStream *);
static size_t (*zstd_bound)(size_t);
static size_t (*zstd_compress)(void *, size_t, const void *, size_t, int);
static unsigned (*zstd_is_error)(size_t);

static void *library(const char *name, const char *mac) {
  if (getenv("NFLD_BUILTIN_CODEC")) return NULL;
  void *h = dlopen(name, RTLD_NOW | RTLD_LOCAL);
  return h ? h : dlopen(mac, RTLD_NOW | RTLD_LOCAL);
}

/* What is found once is found by pthread_once: the linker's threads (mrbbc's Ractors, scripts/parallel_map.rb) call these
 * functions side by side, and one that saw another's half-made answer compressed with the linker's own code instead. */
static int zlib_found, zstd_found;
static void find_zlib(void) {
  void *h = library("libz.so.1", "libz.1.dylib");
  zlib_found = h != NULL && (*(void **)&z_version = dlsym(h, "zlibVersion")) != NULL &&
               (*(void **)&z_bound = dlsym(h, "compressBound")) != NULL && (*(void **)&z_adler32 = dlsym(h, "adler32")) != NULL &&
               (*(void **)&z_init = dlsym(h, "deflateInit2_")) != NULL && (*(void **)&z_deflate = dlsym(h, "deflate")) != NULL &&
               (*(void **)&z_end = dlsym(h, "deflateEnd")) != NULL;
}
static int have_zlib(void) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, find_zlib);
  return zlib_found;
}

static void find_zstd(void) {
  void *h = library("libzstd.so.1", "libzstd.1.dylib");
  zstd_found = h != NULL && (*(void **)&zstd_bound = dlsym(h, "ZSTD_compressBound")) != NULL &&
               (*(void **)&zstd_compress = dlsym(h, "ZSTD_compress")) != NULL &&
               (*(void **)&zstd_is_error = dlsym(h, "ZSTD_isError")) != NULL;
}
static int have_zstd(void) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, find_zstd);
  return zstd_found;
}

/* data[from...to] of the call's arguments, or 0 when they are not that */
static int run_of(const MV *data, const MV *from, const MV *to, const unsigned char **p, long *n) {
  const char *s;
  long size;
  int64_t a, b;
  if (!mrbbc_str_view(data, &s, &size) || !mrbbc_int_read(from, &a) || !mrbbc_int_read(to, &b)) return 0;
  if (a < 0 || b < a || b > size || b - a > 1 << 30) return 0;
  *p = (const unsigned char *)s + a;
  *n = (long)(b - a);
  return 1;
}

/* Raw deflate blocks, the last not marked as such, ending at a byte (Z_SYNC_FLUSH): shards are put one behind another */
int nfcx_modfn_nfld_deflate(MV *ret, MV *data, MV *from, MV *to, MV *level) {
  const unsigned char *p;
  long n;
  int64_t l;
  if (!run_of(data, from, to, &p, &n) || !mrbbc_int_read(level, &l)) return 0;
  if (!have_zlib()) {
    mrbbc_set_nil(ret);
    return 1;
  }
  const size_t room = z_bound((unsigned long)n) + 64;
  unsigned char *out = malloc(room);
  ZStream z = {0};
  if (out == NULL || z_init(&z, (int)l, 8, -15, 8, 0, z_version(), (int)sizeof z) != 0) {
    free(out);
    mrbbc_set_nil(ret);
    return 1;
  }
  z.next_in = p;
  z.avail_in = (unsigned)n;
  z.next_out = out;
  z.avail_out = (unsigned)room;
  if (z_deflate(&z, 2) == 0 && z.avail_in == 0 && z.avail_out > 0) mrbbc_str_new(ret, (const char *)out, (long)(room - z.avail_out));
  else mrbbc_set_nil(ret);
  z_end(&z);
  free(out);
  return 1;
}

int nfcx_modfn_nfld_adler32(MV *ret, MV *data, MV *from, MV *to) {
  const unsigned char *p;
  long n;
  if (!run_of(data, from, to, &p, &n)) return 0;
  if (have_zlib()) mrbbc_int_new(ret, (long long)z_adler32(1, p, (unsigned)n));
  else mrbbc_set_nil(ret);
  return 1;
}

int nfcx_modfn_nfld_zstd(MV *ret, MV *data, MV *from, MV *to, MV *level) {
  const unsigned char *p;
  long n;
  int64_t l;
  if (!run_of(data, from, to, &p, &n) || !mrbbc_int_read(level, &l)) return 0;
  if (!have_zstd()) {
    mrbbc_set_nil(ret);
    return 1;
  }
  const size_t room = zstd_bound((size_t)n);
  unsigned char *out = malloc(room);
  const size_t size = out ? zstd_compress(out, room, p, (size_t)n, (int)l) : 0;
  if (out && !zstd_is_error(size)) mrbbc_str_new(ret, (const char *)out, (long)size);
  else mrbbc_set_nil(ret);
  free(out);
  return 1;
}

/* The build ID's checksums of data[from...to] (Linker#digest): zlib's CRC-32 and Adler-32 (RFC 1952, RFC 1950), which
 * CRuby's Zlib gives nfld-codec-ruby.rb, as eight bytes; `before` is "" or the eight of the bytes that these follow, and
 * the sums are then of both (Linker#write_mapped, which sums a slice as it goes). Not through the system's zlib, which may not be there: with
 * carry-less multiplication and byte sums in vectors where the compiler and the processor have them, several times as fast
 * as SHA-256 is with the processor's instructions, and both over a piece that stays in the cache. */
static uint32_t zck_crc_table[8][256];
static void zck_crc_fill(void) {
  uint32_t i, k;
  for (i = 0; i < 256; i++) {
    uint32_t c = i;
    for (k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ c >> 1 : c >> 1;
    zck_crc_table[0][i] = c;
  }
  for (i = 0; i < 256; i++)
    for (k = 1; k < 8; k++) zck_crc_table[k][i] = zck_crc_table[0][zck_crc_table[k - 1][i] & 0xff] ^ zck_crc_table[k - 1][i] >> 8;
}
static void zck_crc_init(void) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, zck_crc_fill);
}
/* (c is the register, the complement of the CRC) */
static uint32_t zck_crc_bytes(uint32_t c, const unsigned char *p, size_t n) {
  zck_crc_init();
  for (; n >= 8; n -= 8, p += 8) {
    const uint32_t a = c ^ ((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24);
    c = zck_crc_table[7][a & 0xff] ^ zck_crc_table[6][a >> 8 & 0xff] ^ zck_crc_table[5][a >> 16 & 0xff] ^ zck_crc_table[4][a >> 24] ^
        zck_crc_table[3][p[4]] ^ zck_crc_table[2][p[5]] ^ zck_crc_table[1][p[6]] ^ zck_crc_table[0][p[7]];
  }
  for (; n > 0; n--, p++) c = zck_crc_table[0][(c ^ *p) & 0xff] ^ c >> 8;
  return c;
}
static uint32_t zck_adler_bytes(uint32_t a, const unsigned char *p, size_t n) {
  uint32_t s1 = a & 0xffff, s2 = a >> 16;
  while (n > 0) {
    size_t k = n < 5552 ? n : 5552; /* (the most bytes whose sums fit in 32 bits) */
    n -= k;
    for (; k > 0; k--, p++) {
      s1 += *p;
      s2 += s1;
    }
    s1 %= 65521;
    s2 %= 65521;
  }
  return s2 << 16 | s1;
}
#ifdef ZCK_VECTORS
static int zck_vectors;
static void zck_find_vectors(void) {
  unsigned a, b, c, d;
  zck_vectors = __get_cpuid(1, &a, &b, &c, &d) && (c >> 1 & 1) && (c >> 9 & 1) && (c >> 19 & 1); /* PCLMULQDQ, SSSE3, SSE4.1 */
}
static int zck_has_vectors(void) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, zck_find_vectors);
  return zck_vectors;
}
/* n is a multiple of 16, 64 or more: four 128-bit parts are folded onto the next four, then onto one, and that one is 16
 * bytes whose CRC, from a register of 0, is the whole's (Gopal and others, "Fast CRC Computation for Generic Polynomials
 * Using PCLMULQDQ Instruction") */
__attribute__((target("pclmul,sse4.1"))) static uint32_t zck_crc_fold(uint32_t c, const unsigned char *p, size_t n) {
  const __m128i k12 = _mm_set_epi64x(0x01c6e41596LL, 0x0154442bd4LL), k34 = _mm_set_epi64x(0x00ccaa009eLL, 0x01751997d0LL);
  __m128i x1 = _mm_loadu_si128((const __m128i *)(const void *)p), x2 = _mm_loadu_si128((const __m128i *)(const void *)(p + 16));
  __m128i x3 = _mm_loadu_si128((const __m128i *)(const void *)(p + 32)), x4 = _mm_loadu_si128((const __m128i *)(const void *)(p + 48));
  unsigned char last[16];
  x1 = _mm_xor_si128(x1, _mm_cvtsi32_si128((int)c));
  for (p += 64, n -= 64; n >= 64; p += 64, n -= 64) {
#define ZCK_FOLD(x, k, next) \
  x = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(x, k, 0x00), _mm_clmulepi64_si128(x, k, 0x11)), next)
    ZCK_FOLD(x1, k12, _mm_loadu_si128((const __m128i *)(const void *)p));
    ZCK_FOLD(x2, k12, _mm_loadu_si128((const __m128i *)(const void *)(p + 16)));
    ZCK_FOLD(x3, k12, _mm_loadu_si128((const __m128i *)(const void *)(p + 32)));
    ZCK_FOLD(x4, k12, _mm_loadu_si128((const __m128i *)(const void *)(p + 48)));
  }
  ZCK_FOLD(x1, k34, x2);
  ZCK_FOLD(x1, k34, x3);
  ZCK_FOLD(x1, k34, x4);
  for (; n >= 16; p += 16, n -= 16) ZCK_FOLD(x1, k34, _mm_loadu_si128((const __m128i *)(const void *)p));
#undef ZCK_FOLD
  _mm_storeu_si128((__m128i *)(void *)last, x1);
  return zck_crc_bytes(0, last, 16);
}
/* n is a multiple of 16: the sums of 16 bytes at a time, the second with each byte's weight */
__attribute__((target("ssse3"))) static uint32_t zck_adler_vec(uint32_t a, const unsigned char *p, size_t n) {
  const __m128i tap = _mm_setr_epi8(16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1), zero = _mm_setzero_si128();
  uint32_t s1 = a & 0xffff, s2 = a >> 16;
  while (n > 0) {
    size_t k = n < 5552 ? n / 16 : 5552 / 16;
    __m128i v1 = zero, v2 = _mm_cvtsi32_si128((int)s2), before = _mm_cvtsi32_si128((int)(s1 * (uint32_t)k));
    unsigned sums[4];
    n -= 16 * k;
    for (; k > 0; k--, p += 16) {
      const __m128i b = _mm_loadu_si128((const __m128i *)(const void *)p);
      before = _mm_add_epi32(before, v1);
      v1 = _mm_add_epi32(v1, _mm_sad_epu8(b, zero));
      v2 = _mm_add_epi32(v2, _mm_madd_epi16(_mm_maddubs_epi16(b, tap), _mm_set1_epi16(1)));
    }
    v2 = _mm_add_epi32(v2, _mm_slli_epi32(before, 4));
    _mm_storeu_si128((__m128i *)(void *)sums, v1);
    s1 = (s1 + sums[0] + sums[1] + sums[2] + sums[3]) % 65521;
    _mm_storeu_si128((__m128i *)(void *)sums, v2);
    s2 = (uint32_t)(((uint64_t)sums[0] + sums[1] + sums[2] + sums[3]) % 65521);
  }
  return s2 << 16 | s1;
}
#ifdef ZCK_WIDE
/* The same numbers with 512-bit registers, where the processor has them (AVX-512 and VPCLMULQDQ) and the system keeps
 * them: about twice as fast over bytes that are in the cache, and the build ID is what it was.
 * n is a multiple of 64, 256 or more: zck_crc_fold's four parts are one register, four registers are folded onto the
 * next 256 bytes (x^2080 and x^2016 mod the polynomial, as k12 is x^544 and x^480), and then onto one, whose parts end
 * as zck_crc_fold's do */
__attribute__((target("avx512f,avx512vl,vpclmulqdq,pclmul,sse4.1"))) static uint32_t zck_crc_fold512(uint32_t c, const unsigned char *p, size_t n) {
  const __m512i far = _mm512_broadcast_i32x4(_mm_set_epi64x(0x01322d1430LL, 0x011542778aLL));
  const __m512i k12 = _mm512_broadcast_i32x4(_mm_set_epi64x(0x01c6e41596LL, 0x0154442bd4LL));
  const __m128i k34 = _mm_set_epi64x(0x00ccaa009eLL, 0x01751997d0LL);
  __m512i z1 = _mm512_loadu_si512((const void *)p), z2 = _mm512_loadu_si512((const void *)(p + 64));
  __m512i z3 = _mm512_loadu_si512((const void *)(p + 128)), z4 = _mm512_loadu_si512((const void *)(p + 192));
  __m128i x1;
  unsigned char last[16];
  z1 = _mm512_xor_si512(z1, _mm512_zextsi128_si512(_mm_cvtsi32_si128((int)c)));
#define ZCK_FOLD512(z, k, next) \
  z = _mm512_ternarylogic_epi64(_mm512_clmulepi64_epi128(z, k, 0x00), _mm512_clmulepi64_epi128(z, k, 0x11), next, 0x96)
  for (p += 256, n -= 256; n >= 256; p += 256, n -= 256) {
    ZCK_FOLD512(z1, far, _mm512_loadu_si512((const void *)p));
    ZCK_FOLD512(z2, far, _mm512_loadu_si512((const void *)(p + 64)));
    ZCK_FOLD512(z3, far, _mm512_loadu_si512((const void *)(p + 128)));
    ZCK_FOLD512(z4, far, _mm512_loadu_si512((const void *)(p + 192)));
  }
  ZCK_FOLD512(z1, k12, z2);
  ZCK_FOLD512(z1, k12, z3);
  ZCK_FOLD512(z1, k12, z4);
  for (; n >= 64; p += 64, n -= 64) ZCK_FOLD512(z1, k12, _mm512_loadu_si512((const void *)p));
#undef ZCK_FOLD512
#define ZCK_FOLD(x, k, next) \
  x = _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(x, k, 0x00), _mm_clmulepi64_si128(x, k, 0x11)), next)
  x1 = _mm512_castsi512_si128(z1);
  ZCK_FOLD(x1, k34, _mm512_extracti32x4_epi32(z1, 1));
  ZCK_FOLD(x1, k34, _mm512_extracti32x4_epi32(z1, 2));
  ZCK_FOLD(x1, k34, _mm512_extracti32x4_epi32(z1, 3));
#undef ZCK_FOLD
  _mm_storeu_si128((__m128i *)(void *)last, x1);
  return zck_crc_bytes(0, last, 16);
}
/* n is a multiple of 64: zck_adler_vec with 64 bytes at a time (4096 at most between the remainders: the sums of the
 * register's parts fit in 32 bits) */
__attribute__((target("avx512f,avx512bw"))) static uint32_t zck_adler_vec512(uint32_t a, const unsigned char *p, size_t n) {
  const __m512i tap = _mm512_set_epi8(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32,
                                      33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64);
  const __m512i zero = _mm512_setzero_si512(), ones = _mm512_set1_epi16(1);
  uint32_t s1 = a & 0xffff, s2 = a >> 16;
  while (n > 0) {
    size_t k = n < 4096 ? n / 64 : 4096 / 64;
    __m512i v1 = zero, v2 = zero, before = zero;
    const uint32_t head = s1 * (uint32_t)(64 * k);
    n -= 64 * k;
    for (; k > 0; k--, p += 64) {
      const __m512i b = _mm512_loadu_si512((const void *)p);
      before = _mm512_add_epi32(before, v1);
      v1 = _mm512_add_epi32(v1, _mm512_sad_epu8(b, zero));
      v2 = _mm512_add_epi32(v2, _mm512_madd_epi16(_mm512_maddubs_epi16(b, tap), ones));
    }
    v2 = _mm512_add_epi32(v2, _mm512_slli_epi32(before, 6));
    s1 = (s1 + (uint32_t)_mm512_reduce_add_epi32(v1)) % 65521;
    s2 = (uint32_t)(((uint64_t)s2 + head + (uint32_t)_mm512_reduce_add_epi32(v2)) % 65521);
  }
  return s2 << 16 | s1;
}
static int zck_wide;
static void zck_find_wide(void) {
  __builtin_cpu_init();
  zck_wide = __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw") && __builtin_cpu_supports("avx512vl") &&
             __builtin_cpu_supports("vpclmulqdq") && __builtin_cpu_supports("pclmul");
}
static int zck_has_wide(void) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, zck_find_wide);
  return zck_wide;
}
#endif
#endif
int nfcx_modfn_nfld_sums(MV *ret, MV *data, MV *from, MV *to, MV *before) {
  const char *s, *was;
  long size, had;
  int64_t a, b;
  const unsigned char *p;
  size_t n;
  uint32_t c = 0xffffffffu, adler = 1;
  unsigned char out[8];
  if (!mrbbc_str_view(data, &s, &size) || !mrbbc_int_read(from, &a) || !mrbbc_int_read(to, &b)) return 0;
  if (a < 0 || b < a || b > size || !mrbbc_str_view(before, &was, &had) || (had != 0 && had != 8)) return 0;
  if (had == 8) { /* (the sums of the bytes before these) */
    const unsigned char *w = (const unsigned char *)was;
    c = ~((uint32_t)w[0] | (uint32_t)w[1] << 8 | (uint32_t)w[2] << 16 | (uint32_t)w[3] << 24);
    adler = (uint32_t)w[4] | (uint32_t)w[5] << 8 | (uint32_t)w[6] << 16 | (uint32_t)w[7] << 24;
  }
  p = (const unsigned char *)s + a;
  n = (size_t)(b - a);
#ifdef ZCK_VECTORS
#ifdef ZCK_WIDE
  while (n >= 256 && zck_has_wide()) {
    const size_t piece = n < 32768 ? n & ~(size_t)63 : 32768;
    c = zck_crc_fold512(c, p, piece);
    adler = zck_adler_vec512(adler, p, piece);
    p += piece;
    n -= piece;
  }
#endif
  while (n >= 64 && zck_has_vectors()) {
    const size_t piece = n < 32768 ? n & ~(size_t)15 : 32768;
    c = zck_crc_fold(c, p, piece);
    adler = zck_adler_vec(adler, p, piece);
    p += piece;
    n -= piece;
  }
#endif
  c = ~zck_crc_bytes(c, p, n);
  adler = zck_adler_bytes(adler, p, n);
  out[0] = (unsigned char)c, out[1] = (unsigned char)(c >> 8), out[2] = (unsigned char)(c >> 16), out[3] = (unsigned char)(c >> 24);
  out[4] = (unsigned char)adler, out[5] = (unsigned char)(adler >> 8), out[6] = (unsigned char)(adler >> 16), out[7] = (unsigned char)(adler >> 24);
  mrbbc_str_new(ret, (const char *)out, 8);
  return 1;
}

/* The table of a merged section's strings (Linker#merge_native, docs/notes/nfld.md "Merging strings"). The program's Hash
 * takes a String for each string of the input and three misses of the cache for each lookup (its index, its keys, the key's
 * String); here a string is hashed where it lies in the input, and a slot holds 32 bits of its hash beside its place, so a
 * lookup that finds it reads one slot and the string once. A table is the program's own memory behind a number (its
 * address): no value of the program is kept or changed.
 *
 * A table that is `own` is one thread's list of the strings another table lacks: its strings stand one after another with
 * no padding, numbered in the order they came. */
#include <string.h>
#define STRS_NEW UINT32_C(0x80000000) /* (StringPlaces::NEW) */
typedef struct {
  uint64_t *slots; /* 0, or hash << 32 | (place or number) + 1 */
  size_t cap, n;
  unsigned char *data;
  size_t size, room;
  uint32_t *starts; /* own: where each string starts */
  size_t starts_room;
  long align, unit;
  int constants, own;
} Strs;

/* (16 bytes a multiplication, whose two halves are folded: a string of debug information has 70 on average, and the
 * hash was a third of the time of looking one up when it took a multiplication for each 8) */
static uint64_t strs_fold(uint64_t a, uint64_t b) {
  const unsigned __int128 m = (unsigned __int128)a * b;
  return (uint64_t)m ^ (uint64_t)(m >> 64);
}
static uint32_t strs_hash(const unsigned char *p, size_t n) {
  uint64_t c = UINT64_C(0x9E3779B97F4A7C15) ^ n, a, b;
  for (; n >= 16; p += 16, n -= 16) {
    memcpy(&a, p, 8);
    memcpy(&b, p + 8, 8);
    c = strs_fold(a ^ UINT64_C(0xff51afd7ed558ccd), b ^ c);
  }
  a = b = 0;
  if (n >= 8) {
    memcpy(&a, p, 8);
    memcpy(&b, p + 8, n - 8);
  } else {
    memcpy(&a, p, n);
  }
  c = strs_fold(a ^ UINT64_C(0xc4ceb9fe1a85ec53), b ^ c);
  c ^= c >> 32;
  return (uint32_t)(c * UINT64_C(0x9E3779B97F4A7C15) >> 32);
}

/* the end of the string at p + at (its terminator included), or 0 when it has none before n */
static size_t strs_end(const Strs *t, const unsigned char *p, size_t at, size_t n) {
  const size_t u = (size_t)t->unit;
  if (t->constants) return at + u <= n ? at + u : 0;
  if (u == 1) {
    const unsigned char *z = memchr(p + at, 0, n - at);
    return z ? (size_t)(z - p) + 1 : 0;
  }
  for (; at + u <= n; at += u) {
    size_t i;
    for (i = 0; i < u && p[at + i] == 0; i++) {}
    if (i == u) return at + u;
  }
  return 0;
}

static size_t strs_at(const Strs *t, uint64_t slot) {
  const size_t v = (size_t)(uint32_t)slot - 1;
  return t->own ? t->starts[v] : v;
}

/* the place (or number) of the string, or -1 */
static long strs_find(const Strs *t, const unsigned char *p, size_t n, uint32_t h) {
  size_t i;
  if (t->cap == 0) return -1;
  for (i = h & (t->cap - 1); t->slots[i] != 0; i = (i + 1) & (t->cap - 1)) {
    if ((uint32_t)(t->slots[i] >> 32) == h) {
      const size_t at = strs_at(t, t->slots[i]);
      if (at + n <= t->size && memcmp(t->data + at, p, n) == 0) return (long)(uint32_t)t->slots[i] - 1;
    }
  }
  return -1;
}

static int strs_grow(Strs *t) {
  const size_t cap = t->cap ? 2 * t->cap : 1024;
  uint64_t *slots = calloc(cap, sizeof *slots);
  size_t i, k;
  if (slots == NULL) return 0;
  for (k = 0; k < t->cap; k++) {
    if (t->slots[k] == 0) continue;
    for (i = (size_t)(t->slots[k] >> 32) & (cap - 1); slots[i] != 0; i = (i + 1) & (cap - 1)) {}
    slots[i] = t->slots[k];
  }
  free(t->slots);
  t->slots = slots;
  t->cap = cap;
  return 1;
}

/* puts the string, which the table lacks, at its end; its place (or number), or -1 */
static long strs_put(Strs *t, const unsigned char *p, size_t n, uint32_t h) {
  size_t to = t->size, i, v;
  if (!t->own) to = (to + (size_t)t->align - 1) / (size_t)t->align * (size_t)t->align;
  if (to + n > t->room) {
    size_t room = t->room ? t->room : 1 << 16;
    unsigned char *data;
    while (room < to + n) room *= 2;
    if ((data = realloc(t->data, room)) == NULL) return -1;
    t->data = data;
    t->room = room;
  }
  if (to + n >= STRS_NEW || 2 * (t->n + 1) > t->cap) {
    if (to + n >= STRS_NEW || !strs_grow(t)) return -1;
  }
  memset(t->data + t->size, 0, to - t->size);
  memcpy(t->data + to, p, n);
  t->size = to + n;
  v = to;
  if (t->own) {
    if (t->n == t->starts_room) {
      const size_t room = t->starts_room ? 2 * t->starts_room : 1024;
      uint32_t *starts = realloc(t->starts, room * sizeof *starts);
      if (starts == NULL) return -1;
      t->starts = starts;
      t->starts_room = room;
    }
    t->starts[t->n] = (uint32_t)to;
    v = t->n;
  }
  for (i = h & (t->cap - 1); t->slots[i] != 0; i = (i + 1) & (t->cap - 1)) {}
  t->slots[i] = (uint64_t)h << 32 | (uint64_t)(v + 1);
  t->n++;
  return (long)v;
}

static Strs *strs_of(const MV *v) {
  int64_t a;
  return mrbbc_int_read(v, &a) && a != 0 ? (Strs *)(uintptr_t)a : NULL;
}

static void strs_free(Strs *t) {
  free(t->slots);
  free(t->data);
  free(t->starts);
  free(t);
}

/* A new table: strings of `unit` bytes a character (or constants of that size) put at multiples of `align` */
int nfcx_modfn_nfld_strs_new(MV *ret, MV *align, MV *unit, MV *constants, MV *own) {
  int64_t a, u, c, o;
  Strs *t;
  if (!mrbbc_int_read(align, &a) || !mrbbc_int_read(unit, &u) || !mrbbc_int_read(constants, &c) || !mrbbc_int_read(own, &o)) return 0;
  if (a < 1 || u < 1 || (t = calloc(1, sizeof *t)) == NULL) return 0;
  t->align = (long)a;
  t->unit = (long)u;
  t->constants = c != 0;
  t->own = o != 0;
  mrbbc_int_new(ret, (long long)(uintptr_t)t);
  return 1;
}

/* For each string of data[from...to] its place in `table`, where it is put when it is not there; with `others` (an own
 * table), its number there and STRS_NEW instead, and `table` is only read. What is given is what nfld_strs_place looks a
 * place up in, so that no process reads the section again to find where its strings start. Words of 32 bits: how many
 * strings, and 0; for each string where it starts in the run, and its place; then for each 32 bytes of the run the last
 * string that starts before them or with them. */
static int strs_words(MV *ret, Strs *t, Strs *others, const MV *data, const MV *from, const MV *to) {
  const char *s;
  long size;
  int64_t a, b;
  const unsigned char *p;
  size_t n, at = 0, count = 0, room, blocks, k = 0;
  uint32_t *words, *near;
  if (t == NULL || !mrbbc_str_view(data, &s, &size) || !mrbbc_int_read(from, &a) || !mrbbc_int_read(to, &b)) return 0;
  if (a < 0 || b < a || b > size) return 0;
  p = (const unsigned char *)s + a;
  n = (size_t)(b - a);
  blocks = (n + 31) / 32;
  room = n / 64 + 1024; /* (a string of debug information has 70 bytes on average: seldom more room is asked for) */
  if (n >= STRS_NEW || (words = malloc((2 + 2 * room) * sizeof *words)) == NULL) return 0;
  if ((near = malloc((blocks ? blocks : 1) * sizeof *near)) == NULL) {
    free(words);
    return 0;
  }
  while (at < n) {
    const size_t stop = strs_end(t, p, at, n);
    uint32_t h;
    long v;
    if (stop == 0) break;
    h = strs_hash(p + at, stop - at);
    v = strs_find(t, p + at, stop - at, h);
    if (v < 0 && others != NULL) {
      v = strs_find(others, p + at, stop - at, h);
      if (v < 0) v = strs_put(others, p + at, stop - at, h);
      if (v >= 0) v += (long)STRS_NEW;
    } else if (v < 0) {
      v = strs_put(t, p + at, stop - at, h);
    }
    if (v < 0) break;
    if (count == room) {
      uint32_t *more = realloc(words, (2 + 4 * room) * sizeof *words);
      if (more == NULL) break;
      words = more;
      room *= 2;
    }
    words[2 + 2 * count] = (uint32_t)at; /* (the hosts of a native build are little-endian) */
    words[3 + 2 * count] = (uint32_t)v;
    for (; 32 * k < stop && k < blocks; k++) near[k] = (uint32_t)count; /* (no later string starts before 32 * k) */
    count++;
    at = stop;
  }
  if (at == n) {
    uint32_t *more = realloc(words, (2 + 2 * count + blocks) * sizeof *words);
    if (more == NULL) at = 0, n = 1;
    else words = more;
  }
  if (at < n) {
    free(words);
    free(near);
    return 0;
  }
  words[0] = (uint32_t)count;
  words[1] = 0;
  memcpy(words + 2 + 2 * count, near, blocks * sizeof *near);
  free(near);
  mrbbc_str_new(ret, (const char *)words, (long)((2 + 2 * count + blocks) * sizeof *words));
  free(words);
  return 1;
}

int nfcx_modfn_nfld_strs_add(MV *ret, MV *table, MV *data, MV *from, MV *to) {
  return strs_words(ret, strs_of(table), NULL, data, from, to);
}

int nfcx_modfn_nfld_strs_find(MV *ret, MV *table, MV *others, MV *data, MV *from, MV *to) {
  Strs *o = strs_of(others);
  return o != NULL && o->own && strs_words(ret, strs_of(table), o, data, from, to);
}

/* The symbols of a file that may be in a merged section (Linker#move_symbols): of the `count` symbols at data[first...],
 * 24 bytes each, the numbers, 32 bits each, of those that are no section's own symbol and whose section has a byte that is
 * not 0 in `marks`, or is told elsewhere (SHN_XINDEX). The first symbol is none. nil when the table is not all in `data`. */
int nfcx_modfn_nfld_syms_in(MV *ret, MV *data, MV *first, MV *count, MV *marks) {
  const char *d, *m;
  long size, sections;
  int64_t a, n, i;
  uint32_t *found;
  size_t k = 0;
  if (!mrbbc_str_view(data, &d, &size) || !mrbbc_int_read(first, &a) || !mrbbc_int_read(count, &n)) return 0;
  if (!mrbbc_str_view(marks, &m, &sections)) return 0;
  mrbbc_set_nil(ret);
  if (a < 0 || n < 0 || a > size || n > (size - a) / 24) return 1;
  if ((found = malloc((size_t)(n > 0 ? n : 1) * sizeof *found)) == NULL) return 1;
  for (i = 1; i < n; i++) {
    const unsigned char *p = (const unsigned char *)d + a + 24 * i;
    const unsigned shndx = (unsigned)p[6] | (unsigned)p[7] << 8;
    if ((p[4] & 15) == 3) continue; /* STT_SECTION */
    if (shndx == 0xffff || ((long)shndx < sections && m[shndx] != 0)) found[k++] = (uint32_t)i;
  }
  mrbbc_str_new(ret, (const char *)found, (long)(k * sizeof *found));
  free(found);
  return 1;
}

/* The table's bytes: the merged section, or an own table's strings in their order. The table is no more. */
int nfcx_modfn_nfld_strs_take(MV *ret, MV *table) {
  Strs *t = strs_of(table);
  if (t == NULL) return 0;
  mrbbc_str_new(ret, t->size ? (const char *)t->data : "", (long)t->size);
  strs_free(t);
  return 1;
}

/* The output file mapped for writing (Linker#map_output): the file at `path`, made `size` bytes long, as a String whose
 * bytes are the file's; nil where the runtime has no such mapping, and the file is then written as before. */
int nfcx_modfn_nfld_out_map(MV *ret, MV *path, MV *size) {
  const char *p;
  long n;
  int64_t bytes;
  char name[4096];
  if (!mrbbc_str_view(path, &p, &n) || !mrbbc_int_read(size, &bytes)) return 0;
  mrbbc_set_nil(ret);
  if (n <= 0 || (size_t)n >= sizeof name || memchr(p, 0, (size_t)n) != NULL) return 1;
  memcpy(name, p, (size_t)n);
  name[n] = 0;
  (void)mrbbc_str_map_file(ret, name, (long long)bytes);
  return 1;
}
/* The file at `path` cut to `size` bytes when it is longer (the mapping ends with a page): true when it is that long now. */
int nfcx_modfn_nfld_out_cut(MV *ret, MV *path, MV *size) {
  const char *p;
  long n;
  int64_t bytes;
  char name[4096];
  struct stat st;
  if (!mrbbc_str_view(path, &p, &n) || !mrbbc_int_read(size, &bytes)) return 0;
  mrbbc_set_nil(ret);
  if (n <= 0 || (size_t)n >= sizeof name || memchr(p, 0, (size_t)n) != NULL || bytes < 0) return 1;
  memcpy(name, p, (size_t)n);
  name[n] = 0;
  if (stat(name, &st) != 0) return 1;
  if (st.st_size > (off_t)bytes && truncate(name, (off_t)bytes) != 0) return 1;
  mrbbc_int_new(ret, (long long)bytes);
  return 1;
}
/* dst[at, len] = src[from, len] with no String between them: a section's bytes into the mapped output. dst is to own its
 * bytes; the count, or nil when the bytes are not all there. */
int nfcx_modfn_nfld_out_copy(MV *ret, MV *dst, MV *at, MV *src, MV *from, MV *len) {
  const char *s, *d;
  char *to;
  long have, room;
  int64_t a, b, n;
  if (!mrbbc_str_view(dst, &d, &room) || !mrbbc_str_view(src, &s, &have)) return 0;
  if (!mrbbc_int_read(at, &a) || !mrbbc_int_read(from, &b) || !mrbbc_int_read(len, &n)) return 0;
  mrbbc_set_nil(ret);
  if (a < 0 || b < 0 || n < 0 || n > room - a || n > have - b || a > room || b > have) return 1;
  mrbbc_str_modify(dst);
  to = (char *)mrbbc_str_cstr_inplace(dst);
  if (to == NULL) return 1;
  memmove(to + a, s + b, (size_t)n);
  mrbbc_int_new(ret, (long long)n);
  return 1;
}

/* Where byte `at` of a section is in the merged one (StringPlaces#merged_at): `places` are the section's words from
 * nfld_strs_add or nfld_strs_find, and `news` those that nfld_strs_add gave for the strings its thread's own table had (a
 * word of STRS_NEW and a number is the place of that one of them). The string is the last that starts at `at` or before. */
#if defined(__GNUC__)
/* (in the loop of nfld_relocs, where it is a third of the relocations of a debug link) */
static inline int strs_place_of(const char *s, long size, const char *m, long more, int64_t a, int64_t *place) __attribute__((always_inline));
#endif
static inline int strs_place_of(const char *s, long size, const char *m, long more, int64_t a, int64_t *place) {
  size_t count, i;
  uint32_t from, to, next;
  if (size < 16 || a < 0) return 0;
  memcpy(&from, s, 4);
  count = from;
  if (count == 0 || 8 + 8 * count > (size_t)size) return 0;
  i = count - 1;
  if (8 + 8 * count + 4 * ((size_t)a >> 5) + 4 <= (size_t)size) {
    memcpy(&from, s + 8 + 8 * count + 4 * ((size_t)a >> 5), 4);
    if (from >= count) return 0;
    for (i = from; i + 1 < count; i++) {
      memcpy(&next, s + 8 + 8 * (i + 1), 4);
      if ((int64_t)next > a) break;
    }
  }
  memcpy(&from, s + 8 + 8 * i, 4);
  memcpy(&to, s + 8 + 8 * i + 4, 4);
  if (to >= STRS_NEW) {
    const size_t k = (size_t)(to - STRS_NEW);
    if (more < 16 || 16 + 8 * k > (size_t)more) return 0;
    memcpy(&to, m + 8 + 8 * k + 4, 4);
  }
  *place = (int64_t)to + a - (int64_t)from;
  return 1;
}
int nfcx_modfn_nfld_strs_place(MV *ret, MV *places, MV *news, MV *at) {
  const char *s, *m;
  long size, more;
  int64_t a, place;
  if (!mrbbc_str_view(places, &s, &size) || !mrbbc_str_view(news, &m, &more) || !mrbbc_int_read(at, &a)) return 0;
  if (!strs_place_of(s, size, m, more, a, &place)) return 0;
  mrbbc_int_new(ret, (long long)place);
  return 1;
}

/* The plain relocations of an x86-64 table, applied where they are (Linker#relocate_words): from `at` of `data`, 24 bytes
 * each, up to `stop`. One is plain when it is R_X86_64_64 or R_X86_64_32 against a symbol whose address `addresses` has (an
 * Integer; Linker::DROPPED there stands for `dropped`, with no addend), or a 32-bit one whose info is `sinfo`, the section symbol of
 * merged strings whose places `places` and `news` give (nfld_strs_place) and whose address is `saddr`; `places` nil is no such
 * symbol. The word goes to out[base + offset]. The answer is where the first relocation is that is not plain, or that the
 * caller is to look at: one before `last` when `sorted` is not 0, a place outside `out`, a value that does not fit. */
int nfcx_modfn_nfld_relocs(MV *ret, MV *out, MV *base, MV *data, MV *at, MV *stop, MV *addresses, MV *dropped,
                           MV *sorted, MV *last, MV *sinfo, MV *saddr, MV *places, MV *news) {
  const char *d, *o, *sp = NULL, *sn = NULL;
  char *to;
  const MV *items;
  long have, room, count, ssize = 0, smore = 0;
  const int64_t nil_at = -((int64_t)1 << 61); /* (Linker::DROPPED) */
  int64_t b, a, e, drop, check, prev, si, sa;
  if (!mrbbc_str_view(out, &o, &room) || !mrbbc_str_view(data, &d, &have)) return 0;
  if (!mrbbc_int_read(base, &b) || !mrbbc_int_read(at, &a) || !mrbbc_int_read(stop, &e) || !mrbbc_int_read(dropped, &drop) ||
      !mrbbc_int_read(sorted, &check) || !mrbbc_int_read(last, &prev) ||
      !mrbbc_int_read(sinfo, &si) || !mrbbc_int_read(saddr, &sa))
    return 0;
  mrbbc_ary_items(addresses, &items, &count);
  if (!mrbbc_is_nil_value(places) && (!mrbbc_str_view(places, &sp, &ssize) || !mrbbc_str_view(news, &sn, &smore))) return 0;
  mrbbc_int_new(ret, (long long)a);
  if (a < 0 || e > have || a >= e || b < 0) return 1;
  mrbbc_str_modify(out);
  to = (char *)mrbbc_str_cstr_inplace(out);
  if (to == NULL) return 1;
  for (; a + 24 <= e; a += 24) {
    int64_t off, info, addend, v, place;
    uint64_t type, sym;
    memcpy(&off, d + a, 8);
    memcpy(&info, d + a + 8, 8);
    memcpy(&addend, d + a + 16, 8);
    if (off < 0 || off > (int64_t)room - b - 8 || (check != 0 && off < prev)) break;
    if (sp != NULL && info == si) {
      uint32_t w;
      if (!strs_place_of(sp, ssize, sn, smore, addend, &place)) break;
      w = (uint32_t)(uint64_t)(place + sa);
      memcpy(to + b + off, &w, 4);
      prev = off;
      continue;
    }
    if (info < 0) break;
    type = (uint64_t)info & 0xffffffffu;
    sym = (uint64_t)info >> 32;
    if ((type != 1 && type != 10) || sym >= (uint64_t)count || !mrbbc_int_read_here(items + sym, &v)) break;
    if (v == nil_at) v = drop;
    else if (__builtin_add_overflow(v, addend, &v)) break;
    if (type == 1) {
      memcpy(to + b + off, &v, 8);
    } else {
      uint32_t w = (uint32_t)v;
      if (v < 0 || v > 0xffffffffLL) break;
      memcpy(to + b + off, &w, 4);
    }
    prev = off;
  }
  mrbbc_int_new(ret, (long long)a);
  return 1;
}

/* Where the byte at `at` of a section went when bytes were taken out of it (ObjectFile#riscv_place): `places` are where,
 * in order, and `gone` how many bytes had gone in all after each. A RISC-V link's relaxation asks for every relocation's
 * addend and every symbol that is in a section of code. */
int nfcx_modfn_nfld_riscv_place(MV *ret, MV *places, MV *gone, MV *at) {
  const MV *p, *g;
  long count, sums, low = 0, high;
  int64_t a, v, before = 0, after, inside;
  if (!mrbbc_int_read(at, &a)) return 0;
  mrbbc_ary_items(places, &p, &count);
  mrbbc_ary_items(gone, &g, &sums);
  high = count;
  while (low < high) { /* (the first cut at or behind it) */
    long mid = low + (high - low) / 2;
    if (!mrbbc_int_read_here(p + mid, &v)) return 0;
    if (v < a) low = mid + 1;
    else high = mid;
  }
  if (low > 0) {
    if (low > sums || !mrbbc_int_read_here(g + low - 1, &after) || !mrbbc_int_read_here(p + low - 1, &v)) return 0;
    if (low > 1 && !mrbbc_int_read_here(g + low - 2, &before)) return 0;
    inside = a - v;
    a -= before + (inside < after - before ? inside : after - before);
  }
  mrbbc_int_new(ret, (long long)a);
  return 1;
}

static uint32_t word_at(const char *p) {
  uint32_t w;
  memcpy(&w, p, 4);
  return w;
}

/* The plain relocations of a RISC-V table, applied where they are (Linker#riscv_relocate_words; nfld_relocs is x86-64's):
 * from `at` of `data`, 24 bytes each, up to `stop`, for a section at `addr` whose byte 0 is out[base]. One is plain when
 * nothing is written for it (NONE, RELAX, TPREL_ADD, ALIGN), or when it is one of the kinds below against a symbol whose
 * address `addresses` has (SET_ULEB128 too, which is applied with the SUB_ULEB128 after it): the caller puts there only
 * the address that is also what a jump goes to, of a symbol that is defined and no merged string. The answer is where the
 * first relocation is that is not plain, or that the caller is to look at: one before `last` when `sorted` is not 0, a
 * place outside `out`, a distance that does not fit. */
int nfcx_modfn_nfld_riscv_relocs(MV *ret, MV *out, MV *base, MV *data, MV *at, MV *stop, MV *addresses, MV *addr,
                                 MV *sorted, MV *last) {
  /* the bytes written for each kind (9 and 10: none; 0: not plain) */
  static const unsigned char widths[64] = {
      [0] = 9,  [32] = 9, [43] = 9, [51] = 9,                               /* NONE, TPREL_ADD, ALIGN, RELAX */
      [60] = 10,                                                            /* SET_ULEB128: none either, of a known symbol */
      [1] = 4,  [2] = 8,                                                    /* 32, 64 */
      [16] = 4, [17] = 4, [44] = 2, [45] = 2,                               /* BRANCH, JAL, RVC_BRANCH, RVC_JUMP */
      [33] = 1, [34] = 2, [35] = 4, [36] = 8,                               /* ADD8 .. ADD64 */
      [37] = 1, [38] = 2, [39] = 4, [40] = 8,                               /* SUB8 .. SUB64 */
      [52] = 1, [53] = 1, [54] = 1, [55] = 2, [56] = 4, [57] = 4,           /* SUB6, SET6, SET8, SET16, SET32, 32_PCREL */
  };
  const char *d, *o;
  char *to;
  const MV *items;
  long have, room, count;
  int64_t b, a, e, start, check, prev;
  if (!mrbbc_str_view(out, &o, &room) || !mrbbc_str_view(data, &d, &have)) return 0;
  if (!mrbbc_int_read(base, &b) || !mrbbc_int_read(at, &a) || !mrbbc_int_read(stop, &e) || !mrbbc_int_read(addr, &start) ||
      !mrbbc_int_read(sorted, &check) || !mrbbc_int_read(last, &prev))
    return 0;
  mrbbc_ary_items(addresses, &items, &count);
  mrbbc_int_new(ret, (long long)a);
  if (a < 0 || e > have || a >= e) return 1;
  mrbbc_str_modify(out);
  to = (char *)mrbbc_str_cstr_inplace(out);
  if (to == NULL) return 1;
  for (; a + 24 <= e; a += 24) {
    int64_t off, info, addend, v, pos, reach;
    uint64_t type, sym, u, old;
    unsigned width;
    uint32_t w;
    uint16_t h;
    char *p;
    memcpy(&off, d + a, 8);
    memcpy(&info, d + a + 8, 8);
    memcpy(&addend, d + a + 16, 8);
    if ((check != 0 && off < prev) || info < 0) break;
    type = (uint64_t)info & 0xffffffffu;
    sym = (uint64_t)info >> 32;
    width = type < 64 ? widths[type] : 0;
    if (width == 0) break;
    if (width == 9) {
      prev = off;
      continue;
    }
    if (sym >= (uint64_t)count || !mrbbc_int_read_here(items + sym, &v)) break;
    if (width == 10) {
      prev = off;
      continue;
    }
    if (off < 0 || __builtin_add_overflow(b, off, &pos) || pos < 0 || pos > (int64_t)room - (int64_t)width) break;
    if (__builtin_add_overflow(v, addend, &v)) break;
    p = to + pos;
    reach = 0;
    switch (type) {
    case 16: reach = 0x1000; break;
    case 17: reach = 0x100000; break;
    case 44: reach = 0x100; break;
    case 45: reach = 0x800; break;
    case 57: reach = (int64_t)1 << 31; break;
    default: break;
    }
    if (reach != 0) { /* (a distance from the place) */
      int64_t place;
      if (__builtin_add_overflow(start, off, &place) || __builtin_sub_overflow(v, place, &v)) break;
      if (v < -reach || v > reach - 1) break;
    }
    u = (uint64_t)v;
    switch (type) {
    case 1: case 56: case 57:
      w = (uint32_t)u;
      memcpy(p, &w, 4);
      break;
    case 2:
      memcpy(p, &u, 8);
      break;
    case 16:
      w = (word_at(p) & 0x01fff07fu) |
          (uint32_t)((u >> 12 & 1) << 31 | (u >> 5 & 0x3f) << 25 | (u >> 1 & 15) << 8 | (u >> 11 & 1) << 7);
      memcpy(p, &w, 4);
      break;
    case 17:
      w = (word_at(p) & 0xfffu) |
          (uint32_t)((u >> 20 & 1) << 31 | (u >> 1 & 0x3ff) << 21 | (u >> 11 & 1) << 20 | (u >> 12 & 0xff) << 12);
      memcpy(p, &w, 4);
      break;
    case 44:
      memcpy(&h, p, 2);
      h = (uint16_t)((h & 0xe383u) |
                     ((u >> 8 & 1) << 12 | (u >> 3 & 3) << 10 | (u >> 6 & 3) << 5 | (u >> 1 & 3) << 3 | (u >> 5 & 1) << 2));
      memcpy(p, &h, 2);
      break;
    case 45:
      memcpy(&h, p, 2);
      h = (uint16_t)((h & 0xe003u) |
                     ((u >> 11 & 1) << 12 | (u >> 4 & 1) << 11 | (u >> 8 & 3) << 9 | (u >> 10 & 1) << 8 | (u >> 6 & 1) << 7 |
                      (u >> 7 & 1) << 6 | (u >> 1 & 7) << 3 | (u >> 5 & 1) << 2));
      memcpy(p, &h, 2);
      break;
    case 52: /* SUB6, SET6: the low six bits of a byte */
      *p = (char)((*p & 0xc0) | (((uint64_t)(*p & 0x3f) - u) & 0x3f));
      break;
    case 53:
      *p = (char)((*p & 0xc0) | (u & 0x3f));
      break;
    case 54: case 55: /* SET8, SET16 */
      memcpy(p, &u, width);
      break;
    default: /* ADD8 .. SUB64: what is there, and the address more or less */
      old = 0;
      memcpy(&old, p, width);
      old = type < 37 ? old + u : old - u;
      memcpy(p, &old, width);
      break;
    }
    prev = off;
  }
  mrbbc_int_new(ret, (long long)a);
  return 1;
}

/* A shared library's own table of the names it defines, DT_GNU_HASH (SharedFile#find): `hash` is where the section is in the
 * file, `syms` where its symbols are, `count` of them, 24 bytes each. The table has the symbols from `first` on, those of one
 * bucket one after another, and a word for each: its name's hash, with the lowest bit set on a bucket's last. */
typedef struct {
  const unsigned char *d;
  size_t size, syms, count, bloom, buckets, chain;
  uint32_t nbuckets, first, words, shift;
} Dso;
static uint32_t dso_u32(const unsigned char *p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}
static int dso_open(Dso *t, const char *d, long size, int64_t h, int64_t s, int64_t n) {
  if (h < 0 || s < 0 || n < 0 || h > size - 16 || s > size || n > (size - s) / 24) return 0;
  t->d = (const unsigned char *)d;
  t->size = (size_t)size;
  t->syms = (size_t)s;
  t->count = (size_t)n;
  t->nbuckets = dso_u32(t->d + h);
  t->first = dso_u32(t->d + h + 4);
  t->words = dso_u32(t->d + h + 8);
  t->shift = dso_u32(t->d + h + 12);
  t->bloom = (size_t)h + 16;
  t->buckets = t->bloom + 8 * (size_t)t->words;
  t->chain = t->buckets + 4 * (size_t)t->nbuckets;
  /* (a word of the chain for each symbol of the table) */
  if (t->nbuckets == 0 || t->words == 0 || t->shift > 31 || t->first > t->count || t->chain > t->size ||
      (t->size - t->chain) / 4 < t->count - t->first)
    return 0;
  return 1;
}

/* Where the table's symbols start, when every symbol before is undefined or local and every one from there on is defined
 * or local: then the names that the library leaves undefined are those before, and a name it defines is found by
 * nfld_dso_find. -1 for a library that is not so, or whose table is not within the file. */
int nfcx_modfn_nfld_dso_split(MV *ret, MV *data, MV *hash, MV *syms, MV *count) {
  Dso t;
  const char *d;
  long size;
  int64_t h, s, n;
  size_t i;
  if (!mrbbc_str_view(data, &d, &size) || !mrbbc_int_read(hash, &h) || !mrbbc_int_read(syms, &s) || !mrbbc_int_read(count, &n)) return 0;
  mrbbc_int_new(ret, -1);
  if (!dso_open(&t, d, size, h, s, n)) return 1;
  for (i = 1; i < t.count; i++) {
    const unsigned char *sym = t.d + t.syms + 24 * i;
    const int local = sym[4] >> 4 == 0, undefined = sym[6] == 0 && sym[7] == 0;
    if (!local && undefined != (i < t.first)) return 1;
  }
  mrbbc_int_new(ret, (long long)t.first);
  return 1;
}

/* The first symbol of the library that defines a name, whose hash is h, for whoever asks without a version, or -1: one that
 * is not local, and whose version (`versions`: where the symbols' version numbers are, -1 for none) is neither 0, the
 * library's own, nor hidden (bit 15, name@VERSION). `names` is where the symbols' names are. */
static long dso_find(const Dso *t, int64_t names, int64_t versions, const char *text, size_t length, uint32_t h) {
  uint64_t word;
  size_t i;
  if (names < 0 || (size_t)names > t->size || (versions >= 0 && (size_t)versions > t->size)) return -1;
  memcpy(&word, t->d + t->bloom + 8 * ((h / 64) % t->words), 8);
  if ((word >> (h % 64) & word >> ((h >> t->shift) % 64) & 1) == 0) return -1;
  i = dso_u32(t->d + t->buckets + 4 * (h % t->nbuckets));
  if (i < t->first) return -1; /* (0: an empty bucket) */
  for (; i < t->count; i++) {
    const uint32_t c = dso_u32(t->d + t->chain + 4 * (i - t->first));
    if ((c | 1) == (h | 1)) {
      const unsigned char *sym = t->d + t->syms + 24 * i;
      const size_t at = (size_t)names + dso_u32(sym);
      if (sym[4] >> 4 != 0 && (sym[6] != 0 || sym[7] != 0) && at < t->size && length < t->size - at &&
          memcmp(t->d + at, text, length) == 0 && t->d[at + length] == 0) {
        unsigned v = 1;
        if (versions >= 0) {
          if ((size_t)versions + 2 * i + 2 > t->size) return -1;
          v = t->d[(size_t)versions + 2 * i] | (unsigned)t->d[(size_t)versions + 2 * i + 1] << 8;
        }
        if (v != 0 && (v & 0x8000) == 0) return (long)i;
      }
    }
    if (c & 1) break;
  }
  return -1;
}

/* The first of the libraries from number `from` on that has such a definition of `name`, and the symbol: the library's
 * number in the high 32 bits and the symbol's in the low ones, or -1 when none has. `files` are the libraries' bytes and
 * `places` five words of 64 bits for each: where its table, its symbols, their names and their versions (or -1) are, and
 * how many symbols it has (SharedFile#place). A library whose first word is -1 has no table to look in: the answer is
 * then -2 - its number, for the caller to look in its own list and to ask again from the next. */
int nfcx_modfn_nfld_dso_find(MV *ret, MV *files, MV *places, MV *from, MV *name) {
  const MV *items;
  const char *text, *p, *d;
  long count, length, room, size, i;
  int64_t k, w[5];
  uint32_t h = 5381;
  if (!mrbbc_str_view(places, &p, &room) || !mrbbc_str_view(name, &text, &length) || !mrbbc_int_read(from, &k)) return 0;
  mrbbc_ary_items(files, &items, &count);
  for (i = 0; i < length; i++) h = h * 33 + (unsigned char)text[i];
  mrbbc_int_new(ret, -1);
  for (; k >= 0 && k < count && 40 * (k + 1) <= room; k++) {
    Dso t;
    long at;
    memcpy(w, p + 40 * k, 40);
    if (w[0] < 0 || !mrbbc_str_view(&items[k], &d, &size) || !dso_open(&t, d, size, w[0], w[1], w[2])) {
      mrbbc_int_new(ret, (long long)(-2 - k));
      return 1;
    }
    at = dso_find(&t, w[3], w[4], text, (size_t)length, h);
    if (at >= 0) {
      mrbbc_int_new(ret, (long long)((uint64_t)k << 32 | (uint64_t)at));
      return 1;
    }
  }
  return 1;
}

/* The first symbol from number `from` on whose value is `value`, or -1 (SharedFile#names_at) */
int nfcx_modfn_nfld_dso_at(MV *ret, MV *data, MV *syms, MV *count, MV *value, MV *from) {
  const char *d;
  long size;
  int64_t s, n, v, i, x;
  if (!mrbbc_str_view(data, &d, &size) || !mrbbc_int_read(syms, &s) || !mrbbc_int_read(count, &n) || !mrbbc_int_read(value, &v) ||
      !mrbbc_int_read(from, &i))
    return 0;
  mrbbc_int_new(ret, -1);
  if (s < 0 || n < 0 || i < 0 || s > size || n > (size - s) / 24) return 1;
  for (; i < n; i++) {
    memcpy(&x, d + s + 24 * i + 8, 8);
    if (x == v) {
      mrbbc_int_new(ret, (long long)i);
      return 1;
    }
  }
  return 1;
}

/* A whole input file is to be read by this process: the pages of the file's mapping (the runtime maps a large file that
 * is read whole, and its pages come as they are read) are asked for at once, which costs less than a fault for every few
 * of them. Nothing for a String that is no mapping, or where the system does not do it. */
int nfcx_modfn_nfld_read_ahead(MV *ret, MV *data) {
  const char *d;
  long size;
  mrbbc_set_nil(ret);
  if (!mrbbc_str_view(data, &d, &size)) return 1;
#if defined(__linux__)
#ifndef MADV_POPULATE_READ
#define MADV_POPULATE_READ 22
#endif
  if (size >= 1048576 && ((uintptr_t)d & (uintptr_t)(sysconf(_SC_PAGESIZE) - 1)) == 0)
    (void)madvise((void *)(uintptr_t)d, (size_t)size, MADV_POPULATE_READ);
#endif
  return 1;
}

/* A table of names, each with the number it got when it came (0, 1, ...): the global symbols' and the COMDAT groups' that
 * the linker has met (Linker#add_object, ObjectFile#take_groups). A name is looked up where it is in an input file, up to
 * its NUL, so the linker makes no String of a name that it knows. The table is never freed: it lasts as long as the link. */
typedef struct {
  uint64_t *slots; /* 0, or hash << 32 | number + 1 */
  size_t cap, n;
  char *bytes; /* the names, each with its NUL */
  size_t size, room;
  uint32_t *starts;
  size_t starts_room;
} Names;
static Names *names_of(const MV *v) {
  int64_t a;
  return mrbbc_int_read(v, &a) && a != 0 ? (Names *)(uintptr_t)a : NULL;
}
int nfcx_modfn_nfld_names_new(MV *ret) {
  Names *t = calloc(1, sizeof *t);
  if (t == NULL) mrbbc_set_nil(ret);
  else mrbbc_int_new(ret, (long long)(uintptr_t)t);
  return 1;
}
/* (not strs_hash, nor the same instructions, which the compiler would make one function of: that one is part of its
 * only caller, the loop over a section's strings) */
static uint32_t names_hash(const char *p, size_t n) {
  uint64_t c = UINT64_C(0xff51afd7ed558ccd) ^ n, w;
  for (; n >= 8; p += 8, n -= 8) {
    memcpy(&w, p, 8);
    c = (c ^ w) * UINT64_C(0x9E3779B97F4A7C15);
    c ^= c >> 31;
  }
  if (n > 0) {
    w = 0;
    memcpy(&w, p, n);
    c = (c ^ w) * UINT64_C(0x9E3779B97F4A7C15);
  }
  c ^= c >> 33;
  c *= UINT64_C(0xc4ceb9fe1a85ec53);
  return (uint32_t)(c >> 32);
}
/* The name at data[at]: its bytes and length, and its hash */
static int names_key(const MV *data, const MV *at, const char **p, size_t *n, uint32_t *h) {
  const char *d, *end;
  long size;
  int64_t a;
  if (!mrbbc_str_view(data, &d, &size) || !mrbbc_int_read(at, &a) || a < 0 || a > size) return 0;
  end = memchr(d + a, 0, (size_t)(size - a));
  *p = d + a;
  *n = end != NULL ? (size_t)(end - (d + a)) : (size_t)(size - a);
  *h = names_hash(*p, *n);
  return 1;
}
static long names_find(const Names *t, const char *p, size_t n, uint32_t h) {
  size_t i;
  if (t->cap == 0) return -1;
  for (i = h & (t->cap - 1); t->slots[i] != 0; i = (i + 1) & (t->cap - 1)) {
    if ((uint32_t)(t->slots[i] >> 32) == h) {
      const size_t k = (size_t)(uint32_t)t->slots[i] - 1;
      const size_t length = (k + 1 < t->n ? t->starts[k + 1] : t->size) - t->starts[k] - 1;
      if (length == n && memcmp(t->bytes + t->starts[k], p, n) == 0) return (long)k;
    }
  }
  return -1;
}
/* The number of the name at data[at], or -1 */
int nfcx_modfn_nfld_names_find(MV *ret, MV *table, MV *data, MV *at) {
  const Names *t = names_of(table);
  const char *p;
  size_t n;
  uint32_t h;
  if (t == NULL || !names_key(data, at, &p, &n, &h)) return 0;
  mrbbc_int_new(ret, (long long)names_find(t, p, n, h));
  return 1;
}
/* The same for a name that is put into the table when it is not there: its new number then, and -1 - its number when it
 * was there */
int nfcx_modfn_nfld_names_add(MV *ret, MV *table, MV *data, MV *at) {
  Names *t = names_of(table);
  const char *p;
  size_t n, i;
  uint32_t h;
  long k;
  if (t == NULL || !names_key(data, at, &p, &n, &h)) return 0;
  k = names_find(t, p, n, h);
  if (k >= 0) {
    mrbbc_int_new(ret, (long long)(-1 - k));
    return 1;
  }
  if (2 * (t->n + 1) > t->cap) { /* (at most half full) */
    const size_t cap = t->cap ? 2 * t->cap : 4096;
    uint64_t *slots = calloc(cap, sizeof *slots);
    if (slots == NULL) return 0;
    for (i = 0; i < t->cap; i++) {
      size_t j;
      if (t->slots[i] == 0) continue;
      for (j = (size_t)(t->slots[i] >> 32) & (cap - 1); slots[j] != 0; j = (j + 1) & (cap - 1)) {}
      slots[j] = t->slots[i];
    }
    free(t->slots);
    t->slots = slots;
    t->cap = cap;
  }
  if (t->n + 1 > t->starts_room) {
    const size_t room = t->starts_room ? 2 * t->starts_room : 2048;
    uint32_t *starts = realloc(t->starts, room * sizeof *starts);
    if (starts == NULL) return 0;
    t->starts = starts;
    t->starts_room = room;
  }
  if (t->size + n + 1 > t->room) {
    size_t room = t->room ? 2 * t->room : 65536;
    char *bytes;
    while (room < t->size + n + 1) room *= 2;
    if (room > UINT32_MAX || (bytes = realloc(t->bytes, room)) == NULL) return 0;
    t->bytes = bytes;
    t->room = room;
  }
  memcpy(t->bytes + t->size, p, n);
  t->bytes[t->size + n] = 0;
  t->starts[t->n] = (uint32_t)t->size;
  t->size += n + 1;
  for (i = h & (t->cap - 1); t->slots[i] != 0; i = (i + 1) & (t->cap - 1)) {}
  t->slots[i] = (uint64_t)h << 32 | (uint64_t)(t->n + 1);
  mrbbc_int_new(ret, (long long)t->n);
  t->n++;
  return 1;
}
