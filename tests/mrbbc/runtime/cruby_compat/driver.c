/* The main of a lowered program with CRuby C extensions (README.md): it starts the runtime, binds the CRuby layer
 * (rb_cx_init), runs each extension's Init_ function in order, and then the program's top level. The extensions are named at
 * compile time: -DCX_INITS='X(escape) X(cxtest)' calls Init_escape and Init_cxtest. */
#include "../mrbrt.h"
#include "ruby/ruby.h"
#include <string.h>

#ifndef CX_INITS
#error "name the extensions' Init functions: -DCX_INITS='X(name) ...'"
#endif
#define X(name) void Init_##name(void);
CX_INITS
#undef X

/* CX_FEATURES: extensions whose Init runs when the program requires their feature (require 'NAME'), as CRuby's loader does:
 * the Ruby part of the program (its constants, a module the extension reads at Init) runs before them. */
struct cx_feature {
  const char *name;
  void (*init)(void);
  int loaded;
};
/* CX_FEATURE_MAP: features whose name is not the Init function's: -DCX_FEATURE_MAP='XA("digest/md5", md5)' loads Init_md5
 * at require 'digest/md5' (CRuby's md5.so is the feature digest/md5) */
#ifndef CX_FEATURE_MAP
#define CX_FEATURE_MAP
#endif
#ifdef CX_FEATURES
#define X(name) void Init_##name(void);
#define XA(feature, name) void Init_##name(void);
CX_FEATURES
CX_FEATURE_MAP
#undef X
#undef XA
#define X(name) {#name, Init_##name, 0},
#define XA(feature, name) {feature, Init_##name, 0},
static struct cx_feature cx_features[] = {CX_FEATURES CX_FEATURE_MAP {NULL, NULL, 0}};
#undef X
#undef XA
/* whether the path of a require_relative, below a gem's lib, is the feature's: it says .so, or the feature's name has a directory of its own
 * (landlock/native.rb's `require_relative "landlock"`; lib/openssl alone may be openssl.rb) */
static int cx_feature_path(const char *data, size_t size, const char *name, int so) {
  const size_t n = strlen(name);
  return size > n + 5 && data[0] == '/' && memcmp(data + size - n, name, n) == 0 && memcmp(data + size - n - 5, "/lib/", 5) == 0 &&
         (so || strchr(name, '/') != NULL);
}
/* Kernel#require through the runtime's host hook: a feature in the table is loaded once (true), then false, as CRuby's */
static int cx_require(MV *dst, const MV *feature) {
  const char *data;
  long size;
  int so = 0;
  if (!mrbbc_str_view(feature, &data, &size)) return 0;
  if (size > 3 && memcmp(data + size - 3, ".so", 3) == 0) so = 1, size -= 3; /* require 'bigdecimal.so' is the feature bigdecimal */
  for (struct cx_feature *f = cx_features; f->name; f++) {
    if ((strlen(f->name) == (size_t)size && memcmp(f->name, data, size) == 0) || cx_feature_path(data, (size_t)size, f->name, so)) {
      if (!f->loaded) {
        static int started;
        if (!started) { started = 1; rb_cx_init(); }
        f->loaded = 1;
        f->init();
        mrbbc_set_bool(dst, 1);
      } else {
        mrbbc_set_bool(dst, 0);
      }
      return 1;
    }
  }
  return 0;
}
#endif

extern void mrb_irep_0(MV *ret);

static void entry(MV *ret) {
#ifdef CX_FEATURES
  /* the layer starts at the first require, after the program's own top-level code above it (the constants it reads then) */
  mrbbc_require_hook = cx_require;
#else
  rb_cx_init();
#endif
#define X(name) Init_##name();
  CX_INITS
#undef X
  mrb_irep_0(ret);
}

int main(int argc, char **argv) {
  MV ret = MRBBC_NIL_INIT;
  if (argc < 1) return 2;
  mrbbc_progname = argv[0];
  mrbbc_set_args(argc, argv);
  mrbbc_run(entry, &ret);
  return 0;
}
