/* Native mrbgem methods on the mrbbc runtime, through the compatibility layer's mruby names. A "gem" here is C++ written against
 * mruby's API: it makes a class Counter, a module Util, a data class Box, and calls them with mrb_funcall, mrb_funcall_with_block
 * and mrb_obj_new. The runtime reaches the native methods through mrbbc_user_call, as the lowered program's dispatcher does: the
 * stub below is that dispatcher with no program branches. Errors that raise end the process, so this checks success paths only. */
#include <stdio.h>
#include "../mruby.h"

extern "C" void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  mrbbc_native_user_call(id, ret, argv, blk, argc);
}
/* the lowered block dispatcher: a Symbol block (as &:name gives) does not reach it, so this test has no program blocks */
extern "C" void mrbbc_user_yield(MV *, const MV *, MV *, long) { abort(); }

extern "C" void native_c_gem_init(mrb_state *);

static mrb_state M;

/* NATIVE_GC_STRESS set to a non-empty value (run_native_gem.sh passes it as 1 or nothing) */
static bool gc_stress(void) {
  const char *g = getenv("NATIVE_GC_STRESS");
  return g != NULL && *g != 0;
}
static int failures = 0;
static RClass *counter_cls, *util_mod, *box_cls, *slots_cls;
static int box_releases = 0;

static void check(bool ok, const char *what) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

static mrb_sym sym(const char *name) { return mrb_intern_cstr(&M, name); }

/* Counter#initialize(start, step = 1) */
static mrb_value counter_init(mrb_state *m, mrb_value self) {
  mrb_int start = 0, step = 1;
  mrb_get_args(m, "i|i", &start, &step);
  mrb_iv_set(m, self, sym("@value"), mrb_fixnum_value(start));
  mrb_iv_set(m, self, sym("@step"), mrb_fixnum_value(step));
  return mrb_nil_value();
}

/* Counter#add(n): @value += n * @step; returns self */
static mrb_value counter_add(mrb_state *m, mrb_value self) {
  mrb_int n = 0;
  mrb_get_args(m, "i", &n);
  mrb_int v = mrb_fixnum(mrb_iv_get(m, self, sym("@value")));
  mrb_int s = mrb_fixnum(mrb_iv_get(m, self, sym("@step")));
  mrb_iv_set(m, self, sym("@value"), mrb_fixnum_value(v + n * s));
  return self;
}

/* Counter#value */
static mrb_value counter_value(mrb_state *m, mrb_value self) { return mrb_iv_get(m, self, sym("@value")); }

/* Counter#each(&blk): yields self three times and returns the array of the results; without a block it returns self */
static mrb_value counter_each(mrb_state *m, mrb_value self) {
  mrb_value blk;
  mrb_get_args(m, "&", &blk);
  if (mrb_nil_p(blk)) return self;
  mrb_value out = mrb_ary_new(m);
  for (int i = 0; i < 3; i++) mrb_ary_push(m, out, mrb_yield(m, blk, self));
  return out;
}

/* Counter#label(s): "label:" followed by the String */
static mrb_value counter_label(mrb_state *m, mrb_value self) {
  mrb_value s;
  (void)self;
  mrb_get_args(m, "S", &s);
  const char *bytes;
  mrb_int length;
  mrb_get_args(m, "s", &bytes, &length);
  check(bytes == RSTRING_PTR(s) && length == RSTRING_LEN(s), "s borrows the rooted argument");
  mrb_value out = mrb_str_new_cstr(m, "label:");
  mrb_str_cat(m, out, bytes, length);
  return out;
}

/* Counter#scale(x): x times two, read as a Float ("f" takes an Integer too), returned as a Float */
static mrb_value counter_scale(mrb_state *m, mrb_value self) {
  double x = 0.0;
  (void)self;
  mrb_get_args(m, "f", &x);
  return mrb_float_value(m, x * 2.0);
}

/* Counter#sum(*xs): the sum of the Integer arguments (a rest parameter) */
static mrb_value counter_sum(mrb_state *m, mrb_value self) {
  mrb_value *xs = nullptr;
  mrb_int n = 0;
  (void)self;
  mrb_get_args(m, "*", &xs, &n);
  mrb_int total = 0;
  for (mrb_int i = 0; i < n; i++) total += mrb_fixnum(xs[i]);
  return mrb_fixnum_value(total);
}

/* Counter.version: the class's VERSION constant */
static mrb_value counter_version(mrb_state *m, mrb_value self) {
  (void)self;
  return mrb_str_new_cstr(m, "1.0");
}

/* Util.twice(n) (a module function) */
static mrb_value util_twice(mrb_state *m, mrb_value self) {
  mrb_int n = 0;
  (void)self;
  mrb_get_args(m, "i", &n);
  return mrb_fixnum_value(2 * n);
}

/* Box: the C data of a Box is an int, released with the object by box_free */
static const mrb_data_type box_type = {"Box", [](mrb_state *, void *p) { box_releases++; free(p); }};

/* Box.make(n): a Box holding n */
static mrb_value box_make(mrb_state *m, mrb_value self) {
  mrb_int n = 0;
  (void)self;
  mrb_get_args(m, "i", &n);
  int *p = (int *)malloc(sizeof(int));
  *p = (int)n;
  return mrb_obj_value(mrb_data_object_alloc(m, box_cls, p, &box_type));
}

/* Box#payload: the int the Box holds */
static mrb_value box_payload(mrb_state *m, mrb_value self) {
  int *p = (int *)mrb_data_get_ptr(m, self, &box_type);
  return mrb_fixnum_value(*p);
}

