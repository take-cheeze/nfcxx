/* A CRuby C extension that exercises the C API the mrbbc CRuby layer provides. It is plain CRuby code: run.sh builds it
 * with CRuby's mkmf and runs app.rb under CRuby, then builds it against tests/mrbbc/runtime/cruby_compat and runs the
 * lowered app.rb, and the two outputs must be the same. */
#include "ruby.h"
#include "ruby/encoding.h"

static VALUE mCx, cCounter, cPoint, eCxError;
static ID id_call, id_to_s, id_size;
static VALUE kept;  /* a registered global (rb_gc_register_address) */

/* ---- module functions of every arity form ---- */
static VALUE cx_add(VALUE self, VALUE a, VALUE b) { return LONG2NUM(NUM2LONG(a) + NUM2LONG(b)); }
static VALUE cx_sum(int argc, VALUE *argv, VALUE self) {
  long s = 0;
  for (int i = 0; i < argc; i++) s += NUM2LONG(argv[i]);
  return LONG2NUM(s);
}
static VALUE cx_args(VALUE self, VALUE args) { return rb_ary_new_from_args(2, LONG2NUM(RARRAY_LEN(args)), args); }
static VALUE cx_scan(int argc, VALUE *argv, VALUE self) {
  VALUE a, b, rest, blk;
  int n = rb_scan_args(argc, argv, "11*&", &a, &b, &rest, &blk);
  return rb_ary_new_from_args(5, INT2FIX(n), a, b, rest, RTEST(blk) ? Qtrue : Qfalse);
}

/* ---- values and conversions ---- */
static VALUE cx_types(VALUE self, VALUE v) {
  switch (TYPE(v)) {
    case T_NIL: return rb_str_new_cstr("nil");
    case T_TRUE: return rb_str_new_cstr("true");
    case T_FALSE: return rb_str_new_cstr("false");
    case T_FIXNUM: return rb_str_new_cstr("fixnum");
    case T_BIGNUM: return rb_str_new_cstr("bignum");
    case T_FLOAT: return rb_str_new_cstr("float");
    case T_STRING: return rb_str_new_cstr("string");
    case T_SYMBOL: return rb_str_new_cstr("symbol");
    case T_ARRAY: return rb_str_new_cstr("array");
    case T_HASH: return rb_str_new_cstr("hash");
    case T_CLASS: return rb_str_new_cstr("class");
    case T_MODULE: return rb_str_new_cstr("module");
    case T_DATA: return rb_str_new_cstr("data");
    case T_OBJECT: return rb_str_new_cstr("object");
    default: return rb_str_new_cstr("other");
  }
}
static VALUE cx_truth(VALUE self, VALUE v) {
  /* Qfalse is the zero word, as in CRuby: a zero-filled VALUE is false */
  VALUE zero = 0;
  return rb_ary_new_from_args(4, RTEST(v) ? Qtrue : Qfalse, NIL_P(v) ? Qtrue : Qfalse, zero == Qfalse ? Qtrue : Qfalse,
                              RTEST(zero) ? Qtrue : Qfalse);
}
static VALUE cx_nums(VALUE self, VALUE i, VALUE f) {
  long n = NUM2LONG(i);
  double d = NUM2DBL(f);
  return rb_ary_new_from_args(6, LONG2NUM(n * 2), DBL2NUM(d * 2), INT2FIX(FIXNUM_P(i)), LL2NUM(4611686018427387904LL),
                              ULL2NUM(18446744073709551615ULL), DBL2NUM((double)NUM2INT(f)));
}
static VALUE cx_bad_long(VALUE self, VALUE v) { return LONG2NUM(NUM2LONG(v)); }

