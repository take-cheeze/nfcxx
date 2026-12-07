/* More of PHP's library: arrays, strings, hashes, encodings, classes (phprt_builtin, after the others). */
#include <ctype.h>
#include <strings.h>
#include <sys/random.h>
#include <sys/time.h>
#include <unistd.h>

static PArr *arr_arg(PV *v, const char *fn, int i, const char *pname) {
  const PV *d = deref(v);
  if (d->tag != PHP_ARRAY)
    fatalf("TypeError", "%s(): Argument #%d ($%s) must be of type array, %s given", fn, i, pname, type_name(d));
  return arr(d);
}

static void replace_into(PArr *dst, PArr *src, int recursive) {
  for (int64_t e = 0; e < src->n; e++) {
    if (src->vals[e].tag == PHP_UNDEF) continue;
    PV *slot = arr_lookup_w(dst, &src->keys[e]);
    const PV *sv = deref(&src->vals[e]);
    if (recursive && sv->tag == PHP_ARRAY && slot->tag != PHP_UNDEF && deref(slot)->tag == PHP_ARRAY) {
      PV *t = W(slot);
      PArr *c = separate(t);
      replace_into(c, arr(sv), 1);
    } else {
      phprt_assign(slot, sv);
    }
  }
}

static void merge_into(PArr *dst, PArr *src, int recursive) {
  for (int64_t e = 0; e < src->n; e++) {
    if (src->vals[e].tag == PHP_UNDEF) continue;
    const PV *sv = deref(&src->vals[e]);
    if (src->keys[e].tag == PHP_LONG) {
      phprt_assign(arr_append(dst), sv);
      continue;
    }
    int64_t f = arr_find(dst, &src->keys[e]);
    if (!recursive || f < 0) {
      phprt_assign(arr_lookup_w(dst, &src->keys[e]), sv);
      continue;
    }
    /* both have the key: an array of both (recursively merged) */
    PV *slot = &dst->vals[f];
    PV *t = W(slot);
    if (t->tag != PHP_ARRAY) {
      PArr *w = new_arr(4);
      phprt_assign(arr_append(w), t);
      PV nv = {0};
      set_parr(&nv, w);
      *t = nv;
    }
    PArr *c = separate(t);
    if (sv->tag == PHP_ARRAY) merge_into(c, arr(sv), 1);
    else phprt_assign(arr_append(c), sv);
  }
}

static int64_t first_live(PArr *a, int64_t from) {
  while (from < a->n && a->vals[from].tag == PHP_UNDEF) from++;
  return from;
}

static PStr *hex_of(const unsigned char *d, int n) {
  static const char hx[] = "0123456789abcdef";
  char *o = xalloc((size_t)n * 2 + 1);
  for (int i = 0; i < n; i++) {
    o[2 * i] = hx[d[i] >> 4];
    o[2 * i + 1] = hx[d[i] & 15];
  }
  PStr *s = new_str(o, n * 2);
  free(o);
  return s;
}

/* ---- MD5, SHA-1, SHA-256, CRC-32 */
typedef struct { uint32_t s[4]; uint64_t len; unsigned char buf[64]; } Md5;
static uint32_t rol(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }
static void md5_block(Md5 *m, const unsigned char *p) {
  static const uint32_t K[64] = {
      0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501, 0x698098d8,
      0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340,
      0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8, 0x21e1cde6, 0xc33707d6, 0xf4d50d87,
      0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
      0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039,
      0xe6db99e5, 0x1fa27cf8, 0xc4ac5665, 0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92,
      0xffeff47d, 0x85845dd1, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb,
      0xeb86d391};
  static const int R[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9,  14, 20, 5, 9,
                            14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                            4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
  uint32_t w[16];
  for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] | (uint32_t)p[4 * i + 1] << 8 | (uint32_t)p[4 * i + 2] << 16 | (uint32_t)p[4 * i + 3] << 24;
  uint32_t a = m->s[0], b = m->s[1], c = m->s[2], d = m->s[3];
  for (int i = 0; i < 64; i++) {
    uint32_t f;
    int g;
    if (i < 16) { f = (b & c) | (~b & d); g = i; }
    else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
    else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
    else { f = c ^ (b | ~d); g = (7 * i) % 16; }
    uint32_t t = d;
    d = c;
    c = b;
    b = b + rol(a + f + K[i] + w[g], R[i]);
    a = t;
  }
  m->s[0] += a; m->s[1] += b; m->s[2] += c; m->s[3] += d;
}
static void md5(const unsigned char *d, size_t n, unsigned char out[16]) {
  Md5 m = {{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476}, 0, {0}};
  size_t i = 0;
  for (; i + 64 <= n; i += 64) md5_block(&m, d + i);
  unsigned char t[128] = {0};
  size_t r = n - i;
  memcpy(t, d + i, r);
  t[r] = 0x80;
  size_t tl = r + 1 + 8 <= 64 ? 64 : 128;
  uint64_t bits = (uint64_t)n * 8;
  for (int k = 0; k < 8; k++) t[tl - 8 + k] = (unsigned char)(bits >> (8 * k));
  md5_block(&m, t);
  if (tl == 128) md5_block(&m, t + 64);
  for (int k = 0; k < 4; k++)
    for (int j = 0; j < 4; j++) out[4 * k + j] = (unsigned char)(m.s[k] >> (8 * j));
}
static void sha1(const unsigned char *d, size_t n, unsigned char out[20]) {
  uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
  size_t tl = ((n + 8) / 64 + 1) * 64;
  unsigned char *t = xalloc(tl);
  memset(t, 0, tl);
  memcpy(t, d, n);
  t[n] = 0x80;
  uint64_t bits = (uint64_t)n * 8;
  for (int k = 0; k < 8; k++) t[tl - 1 - k] = (unsigned char)(bits >> (8 * k));
  for (size_t o = 0; o < tl; o += 64) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)t[o + 4 * i] << 24 | (uint32_t)t[o + 4 * i + 1] << 16 | (uint32_t)t[o + 4 * i + 2] << 8 | t[o + 4 * i + 3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], dd = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
      uint32_t f, k;
      if (i < 20) { f = (b & c) | (~b & dd); k = 0x5A827999; }
      else if (i < 40) { f = b ^ c ^ dd; k = 0x6ED9EBA1; }
      else if (i < 60) { f = (b & c) | (b & dd) | (c & dd); k = 0x8F1BBCDC; }
      else { f = b ^ c ^ dd; k = 0xCA62C1D6; }
      uint32_t tmp = rol(a, 5) + f + e + k + w[i];
      e = dd; dd = c; c = rol(b, 30); b = a; a = tmp;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += dd; h[4] += e;
  }
  free(t);
  for (int i = 0; i < 5; i++)
    for (int j = 0; j < 4; j++) out[4 * i + j] = (unsigned char)(h[i] >> (24 - 8 * j));
}
static uint32_t ror(uint32_t x, int c) { return (x >> c) | (x << (32 - c)); }
static void sha256(const unsigned char *d, size_t n, unsigned char out[32]) {
  static const uint32_t K[64] = {
      0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
      0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
      0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
      0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
      0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
      0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
      0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
      0xc67178f2};
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  size_t tl = ((n + 8) / 64 + 1) * 64;
  unsigned char *t = xalloc(tl);
  memset(t, 0, tl);
  memcpy(t, d, n);
  t[n] = 0x80;
  uint64_t bits = (uint64_t)n * 8;
  for (int k = 0; k < 8; k++) t[tl - 1 - k] = (unsigned char)(bits >> (8 * k));
  for (size_t o = 0; o < tl; o += 64) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)t[o + 4 * i] << 24 | (uint32_t)t[o + 4 * i + 1] << 16 | (uint32_t)t[o + 4 * i + 2] << 8 | t[o + 4 * i + 3];
    for (int i = 16; i < 64; i++) {
      uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
      uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], dd = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
      uint32_t S1 = ror(e, 6) ^ ror(e, 11) ^ ror(e, 25), ch = (e & f) ^ (~e & g);
      uint32_t t1 = hh + S1 + ch + K[i] + w[i];
      uint32_t S0 = ror(a, 2) ^ ror(a, 13) ^ ror(a, 22), mj = (a & b) ^ (a & c) ^ (b & c);
      uint32_t t2 = S0 + mj;
      hh = g; g = f; f = e; e = dd + t1; dd = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += dd; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
  }
  free(t);
  for (int i = 0; i < 8; i++)
    for (int j = 0; j < 4; j++) out[4 * i + j] = (unsigned char)(h[i] >> (24 - 8 * j));
}
static uint32_t crc32_of(const unsigned char *d, size_t n) {
  uint32_t c = 0xffffffff;
  for (size_t i = 0; i < n; i++) {
    c ^= d[i];
    for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320 & (0u - (c & 1)));
  }
  return ~c;
}

/* hash()'s xxh32, xxh64, xxh3 and xxh128 (libxxhash, header only), seed 0, in their canonical byte order: the
 * digest's length, or 0 for another name */