/* Box#plus(other, maybe = nil): its int plus the other Box's ("d") and the optional one's ("d!", 0 for nil) */
static mrb_value box_plus(mrb_state *m, mrb_value self) {
  int *other = NULL, *maybe = NULL;
  mrb_get_args(m, "d|d!", &other, &box_type, &maybe, &box_type);
  return mrb_fixnum_value(*(int *)mrb_data_get_ptr(m, self, &box_type) + *other + (maybe != NULL ? *maybe : 0));
}

/* a method table (the shape of the fork's MRB_MT_ENTRY rows): Gauge#width, Gauge#width=, Gauge#full? */
static mrb_value gauge_width(mrb_state *m, mrb_value self) { return mrb_iv_get(m, self, sym("@width")); }
static mrb_value gauge_set_width(mrb_state *m, mrb_value self) {
  mrb_value w;
  mrb_get_args(m, "o", &w);
  mrb_iv_set(m, self, sym("@width"), w);
  return w;
}
static mrb_value gauge_full(mrb_state *m, mrb_value self) {
  (void)m;
  return mrb_fixnum(mrb_iv_get(m, self, sym("@width"))) >= 10 ? mrb_true_value() : mrb_false_value();
}
static const nfcx_mt_row gauge_rows[] = {
  NFCX_MT_ENTRY(gauge_width, "width", MRB_ARGS_NONE())
  NFCX_MT_ENTRY(gauge_set_width, "width=", MRB_ARGS_REQ(1))
  NFCX_MT_ENTRY(gauge_full, "full?", MRB_ARGS_NONE())
};

/* Meter: a static table of MRB_MT_ENTRY rows (MRB_MT_INIT_ROM), whose rows stay in the table (mrbbc_def_rows): a name a
 * later row repeats is that row's, a method defined after the table replaces its row, and an alias copies a row */
static mrb_value meter_level(mrb_state *m, mrb_value self) { return mrb_iv_get(m, self, sym("@level")); }
static mrb_value meter_set_level(mrb_state *m, mrb_value self) {
  mrb_value v;
  mrb_get_args(m, "o", &v);
  mrb_iv_set(m, self, sym("@level"), v);
  return v;
}
static mrb_value meter_peak_old(mrb_state *m, mrb_value self) { (void)m; (void)self; return mrb_fixnum_value(1); }
static mrb_value meter_peak(mrb_state *m, mrb_value self) { (void)m; (void)self; return mrb_fixnum_value(2); }
static mrb_value meter_reset_old(mrb_state *m, mrb_value self) { (void)m; (void)self; return mrb_fixnum_value(3); }
static mrb_value meter_reset(mrb_state *m, mrb_value self) { (void)m; (void)self; return mrb_fixnum_value(4); }
static mrb_value meter_unit(mrb_state *m, mrb_value self) { (void)self; return mrb_str_new_cstr(m, "dB"); }
static const mrb_mt_entry meter_rows[] = {
  MRB_MT_ENTRY(meter_peak_old, MRB_SYM(peak), MRB_ARGS_NONE())
  MRB_MT_ENTRY(meter_level, MRB_SYM(level), MRB_ARGS_NONE())
  MRB_MT_ENTRY(meter_set_level, MRB_SYM_E(level), MRB_ARGS_REQ(1))
  MRB_MT_ENTRY(meter_reset_old, MRB_SYM(reset), MRB_ARGS_NONE())
  MRB_MT_ENTRY(meter_peak, MRB_SYM(peak), MRB_ARGS_NONE())
};
static const mrb_mt_entry meter_s_rows[] = {
  MRB_MT_ENTRY(meter_unit, MRB_SYM(unit), MRB_ARGS_NONE())
};

/* Slots: a data type whose instance variables are slots of its struct (the fork's data-ivar descriptors) */
struct SlotsData {
  mrb_int count;
  mrb_bool flag;
  mrb_value name;
};
static const mrb_data_ivar slots_ivars[] = {
  MRB_DATA_IVAR_ENTRY(count, offsetof(SlotsData, count), MRB_DATA_IVAR_INT),
  MRB_DATA_IVAR_ENTRY(flag, offsetof(SlotsData, flag), MRB_DATA_IVAR_BOOL),
  MRB_DATA_IVAR_ENTRY(name, offsetof(SlotsData, name), MRB_DATA_IVAR_VALUE),
};
static const mrb_data_type slots_type = {"Slots", nullptr, slots_ivars, 3, sizeof(SlotsData), nullptr, 0, nullptr};

/* Slots.make: a Slots with its struct set to nil, count 0 and flag false */
static mrb_value slots_make(mrb_state *m, mrb_value self) {
  SlotsData *d = (SlotsData *)calloc(1, sizeof *d);
  (void)self;
  d->name = mrb_nil_value();
  return mrb_obj_value(mrb_data_object_alloc(m, slots_cls, d, &slots_type));
}