/* ---- strings ---- */
static VALUE cx_str(VALUE self, VALUE s) {
  StringValue(s);
  VALUE out = rb_str_buf_new(16);
  rb_str_cat_cstr(out, "<");
  rb_str_cat(out, RSTRING_PTR(s), RSTRING_LEN(s));
  rb_str_cat(out, ">", 1);
  rb_str_append(out, rb_str_new_cstr("!"));
  rb_str_concat(out, INT2FIX(65));
  return rb_ary_new_from_args(4, out, LONG2NUM(RSTRING_LEN(out)), rb_sprintf("%s=%d %" PRIsVALUE " %+" PRIsVALUE, "n", 42, s, s),
                              rb_str_new(RSTRING_PTR(s), RSTRING_LEN(s) > 2 ? 2 : RSTRING_LEN(s)));
}
static VALUE cx_upcase_in_place(VALUE self, VALUE s) {
  rb_str_modify(s);
  char *p = RSTRING_PTR(s);
  for (long i = 0; i < RSTRING_LEN(s); i++)
    if (p[i] >= 'a' && p[i] <= 'z') p[i] -= 32;
  return s;
}
static VALUE cx_encoding(VALUE self, VALUE s) {
  VALUE b = rb_str_dup(s);
  rb_enc_associate(b, rb_ascii8bit_encoding());
  return rb_ary_new_from_args(4, rb_str_new_cstr(rb_enc_get(s)->name), rb_str_new_cstr(rb_enc_get(b)->name),
                              INT2FIX(rb_enc_str_coderange(s) == ENC_CODERANGE_7BIT),
                              INT2FIX(rb_enc_str_asciionly_p(s)));
}

/* a buffer that takes the encoding of the first bytes that are not ASCII (rb_enc_str_buf_cat, Nokogiri's HTML5 serializer) */
static VALUE cx_enc_buf(VALUE self, VALUE s, VALUE more) {
  VALUE out = rb_str_buf_new(16);
  rb_enc_str_buf_cat(out, "<", 1, rb_utf8_encoding());
  VALUE before = rb_str_dup(out);
  rb_enc_str_buf_cat(out, RSTRING_PTR(s), RSTRING_LEN(s), rb_enc_get(s));
  rb_enc_str_buf_cat(out, RSTRING_PTR(more), RSTRING_LEN(more), rb_enc_get(more));
  return rb_ary_new_from_args(2, before, out);
}

/* a string exported to an encoding (rb_str_export_to_enc, pg's text encoder): [the result's encoding, its bytes, whether it is
 * the argument itself, the argument's encoding afterwards] */
static VALUE cx_export_enc(VALUE self, VALUE s, VALUE to) {
  rb_encoding *enc = rb_enc_find(StringValueCStr(to));
  VALUE out = rb_str_export_to_enc(s, enc);
  return rb_ary_new_from_args(4, rb_str_new_cstr(rb_enc_get(out)->name), rb_funcall(out, rb_intern("bytes"), 0),
                              out == s ? Qtrue : Qfalse, rb_str_new_cstr(rb_enc_get(s)->name));
}

/* ---- arrays and hashes ---- */
static int cx_pair(VALUE key, VALUE value, VALUE acc) {
  rb_ary_push(acc, rb_ary_new_from_args(2, key, value));
  return ST_CONTINUE;
}
static VALUE cx_collections(VALUE self, VALUE ary, VALUE hash) {
  VALUE a = rb_ary_new();
  for (long i = 0; i < RARRAY_LEN(ary); i++) rb_ary_push(a, rb_funcall(RARRAY_AREF(ary, i), rb_intern("*"), 1, INT2FIX(10)));
  rb_ary_store(a, 5, rb_str_new_cstr("five"));
  VALUE h = rb_hash_new();
  rb_hash_aset(h, ID2SYM(rb_intern("n")), LONG2NUM(RARRAY_LEN(a)));
  rb_hash_aset(h, rb_str_new_cstr("first"), rb_ary_entry(a, 0));
  VALUE pairs = rb_ary_new();
  rb_hash_foreach(hash, cx_pair, pairs);
  return rb_ary_new_from_args(5, a, h, pairs, rb_hash_aref(hash, ID2SYM(rb_intern("x"))),
                              rb_hash_lookup2(hash, ID2SYM(rb_intern("nope")), INT2FIX(-1)));
}

/* ---- calls, blocks, symbols ---- */
static VALUE cx_call(VALUE self, VALUE recv, VALUE name, VALUE arg) {
  return rb_funcall(recv, rb_to_id(name), 1, arg);
}
static VALUE cx_each_twice(VALUE self, VALUE v) {
  if (!rb_block_given_p()) return rb_str_new_cstr("no block");
  VALUE r1 = rb_yield(v);
  VALUE r2 = rb_yield_values(2, v, r1);
  return rb_ary_new_from_args(2, r1, r2);
}
static VALUE cx_loop(VALUE self, VALUE n) {
  /* a break in the block ends this C loop and returns the break's value to the caller, as under CRuby */
  long count = 0;
  for (long i = 0; i < NUM2LONG(n); i++) {
    rb_yield(LONG2NUM(i));
    count++;
  }
  return LONG2NUM(count);
}
static VALUE cx_syms(VALUE self) {
  ID a = rb_intern("alpha");
  return rb_ary_new_from_args(4, ID2SYM(a), rb_str_new_cstr(rb_id2name(a)), rb_sym2str(ID2SYM(a)),
                              SYM2ID(ID2SYM(a)) == a ? Qtrue : Qfalse);
}
static VALUE cx_send_block(VALUE self, VALUE recv) {
  VALUE seven = INT2FIX(7);
  return rb_funcall_passing_block(recv, id_call, 1, &seven);
}

