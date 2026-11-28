/* the msgpack fallback on mrbrt: the original msgpack C extension runs in an embedded CRuby VM, and the mruby-side values and the
 * calls go through the compatibility layer (the fallback glue, tools/cext2mrbgem/cruby_fallback/nfcx_cruby_glue.c, which is
 * built as C++ against it). A Packer and an Unpacker are handles; the hash round trips through msgpack bytes. Usage:
 * msgpack_fallback_test SO_PATH, where SO_PATH is the msgpack extension (msgpack.so) built against this ruby. */
#include <stdio.h>
#include <string.h>
#include "../mruby.h"

extern "C" int nfcx_cruby_boot(const char *so_path, char *err, size_t errlen);
mrb_value nfcx_cruby_fallback(mrb_state *M, const char *recv_path, const char *meth, mrb_int argc, const mrb_value *argv);
mrb_int nfcx_cruby_new_handle(mrb_state *M, const char *class_path, const char *ctor, mrb_int argc, const mrb_value *argv);
mrb_value nfcx_cruby_fallback_handle(mrb_state *M, mrb_int id, const char *meth, mrb_int argc, const mrb_value *argv);
extern "C" void mrb_mruby_marshal_gem_init(mrb_state *M);  /* defines Marshal::MAJOR_VERSION and MINOR_VERSION */

extern "C" {
/* a lowered program supplies these; this test calls no program method */
void mrbbc_user_call(int, MV *, MV *, MV *, long) { abort(); }
void mrbbc_user_yield(MV *, const MV *, MV *, long) { abort(); }
}

static mrb_state M;
static char *so_path;
static int failures = 0;

static void check(bool ok, const char *what) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

static mrb_value str(const char *s) { return mrb_str_new(&M, s, (mrb_int)strlen(s)); }
static bool str_is(mrb_value v, const char *s) {
  return mrb_type(v) == MRB_TT_STRING && RSTRING_LEN(v) == (mrb_int)strlen(s) && memcmp(RSTRING_PTR(v), s, strlen(s)) == 0;
}

static void entry(MV *ret) {
  char err[512] = "";
  if (nfcx_cruby_boot(so_path, err, sizeof err)) {
    printf("boot failed: %s\n", err);
    failures++;
    *ret = mrb_nil_value();
    return;
  }
  /* {"topic_id"=>42, "tags"=>["ruby", "mruby"], "closed"=>false, "note"=>nil} */
  mrb_value data = mrb_hash_new_capa(&M, 4);
  mrb_hash_set(&M, data, str("topic_id"), mrb_fixnum_value(42));
  mrb_value tags = mrb_ary_new(&M);
  mrb_ary_push(&M, tags, str("ruby"));
  mrb_ary_push(&M, tags, str("mruby"));
  mrb_hash_set(&M, data, str("tags"), tags);
  mrb_hash_set(&M, data, str("closed"), mrb_false_value());
  mrb_hash_set(&M, data, str("note"), mrb_nil_value());

  mrb_int packer = nfcx_cruby_new_handle(&M, "MessagePack::Packer", "new", 0, NULL);
  nfcx_cruby_fallback_handle(&M, packer, "write", 1, &data);
  mrb_value packed = nfcx_cruby_fallback_handle(&M, packer, "to_s", 0, NULL);
  check(mrb_type(packed) == MRB_TT_STRING && RSTRING_LEN(packed) > 0, "the packer writes msgpack bytes");

  mrb_int unpacker = nfcx_cruby_new_handle(&M, "MessagePack::Unpacker", "new", 0, NULL);
  nfcx_cruby_fallback_handle(&M, unpacker, "feed", 1, &packed);
  mrb_value back = nfcx_cruby_fallback_handle(&M, unpacker, "read", 0, NULL);
  check(mrb_type(back) == MRB_TT_HASH, "the unpacker reads a hash");
  check(mrb_fixnum(mrb_hash_get(&M, back, str("topic_id"))) == 42, "topic_id is 42 after the round trip");
  mrb_value back_tags = mrb_hash_get(&M, back, str("tags"));
  check(mrb_type(back_tags) == MRB_TT_ARRAY && str_is(mrb_ary_ref(&M, back_tags, 1), "mruby"), "tags[1] is \"mruby\"");
  check(mrb_type(mrb_hash_get(&M, back, str("closed"))) == MRB_TT_FALSE && !mrb_nil_p(mrb_hash_get(&M, back, str("closed"))),
        "closed is false");
  check(mrb_nil_p(mrb_hash_get(&M, back, str("note"))), "note is nil");
  *ret = mrb_nil_value();
}

int main(int argc, char **argv) {
  MV ret = {0};
  if (argc != 2) { fprintf(stderr, "usage: msgpack_fallback_test SO_PATH\n"); return 2; }
  so_path = argv[1];
  mrbbc_progname = argv[0];
  nfcx_state_init(&M);
  mrb_mruby_marshal_gem_init(&M);
  mrbbc_run(entry, &ret);
  printf(failures ? "msgpack fallback on mrbrt FAILED\n" : "msgpack fallback on mrbrt OK\n");
  return failures ? 1 : 0;
}