static void define_natives(void) {
  slots_cls = mrb_define_class(&M, "Slots", M.object_class);
  mrb_define_class_method(&M, slots_cls, "make", slots_make, MRB_ARGS_NONE());
  RClass *gauge = mrb_define_class(&M, "Gauge", M.object_class);
  nfcx_mt_define(&M, gauge, gauge_rows, sizeof gauge_rows / sizeof gauge_rows[0], 0);
  RClass *meter = mrb_define_class(&M, "Meter", M.object_class);
  MRB_MT_INIT_ROM(&M, meter, meter_rows);
  MRB_MT_INIT_ROM(&M, mrb_singleton_class_ptr(&M, mrb_obj_value(meter)), meter_s_rows);
  mrb_define_method(&M, meter, "reset", meter_reset, MRB_ARGS_NONE());
  mrb_define_alias(&M, meter, "lvl", "level");
  counter_cls = mrb_define_class(&M, "Counter", M.object_class);
  mrb_define_method(&M, counter_cls, "initialize", counter_init, MRB_ARGS_ARG(1, 1));
  mrb_define_method(&M, counter_cls, "add", counter_add, MRB_ARGS_REQ(1));
  mrb_define_method(&M, counter_cls, "value", counter_value, MRB_ARGS_NONE());
  mrb_define_method(&M, counter_cls, "each", counter_each, MRB_ARGS_BLOCK());
  mrb_define_method(&M, counter_cls, "label", counter_label, MRB_ARGS_REQ(1));
  mrb_define_method(&M, counter_cls, "sum", counter_sum, MRB_ARGS_ANY());
  mrb_define_method(&M, counter_cls, "scale", counter_scale, MRB_ARGS_REQ(1));
  mrb_define_class_method(&M, counter_cls, "version", counter_version, MRB_ARGS_NONE());
  mrb_define_const(&M, counter_cls, "VERSION", mrb_str_new_cstr(&M, "1.0"));

  util_mod = mrb_define_module(&M, "Util");
  mrb_define_module_function(&M, util_mod, "twice", util_twice, MRB_ARGS_REQ(1));

  box_cls = mrb_define_class(&M, "Box", M.object_class);
  mrb_define_class_method(&M, box_cls, "make", box_make, MRB_ARGS_REQ(1));
  mrb_define_method(&M, box_cls, "payload", box_payload, MRB_ARGS_NONE());
  mrb_define_method(&M, box_cls, "plus", box_plus, MRB_ARGS_ARG(1, 1));
}

static mrb_value protect_ok(mrb_state *mrb, void *ud) {
  (void)mrb;
  return mrb_fixnum_value(*(int *)ud + 1);
}

static mrb_value protect_raise(mrb_state *mrb, void *ud) {
  (void)ud;
  mrb_raise(mrb, mrb_class_get(mrb, "RuntimeError"), "protected failure");
  return mrb_nil_value();
}

static mrb_value protect_raise_nested(mrb_state *mrb, void *ud) {
  (void)mrb;
  (void)ud;
  mrbbc_raise("Errno::ENOENT", "missing file");
  return mrb_nil_value();
}