/* ---- errors ---- */
static VALUE cx_raise(VALUE self, VALUE which) {
  switch (NUM2INT(which)) {
    case 0: rb_raise(rb_eArgError, "bad argument %d", 7);
    case 1: rb_raise(eCxError, "custom: %" PRIsVALUE, rb_str_new_cstr("x"));
    case 2: rb_exc_raise(rb_exc_new_cstr(rb_eTypeError, "made"));
    default: rb_check_arity(NUM2INT(which), 0, 2);
  }
  return Qnil;
}
static VALUE cx_body(VALUE arg) {
  if (RTEST(arg)) rb_raise(rb_eRuntimeError, "boom %ld", NUM2LONG(arg));
  return rb_str_new_cstr("fine");
}
static VALUE cx_rescuer(VALUE arg, VALUE exc) {
  return rb_ary_new_from_args(3, arg, rb_obj_class(exc), rb_funcall(exc, rb_intern("message"), 0));
}
static VALUE cx_ensure_log;
static VALUE cx_ensurer(VALUE arg) {
  rb_ary_push(cx_ensure_log, arg);
  return Qnil;
}
static VALUE cx_protect(VALUE self, VALUE arg) {
  int state = 0;
  VALUE r = rb_protect(cx_body, arg, &state);
  VALUE info = state ? rb_funcall(rb_errinfo(), rb_intern("message"), 0) : r;
  rb_set_errinfo(Qnil);
  return rb_ary_new_from_args(2, INT2FIX(state != 0), info);
}
static VALUE cx_rescue(VALUE self, VALUE arg) {
  return rb_rescue2(cx_body, arg, cx_rescuer, rb_str_new_cstr("rescued"), rb_eRuntimeError, (VALUE)0);
}
static VALUE cx_ensure(VALUE self, VALUE arg) {
  cx_ensure_log = rb_ary_new();
  rb_gc_register_address(&cx_ensure_log);
  return rb_ensure(cx_body, arg, cx_ensurer, rb_str_new_cstr("ensured"));
}
/* a block's break or return passes an rb_protect (a method is called before rb_jump_tag passes it on) and an rb_ensure */
static VALUE cx_yielder(VALUE arg) { return rb_yield(arg); }
static VALUE cx_protect_yield(VALUE self, VALUE arg) {
  int state = 0;
  VALUE r = rb_protect(cx_yielder, arg, &state);
  rb_funcall(arg, rb_intern("<<"), 1, INT2FIX(state != 0));
  if (state) rb_jump_tag(state);
  return r;
}
static VALUE cx_yield_ensurer(VALUE arg) { return rb_funcall(arg, rb_intern("<<"), 1, INT2FIX(9)); }
static VALUE cx_ensure_yield(VALUE self, VALUE arg) { return rb_ensure(cx_yielder, arg, cx_yield_ensurer, arg); }
static VALUE cx_ensure_log_get(VALUE self) { return cx_ensure_log; }

