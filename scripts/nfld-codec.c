/* The compiled nfld's way to the system's zlib and zstd (NfldCodec, scripts/nfld-deflate.rb; docs/notes/nfld.md): the calls
 * of nfld-codec.natives. The libraries are opened when first asked for, so that a build needs neither them nor their headers;
 * each call gives nil when its library is not there, and nfld then compresses by itself. scripts/nfld-codec-ruby.rb does the
 * same calls under CRuby, so both linkers write the same bytes. */
#include <dlfcn.h>
#include <stdlib.h>
#include "mrbrt.h"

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

static int have_zlib(void) {
  static int have = -1;
  if (have < 0) {
    void *h = library("libz.so.1", "libz.1.dylib");
    have = h != NULL && (*(void **)&z_version = dlsym(h, "zlibVersion")) != NULL &&
           (*(void **)&z_bound = dlsym(h, "compressBound")) != NULL && (*(void **)&z_adler32 = dlsym(h, "adler32")) != NULL &&
           (*(void **)&z_init = dlsym(h, "deflateInit2_")) != NULL && (*(void **)&z_deflate = dlsym(h, "deflate")) != NULL &&
           (*(void **)&z_end = dlsym(h, "deflateEnd")) != NULL;
  }
  return have;
}

static int have_zstd(void) {
  static int have = -1;
  if (have < 0) {
    void *h = library("libzstd.so.1", "libzstd.1.dylib");
    have = h != NULL && (*(void **)&zstd_bound = dlsym(h, "ZSTD_compressBound")) != NULL &&
           (*(void **)&zstd_compress = dlsym(h, "ZSTD_compress")) != NULL &&
           (*(void **)&zstd_is_error = dlsym(h, "ZSTD_isError")) != NULL;
  }
  return have;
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