static void entry(MV *ret) {
  mrb_value c, c2, out, u, s, sum, box, third;
  /* NATIVE_GC_STRESS=1 collects at every allocation the runtime can, so a value the native code does not root is caught */
  if (gc_stress()) mrbbc_gc_set_threshold(1);
  nfcx_state_init(&M);
  native_c_gem_init(&M);
  {
    mrb_value arg = mrb_str_new_cstr(&M, "hello");
    mrb_value stream = mrb_obj_new(&M, mrb_class_get(&M, "CStream"), 1, &arg);
    mrb_value text = mrb_iv_get(&M, stream, sym("@c_text"));
    check(RSTRING_LEN(text) == 5, "C and C++ share dynamically interned ivar names");
    mrb_value part = mrb_funcall(&M, stream, "slice", 2, mrb_fixnum_value(1), mrb_fixnum_value(3));
    check(RSTRING_LEN(part) == 3 && memcmp(RSTRING_PTR(part), "ell", 3) == 0,
          "C gem parses arguments, slices a String and calls back into the runtime");
    mrb_value len = mrb_funcall(&M, stream, "size", 0);
    check(mrb_fixnum(len) == 5, "C gem mrb_define_method and mrb_define_alias");
    mrb_value cmod = mrb_obj_value(mrb_class_get(&M, "CMathMod"));
    mrb_value half = mrb_funcall(&M, cmod, "half", 1, mrb_fixnum_value(7));
    check(mrbbc_tag(&half) == MRBBC_FLT && mrb_float(half) == 3.5, "C gem float and module helpers");
    mrb_value io = mrb_obj_value(mrb_class_get(&M, "IO")), seek;
    mrbbc_getmcnst(&seek, &io, "SEEK_SET");
    check(mrb_fixnum(seek) == 0, "C gem supplies IO constants without host I/O");
  }
  {
    /* SYM_MEMO: mrb_symbol of a symbol made from an id gives the id back, through the memo too; 96 names share its 32
     * slots, each read twice in each of two rounds */
    bool same = true;
    mrb_sym ids[96];
    char name[16];
    for (int i = 0; i < 96; i++) {
      snprintf(name, sizeof name, "memo_%d", i);
      ids[i] = mrb_intern_cstr(&M, name);
    }
    for (int round = 0; round < 2; round++)
      for (int i = 0; i < 96; i++) {
        mrb_value v = mrb_symbol_value(ids[i]);
        same = same && mrb_symbol(v) == ids[i] && mrb_symbol(v) == ids[i];
      }
    check(same, "mrb_symbol(mrb_symbol_value(id)) is id for 96 symbols");
  }
  define_natives();
  {
    /* mrb_const_set then mrb_const_defined, as a host sets a flag constant and reads it each frame (rpg-maker-clone's
     * TIMEOUT_MS) */
    mrb_value top = mrb_obj_value(M.object_class), util = mrb_obj_value(util_mod);
    check(!mrb_const_defined(&M, top, sym("NATIVE_FLAG")), "an unset top-level constant is not defined");
    mrb_const_set(&M, top, sym("NATIVE_FLAG"), mrb_fixnum_value(5));
    check(mrb_const_defined(&M, top, sym("NATIVE_FLAG")), "a constant set on Object is defined");
    mrb_const_set(&M, util, sym("UTIL_FLAG"), mrb_fixnum_value(6));
    check(mrb_const_defined(&M, util, sym("UTIL_FLAG")) && !mrb_const_defined(&M, top, sym("UTIL_FLAG")),
          "a module's constant is defined on the module only");
    check(!mrb_const_defined(&M, util, sym("NATIVE_FLAG")), "Object's constants are not a module's (mrb_const_defined)");
    check(mrb_fixnum(mrb_const_get(&M, top, sym("NATIVE_FLAG"))) == 5, "mrb_const_get reads it through Object's value");
    check(mrb_as_int(&M, mrb_float_value(&M, -3.9)) == -3, "a Float is truncated where an Integer is taken");
    /* mrb_cv_defined walks a class path a name at a time (mruby-marshal's Marshal.load of a nested class) */
    mrb_define_class_under(&M, util_mod, "Nested", M.object_class);
    check(mrb_cv_defined(&M, util, sym("Nested")) && mrb_cv_defined(&M, util, sym("UTIL_FLAG")) &&
              !mrb_cv_defined(&M, util, sym("NoSuch")) && !mrb_cv_defined(&M, top, sym("Nested")),
          "mrb_cv_defined looks in the module it is given");
  }

  /* a native class and its methods, with optional arguments */
  mrb_value init2[2] = {mrb_fixnum_value(5), mrb_fixnum_value(2)};
  c = mrb_obj_new(&M, counter_cls, 2, init2);
  check(mrb_fixnum(mrb_funcall(&M, c, "value", 0)) == 5, "Counter.new(5, 2): value is 5");
  mrb_funcall(&M, c, "add", 1, mrb_fixnum_value(3));
  check(mrb_fixnum(mrb_funcall(&M, c, "value", 0)) == 11, "add(3) with step 2: value is 11");
  mrb_value init1[1] = {mrb_fixnum_value(7)};
  c2 = mrb_obj_new(&M, counter_cls, 1, init1);
  check(mrb_fixnum(mrb_funcall(&M, c2, "value", 0)) == 7, "optional step defaults to 1 when omitted");
  check(mrb_obj_is_instance_of(&M, c, counter_cls), "mrb_obj_new makes an instance of the native class");
  check(mrb_class(&M, c) == counter_cls, "mrb_class of the native instance is Counter");

  /* a block through mrb_yield: each with a Symbol block calls :value on each yielded Counter */
  out = mrb_funcall_with_block(&M, c, sym("each"), 0, nullptr, mrb_symbol_value(sym("value")));
  check(mrb_type(out) == MRB_TT_ARRAY && RARRAY_LEN(out) == 3, "each with a block yields three times");
  check(mrb_fixnum(mrb_ary_ref(&M, out, 2)) == 11, "each's yielded results are the Counter's value (11)");
  check(mrb_obj_equal(&M, mrb_funcall(&M, c, "each", 0), c), "each without a block returns self (mrb_block_given_p is false)");

  /* mrb_get_args with a String, and with a rest parameter */
  s = mrb_funcall(&M, c, "label", 1, mrb_str_new(&M, "a\0b", 3));
  check(RSTRING_LEN(s) == 9 && memcmp(RSTRING_PTR(s), "label:a\0b", 9) == 0, "s preserves embedded NUL bytes");
  s = mrb_funcall(&M, c, "label", 1, mrb_str_new_cstr(&M, "hi"));
  check(RSTRING_LEN(s) == 8 && memcmp(RSTRING_PTR(s), "label:hi", 8) == 0, "label(\"hi\") is \"label:hi\" (S)");
  /* a borrowed String (mrb_str_new_static): read in place, and a change copies its bytes first */
  {
    static const char rom[] = "rom bytes";
    mrb_value b = mrb_str_new_static(&M, rom, 9);
    check(RSTRING_PTR(b) == rom && RSTRING_LEN(b) == 9, "mrb_str_new_static keeps the bytes where they are");
    mrb_value l = mrb_funcall(&M, c, "label", 1, b);
    check(RSTRING_LEN(l) == 15 && memcmp(RSTRING_PTR(l), "label:rom bytes", 15) == 0, "a borrowed String reads as any other");
    mrb_str_cat(&M, b, "!", 1);
    check(RSTRING_LEN(b) == 10 && memcmp(RSTRING_PTR(b), "rom bytes!", 10) == 0 && RSTRING_PTR(b) != rom &&
              strcmp(rom, "rom bytes") == 0,
          "appending to a borrowed String copies its bytes and leaves them unchanged");
    mrb_value b2 = mrb_str_new_static(&M, rom, 9);
    mrb_str_resize(&M, b2, 3);
    check(RSTRING_LEN(b2) == 3 && memcmp(RSTRING_PTR(b2), "rom", 3) == 0 && RSTRING_PTR(b2) != rom &&
              strcmp(rom, "rom bytes") == 0,
          "resizing a borrowed String copies its bytes first");
  }
  sum = mrb_funcall(&M, c, "sum", 3, mrb_fixnum_value(1), mrb_fixnum_value(2), mrb_fixnum_value(3));
  check(mrb_fixnum(sum) == 6, "sum(1, 2, 3) is 6 (rest parameter)");
  sum = mrb_funcall(&M, c, "sum", 0);
  check(mrb_fixnum(sum) == 0, "sum() with no arguments is 0");

  /* a method table: rows name the methods, and a setter takes its argument */
  {
    mrb_value g = mrb_obj_new(&M, mrb_class_get(&M, "Gauge"), 0, nullptr);
    mrb_funcall(&M, g, "width=", 1, mrb_fixnum_value(12));
    check(mrb_fixnum(mrb_funcall(&M, g, "width", 0)) == 12, "table row width= then width reads 12");
    check(mrb_type(mrb_funcall(&M, g, "full?", 0)) == MRB_TT_TRUE, "table row full? is true at width 12");
  }

  /* a static table's rows */
  {
    RClass *meter = mrb_class_get(&M, "Meter");
    mrb_value g = mrb_obj_new(&M, meter, 0, nullptr);
    mrb_funcall(&M, g, "level=", 1, mrb_fixnum_value(7));
    check(mrb_fixnum(mrb_funcall(&M, g, "level", 0)) == 7, "ROM table rows level= then level read 7");
    check(mrb_fixnum(mrb_funcall(&M, g, "peak", 0)) == 2, "a name two rows of a ROM table have is the later row's");
    check(mrb_fixnum(mrb_funcall(&M, g, "reset", 0)) == 4, "a method defined after a ROM table replaces its row");
    check(mrb_fixnum(mrb_funcall(&M, g, "lvl", 0)) == 7, "mrb_define_alias copies a ROM table row");
    check(mrb_respond_to(&M, g, sym("level=")) && !mrb_respond_to(&M, g, sym("unit")),
          "a ROM table's rows are the class's instance methods");
    mrb_value u = mrb_funcall(&M, mrb_obj_value(meter), "unit", 0);
    check(RSTRING_LEN(u) == 2 && memcmp(RSTRING_PTR(u), "dB", 2) == 0, "a ROM table of the singleton class: Meter.unit");
  }

  /* data slots: an ivar the type names is a slot of its struct, read and written there; a VALUE slot is marked */
  {
    mrb_value sl = mrb_funcall(&M, mrb_obj_value(slots_cls), "make", 0);
    SlotsData *d = (SlotsData *)DATA_PTR(sl);
    mrb_iv_set(&M, sl, "@count", mrb_fixnum_value(42));
    check(d->count == 42, "a data slot @count is the struct's count (INT kind)");
    check(mrb_fixnum(mrb_iv_get(&M, sl, "@count")) == 42, "@count reads back as 42");
    mrb_iv_set(&M, sl, "@flag", mrb_true_value());
    check(d->flag != 0 && mrb_type(mrb_iv_get(&M, sl, "@flag")) == MRB_TT_TRUE, "a data slot @flag is the struct's bool (BOOL kind)");
    check(DATA_TYPE(sl) == &slots_type, "DATA_TYPE of a Slots is its type");
    mrb_iv_set(&M, sl, "@name", mrb_str_new_cstr(&M, "kept"));
    /* enough garbage to reuse the memory of anything the collector frees, then a collection and more garbage (the arena would
     * keep each string: nothing would be freed, and a collection at every allocation would mark all of them) */
    const int slots_ai = mrb_gc_arena_save(&M);
    for (int i = 0; i < 200000; i++) {
      mrb_str_new_cstr(&M, "garbage garbage garbage");
      mrb_gc_arena_restore(&M, slots_ai);
    }
    mrbbc_gc_collect();
    for (int i = 0; i < 200000; i++) {
      mrb_str_new_cstr(&M, "GARBAGE GARBAGE GARBAGE");
      mrb_gc_arena_restore(&M, slots_ai);
    }
    mrbbc_gc_collect();
    mrb_value kept = mrb_iv_get(&M, sl, "@name");
    check(RSTRING_LEN(kept) == 4 && memcmp(RSTRING_PTR(kept), "kept", 4) == 0,
          "a VALUE slot survives a collection (the type's mark keeps it)");
    mrb_iv_set(&M, sl, "@other", mrb_fixnum_value(5));
    check(mrb_fixnum(mrb_iv_get(&M, sl, "@other")) == 5, "an ivar the type does not name is an ordinary ivar");
  }

  /* Floats: "f" reads a Float or an Integer, and a Float comes back as one */
  {
    mrb_value f1 = mrb_funcall(&M, c, "scale", 1, mrb_float_value(&M, 1.25));
    check(mrb_type(f1) == MRB_TT_FLOAT && mrb_float(f1) == 2.5, "scale(1.25) is the Float 2.5");
    mrb_value f2 = mrb_funcall(&M, c, "scale", 1, mrb_fixnum_value(3));
    check(mrb_type(f2) == MRB_TT_FLOAT && mrb_float(f2) == 6.0, "scale(3) reads an Integer as a Float: 6.0");
    check(mrb_float(mrb_float_value(&M, -0.5)) == -0.5, "a Float's value round-trips through the runtime");
  }

  /* the collector's type counts: allocations grow with new strings, and a collection frees the garbage */
  {
    size_t live0[MRB_TT_MAXDEFINE], allocs0[MRB_TT_MAXDEFINE], live1[MRB_TT_MAXDEFINE], allocs1[MRB_TT_MAXDEFINE];
    mrb_gc_type_counts(&M, live0, allocs0);
    /* (the arena keeps what the layer hands out until it is restored, as mruby's does) */
    const int ai = mrb_gc_arena_save(&M);
    for (int i = 0; i < 1000; i++) mrb_str_new_cstr(&M, "counted garbage");
    mrb_gc_arena_restore(&M, ai);
    mrb_gc_type_counts(&M, live1, allocs1);
    check(allocs1[MRB_TT_STRING] >= allocs0[MRB_TT_STRING] + 1000, "the string allocation count grows by the strings made");
    mrbbc_gc_collect();
    mrb_gc_type_counts(&M, live1, allocs1);
    check(live1[MRB_TT_STRING] < live0[MRB_TT_STRING] + 1000, "a collection frees the garbage strings from the live count");
#if MRBBC_VALUE == 16
    /* the 16-byte layout holds a Float inline, not on the heap: the collector does not count it */
    check(allocs1[MRB_TT_FLOAT] == 0, "a Float is inline (not counted) in the 16-byte layout");
#elif MRBBC_FLONUM
    /* a flonum is its word: a Float with an object of its own (here one past the flonum range) is counted */
    {
      MV huge = MRBBC_NIL_INIT;
      double big = 1e300;
      long long bits;
      memcpy(&bits, &big, sizeof bits);
      mrbbc_flt_new(&huge, bits);
      mrb_gc_type_counts(&M, live1, allocs1);
      check(allocs1[MRB_TT_FLOAT] > 0, "a Float that has an object is counted by type");
    }
#else
    check(allocs1[MRB_TT_FLOAT] > 0, "Floats made earlier in the run are counted by type");
#endif
  }

  /* a class method, a module function, a constant */
  check(RSTRING_LEN(mrb_funcall(&M, mrb_obj_value(counter_cls), "version", 0)) == 3, "Counter.version (class method)");
  u = mrb_funcall(&M, mrb_obj_value(util_mod), "twice", 1, mrb_fixnum_value(21));
  check(mrb_fixnum(u) == 42, "Util.twice(21) is 42 (module function)");
  {
    MV cv, cls = mrb_obj_value(counter_cls);
    mrbbc_getmcnst(&cv, &cls, "VERSION");
    check(mrb_type(cv) == MRB_TT_STRING && RSTRING_LEN(cv) == 3, "Counter::VERSION is defined by mrb_define_const");
  }

  /* C data: a Box owns an int through mrb_data_object_alloc; DATA_PTR and mrb_data_get_ptr read it back */
  box = mrb_funcall(&M, mrb_obj_value(box_cls), "make", 1, mrb_fixnum_value(9));
  check(mrb_type(box) == MRB_TT_OBJECT, "Box.make(9) is an object of the native class");
  check(mrb_fixnum(mrb_funcall(&M, box, "payload", 0)) == 9, "Box#payload reads the C data (9)");
  check(DATA_PTR(box) != nullptr, "DATA_PTR of a Box is its pointer");
  check(mrb_data_check_get_ptr(&M, mrb_fixnum_value(1), &box_type) == nullptr, "a non-Box has no Box data");
  /* BORROWED_WALK: nfcx_each_borrowed reports a live borrowed String's bytes and a C data's pointer with its type */
  {
    static const char rom[] = "mapped bytes";
    struct Seen { const char *rom; void *box; int str, data; } seen = {rom, DATA_PTR(box), 0, 0};
    mrb_value b = mrb_str_new_static(&M, rom, 12);
    nfcx_each_borrowed(
        &M, [](const char *p, long n, void *ctx) { Seen *s = (Seen *)ctx; s->str += p == s->rom && n == 12; },
        [](void *ptr, const mrb_data_type *t, void *ctx) { Seen *s = (Seen *)ctx; s->data += ptr == s->box && t == &box_type; },
        &seen);
    check(seen.str == 1 && seen.data == 1, "nfcx_each_borrowed reports the borrowed String and the Box's data");
    check(RSTRING_PTR(b) == rom, "the walk leaves a borrowed String in place");
    /* mruby's NOFREE: a borrowed String's bytes stay valid, so a native may keep a pointer into them (lcf's mapped views) */
    check(RSTR_NOFREE_P(mrb_str_ptr(b)) && mrb_str_ptr(b)->as.heap.ptr == rom, "a borrowed String is NOFREE");
    check(!RSTR_NOFREE_P(mrb_str_ptr(mrb_str_new_cstr(&M, "own"))), "a String with its own bytes is not NOFREE");
  }
  {
    mrb_value raw = mrb_obj_value(mrb_obj_alloc(&M, MRB_TT_DATA, box_cls));
    check(DATA_PTR(raw) == nullptr && DATA_TYPE(raw) == nullptr, "a new data object has a null pointer and type");
    int *p1 = (int *)malloc(sizeof(int)), *p2 = (int *)malloc(sizeof(int));
    *p1 = 3;
    *p2 = 4;
    DATA_PTR(raw) = p1;
    mrb_data_init(raw, p1, &box_type);
    check(DATA_PTR(raw) == p1 && DATA_TYPE(raw) == &box_type, "mrb_data_init installs the type after a direct pointer write");
    free(p1);
    mrb_data_init(raw, p2, &box_type);
    mrbbc_gc_collect();
    check(mrb_fixnum(mrb_funcall(&M, raw, "payload", 0)) == 4, "reinitialization keeps the replacement data through GC");
  }
  /* the object's data field and DATA_PTR are one storage: a write to either is read through the other */
  {
    int *p1 = (int *)malloc(sizeof(int)), *p2 = (int *)malloc(sizeof(int));
    *p1 = 1;
    *p2 = 2;
    RData *rd = mrb_data_object_alloc(&M, box_cls, p1, &box_type);
    mrb_value rv = mrb_obj_value(rd);
    check(rd->data == DATA_PTR(rv) && (int *)DATA_PTR(rv) == p1, "the data field and DATA_PTR agree on the pointer");
    rd->data = p2;
    check((int *)DATA_PTR(rv) == p2, "a write to the data field is read through DATA_PTR");
    DATA_PTR(rv) = p1;
    check(rd->data == p1, "a write through DATA_PTR is in the data field");
  }
  check(box_releases == 0, "no Box is released while live");
  /* after the release check: the second Box is garbage once this block ends */
  {
    mrb_value two = mrb_funcall(&M, mrb_obj_value(box_cls), "make", 1, mrb_fixnum_value(2));
    check(mrb_fixnum(mrb_funcall(&M, box, "plus", 1, two)) == 11, "mrb_get_args \"d\" reads another Box's data (9 + 2)");
    check(mrb_fixnum(mrb_funcall(&M, box, "plus", 2, two, two)) == 13 &&
              mrb_fixnum(mrb_funcall(&M, box, "plus", 2, two, mrb_nil_value())) == 11,
          "mrb_get_args \"d!\" takes a Box or nil (NULL)");
  }

  third = mrb_ary_entry(out, -1);
  check(mrb_fixnum(third) == 11, "mrb_ary_entry with a negative index reads the last element");
  check(mrb_fixnum(mrb_hash_fetch(&M, mrb_hash_new(&M), mrb_fixnum_value(1), mrb_fixnum_value(4))) == 4,
        "mrb_hash_fetch returns the default for a missing key");

  {
    mrb_state *core = mrb_open_core();
    check(core != NULL && core->exc == NULL, "mrb_open_core allocates initialized state");
    core->gc.step_ratio = 200;
    core->gc.interval_ratio = 200;
    int arg = 41;
    mrb_bool failed = 1;
    mrb_value okv = mrb_protect_error(core, protect_ok, &arg, &failed);
    check(!failed && mrb_fixnum(okv) == 42, "mrb_protect_error returns body result when no error");
    mrb_value errv = mrb_protect_error(core, protect_raise, NULL, &failed);
    check(failed && !mrb_nil_p(errv), "mrb_protect_error catches raised error");
    RBasic *mesg = mrb_exc_ptr(errv)->mesg;
    check(mesg != NULL && mesg->tt == MRB_TT_STRING && strcmp(RSTRING_PTR(mrb_obj_value(mesg)), "protected failure") == 0,
          "mrb_exc_ptr->mesg exposes exception message");
    check(!MRB_EXC_EXIT_P(mrb_obj_ptr(errv)), "MRB_EXC_EXIT_P is false for RuntimeError");
    mrb_value nested_err = mrb_protect_error(core, protect_raise_nested, NULL, &failed);
    check(failed && !mrb_nil_p(nested_err), "mrb_protect_error catches nested Errno::ENOENT error");
    RBasic *nested_mesg = mrb_exc_ptr(nested_err)->mesg;
    check(nested_mesg != NULL && strcmp(RSTRING_PTR(mrb_obj_value(nested_mesg)), "missing file") == 0,
          "mrb_protect_error preserves message when falling back to StandardError");
    mrb_value reg = mrb_str_new_cstr(core, "pinned-by-gc-register");
    mrb_gc_register(core, reg);
    reg = mrb_nil_value();
    mrbbc_gc_collect();
    mrb_gc_unregister(core, mrb_nil_value());
    mrb_gv_set(core, mrb_intern_lit(core, "$compat_gv"), mrb_fixnum_value(77));
    MV gv_out = mrb_nil_value();
    mrbbc_getglobal(&gv_out, "$compat_gv");
    check(mrb_fixnum(gv_out) == 77, "mrb_gv_set sets runtime global");
    check(MRB_INT_MIN < 0 && MRB_INT_MIN < MRB_INT_MAX, "MRB_INT_MIN is defined and less than MRB_INT_MAX");
  {
    /* a C pointer kept in a value (RGSS::_display) reads back as that pointer */
    static int target;
    check(mrb_cptr(mrb_cptr_value(&M, &target)) == &target, "mrb_cptr of mrb_cptr_value is the pointer");
  }

    mrb_method_t sort_m = mrb_method_search(core, core->array_class, mrb_intern_lit(core, "sort!"));
    check(MRB_METHOD_FUNC_P(sort_m), "mrb_method_search finds Array#sort! as a C function");
    mrb_define_method(core, core->array_class, "_compat_sort!", MRB_METHOD_FUNC(sort_m), MRB_ARGS_NONE());
    mrb_method_t alias_m = mrb_method_search(core, core->array_class, mrb_intern_lit(core, "_compat_sort!"));
    check(MRB_METHOD_FUNC_P(alias_m) && MRB_METHOD_FUNC(alias_m) == MRB_METHOD_FUNC(sort_m),
          "mrb_define_method on core Array registers method searchable by mrb_method_search");

    MV pkg = mrb_nil_value(), pkg_tgt = mrb_nil_value(), nilv = mrb_nil_value(), nested_file = mrb_nil_value();
    mrbbc_module(&pkg, &nilv, "CompatPkg", &pkg_tgt);
    mrbbc_class(&nested_file, &pkg, &nilv, "File", &pkg);
    check(mrbbc_tag(&nested_file) == MRBBC_CLS, "nested CompatPkg::File class is allowed");
    {
      /* a nested class is its outer's constant, not a top-level one of its plain name */
      RClass *outer = nfcx_class_of_value(pkg);
      RClass *got = mrb_class_get_under_id(core, outer, mrb_intern_lit(core, "File"));
      check(strcmp(got->name, "CompatPkg::File") == 0 && mrbbc_obj_identity(&got->v) == mrbbc_obj_identity(&nested_file),
            "mrb_class_get_under_id(CompatPkg, :File) is CompatPkg::File");
    }

    MV obj_cls = mrb_nil_value(), err_cls = mrb_nil_value(), std_err = mrb_nil_value(), no_meth = mrb_nil_value();
    mrbbc_class(&obj_cls, &nilv, &nilv, "Object", &nilv);
    mrbbc_getconst(&std_err, "StandardError");
    mrbbc_class(&err_cls, &nilv, &std_err, "NameError", &nilv);
    mrbbc_class(&no_meth, &nilv, &err_cls, "NoMethodError", &nilv);
    check(mrbbc_tag(&obj_cls) == MRBBC_CLS && mrbbc_tag(&no_meth) == MRBBC_CLS,
          "reopening Object, NameError < StandardError, and NoMethodError < NameError succeed");
    free(core);
  }
  {
    /* mrb_get_args ':' keyword arguments (required, optional, rest, missing/unknown errors) and mrbbc_cls_word_init */
    RClass *kw_cls = mrb_define_class(&M, "KwNativeBox", M.object_class);
    auto kw_fn = [](mrb_state *mrb, mrb_value) -> mrb_value {
      mrb_int base = 0;
      const mrb_sym syms[2] = {mrb_intern_lit(mrb, "a"), mrb_intern_lit(mrb, "b")};
      mrb_value vals[2] = {mrb_nil_value(), mrb_nil_value()};
      mrb_value rest = mrb_nil_value();
      mrb_kwargs kw = {2, 1, syms, vals, &rest};
      mrb_get_args(mrb, "i:", &base, &kw);
      mrb_int a = mrb_as_int(mrb, vals[0]);
      mrb_int b = mrb_nil_p(vals[1]) ? 10 : mrb_as_int(mrb, vals[1]);
      return mrb_fixnum_value(base + a + b + (mrb_int)mrbbc_hash_size(&rest));
    };
    mrb_define_class_method(&M, kw_cls, "compute", kw_fn, MRB_ARGS_REQ(1) | MRB_ARGS_OPT(1));
    mrb_value h = mrb_hash_new(&M);
    mrb_hash_set(&M, h, mrb_symbol_value(mrb_intern_lit(&M, "a")), mrb_fixnum_value(5));
    mrb_hash_set(&M, h, mrb_symbol_value(mrb_intern_lit(&M, "extra")), mrb_fixnum_value(99));
    mrb_value r = mrb_funcall(&M, mrb_obj_value(kw_cls), "compute", 2, mrb_fixnum_value(20), h);
    check(mrb_fixnum(r) == 36, "mrb_get_args ':' extracts required/optional/rest kwargs");
    long cell = 0;
    mrbbc_cls_word_init(&cell, "KwNativeBox");
    check(cell != 0, "mrbbc_cls_word_init resolves C++-defined gem class");
    long missing_cell = 0;
    mrbbc_cls_word_init(&missing_cell, "NoSuchNativeClass");
    check(missing_cell == 0, "mrbbc_cls_word_init leaves unknown class cell 0");
  }
  {
    /* mrb_get_args post-rest arguments ("i*i") and frame-owned 'z' C-string copies */
    RClass *pr_cls = mrb_define_class(&M, "PostRestBox", M.object_class);
    auto pr_fn = [](mrb_state *mrb, mrb_value) -> mrb_value {
      mrb_int head = 0, tail = 0, rest_n = 0;
      mrb_value *rest = NULL;
      mrb_get_args(mrb, "i*i", &head, &rest, &rest_n, &tail);
      mrb_int sum = head + tail;
      for (mrb_int j = 0; j < rest_n; j++) sum += mrb_as_int(mrb, rest[j]);
      return mrb_fixnum_value(sum * 10 + rest_n);
    };
    auto z_fn = [](mrb_state *mrb, mrb_value) -> mrb_value {
      const char *a = NULL, *b = NULL;
      mrb_get_args(mrb, "zz", &a, &b);
      return mrb_fixnum_value((mrb_int)(strlen(a) + strlen(b)));
    };
    mrb_define_class_method(&M, pr_cls, "mix", pr_fn, MRB_ARGS_REQ(2) | MRB_ARGS_REST());
    mrb_define_class_method(&M, pr_cls, "zlen", z_fn, MRB_ARGS_REQ(2));
    mrb_value r1 = mrb_funcall(&M, mrb_obj_value(pr_cls), "mix", 2, mrb_fixnum_value(1), mrb_fixnum_value(9));
    check(mrb_fixnum(r1) == 100, "mrb_get_args 'i*i' with empty rest");
    mrb_value r2 = mrb_funcall(&M, mrb_obj_value(pr_cls), "mix", 4, mrb_fixnum_value(1), mrb_fixnum_value(2),
                               mrb_fixnum_value(3), mrb_fixnum_value(9));
    check(mrb_fixnum(r2) == 152, "mrb_get_args 'i*i' with non-empty rest and post arg");
    mrb_value s1 = mrb_str_new_lit(&M, "hello");
    mrb_value s2 = mrb_str_new_lit(&M, "world!");
    mrb_value rz = mrb_funcall(&M, mrb_obj_value(pr_cls), "zlen", 2, s1, s2);
    check(mrb_fixnum(rz) == 11, "mrb_get_args 'zz' returns valid NUL-terminated strings freed on frame pop");
  }
  *ret = mrb_nil_value();
}

