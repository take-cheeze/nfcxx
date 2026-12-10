/* Prism's parser as two native methods of the mrbbc runtime (docs/notes/mrbc-rb-native.md):
 *
 *   PrismNative.prism_serialize_parse(source, filepath, line, scopes)   pm_serialize_parse
 *   PrismNative.prism_serialize_lex(source, filepath, line, scopes)     pm_serialize_lex
 *
 * Each returns the serialized result as a binary String, which the gem's Serialize (lib/prism/serialize.rb) loads, as the
 * gem's FFI backend (lib/prism/ffi.rb) does. filepath is a String or nil, line an Integer, scopes nil or an Array of Arrays of
 * local names (Symbols or Strings); the options bytes are ffi.rb's dump_options for those keys (every other option at its
 * default). The parser is Prism's C sources of the pinned gem (Gemfile.lock), compiled into the executable
 * (bc2cpp/tools/mrbc_rb/native/build.rb); nothing here depends on CRuby.
 *
 * prism_native_install registers the module and its two methods, and the runtime's native hook that runs them: call it
 * from the program's entry, before mrb_irep_0 (native_main.c). It does not combine with mruby_compat's hook (one native hook
 * per program). C99. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "mrbrt.h"
#include "prism.h"
#include "prism_native.h"

enum { PRISM_NATIVE_PARSE = MRBBC_NATIVE_ID_BASE, PRISM_NATIVE_LEX };

static void put_u32(pm_buffer_t *b, uint32_t v) { pm_buffer_append_bytes(b, (const uint8_t *)&v, 4); }
static void put_u8(pm_buffer_t *b, uint8_t v) { pm_buffer_append_bytes(b, &v, 1); }

/* the bytes of a String or a Symbol (*len); NULL for another value */
static const char *name_bytes(const MV *v, long *len) {
  const char *p = NULL;
  if (mrbbc_tag(v) == MRBBC_SYM) {
    p = mrbbc_sym_name(mrbbc_sym_index(v));
    *len = (long)strlen(p);
    return p;
  }
  if (mrbbc_str_view(v, &p, len)) return p;
  return NULL;
}

/* ffi.rb's dump_options of { filepath:, line:, scopes: } into out */
static void dump_options(pm_buffer_t *out, const MV *filepath, const MV *line, const MV *scopes) {
  const char *p = NULL;
  long n = 0, i, j;
  int64_t l = 1;
  if (mrbbc_tag(filepath) != MRBBC_NIL) {
    if (!mrbbc_str_view(filepath, &p, &n)) mrbbc_raise("TypeError", "filepath must be a String");
    put_u32(out, (uint32_t)n);
    pm_buffer_append_bytes(out, (const uint8_t *)p, (size_t)n);
  } else {
    put_u32(out, 0);
  }
  if (mrbbc_tag(line) != MRBBC_NIL && !mrbbc_int_read(line, &l)) mrbbc_raise("TypeError", "line must be an Integer");
  put_u32(out, (uint32_t)(int32_t)l);
  put_u32(out, 0);  /* encoding: none */
  put_u8(out, 0);   /* frozen_string_literal */
  put_u8(out, 0);   /* command_line */
  put_u8(out, 0);   /* version: latest */
  put_u8(out, 0);   /* encoding_locked */
  put_u8(out, 0);   /* main_script */
  put_u8(out, 0);   /* partial_script */
  put_u8(out, 0);   /* freeze */
  if (mrbbc_tag(scopes) == MRBBC_NIL) {
    put_u32(out, 0);
    return;
  }
  if (mrbbc_tag(scopes) != MRBBC_ARY) mrbbc_raise("TypeError", "scopes must be an Array");
  n = mrbbc_ary_len(scopes);
  put_u32(out, (uint32_t)n);
  for (i = 0; i < n; i++) {
    MV scope, local;
    long m;
    mrbbc_ary_elt(&scope, scopes, i);
    if (mrbbc_tag(&scope) != MRBBC_ARY) mrbbc_raise("TypeError", "a scope must be an Array of local names");
    m = mrbbc_ary_len(&scope);
    put_u32(out, (uint32_t)m);
    put_u8(out, 0);  /* forwarding */
    for (j = 0; j < m; j++) {
      long len = 0;
      const char *name;
      mrbbc_ary_elt(&local, &scope, j);
      name = name_bytes(&local, &len);
      if (name == NULL) mrbbc_raise("TypeError", "a local name must be a Symbol or a String");
      put_u32(out, (uint32_t)len);
      pm_buffer_append_bytes(out, (const uint8_t *)name, (size_t)len);
    }
  }
}

/* argv[0] is self (the module), argv[1..4] the arguments */
static int prism_native_hook(int id, MV *ret, MV *argv, MV *blk, long argc) {
  pm_buffer_t options, result;
  const char *src = NULL;
  long len = 0;
  MV out[1];
  MrbbcGCFrame frame;
  (void)blk;
  if (id != PRISM_NATIVE_PARSE && id != PRISM_NATIVE_LEX) return 0;
  if (argc != 4) mrbbc_raise("ArgumentError", "wrong number of arguments (expected 4)");
  if (!mrbbc_str_view(&argv[1], &src, &len)) mrbbc_raise("TypeError", "the source must be a String");
  if (!pm_buffer_init(&options) || !pm_buffer_init(&result)) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  dump_options(&options, &argv[2], &argv[3], &argv[4]);
  /* pm_parser_init asserts a non-NULL source: an empty String's view may have none */
  if (src == NULL) src = "";
  if (id == PRISM_NATIVE_PARSE)
    pm_serialize_parse(&result, (const uint8_t *)src, (size_t)len, pm_buffer_value(&options));
  else
    pm_serialize_lex(&result, (const uint8_t *)src, (size_t)len, pm_buffer_value(&options));
  /* the String is rooted while String#b makes its binary copy (Serialize checks the bytes are ASCII-8BIT) */
  mrbbc_gc_enter(&frame, out, 1);
  mrbbc_str_new(&out[0], pm_buffer_value(&result), (long)pm_buffer_length(&result));
  pm_buffer_free(&options);
  pm_buffer_free(&result);
  mrbbc_send0(ret, &out[0], MRBBC_M_BINARY);
  mrbbc_gc_leave(&frame);
  return 1;
}

void prism_native_install(void) {
  MV nil, mod;
  memset(&nil, 0, sizeof nil);  /* nil in every layout */
  mrbbc_module(&mod, &nil, "PrismNative", &nil);
  mrbbc_def_singleton(&mod, "prism_serialize_parse", PRISM_NATIVE_PARSE, 4, 4, 0);
  mrbbc_def_singleton(&mod, "prism_serialize_lex", PRISM_NATIVE_LEX, 4, 4, 0);
  mrbbc_set_native_hook(prism_native_hook);
}