#define XXH_INLINE_ALL
#include <xxhash.h>
static int xxh_digest(const char *algo, const char *p, size_t n, unsigned char *d) {
  if (!strcasecmp(algo, "xxh32")) {
    XXH32_canonicalFromHash((XXH32_canonical_t *)d, XXH32(p, n, 0));
    return 4;
  }
  if (!strcasecmp(algo, "xxh64")) {
    XXH64_canonicalFromHash((XXH64_canonical_t *)d, XXH64(p, n, 0));
    return 8;
  }
  if (!strcasecmp(algo, "xxh3")) {
    XXH64_canonicalFromHash((XXH64_canonical_t *)d, XXH3_64bits(p, n));
    return 8;
  }
  if (!strcasecmp(algo, "xxh128")) {
    XXH128_canonicalFromHash((XXH128_canonical_t *)d, XXH3_128bits(p, n));
    return 16;
  }
  return 0;
}

static void digest_result(PV *r, const unsigned char *d, int n, int raw) {
  if (raw) set_pstr(r, new_str((const char *)d, n));
  else set_pstr(r, hex_of(d, n));
}

/* version_compare's canonical form and ordering (ext/standard/versioning.c) */
static int vc_special(const char *s, size_t n) {
  static const struct { const char *name; int order; } forms[] = {
      {"dev", 0}, {"alpha", 1}, {"a", 1}, {"beta", 2}, {"b", 2}, {"RC", 3}, {"rc", 3}, {"#", 4}, {"pl", 5}, {"p", 5}};
  for (size_t i = 0; i < sizeof forms / sizeof forms[0]; i++)
    if (strncmp(s, forms[i].name, strlen(forms[i].name)) == 0 && strlen(forms[i].name) <= n) return forms[i].order;
  return -6;
}
static char *vc_canon(const char *v) {
  size_t n = strlen(v);
  char *o = xalloc(2 * n + 1), *q = o;
  if (!n) {
    *o = 0;
    return o;
  }
  const char *p = v;
  char lp = *p;
  *q++ = *p++;
#define isdig(x) ((x) >= '0' && (x) <= '9')
#define isspecialver(x) ((x) == '-' || (x) == '_' || (x) == '+')
  while (*p) {
    char lq = *(q - 1);
    if (isspecialver(*p)) {
      if (lq != '.') *q++ = '.';
    } else if ((isdig(lp) && !isdig(*p) && *p != '.') || (!isdig(lp) && lp != '.' && isdig(*p))) {
      if (lq != '.') *q++ = '.';
      *q++ = *p;
    } else if (!isalnum((unsigned char)*p)) {
      if (lq != '.') *q++ = '.';
    } else {
      *q++ = *p;
    }
    lp = *p++;
  }
  *q = 0;
  return o;
}
static int vc_cmp_part(const char *a, size_t la, const char *b, size_t lb) {
  int da = la && isdig(a[0]), db = lb && isdig(b[0]);
  if (da && db) {
    long x = strtol(a, NULL, 10), y = strtol(b, NULL, 10);
    return x < y ? -1 : x > y;
  }
  if (!da && !db) {
    int x = vc_special(a, la), y = vc_special(b, lb);
    return x < y ? -1 : x > y;
  }
  if (da) return vc_special(b, lb) >= 4 ? -1 : 1;  /* a number vs "#"/"pl"/"p": the special is greater */
  return vc_special(a, la) >= 4 ? 1 : -1;
}
static int version_compare(const char *v1, const char *v2) {
  char *a = vc_canon(v1), *b = vc_canon(v2);
  if (!*a && !*b) return 0;
  if (!*a) return -1;  /* simplification: an empty version is the smaller */
  if (!*b) return 1;
  char *pa = a, *pb = b;
  int c = 0;
  while (*pa && *pb && !c) {
    char *ea = strchr(pa, '.'), *eb = strchr(pb, '.');
    size_t la = ea ? (size_t)(ea - pa) : strlen(pa), lb = eb ? (size_t)(eb - pb) : strlen(pb);
    c = vc_cmp_part(pa, la, pb, lb);
    pa = ea ? ea + 1 : pa + la;
    pb = eb ? eb + 1 : pb + lb;
  }
  if (!c) {
    if (*pa) c = isdig(*pa) ? 1 : vc_cmp_part(pa, strcspn(pa, "."), "#", 1);
    else if (*pb) c = isdig(*pb) ? -1 : vc_cmp_part("#", 1, pb, strcspn(pb, "."));
  }
  free(a);
  free(b);
  return c;
}

static PStr *url_encode(PStr *s, int raw) {
  static const char hx[] = "0123456789ABCDEF";
  Buf b = {0};
  for (int64_t i = 0; i < s->len; i++) {
    unsigned char c = (unsigned char)s->s[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || (raw && c == '~')) buf_put(&b, (char *)&c, 1);
    else if (!raw && c == ' ') buf_puts(&b, "+");
    else {
      char t[3] = {'%', hx[c >> 4], hx[c & 15]};
      buf_put(&b, t, 3);
    }
  }
  return buf_str(&b);
}
static PStr *url_decode(PStr *s, int raw) {
  Buf b = {0};
  for (int64_t i = 0; i < s->len; i++) {
    char c = s->s[i];
    if (c == '+' && !raw) c = ' ';
    else if (c == '%' && i + 2 < s->len + 0 && isxdigit((unsigned char)s->s[i + 1]) && isxdigit((unsigned char)s->s[i + 2])) {
      c = (char)strtol((char[]){s->s[i + 1], s->s[i + 2], 0}, NULL, 16);
      i += 2;
    }
    buf_put(&b, &c, 1);
  }
  return buf_str(&b);
}

static void build_query(Buf *b, PArr *a, const char *prefix, const char *sep, int raw) {
  for (int64_t e = 0; e < a->n; e++) {
    if (a->vals[e].tag == PHP_UNDEF) continue;
    const PV *v = deref(&a->vals[e]);
    if (v->tag == PHP_NULL) continue;
    PStr *k = to_str(&a->keys[e]);
    Buf kb = {0};
    if (prefix) {
      buf_puts(&kb, prefix);
      buf_puts(&kb, "[");
      buf_put(&kb, k->s, k->len);
      buf_puts(&kb, "]");
    } else {
      buf_put(&kb, k->s, k->len);
    }
    PStr *key = buf_str(&kb);
    if (v->tag == PHP_ARRAY || v->tag == PHP_OBJECT) {
      PArr *sub = v->tag == PHP_ARRAY ? arr(v) : obj_props_array(obj(v), NULL, 0);
      build_query(b, sub, key->s, sep, raw);
      continue;
    }
    if (b->n) buf_puts(b, sep);
    PStr *ek = url_encode(key, raw);
    buf_put(b, ek->s, ek->len);
    buf_puts(b, "=");
    PStr *ev = v->tag == PHP_TRUE ? cstr("1") : v->tag == PHP_FALSE ? cstr("0") : url_encode(to_str(v), raw);
    buf_put(b, ev->s, ev->len);
  }
}

static int64_t rand_range(int64_t lo, int64_t hi) {
  uint64_t span = (uint64_t)hi - (uint64_t)lo + 1, x;
  if (getrandom(&x, sizeof x, 0) != sizeof x) x = (uint64_t)rand() << 32 ^ (uint64_t)rand();
  if (span == 0) return (int64_t)x;
  return (int64_t)((uint64_t)lo + x % span);
}

/* strnatcmp_ex, simplified: digit runs compare by value, other bytes one by one */
static int natcmp(PStr *a, PStr *b, int fold) {
  const char *p = a->s, *q = b->s, *pe = a->s + a->len, *qe = b->s + b->len;
  while (p < pe && q < qe) {
    while (p < pe && isspace((unsigned char)*p)) p++;
    while (q < qe && isspace((unsigned char)*q)) q++;
    if (p >= pe || q >= qe) break;
    if (isdigit((unsigned char)*p) && isdigit((unsigned char)*q)) {
      while (p < pe - 1 && *p == '0' && isdigit((unsigned char)p[1])) p++;
      while (q < qe - 1 && *q == '0' && isdigit((unsigned char)q[1])) q++;
      const char *ps = p, *qs = q;
      while (p < pe && isdigit((unsigned char)*p)) p++;
      while (q < qe && isdigit((unsigned char)*q)) q++;
      if (p - ps != q - qs) return p - ps < q - qs ? -1 : 1;
      int c = memcmp(ps, qs, (size_t)(p - ps));
      if (c) return c < 0 ? -1 : 1;
      continue;
    }
    int x = (unsigned char)*p, y = (unsigned char)*q;
    if (fold) {
      x = tolower(x);
      y = tolower(y);
    }
    if (x != y) return x < y ? -1 : 1;
    p++;
    q++;
  }
  if (p < pe) return 1;
  if (q < qe) return -1;
  return 0;
}

#include <openssl/evp.h>
#include <openssl/hmac.h>