/* ---- a class with typed data, an allocator and a mark function ---- */
typedef struct { long count; VALUE label; } counter_t;
static void counter_mark(void *p) { rb_gc_mark(((counter_t *)p)->label); }
static size_t counter_size(const void *p) { return sizeof(counter_t); }
static const rb_data_type_t counter_type = {
  "Cx::Counter", {counter_mark, RUBY_DEFAULT_FREE, counter_size}, 0, 0, RUBY_TYPED_FREE_IMMEDIATELY,
};
static VALUE counter_alloc(VALUE klass) {
  counter_t *c;
  VALUE obj = TypedData_Make_Struct(klass, counter_t, &counter_type, c);
  c->count = 0;
  c->label = Qnil;
  return obj;
}
static counter_t *counter_get(VALUE self) {
  counter_t *c;
  TypedData_Get_Struct(self, counter_t, &counter_type, c);
  return c;
}
static VALUE counter_init(int argc, VALUE *argv, VALUE self) {
  VALUE start, label;
  rb_scan_args(argc, argv, "02", &start, &label);
  counter_t *c = counter_get(self);
  c->count = NIL_P(start) ? 0 : NUM2LONG(start);
  c->label = NIL_P(label) ? rb_str_new_cstr("counter") : label;
  return self;
}
static VALUE counter_incr(VALUE self) {
  counter_t *c = counter_get(self);
  c->count++;
  if (rb_block_given_p()) rb_yield(LONG2NUM(c->count));
  return self;
}
static VALUE counter_set_step(VALUE self, VALUE step) {
  counter_get(self)->count += NUM2LONG(step);
  return step;
}
static VALUE cx_time(VALUE self, VALUE sec, VALUE nsec, VALUE offset) {
  struct timespec ts;
  ts.tv_sec = NUM2LONG(sec);
  ts.tv_nsec = NUM2LONG(nsec);
  return rb_time_timespec_new(&ts, NIL_P(offset) ? INT_MAX - 1 : NUM2INT(offset));
}
static VALUE cx_time_nano(VALUE self, VALUE sec, VALUE nsec) { return rb_time_nano_new(NUM2LONG(sec), NUM2LONG(nsec)); }
static VALUE counter_count(VALUE self) { return LONG2NUM(counter_get(self)->count); }
static VALUE counter_to_s(VALUE self) {
  counter_t *c = counter_get(self);
  return rb_sprintf("%" PRIsVALUE "=%ld", c->label, c->count);
}
static VALUE counter_make(VALUE klass, VALUE n) {
  VALUE obj = rb_class_new_instance(1, &n, klass);
  return obj;
}

/* an exception that C makes with its class's new (Oj's parse errors) */
static VALUE cx_new_error(VALUE self, VALUE klass, VALUE text) { return rb_class_new_instance(1, &text, klass); }

/* ---- a plain class with attributes and constants ---- */
static VALUE point_init(VALUE self, VALUE x, VALUE y) {
  rb_iv_set(self, "@x", x);
  rb_ivar_set(self, rb_intern("@y"), y);
  return self;
}
static VALUE point_norm1(VALUE self) {
  return rb_funcall(rb_funcall(rb_iv_get(self, "@x"), rb_intern("abs"), 0), rb_intern("+"), 1,
                    rb_funcall(rb_iv_get(self, "@y"), rb_intern("abs"), 0));
}

/* ---- the collector ---- */
static VALUE cx_keep(VALUE self, VALUE v) {
  kept = v;
  return Qnil;
}
static VALUE cx_kept(VALUE self) { return kept; }
static VALUE cx_churn(VALUE self, VALUE n) {
  VALUE a = rb_ary_new();
  for (long i = 0; i < NUM2LONG(n); i++) {
    rb_ary_push(a, rb_str_new_cstr("x"));
    if (RARRAY_LEN(a) > 100) a = rb_ary_new();
  }
  return LONG2NUM(RARRAY_LEN(a));
}