static void exit_3(void *) {
  MV status = mrb_fixnum_value(3), r = mrb_nil_value();
  mrbbc_exit(&r, &status);
}

/* exit under mrbbc_run_status, caught as an embedder's protected call catches it, then raised on as a native method does */
static void exit_entry(MV *ret) {
  MrbbcCallError err;
  memset(&err, 0, sizeof err);
  check(!mrbbc_protect(exit_3, NULL, &err), "exit raises");
  mrb_value exc = nfcx_error_object(&M, &err);
  check(MRB_EXC_EXIT_P(mrb_obj_ptr(exc)), "MRB_EXC_EXIT_P is true for exit's exception");
  mrb_value std_err = mrb_nil_value(), base = mrb_nil_value(), hit = mrb_nil_value();
  mrbbc_getconst(&std_err, "StandardError");
  mrbbc_getconst(&base, "Exception");
  mrbbc_rescue_match(&hit, &exc, &std_err);
  check(!mrb_test(hit), "rescue => e does not take exit");
  mrbbc_rescue_match(&hit, &exc, &base);
  check(mrb_test(hit), "rescue Exception takes exit");
  *ret = mrb_nil_value();
  mrb_exc_raise(&M, exc);
}

int main(int argc, char **argv) {
  MV ret = {0};
  (void)argc;
  mrbbc_progname = argv[0];
  mrbbc_run(entry, &ret);
  MrbbcCallError err;
  check(mrbbc_run_status(exit_entry, &ret, &err) == MRBBC_RUN_EXIT, "exit's exception, raised again, ends the run as an exit");
  check(mrbbc_run_exit_status() == 3, "the exit keeps its status");
  if (gc_stress()) printf("collections during the run: %ld\n", mrbbc_gc_count());
  printf(failures ? "native gem milestone FAILED\n" : "native gem milestone OK\n");
  return failures ? 1 : 0;
}