/* hash()'s cryptographic algorithms beyond the runtime's own md5, sha1 and sha256, from OpenSSL (php's names). */
static const EVP_MD *php_md(const char *algo) {
  static const char *names[][2] = {{"md4", "md4"}, {"sha224", "sha224"}, {"sha384", "sha384"}, {"sha512", "sha512"},
                                   {"sha512/224", "sha512-224"}, {"sha512/256", "sha512-256"}, {"sha3-224", "sha3-224"},
                                   {"sha3-256", "sha3-256"}, {"sha3-384", "sha3-384"}, {"sha3-512", "sha3-512"},
                                   {"ripemd160", "ripemd160"}, {"whirlpool", "whirlpool"}};
  for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
    if (!strcasecmp(algo, names[i][0])) return EVP_get_digestbyname(names[i][1]);
  return NULL;
}

static int lib_builtin(int id, PV *r, PV *args, int nargs) {
  switch (id) {
    case B_ARRAY_REPLACE:
    case B_ARRAY_REPLACE_RECURSIVE: {
      const char *fn = id == B_ARRAY_REPLACE ? "array_replace" : "array_replace_recursive";
      PArr *o = arr_copy(arr_arg(&args[0], fn, 1, "array"));
      for (int i = 1; i < nargs; i++) replace_into(o, arr_arg(&args[i], fn, i + 1, "replacements"), id == B_ARRAY_REPLACE_RECURSIVE);
      set_parr(r, o);
      return 1;
    }
    case B_ARRAY_MERGE_RECURSIVE: {
      PArr *o = new_arr(8);
      for (int i = 0; i < nargs; i++) merge_into(o, arr_arg(&args[i], "array_merge_recursive", i + 1, "arrays"), 1);
      set_parr(r, o);
      return 1;
    }
    case B_ARRAY_SPLICE: {
      PArr *a = ref_array(&args[0], "array_splice");
      int64_t live = 0;
      for (int64_t e = 0; e < a->n; e++) live += a->vals[e].tag != PHP_UNDEF;
      int64_t off = get_long(deref(&args[1]));
      if (off < 0) off = live + off < 0 ? 0 : live + off;
      if (off > live) off = live;
      int64_t len = nargs > 2 && deref(&args[2])->tag != PHP_NULL ? get_long(deref(&args[2])) : live - off;
      if (len < 0) len = live - off + len < 0 ? 0 : live - off + len;
      if (off + len > live) len = live - off;
      PArr *removed = new_arr(len + 1), *out = new_arr(a->n + 4);
      int64_t i = 0;
      int inserted = 0;
      for (int64_t e = 0; e <= a->n; e++) {
        if (i == off && !inserted) {
          inserted = 1;
          if (nargs > 3) {
            const PV *rep = deref(&args[3]);
            if (rep->tag == PHP_ARRAY) {
              PArr *ra = arr(rep);
              for (int64_t k = 0; k < ra->n; k++)
                if (ra->vals[k].tag != PHP_UNDEF) phprt_assign(arr_append(out), deref(&ra->vals[k]));
            } else {
              phprt_assign(arr_append(out), rep);
            }
          }
        }
        if (e == a->n) break;
        if (a->vals[e].tag == PHP_UNDEF) continue;
        PArr *into = i >= off && i < off + len ? removed : out;
        if (a->keys[e].tag == PHP_STRING) *arr_lookup_w(into, &a->keys[e]) = a->vals[e];
        else *arr_append(into) = a->vals[e];
        i++;
      }
      PV *target = ref_target(&args[0], "array_splice");
      set_parr(target, out);
      set_parr(r, removed);
      return 1;
    }
    case B_ARRAY_PAD: {
      PArr *a = arr_arg(&args[0], "array_pad", 1, "array");
      int64_t size = get_long(deref(&args[1])), live = 0;
      for (int64_t e = 0; e < a->n; e++) live += a->vals[e].tag != PHP_UNDEF;
      int64_t want = size < 0 ? -size : size;
      if (want <= live) {
        set_parr(r, arr_copy(a));
        return 1;
      }
      PArr *o = new_arr(want);
      if (size < 0)
        for (int64_t k = 0; k < want - live; k++) phprt_assign(arr_append(o), &args[2]);
      for (int64_t e = 0; e < a->n; e++) {
        if (a->vals[e].tag == PHP_UNDEF) continue;
        if (a->keys[e].tag == PHP_STRING) phprt_assign(arr_lookup_w(o, &a->keys[e]), &a->vals[e]);
        else phprt_assign(arr_append(o), &a->vals[e]);
      }
      if (size > 0)
        for (int64_t k = 0; k < want - live; k++) phprt_assign(arr_append(o), &args[2]);
      set_parr(r, o);
      return 1;
    }
    case B_ARRAY_DIFF_KEY:
    case B_ARRAY_INTERSECT_KEY:
    case B_ARRAY_DIFF_ASSOC: {
      const char *fn = id == B_ARRAY_DIFF_KEY ? "array_diff_key" : id == B_ARRAY_INTERSECT_KEY ? "array_intersect_key" : "array_diff_assoc";
      PArr *a = arr_arg(&args[0], fn, 1, "array"), *o = new_arr(a->n + 1);
      for (int i = 1; i < nargs; i++) arr_arg(&args[i], fn, i + 1, "arrays");
      for (int64_t e = 0; e < a->n; e++) {
        if (a->vals[e].tag == PHP_UNDEF) continue;
        int keep = id != B_ARRAY_INTERSECT_KEY;
        for (int i = 1; i < nargs; i++) {
          PArr *b = arr(deref(&args[i]));
          int64_t f = arr_find(b, &a->keys[e]);
          int found = f >= 0 && b->vals[f].tag != PHP_UNDEF;
          if (found && id == B_ARRAY_DIFF_ASSOC) {
            PStr *x = to_str(deref(&a->vals[e])), *y = to_str(deref(&b->vals[f]));
            found = x->len == y->len && memcmp(x->s, y->s, (size_t)x->len) == 0;
          }
          if (id == B_ARRAY_INTERSECT_KEY) {
            if (!found) { keep = 0; break; }
            keep = 1;
          } else if (found) {
            keep = 0;
            break;
          }
        }
        if (keep) phprt_assign(arr_lookup_w(o, &a->keys[e]), &a->vals[e]);
      }
      set_parr(r, o);
      return 1;
    }
    case B_STRTR: {
      PStr *s = to_str(deref(&args[0]));
      if (nargs == 3) {
        PStr *from = to_str(deref(&args[1])), *to = to_str(deref(&args[2]));
        int64_t n = from->len < to->len ? from->len : to->len;
        PStr *o = new_str(s->s, s->len);
        unsigned char map[256];
        for (int i = 0; i < 256; i++) map[i] = (unsigned char)i;
        for (int64_t i = 0; i < n; i++) map[(unsigned char)from->s[i]] = (unsigned char)to->s[i];
        for (int64_t i = 0; i < o->len; i++) o->s[i] = (char)map[(unsigned char)o->s[i]];
        set_pstr(r, o);
        return 1;
      }
      const PV *m = deref(&args[1]);
      if (m->tag != PHP_ARRAY) fatalf("TypeError", "strtr(): Argument #2 ($from) must be of type array, string given");
      PArr *a = arr(m);
      /* the longest key matching at each position wins */
      int64_t nk = 0, maxlen = 0, minlen = INT64_MAX;
      PStr **ks = xalloc(sizeof(PStr *) * (size_t)(a->n + 1));
      PStr **vs = xalloc(sizeof(PStr *) * (size_t)(a->n + 1));
      for (int64_t e = 0; e < a->n; e++) {
        if (a->vals[e].tag == PHP_UNDEF) continue;
        PStr *k = to_str(&a->keys[e]);
        if (k->len == 0) continue;
        ks[nk] = k;
        vs[nk++] = to_str(deref(&a->vals[e]));
        if (k->len > maxlen) maxlen = k->len;
        if (k->len < minlen) minlen = k->len;
      }
      if (!nk) {
        set_pstr(r, s);
        return 1;
      }
      Buf b = {0};
      for (int64_t i = 0; i < s->len;) {
        int64_t best = -1, bl = 0;
        for (int64_t k = 0; k < nk; k++)
          if (ks[k]->len > bl && ks[k]->len <= s->len - i && memcmp(s->s + i, ks[k]->s, (size_t)ks[k]->len) == 0) {
            best = k;
            bl = ks[k]->len;
          }
        if (best >= 0) {
          buf_put(&b, vs[best]->s, vs[best]->len);
          i += bl;
        } else {
          buf_put(&b, s->s + i, 1);
          i++;
        }
      }
      free(ks);
      free(vs);
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_GET_DEBUG_TYPE: {
      const PV *v = deref(&args[0]);
      const char *t;
      switch (v->tag) {
        case PHP_NULL: t = "null"; break;
        case PHP_TRUE: case PHP_FALSE: t = "bool"; break;
        case PHP_LONG: t = "int"; break;
        case PHP_DOUBLE: t = "float"; break;
        case PHP_STRING: t = "string"; break;
        case PHP_ARRAY: t = "array"; break;
        case PHP_OBJECT: t = obj(v)->cls->name->s; break;
        default: t = "unknown"; break;
      }
      set_pstr(r, cstr(t));
      return 1;
    }
    case B_RESET:
    case B_END:
    case B_NEXT:
    case B_PREV:
    case B_CURRENT:
    case B_KEY: {
      const PV *v = deref(&args[0]);
      if (v->tag == PHP_OBJECT) {
        set_bool(r, 0);
        return 1;
      }
      if (v->tag != PHP_ARRAY) {
        static const char *names[] = {"reset", "end", "next", "prev", "current", "key"};
        fatalf("TypeError", "%s(): Argument #1 ($array) must be of type array, %s given", names[id - B_RESET], type_name(v));
      }
      PArr *a = arr(v);
      /* reset, end, next and prev move the pointer of their own array: one still shared is copied first */
      if (id != B_CURRENT && id != B_KEY && args[0].tag == PHP_REFERENCE) a = separate(&ref_of(&args[0])->val);
      if (id == B_RESET) a->ipos = first_live(a, 0);
      else if (id == B_END) {
        int64_t e = a->n - 1;
        while (e >= 0 && a->vals[e].tag == PHP_UNDEF) e--;
        a->ipos = e < 0 ? a->n : e;
      } else if (id == B_NEXT) {
        if (a->ipos < a->n) a->ipos = first_live(a, a->ipos + 1);
      } else if (id == B_PREV) {
        int64_t e = a->ipos - 1;
        while (e >= 0 && a->vals[e].tag == PHP_UNDEF) e--;
        a->ipos = e < 0 ? a->n : e;
      }
      int64_t p = first_live(a, a->ipos);
      if (id == B_KEY) {
        if (p < a->n) *r = pv_copy(&a->keys[p]);
        else set_null(r);
      } else if (p < a->n) {
        *r = pv_copy(deref(&a->vals[p]));
      } else {
        set_bool(r, 0);
      }
      return 1;
    }
    case B_BIN2HEX: {
      PStr *s = to_str(deref(&args[0]));
      set_pstr(r, hex_of((const unsigned char *)s->s, (int)s->len));
      return 1;
    }
    case B_HEX2BIN: {
      PStr *s = to_str(deref(&args[0]));
      if (s->len % 2) {
        warnf("hex2bin(): Hexadecimal input string must have an even length");
        set_bool(r, 0);
        return 1;
      }
      Buf b = {0};
      for (int64_t i = 0; i < s->len; i += 2) {
        if (!isxdigit((unsigned char)s->s[i]) || !isxdigit((unsigned char)s->s[i + 1])) {
          warnf("hex2bin(): Input string must be hexadecimal string");
          free(b.p);
          set_bool(r, 0);
          return 1;
        }
        char c = (char)strtol((char[]){s->s[i], s->s[i + 1], 0}, NULL, 16);
        buf_put(&b, &c, 1);
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_BASE64_ENCODE: {
      static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
      PStr *s = to_str(deref(&args[0]));
      Buf b = {0};
      const unsigned char *p = (const unsigned char *)s->s;
      for (int64_t i = 0; i < s->len; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < s->len ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < s->len ? p[i + 2] : 0);
        char o[4] = {t[v >> 18], t[(v >> 12) & 63], i + 1 < s->len ? t[(v >> 6) & 63] : '=', i + 2 < s->len ? t[v & 63] : '='};
        buf_put(&b, o, 4);
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_BASE64_DECODE: {
      PStr *s = to_str(deref(&args[0]));
      int strict = nargs > 1 && phprt_truthy(&args[1]);
      Buf b = {0};
      uint32_t acc = 0;
      int bits = 0, pad = 0;
      for (int64_t i = 0; i < s->len; i++) {
        char c = s->s[i];
        int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (c == '=') {
          pad++;
          continue;
        }
        if (v < 0) {
          if (strict && !isspace((unsigned char)c)) {
            free(b.p);
            set_bool(r, 0);
            return 1;
          }
          continue;
        }
        if (pad && strict) {
          free(b.p);
          set_bool(r, 0);
          return 1;
        }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
          bits -= 8;
          char o = (char)((acc >> bits) & 0xff);
          buf_put(&b, &o, 1);
        }
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_VERSION_COMPARE: {
      PStr *a = to_str(deref(&args[0])), *b = to_str(deref(&args[1]));
      int c = version_compare(a->s, b->s);
      if (nargs < 3 || deref(&args[2])->tag == PHP_NULL) {
        set_long(r, c);
        return 1;
      }
      const char *op = to_str(deref(&args[2]))->s;
      int res;
      if (!strcmp(op, "<") || !strcmp(op, "lt")) res = c < 0;
      else if (!strcmp(op, "<=") || !strcmp(op, "le")) res = c <= 0;
      else if (!strcmp(op, ">") || !strcmp(op, "gt")) res = c > 0;
      else if (!strcmp(op, ">=") || !strcmp(op, "ge")) res = c >= 0;
      else if (!strcmp(op, "==") || !strcmp(op, "eq")) res = c == 0;
      else if (!strcmp(op, "!=") || !strcmp(op, "<>") || !strcmp(op, "ne")) res = c != 0;
      else fatalf("ValueError", "version_compare(): Argument #3 ($operator) must be a valid comparison operator");
      set_bool(r, res);
      return 1;
    }
    case B_MD5:
    case B_SHA1: {
      PStr *s = to_str(deref(&args[0]));
      unsigned char d[20];
      if (id == B_MD5) md5((const unsigned char *)s->s, (size_t)s->len, d);
      else sha1((const unsigned char *)s->s, (size_t)s->len, d);
      digest_result(r, d, id == B_MD5 ? 16 : 20, nargs > 1 && phprt_truthy(&args[1]));
      return 1;
    }
    case B_CRC32: {
      PStr *s = to_str(deref(&args[0]));
      set_long(r, crc32_of((const unsigned char *)s->s, (size_t)s->len));
      return 1;
    }
    case B_HASH: {
      PStr *algo = to_str(deref(&args[0])), *s = to_str(deref(&args[1]));
      int raw = nargs > 2 && phprt_truthy(&args[2]);
      unsigned char d[32];
      const unsigned char *p = (const unsigned char *)s->s;
      if (!strcasecmp(algo->s, "md5")) { md5(p, (size_t)s->len, d); digest_result(r, d, 16, raw); }
      else if (!strcasecmp(algo->s, "sha1")) { sha1(p, (size_t)s->len, d); digest_result(r, d, 20, raw); }
      else if (!strcasecmp(algo->s, "sha256")) { sha256(p, (size_t)s->len, d); digest_result(r, d, 32, raw); }
      else if (!strcasecmp(algo->s, "crc32b")) {
        uint32_t c = crc32_of(p, (size_t)s->len);
        unsigned char be[4] = {(unsigned char)(c >> 24), (unsigned char)(c >> 16), (unsigned char)(c >> 8), (unsigned char)c};
        digest_result(r, be, 4, raw);
      } else if (php_md(algo->s)) {
        unsigned char md[EVP_MAX_MD_SIZE];
        unsigned int ml = 0;
        EVP_Digest(s->s, (size_t)s->len, md, &ml, php_md(algo->s), NULL);
        digest_result(r, md, (int)ml, raw);
      } else if (xxh_digest(algo->s, s->s, (size_t)s->len, d) > 0) {
        digest_result(r, d, xxh_digest(algo->s, s->s, (size_t)s->len, d), raw);
      } else {
        fatalf("ValueError", "hash(): Argument #1 ($algo) must be a valid hashing algorithm");
      }
      return 1;
    }
    case B_HASH_EQUALS: {
      const PV *a = deref(&args[0]), *b = deref(&args[1]);
      if (a->tag != PHP_STRING) fatalf("TypeError", "hash_equals(): Argument #1 ($known_string) must be of type string, %s given", type_name(a));
      if (b->tag != PHP_STRING) fatalf("TypeError", "hash_equals(): Argument #2 ($user_string) must be of type string, %s given", type_name(b));
      PStr *x = str(a), *y = str(b);
      int eq = x->len == y->len;
      unsigned char acc = 0;
      for (int64_t i = 0; eq && i < x->len; i++) acc |= (unsigned char)(x->s[i] ^ y->s[i]);
      set_bool(r, eq && !acc);
      return 1;
    }
    case B_CLASS_ALIAS: {
      PStr *orig = to_str(deref(&args[0])), *alias = to_str(deref(&args[1]));
      int autoload = nargs < 3 || phprt_truthy(&args[2]);
      const char *on = orig->s[0] == '\\' ? orig->s + 1 : orig->s, *an = alias->s[0] == '\\' ? alias->s + 1 : alias->s;
      PClass *c = autoload ? load_class(on, (int64_t)strlen(on)) : find_class(on, (int64_t)strlen(on));
      if (!c) {
        warnf("Class \"%s\" not found", on);
        set_bool(r, 0);
        return 1;
      }
      if (find_class(an, (int64_t)strlen(an))) {
        warnf("Cannot declare class %s, because the name is already in use", an);
        set_bool(r, 0);
        return 1;
      }
      phprt_class_alias(c, an);
      set_bool(r, 1);
      return 1;
    }
    case B_IS_RESOURCE: {
      const PV *v = deref(&args[0]);
      set_bool(r, v->tag == PHP_RESOURCE && !res_of(v)->closed);
      return 1;
    }
    case B_SYS_GET_TEMP_DIR: {
      const char *t = getenv("TMPDIR");
      if (!t || !*t) t = "/tmp";
      size_t n = strlen(t);
      while (n > 1 && t[n - 1] == '/') n--;
      set_pstr(r, new_str(t, (int64_t)n));
      return 1;
    }
    case B_STRIPOS:
    case B_STRRIPOS: {
      PStr *h = to_str(deref(&args[0])), *n = to_str(deref(&args[1]));
      int64_t off = nargs > 2 ? get_long(deref(&args[2])) : 0;
      const char *fn = id == B_STRIPOS ? "stripos" : "strripos";
      if (off < -h->len || off > h->len) fatalf("ValueError", "%s(): Argument #3 ($offset) must be contained in argument #1 ($haystack)", fn);
      int64_t found = -1;
      if (id == B_STRIPOS) {
        int64_t start = off < 0 ? h->len + off : off;
        for (int64_t i = start; i + n->len <= h->len; i++)
          if (strncasecmp(h->s + i, n->s, (size_t)n->len) == 0) { found = i; break; }
      } else {
        int64_t lo = off >= 0 ? off : 0, hi = off >= 0 ? h->len - n->len : h->len + off;
        if (off < 0 && hi > h->len - n->len) hi = h->len - n->len;
        for (int64_t i = hi; i >= lo; i--)
          if (strncasecmp(h->s + i, n->s, (size_t)n->len) == 0) { found = i; break; }
      }
      if (found < 0) set_bool(r, 0);
      else set_long(r, found);
      return 1;
    }
    case B_STRSTR:
    case B_STRISTR: {
      PStr *h = to_str(deref(&args[0])), *n = to_str(deref(&args[1]));
      int before = nargs > 2 && phprt_truthy(&args[2]);
      int64_t found = -1;
      for (int64_t i = 0; i + n->len <= h->len; i++)
        if ((id == B_STRSTR ? memcmp(h->s + i, n->s, (size_t)n->len) : strncasecmp(h->s + i, n->s, (size_t)n->len)) == 0) {
          found = i;
          break;
        }
      if (found < 0) set_bool(r, 0);
      else if (before) set_pstr(r, new_str(h->s, found));
      else set_pstr(r, new_str(h->s + found, h->len - found));
      return 1;
    }
    case B_STRRCHR: {
      PStr *h = to_str(deref(&args[0])), *n = to_str(deref(&args[1]));
      char c = n->len ? n->s[0] : 0;
      int64_t i = h->len - 1;
      while (i >= 0 && h->s[i] != c) i--;
      if (i < 0) set_bool(r, 0);
      else if (nargs > 2 && phprt_truthy(&args[2])) set_pstr(r, new_str(h->s, i));
      else set_pstr(r, new_str(h->s + i, h->len - i));
      return 1;
    }
    case B_STRSPN:
    case B_STRCSPN: {
      PStr *s = to_str(deref(&args[0])), *m = to_str(deref(&args[1]));
      int64_t off = nargs > 2 ? get_long(deref(&args[2])) : 0, len;
      if (off < 0) off = s->len + off < 0 ? 0 : s->len + off;
      if (off > s->len) off = s->len;
      len = nargs > 3 && deref(&args[3])->tag != PHP_NULL ? get_long(deref(&args[3])) : s->len - off;
      if (len < 0) len = s->len - off + len < 0 ? 0 : s->len - off + len;
      if (off + len > s->len) len = s->len - off;
      int64_t k = 0;
      for (; k < len; k++) {
        int in = memchr(m->s, s->s[off + k], (size_t)m->len) != NULL;
        if (id == B_STRSPN ? !in : in) break;
      }
      set_long(r, k);
      return 1;
    }
    case B_STRPBRK: {
      PStr *s = to_str(deref(&args[0])), *m = to_str(deref(&args[1]));
      for (int64_t i = 0; i < s->len; i++)
        if (memchr(m->s, s->s[i], (size_t)m->len)) {
          set_pstr(r, new_str(s->s + i, s->len - i));
          return 1;
        }
      set_bool(r, 0);
      return 1;
    }
    case B_SUBSTR_REPLACE: {
      const PV *sv = deref(&args[0]);
      if (sv->tag == PHP_ARRAY) {
        /* each string of the array; an array replace, offset or length gives the Nth to the Nth string (its
           replacement "", offset 0, length the whole string past the end of it) */
        PArr *in = arr(sv), *out = new_arr(in->n);
        int64_t nth = 0;
        for (int64_t e = 0; e < in->n; e++) {
          if (in->vals[e].tag == PHP_UNDEF) continue;
          PV a[4], er = {0};
          int na = nargs > 3 ? 4 : 3;
          a[0] = *deref(&in->vals[e]);
          for (int i = 1; i < na; i++) {
            const PV *x = deref(&args[i]);
            if (x->tag != PHP_ARRAY) {
              a[i] = *x;
              continue;
            }
            int64_t seen = 0, f = -1;
            for (int64_t j = 0; j < arr(x)->n && f < 0; j++)
              if (arr(x)->vals[j].tag != PHP_UNDEF && seen++ == nth) f = j;
            if (f >= 0) a[i] = *deref(&arr(x)->vals[f]);
            else if (i == 1) set_pstr(&a[i], cstr(""));
            else if (i == 2) set_long(&a[i], 0);
            else set_null(&a[i]);
          }
          set_null(&er);
          lib_builtin(B_SUBSTR_REPLACE, &er, a, na);
          *arr_lookup_w(out, &in->keys[e]) = er;
          nth++;
        }
        set_parr(r, out);
        return 1;
      }
      PStr *s = to_str(sv), *rep = to_str(deref(&args[1]));
      int64_t off = get_long(deref(&args[2]));
      if (off < 0) off = s->len + off < 0 ? 0 : s->len + off;
      if (off > s->len) off = s->len;
      int64_t len = nargs > 3 && deref(&args[3])->tag != PHP_NULL ? get_long(deref(&args[3])) : s->len;
      if (len < 0) len = s->len - off + len < 0 ? 0 : s->len - off + len;
      if (off + len > s->len) len = s->len - off;
      Buf b = {0};
      buf_put(&b, s->s, off);
      buf_put(&b, rep->s, rep->len);
      buf_put(&b, s->s + off + len, s->len - off - len);
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_HEXDEC:
    case B_OCTDEC:
    case B_BINDEC: {
      PStr *s = to_str(deref(&args[0]));
      int base = id == B_HEXDEC ? 16 : id == B_OCTDEC ? 8 : 2;
      double d = 0;
      uint64_t v = 0;
      int over = 0;
      for (int64_t i = 0; i < s->len; i++) {
        int c = tolower((unsigned char)s->s[i]);
        int x = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 99;
        if (x >= base) continue;
        if (!over && v > ((uint64_t)INT64_MAX - (uint64_t)x) / (uint64_t)base) {
          over = 1;
          d = (double)v;
        }
        if (over) d = d * base + x;
        else v = v * (uint64_t)base + (uint64_t)x;
      }
      if (over) set_double(r, d);
      else set_long(r, (int64_t)v);
      return 1;
    }
    case B_DECBIN:
    case B_DECOCT: {
      uint64_t v = (uint64_t)get_long(deref(&args[0]));
      char t[70];
      int i = 69;
      t[i] = 0;
      int sh = id == B_DECBIN ? 1 : 3;
      do {
        t[--i] = (char)('0' + (v & ((1u << sh) - 1)));
        v >>= sh;
      } while (v);
      set_pstr(r, cstr(t + i));
      return 1;
    }
    case B_RANDOM_INT: {
      int64_t lo = get_long(deref(&args[0])), hi = get_long(deref(&args[1]));
      if (lo > hi) fatalf("ValueError", "random_int(): Argument #1 ($min) must be less than or equal to argument #2 ($max)");
      set_long(r, rand_range(lo, hi));
      return 1;
    }
    case B_MT_RAND:
    case B_RAND: {
      int64_t lo = nargs > 0 ? get_long(deref(&args[0])) : 0, hi = nargs > 1 ? get_long(deref(&args[1])) : 2147483647;
      if (lo > hi && id == B_MT_RAND) fatalf("ValueError", "mt_rand(): Argument #2 ($max) must be greater than or equal to argument #1 ($min)");
      set_long(r, lo > hi ? rand_range(hi, lo) : rand_range(lo, hi));
      return 1;
    }
    case B_UNIQID: {
      struct timeval tv;
      gettimeofday(&tv, NULL);
      char t[64];
      PStr *pre = nargs > 0 ? to_str(deref(&args[0])) : cstr("");
      if (nargs > 1 && phprt_truthy(&args[1]))
        snprintf(t, sizeof t, "%08lx%05lx%.8F", (long)tv.tv_sec, (long)tv.tv_usec, (double)rand_range(0, 999999999) / 1e8);
      else
        snprintf(t, sizeof t, "%08lx%05lx", (long)tv.tv_sec, (long)tv.tv_usec);
      Buf b = {0};
      buf_put(&b, pre->s, pre->len);
      buf_puts(&b, t);
      set_pstr(r, buf_str(&b));
      usleep(1);
      return 1;
    }
    case B_USLEEP: usleep((useconds_t)get_long(deref(&args[0]))); set_null(r); return 1;
    case B_PUTENV: {
      PStr *s = to_str(deref(&args[0]));
      char *e = strchr(s->s, '=');
      if (!e) unsetenv(s->s);
      else {
        char *k = xalloc((size_t)(e - s->s) + 1);
        memcpy(k, s->s, (size_t)(e - s->s));
        k[e - s->s] = 0;
        setenv(k, e + 1, 1);
      }
      set_bool(r, 1);
      return 1;
    }
    case B_HTMLSPECIALCHARS: {
      PStr *s = to_str(deref(&args[0]));
      int64_t flags = nargs > 1 ? get_long(deref(&args[1])) : 3 | 8 | 48; /* ENT_QUOTES | ENT_SUBSTITUTE | ENT_HTML401 */
      int dbl = nargs > 3 ? phprt_truthy(&args[3]) : 1;
      Buf b = {0};
      for (int64_t i = 0; i < s->len; i++) {
        char c = s->s[i];
        if (c == '&') {
          if (!dbl) {
            int64_t j = i + 1;
            while (j < s->len && j - i < 12 && (isalnum((unsigned char)s->s[j]) || s->s[j] == '#')) j++;
            if (j < s->len && s->s[j] == ';' && j > i + 1) {
              buf_put(&b, s->s + i, j - i + 1);
              i = j;
              continue;
            }
          }
          buf_puts(&b, "&amp;");
        } else if (c == '<') buf_puts(&b, "&lt;");
        else if (c == '>') buf_puts(&b, "&gt;");
        else if (c == '"' && (flags & 2)) buf_puts(&b, "&quot;");
        else if (c == '\'' && (flags & 3) == 3) buf_puts(&b, (flags & (16 | 32)) ? "&#039;" : "&#039;");
        else buf_put(&b, &c, 1);
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_PATHINFO: {
      PStr *p = to_str(deref(&args[0]));
      int64_t opt = nargs > 1 ? get_long(deref(&args[1])) : 15;
      PArr *a = new_arr(4);
      PStr *dir = dirname_of(p->s, p->len);
      int has_dir = memchr(p->s, '/', (size_t)p->len) != NULL;
      if ((opt & 1) && has_dir) set_pstr(arr_set_cstr(a, "dirname"), dir);
      else if ((opt & 1) && p->len) set_pstr(arr_set_cstr(a, "dirname"), cstr("."));
      PV base = {0};
      basename_of(&base, p, NULL);
      if (opt & 2) *arr_set_cstr(a, "basename") = base;
      const char *bs = str(&base)->s, *dot = strrchr(bs, '.');
      if ((opt & 4) && dot) set_pstr(arr_set_cstr(a, "extension"), cstr(dot + 1));
      if (opt & 8) set_pstr(arr_set_cstr(a, "filename"), dot ? new_str(bs, dot - bs) : str(&base));
      if (opt == 15) set_parr(r, a);
      else if (a->n) *r = pv_copy(&a->vals[0]);
      else set_pstr(r, cstr(""));
      return 1;
    }
    case B_IS_COUNTABLE: {
      const PV *v = deref(&args[0]);
      set_bool(r, v->tag == PHP_ARRAY || (v->tag == PHP_OBJECT && instance_of_class(obj(v)->cls, find_class("Countable", 9))));
      return 1;
    }
    case B_GET_CLASS_METHODS: {
      PClass *c = class_arg(&args[0], 1);
      PArr *a = new_arr(8);
      if (c)
        for (int64_t e = 0; e < c->methods->n; e++) {
          PMethod *m = ptr_of(&c->methods->vals[e]);
          if ((m->flags & PHPM_PUBLIC) || (phprt_scope && instance_of_class(phprt_scope, m->decl)))
            set_pstr(arr_append(a), m->name);
        }
      set_parr(r, a);
      return 1;
    }
    case B_CLASS_IMPLEMENTS:
    case B_CLASS_PARENTS: {
      PClass *c = class_arg(&args[0], nargs < 2 || phprt_truthy(&args[1]));
      if (!c) {
        set_bool(r, 0);
        return 1;
      }
      PArr *a = new_arr(8);
      if (id == B_CLASS_PARENTS) {
        for (PClass *p = c->parent; p; p = p->parent) set_pstr(arr_set_cstr(a, p->name->s), p->name);
      } else {
        PArr *all = phprt_all_classes();
        for (int64_t e = 0; e < all->n; e++) {
          PClass *i = ptr_of(&all->vals[e]);
          if ((i->flags & PHPCLASS_INTERFACE) && i != c && instance_of_class(c, i)) set_pstr(arr_set_cstr(a, i->name->s), i->name);
        }
      }
      set_parr(r, a);
      return 1;
    }
    case B_TRAIT_EXISTS:
    case B_ENUM_EXISTS: {
      PStr *n = to_str(deref(&args[0]));
      const char *nm = n->s[0] == '\\' ? n->s + 1 : n->s;
      int autoload = nargs < 2 || phprt_truthy(&args[1]);
      PClass *c = autoload ? load_class(nm, (int64_t)strlen(nm)) : find_class(nm, (int64_t)strlen(nm));
      set_bool(r, c && (c->flags & (id == B_TRAIT_EXISTS ? PHPCLASS_TRAIT : PHPCLASS_ENUM)));
      return 1;
    }
    case B_IS_NAN: set_bool(r, isnan(get_double(deref(&args[0])))); return 1;
    case B_IS_FINITE: set_bool(r, isfinite(get_double(deref(&args[0])))); return 1;
    case B_IS_INFINITE: set_bool(r, isinf(get_double(deref(&args[0])))); return 1;
    case B_MEMORY_GET_PEAK_USAGE: set_long(r, 2097152); return 1;
    case B_GETMYPID: set_long(r, getpid()); return 1;
    case B_GETHOSTNAME: {
      char h[256];
      if (gethostname(h, sizeof h) == 0) set_pstr(r, cstr(h));
      else set_bool(r, 0);
      return 1;
    }
    case B_DATE_DEFAULT_TIMEZONE_GET: {
      int64_t e = ini ? arr_find_cstr(ini, "date.timezone") : -1;
      if (e >= 0 && to_str(&ini->vals[e])->len) phprt_copy(r, &ini->vals[e]);
      else set_pstr(r, cstr("UTC"));
      return 1;
    }
    case B_DATE_DEFAULT_TIMEZONE_SET: {
      if (!ini) ini = new_arr(8);
      *arr_set_cstr(ini, "date.timezone") = pv_copy(deref(&args[0]));
      set_bool(r, 1);
      return 1;
    }
    case B_MB_INTERNAL_ENCODING:
      if (nargs == 0 || deref(&args[0])->tag == PHP_NULL) set_pstr(r, cstr("UTF-8"));
      else set_bool(r, 1);
      return 1;
    case B_CTYPE_DIGIT: case B_CTYPE_ALPHA: case B_CTYPE_ALNUM: case B_CTYPE_UPPER:
    case B_CTYPE_LOWER: case B_CTYPE_SPACE: case B_CTYPE_XDIGIT: case B_CTYPE_PUNCT: {
      const PV *v = deref(&args[0]);
      PStr *s;
      if (v->tag == PHP_LONG && v->v >= -128 && v->v <= 255) {
        char c = (char)(v->v < 0 ? v->v + 256 : v->v);
        s = new_str(&c, 1);
      } else if (v->tag == PHP_STRING) {
        s = str(v);
      } else {
        set_bool(r, 0);
        return 1;
      }
      int ok = s->len > 0;
      for (int64_t i = 0; ok && i < s->len; i++) {
        int c = (unsigned char)s->s[i];
        switch (id) {
          case B_CTYPE_DIGIT: ok = c >= '0' && c <= '9'; break;
          case B_CTYPE_ALPHA: ok = (c | 32) >= 'a' && (c | 32) <= 'z'; break;
          case B_CTYPE_ALNUM: ok = (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z'); break;
          case B_CTYPE_UPPER: ok = c >= 'A' && c <= 'Z'; break;
          case B_CTYPE_LOWER: ok = c >= 'a' && c <= 'z'; break;
          case B_CTYPE_SPACE: ok = c == ' ' || (c >= 9 && c <= 13); break;
          case B_CTYPE_XDIGIT: ok = isxdigit(c); break;
          default: ok = c > 32 && c < 127 && !isalnum(c); break;
        }
      }
      set_bool(r, ok);
      return 1;
    }
    case B_ARRAY_RAND: {
      PArr *a = arr_arg(&args[0], "array_rand", 1, "array");
      int64_t live = 0;
      for (int64_t e = 0; e < a->n; e++) live += a->vals[e].tag != PHP_UNDEF;
      int64_t num = nargs > 1 ? get_long(deref(&args[1])) : 1;
      if (live == 0) fatalf("ValueError", "array_rand(): Argument #1 ($array) cannot be empty");
      if (num < 1 || num > live) fatalf("ValueError", "array_rand(): Argument #2 ($num) must be between 1 and the number of elements in argument #1 ($array)");
      if (num == 1) {
        int64_t k = rand_range(0, live - 1);
        for (int64_t e = 0; e < a->n; e++)
          if (a->vals[e].tag != PHP_UNDEF && k-- == 0) {
            *r = pv_copy(&a->keys[e]);
            break;
          }
        return 1;
      }
      PArr *o = new_arr(num);
      int64_t left = live, need = num;
      for (int64_t e = 0; e < a->n && need; e++) {
        if (a->vals[e].tag == PHP_UNDEF) continue;
        if (rand_range(0, left - 1) < need) {
          *arr_append(o) = pv_copy(&a->keys[e]);
          need--;
        }
        left--;
      }
      set_parr(r, o);
      return 1;
    }
    case B_SHUFFLE: {
      PArr *a = ref_array(&args[0], "shuffle");
      PArr *o = new_arr(a->n + 1);
      for (int64_t e = 0; e < a->n; e++)
        if (a->vals[e].tag != PHP_UNDEF) *arr_append(o) = a->vals[e];
      for (int64_t i = o->n - 1; i > 0; i--) {
        int64_t j = rand_range(0, i);
        PV t = o->vals[i];
        o->vals[i] = o->vals[j];
        o->vals[j] = t;
      }
      set_parr(ref_target(&args[0], "shuffle"), o);
      set_bool(r, 1);
      return 1;
    }
    case B_URLENCODE: set_pstr(r, url_encode(to_str(deref(&args[0])), 0)); return 1;
    case B_RAWURLENCODE: set_pstr(r, url_encode(to_str(deref(&args[0])), 1)); return 1;
    case B_URLDECODE: set_pstr(r, url_decode(to_str(deref(&args[0])), 0)); return 1;
    case B_RAWURLDECODE: set_pstr(r, url_decode(to_str(deref(&args[0])), 1)); return 1;
    case B_HTTP_BUILD_QUERY: {
      const PV *d = deref(&args[0]);
      PArr *a = d->tag == PHP_ARRAY ? arr(d) : d->tag == PHP_OBJECT ? obj_props_array(obj(d), NULL, 0) : new_arr(1);
      const char *sep = nargs > 2 && deref(&args[2])->tag != PHP_NULL ? to_str(deref(&args[2]))->s : "&";
      int raw = nargs > 3 && get_long(deref(&args[3])) == 2; /* PHP_QUERY_RFC3986 */
      PStr *prefix = nargs > 1 && deref(&args[1])->tag != PHP_NULL ? to_str(deref(&args[1])) : NULL;
      Buf b = {0};
      if (prefix && prefix->len) {
        /* numeric top-level keys get the prefix */
        PArr *c = new_arr(a->n + 1);
        for (int64_t e = 0; e < a->n; e++) {
          if (a->vals[e].tag == PHP_UNDEF) continue;
          if (a->keys[e].tag == PHP_LONG) {
            Buf kb = {0};
            buf_put(&kb, prefix->s, prefix->len);
            PStr *ks = to_str(&a->keys[e]);
            buf_put(&kb, ks->s, ks->len);
            PV k = {0};
            set_pstr(&k, buf_str(&kb));
            *arr_lookup_w(c, &k) = a->vals[e];
          } else {
            *arr_lookup_w(c, &a->keys[e]) = a->vals[e];
          }
        }
        a = c;
      }
      build_query(&b, a, NULL, sep, raw);
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_VSPRINTF: {
      PArr *a = arr_arg(&args[1], "vsprintf", 2, "values");
      PV *cargs = xalloc(sizeof(PV) * (size_t)(a->n + 2));
      int n = 0;
      cargs[n++] = *deref(&args[0]);
      for (int64_t e = 0; e < a->n; e++)
        if (a->vals[e].tag != PHP_UNDEF) cargs[n++] = *deref(&a->vals[e]);
      PV fn = {0};
      set_pstr(&fn, cstr("sprintf"));
      PCall c;
      phprt_resolve_callable(&c, &fn);
      phprt_call(&c, r, cargs, n);
      return 1;
    }
    case B_STRNATCMP:
    case B_STRNATCASECMP:
      set_long(r, natcmp(to_str(deref(&args[0])), to_str(deref(&args[1])), id == B_STRNATCASECMP));
      return 1;
    case B_SUBSTR_COMPARE: {
      PStr *a = to_str(deref(&args[0])), *b = to_str(deref(&args[1]));
      int64_t off = get_long(deref(&args[2]));
      if (off < 0) off = a->len + off < 0 ? 0 : a->len + off;
      if (off > a->len) fatalf("ValueError", "substr_compare(): Argument #3 ($offset) must be contained in argument #1 ($main_str)");
      int has_len = nargs > 3 && deref(&args[3])->tag != PHP_NULL;
      int64_t len = has_len ? get_long(deref(&args[3])) : (a->len - off > b->len ? a->len - off : b->len);
      if (has_len && len < 0) fatalf("ValueError", "substr_compare(): Argument #4 ($length) must be greater than or equal to 0");
      int fold = nargs > 4 && phprt_truthy(&args[4]);
      int64_t la = a->len - off < len ? a->len - off : len, lb = b->len < len ? b->len : len;
      int64_t m = la < lb ? la : lb;
      int c = fold ? strncasecmp(a->s + off, b->s, (size_t)m) : memcmp(a->s + off, b->s, (size_t)m);
      if (!c) c = la < lb ? -1 : la > lb;
      set_long(r, c < 0 ? -1 : c > 0);
      return 1;
    }
    case B_KEY_EXISTS: {
      PV fn = {0};
      set_pstr(&fn, cstr("array_key_exists"));
      PCall c;
      phprt_resolve_callable(&c, &fn);
      phprt_call(&c, r, args, 2);
      return 1;
    }
    case B_IS_LONG: case B_IS_INTEGER: set_bool(r, deref(&args[0])->tag == PHP_LONG); return 1;
    case B_IS_DOUBLE: set_bool(r, deref(&args[0])->tag == PHP_DOUBLE); return 1;
    case B_SETTYPE: {
      PV *t = ref_target(&args[0], "settype");
      PStr *ty = to_str(deref(&args[1]));
      PV v = *t;
      if (!strcmp(ty->s, "int") || !strcmp(ty->s, "integer")) set_long(t, get_long(&v));
      else if (!strcmp(ty->s, "float") || !strcmp(ty->s, "double")) set_double(t, get_double(&v));
      else if (!strcmp(ty->s, "string")) set_pstr(t, to_str(&v));
      else if (!strcmp(ty->s, "bool") || !strcmp(ty->s, "boolean")) set_bool(t, phprt_truthy(&v));
      else if (!strcmp(ty->s, "null")) set_null(t);
      else if (!strcmp(ty->s, "array")) {
        if (v.tag != PHP_ARRAY) {
          PArr *a = new_arr(1);
          if (v.tag != PHP_NULL) *arr_append(a) = v;
          set_parr(t, a);
        }
      } else fatalf("ValueError", "settype(): Argument #2 ($type) must be a valid type");
      set_bool(r, 1);
      return 1;
    }
    case B_DEBUG_BACKTRACE: set_parr(r, new_arr(1)); return 1;
    case B_GC_COLLECT_CYCLES: set_long(r, 0); return 1;
    case B_REGISTER_SHUTDOWN_FUNCTION: {
      PCall c;
      phprt_resolve_callable(&c, &args[0]); /* a TypeError now when it is not callable */
      phprt_register_shutdown(&args[0], args + 1, nargs - 1);
      set_null(r);
      return 1;
    }
    case B_STR_WORD_COUNT: {
      PStr *s = to_str(deref(&args[0]));
      int64_t fmt = nargs > 1 ? get_long(deref(&args[1])) : 0;
      PArr *a = new_arr(8);
      int64_t count = 0;
      for (int64_t i = 0; i < s->len;) {
        while (i < s->len && !(isalpha((unsigned char)s->s[i]) || s->s[i] == '\'' || s->s[i] == '-')) i++;
        int64_t st = i;
        while (i < s->len && (isalpha((unsigned char)s->s[i]) || s->s[i] == '\'' || s->s[i] == '-')) i++;
        if (i > st) {
          count++;
          PV w = {0};
          set_pstr(&w, new_str(s->s + st, i - st));
          if (fmt == 2) {
            PV k = {0};
            set_long(&k, st);
            *arr_lookup_w(a, &k) = w;
          } else {
            *arr_append(a) = w;
          }
        }
      }
      if (fmt == 0) set_long(r, count);
      else set_parr(r, a);
      return 1;
    }
    case B_NL2BR: {
      PStr *s = to_str(deref(&args[0]));
      int xhtml = nargs < 2 || phprt_truthy(&args[1]);
      Buf b = {0};
      for (int64_t i = 0; i < s->len; i++) {
        char c = s->s[i];
        if (c == '\r' || c == '\n') {
          buf_puts(&b, xhtml ? "<br />" : "<br>");
          buf_put(&b, &c, 1);
          if (i + 1 < s->len && ((c == '\r' && s->s[i + 1] == '\n') || (c == '\n' && s->s[i + 1] == '\r'))) {
            buf_put(&b, &s->s[i + 1], 1);
            i++;
          }
        } else {
          buf_put(&b, &c, 1);
        }
      }
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_WORDWRAP: {
      PStr *s = to_str(deref(&args[0]));
      int64_t width = nargs > 1 ? get_long(deref(&args[1])) : 75;
      PStr *brk = nargs > 2 ? to_str(deref(&args[2])) : cstr("\n");
      int cut = nargs > 3 && phprt_truthy(&args[3]);
      /* php's algorithm (the general case) */
      Buf b = {0};
      int64_t laststart = 0, lastspace = 0, current;
      for (current = 0; current < s->len; current++) {
        if (s->s[current] == brk->s[0] && current + brk->len < s->len && !strncmp(s->s + current, brk->s, (size_t)brk->len)) {
          buf_put(&b, s->s + laststart, current - laststart + brk->len);
          current += brk->len - 1;
          laststart = lastspace = current + 1;
        } else if (s->s[current] == ' ') {
          if (current - laststart >= width) {
            buf_put(&b, s->s + laststart, current - laststart);
            buf_put(&b, brk->s, brk->len);
            laststart = current + 1;
          }
          lastspace = current;
        } else if (current - laststart >= width && cut && laststart >= lastspace) {
          buf_put(&b, s->s + laststart, current - laststart);
          buf_put(&b, brk->s, brk->len);
          laststart = lastspace = current;
        } else if (current - laststart >= width && laststart < lastspace) {
          buf_put(&b, s->s + laststart, lastspace - laststart);
          buf_put(&b, brk->s, brk->len);
          laststart = lastspace = lastspace + 1;
        }
      }
      if (laststart != current) buf_put(&b, s->s + laststart, current - laststart);
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_PARSE_URL: {
      PStr *u = to_str(deref(&args[0]));
      int64_t comp = nargs > 1 ? get_long(deref(&args[1])) : -1;
      PArr *a = new_arr(8);
      const char *p = u->s, *end = u->s + u->len, *q;
      /* scheme */
      for (q = p; q < end && (isalnum((unsigned char)*q) || *q == '+' || *q == '-' || *q == '.'); q++);
      if (q < end && *q == ':' && q > p && !(q + 1 < end && isdigit((unsigned char)q[1]) && !(q + 2 < end && q[1] == '/' ))) {
        set_pstr(arr_set_cstr(a, "scheme"), new_str(p, q - p));
        p = q + 1;
      }
      if (end - p >= 2 && p[0] == '/' && p[1] == '/') {
        p += 2;
        const char *ae = p;
        while (ae < end && *ae != '/' && *ae != '?' && *ae != '#') ae++;
        const char *at = NULL;
        for (const char *x = p; x < ae; x++) if (*x == '@') at = x;
        if (at) {
          const char *colon = memchr(p, ':', (size_t)(at - p));
          if (colon) {
            set_pstr(arr_set_cstr(a, "user"), new_str(p, colon - p));
            set_pstr(arr_set_cstr(a, "pass"), new_str(colon + 1, at - colon - 1));
          } else {
            set_pstr(arr_set_cstr(a, "user"), new_str(p, at - p));
          }
          p = at + 1;
        }
        const char *hs = p, *he = ae, *port = NULL;
        if (hs < he && *hs == '[') {
          const char *rb = memchr(hs, ']', (size_t)(he - hs));
          if (rb && rb + 1 < he && rb[1] == ':') port = rb + 2;
          if (rb) he = port ? rb + 1 : he;
        } else {
          for (const char *x = he - 1; x >= hs; x--)
            if (*x == ':') { port = x + 1; he = x; break; }
        }
        if (he > hs) set_pstr(arr_set_cstr(a, "host"), new_str(hs, he - hs));
        if (port && port < ae) set_long(arr_set_cstr(a, "port"), strtol(port, NULL, 10));
        p = ae;
      }
      const char *qs = memchr(p, '?', (size_t)(end - p)), *hs2 = memchr(p, '#', (size_t)(end - p));
      if (qs && hs2 && hs2 < qs) qs = NULL;
      const char *pe = qs ? qs : hs2 ? hs2 : end;
      if (pe > p) set_pstr(arr_set_cstr(a, "path"), new_str(p, pe - p));
      if (qs) set_pstr(arr_set_cstr(a, "query"), new_str(qs + 1, (hs2 ? hs2 : end) - qs - 1));
      if (hs2) set_pstr(arr_set_cstr(a, "fragment"), new_str(hs2 + 1, end - hs2 - 1));
      /* php's order: scheme host port user pass path query fragment */
      static const char *order[] = {"scheme", "host", "port", "user", "pass", "path", "query", "fragment"};
      PArr *o = new_arr(8);
      for (int i = 0; i < 8; i++) {
        int64_t e = arr_find_cstr(a, order[i]);
        if (e >= 0) *arr_set_cstr(o, order[i]) = a->vals[e];
      }
      if (comp == -1) {
        set_parr(r, o);
      } else {
        static const int64_t codes[] = {0, 1, 2, 3, 4, 5, 6, 7};
        (void)codes;
        if (comp < 0 || comp > 7) fatalf("ValueError", "parse_url(): Argument #2 ($component) must be a valid URL component identifier, %lld given", (long long)comp);
        int64_t e = arr_find_cstr(o, order[comp]);
        if (e >= 0) *r = pv_copy(&o->vals[e]);
        else set_null(r);
      }
      return 1;
    }
    case B_STR_IREPLACE: {
      /* str_replace with case-insensitive search, for string subjects and string or array search/replace */
      const PV *sv = deref(&args[2]);
      if (sv->tag == PHP_ARRAY) {
        /* each value of the array, as a string; the count is the sum */
        PArr *in = arr(sv), *out = new_arr(in->n);
        int64_t total = 0;
        for (int64_t e = 0; e < in->n; e++) {
          if (in->vals[e].tag == PHP_UNDEF) continue;
          const PV *x = deref(&in->vals[e]);
          PV er = {0}, a[4], c = {0};
          PV xs = {0};
          if (x->tag == PHP_ARRAY) {
            to_str(x); /* "Array", with php's warning */
            set_pstr(&xs, cstr("Array"));
            x = &xs;
          }
          a[0] = args[0];
          a[1] = args[1];
          a[2] = *x;
          set_null(&c);
          a[3] = c;
          set_null(&er);
          lib_builtin(B_STR_IREPLACE, &er, a, 4);
          total += get_long(&a[3]);
          *arr_lookup_w(out, &in->keys[e]) = er;
        }
        if (nargs > 3) {
          PV c = {0};
          set_long(&c, total);
          phprt_assign(W(&args[3]), &c);
        }
        set_parr(r, out);
        return 1;
      }
      PStr *subject = to_str(sv);
      const PV *se = deref(&args[0]), *re = deref(&args[1]);
      int64_t count = 0;
      int ns = se->tag == PHP_ARRAY ? (int)arr(se)->n : 1;
      for (int k = 0; k < ns; k++) {
        PStr *needle, *rep;
        if (se->tag == PHP_ARRAY) {
          if (arr(se)->vals[k].tag == PHP_UNDEF) continue;
          needle = to_str(deref(&arr(se)->vals[k]));
          if (re->tag == PHP_ARRAY) rep = k < arr(re)->n && arr(re)->vals[k].tag != PHP_UNDEF ? to_str(deref(&arr(re)->vals[k])) : cstr("");
          else rep = to_str(re);
        } else {
          needle = to_str(se);
          rep = to_str(re);
        }
        if (!needle->len) continue;
        Buf b = {0};
        for (int64_t i = 0; i < subject->len;) {
          if (i + needle->len <= subject->len && strncasecmp(subject->s + i, needle->s, (size_t)needle->len) == 0) {
            buf_put(&b, rep->s, rep->len);
            i += needle->len;
            count++;
          } else {
            buf_put(&b, subject->s + i, 1);
            i++;
          }
        }
        subject = buf_str(&b);
      }
      if (nargs > 3) {
        PV c = {0};
        set_long(&c, count);
        phprt_assign(W(&args[3]), &c);
      }
      set_pstr(r, subject);
      return 1;
    }
    default: return 0;
  }
}