/* blocks made of C functions */
static VALUE sum_i(RB_BLOCK_CALL_FUNC_ARGLIST(x, data)) {
  long *acc = (long *)data;
  *acc += NUM2LONG(x);
  return Qnil;
}
static VALUE cx_block_sum(VALUE self, VALUE ary) {
  long acc = 0;
  rb_block_call(ary, rb_intern("each"), 0, NULL, sum_i, (VALUE)&acc);
  return LONG2NUM(acc);
}
static VALUE find_i(RB_BLOCK_CALL_FUNC_ARGLIST(x, want)) {
  if (rb_equal(x, want)) rb_iter_break_value(rb_sprintf("found %" PRIsVALUE, x));
  return Qnil;
}
static VALUE cx_block_find(VALUE self, VALUE ary, VALUE want) {
  return rb_block_call(ary, rb_intern("each"), 0, NULL, find_i, want);
}
static VALUE twice_i(RB_BLOCK_CALL_FUNC_ARGLIST(x, data)) { return rb_funcall(x, rb_intern("*"), 1, INT2FIX(2)); }
static VALUE cx_block_map(VALUE self, VALUE ary) { return rb_block_call(ary, rb_intern("map"), 0, NULL, twice_i, Qnil); }
static VALUE pair_i(RB_BLOCK_CALL_FUNC_ARGLIST(kv, out)) {
  rb_ary_push(out, rb_sprintf("%" PRIsVALUE "=%d", rb_ary_entry(kv, 0), argc));
  return Qnil;
}
static VALUE cx_block_pairs(VALUE self, VALUE hash) {
  VALUE out = rb_ary_new();
  rb_block_call(hash, rb_intern("each"), 0, NULL, pair_i, out);
  return out;
}
static VALUE wrap_i(RB_BLOCK_CALL_FUNC_ARGLIST(x, data)) { return rb_yield(rb_funcall(x, rb_intern("*"), 1, INT2FIX(10))); }
static VALUE cx_block_wrap(VALUE self, VALUE ary) {
  VALUE r = rb_block_call(ary, rb_intern("each"), 0, NULL, wrap_i, Qnil);
  return rb_ary_new_from_args(2, ID2SYM(rb_intern("done")), r);
}
static VALUE raise_i(RB_BLOCK_CALL_FUNC_ARGLIST(x, data)) {
  if (FIX2LONG(x) == 2) rb_raise(rb_eArgError, "two is not allowed");
  return Qnil;
}
static VALUE cx_block_raise(VALUE self, VALUE ary) { return rb_block_call(ary, rb_intern("each"), 0, NULL, raise_i, Qnil); }
static VALUE collect_i(RB_BLOCK_CALL_FUNC_ARGLIST(x, out)) { return rb_ary_push(out, x); }
static VALUE cx_iterate(VALUE self, VALUE obj) {
  VALUE out = rb_ary_new();
  rb_iterate(rb_each, obj, collect_i, out);
  return out;
}
static VALUE adder_i(RB_BLOCK_CALL_FUNC_ARGLIST(x, n)) {
  return argc == 0 ? n : rb_funcall(x, rb_intern("+"), 1, n);
}
static VALUE cx_make_proc(VALUE self, VALUE n) { return rb_proc_new(adder_i, n); }
static VALUE catch_i(RB_BLOCK_CALL_FUNC_ARGLIST(tag, n)) {
  if (RTEST(n)) rb_throw("done", n);
  return ID2SYM(rb_intern("not_thrown"));
}
static VALUE cx_catch_it(VALUE self, VALUE n) { return rb_catch("done", catch_i, n); }
static VALUE cx_throw_it(VALUE self, VALUE tag, VALUE v) { rb_throw_obj(tag, v); return Qnil; }
static VALUE cx_gc_words(VALUE self) {
  VALUE *words = ALLOC_N(VALUE, 4);
  words[0] = rb_str_new_cstr("first");
  words[1] = INT2FIX(5);
  words[2] = (VALUE)words;
  words[3] = rb_str_new_cstr("last");
  rb_gc_register_address(&words[0]);
  rb_gc_register_address(&words[3]);
  rb_gc();
  VALUE r = rb_ary_new_from_args(2, words[0], words[3]);
  rb_gc_unregister_address(&words[0]);
  rb_gc_unregister_address(&words[3]);
  xfree(words);
  return r;
}

/* rb_call_super: into a program's method (a module prepended to a program's class), another C method, and a singleton's */
static VALUE loud_greet(int argc, VALUE *argv, VALUE self) {
  return rb_str_append(rb_str_dup(rb_call_super(argc, argv)), rb_str_new_cstr("!"));
}
static VALUE counter3_init(VALUE self) {
  VALUE three = INT2FIX(3);
  return rb_call_super(1, &three);
}
static VALUE counter4_s_make(VALUE self, VALUE n) {
  n = INT2FIX(FIX2INT(n) * 2);
  return rb_call_super(1, &n);
}

void Init_cxtest(void) {
  id_call = rb_intern("call");
  id_to_s = rb_intern("to_s");
  id_size = rb_intern("size");
  mCx = rb_define_module("Cx");
  eCxError = rb_define_class_under(mCx, "Error", rb_eStandardError);
  rb_define_const(mCx, "VERSION", rb_str_new_cstr("1.0"));
  rb_define_const(mCx, "LIMIT", INT2FIX(64));
  rb_define_module_function(mCx, "add", cx_add, 2);
  rb_define_module_function(mCx, "sum", cx_sum, -1);
  rb_define_module_function(mCx, "args", cx_args, -2);
  rb_define_module_function(mCx, "scan", cx_scan, -1);
  rb_define_module_function(mCx, "types", cx_types, 1);
  rb_define_module_function(mCx, "truth", cx_truth, 1);
  rb_define_module_function(mCx, "nums", cx_nums, 2);
  rb_define_module_function(mCx, "bad_long", cx_bad_long, 1);
  rb_define_module_function(mCx, "str", cx_str, 1);
  rb_define_module_function(mCx, "upcase_in_place", cx_upcase_in_place, 1);
  rb_define_module_function(mCx, "encoding", cx_encoding, 1);
  rb_define_module_function(mCx, "enc_buf", cx_enc_buf, 2);
  rb_define_module_function(mCx, "export_enc", cx_export_enc, 2);
  rb_define_module_function(mCx, "collections", cx_collections, 2);
  rb_define_module_function(mCx, "call", cx_call, 3);
  rb_define_module_function(mCx, "each_twice", cx_each_twice, 1);
  rb_define_module_function(mCx, "loop", cx_loop, 1);
  rb_define_module_function(mCx, "syms", cx_syms, 0);
  rb_define_module_function(mCx, "send_block", cx_send_block, 1);
  rb_define_module_function(mCx, "raise_it", cx_raise, 1);
  rb_define_module_function(mCx, "protect", cx_protect, 1);
  rb_define_module_function(mCx, "rescue", cx_rescue, 1);
  rb_define_module_function(mCx, "ensure", cx_ensure, 1);
  rb_define_module_function(mCx, "protect_yield", cx_protect_yield, 1);
  rb_define_module_function(mCx, "ensure_yield", cx_ensure_yield, 1);
  rb_define_module_function(mCx, "ensure_log", cx_ensure_log_get, 0);
  rb_define_module_function(mCx, "keep", cx_keep, 1);
  rb_define_module_function(mCx, "kept", cx_kept, 0);
  rb_define_module_function(mCx, "churn", cx_churn, 1);
  rb_gc_register_address(&kept);
  rb_define_module_function(mCx, "block_sum", cx_block_sum, 1);
  rb_define_module_function(mCx, "block_find", cx_block_find, 2);
  rb_define_module_function(mCx, "block_map", cx_block_map, 1);
  rb_define_module_function(mCx, "block_pairs", cx_block_pairs, 1);
  rb_define_module_function(mCx, "block_wrap", cx_block_wrap, 1);
  rb_define_module_function(mCx, "block_raise", cx_block_raise, 1);
  rb_define_module_function(mCx, "iterate", cx_iterate, 1);
  rb_define_module_function(mCx, "new_error", cx_new_error, 2);
  rb_define_module_function(mCx, "make_proc", cx_make_proc, 1);
  rb_define_module_function(mCx, "catch_it", cx_catch_it, 1);
  rb_define_module_function(mCx, "throw_it", cx_throw_it, 2);
  rb_define_module_function(mCx, "gc_words", cx_gc_words, 0);
  rb_define_module_function(mCx, "time", cx_time, 3);
  rb_define_module_function(mCx, "time_nano", cx_time_nano, 2);

  cCounter = rb_define_class_under(mCx, "Counter", rb_cObject);
  rb_define_alloc_func(cCounter, counter_alloc);
  rb_define_method(cCounter, "initialize", counter_init, -1);
  rb_define_method(cCounter, "incr", counter_incr, 0);
  rb_define_method(cCounter, "count", counter_count, 0);
  rb_define_method(cCounter, "step=", counter_set_step, 1);
  rb_define_method(cCounter, "to_s", counter_to_s, 0);
  rb_define_singleton_method(cCounter, "make", counter_make, 1);
  rb_define_alias(cCounter, "value", "count");

  cPoint = rb_define_class_under(mCx, "Point", rb_cObject);
  rb_define_method(cPoint, "initialize", point_init, 2);
  rb_define_attr(cPoint, "x", 1, 0);
  rb_define_attr(cPoint, "y", 1, 1);
  rb_define_method(cPoint, "norm1", point_norm1, 0);
  rb_define_method(cPoint, "format", point_norm1, 0);

  VALUE mLoud = rb_define_module_under(mCx, "Loud");
  rb_define_method(mLoud, "greet", loud_greet, -1);
  rb_define_method(mLoud, "missing_super", loud_greet, -1);
  VALUE cCounter3 = rb_define_class_under(mCx, "Counter3", cCounter);
  rb_define_method(cCounter3, "initialize", counter3_init, 0);
  VALUE cCounter4 = rb_define_class_under(mCx, "Counter4", cCounter);
  rb_define_singleton_method(cCounter4, "make", counter4_s_make, 1);
}
