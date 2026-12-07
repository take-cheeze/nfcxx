/* A C11 gem called through the same registry and argument frames as C++ gems. */
#include <mruby.h>
#include <mruby/string.h>
#include <mruby/variable.h>

static mrb_value initialize(mrb_state *mrb, mrb_value self) {
  mrb_value s;
  mrb_get_args(mrb, "S", &s);
  mrb_iv_set(mrb, self, mrb_intern_lit(mrb, "@c_text"), s);
  return self;
}

static mrb_value slice(mrb_state *mrb, mrb_value self) {
  mrb_int start, len;
  mrb_get_args(mrb, "ii", &start, &len);
  mrb_value s = mrb_iv_get(mrb, self, mrb_intern_lit(mrb, "@c_text"));
  mrb_value result = mrb_str_byte_subseq(mrb, s, start, len);
  return mrb_funcall(mrb, result, "to_str", 0);
}

static mrb_value cstream_len(mrb_state *mrb, mrb_value self) {
  mrb_value s = mrb_iv_get(mrb, self, mrb_intern_lit(mrb, "@c_text"));
  return mrb_fixnum_value(RSTRING_LEN(s));
}

static mrb_value cstream_half(mrb_state *mrb, mrb_value self) {
  (void)self;
  return mrb_float_value(mrb, mrb_as_float(mrb, mrb_get_arg1(mrb)) * 0.5);
}

void native_c_gem_init(mrb_state *mrb) {
  RClass *c = mrb_define_class(mrb, "CStream", mrb->object_class);
  const mrb_mt_entry methods[] = {
    { initialize, mrb_intern_lit(mrb, "initialize"), MRB_ARGS_REQ(1) },
    { slice, mrb_intern_lit(mrb, "slice"), MRB_ARGS_REQ(2) }
  };
  MRB_MT_INIT_ROM(mrb, c, methods);
  mrb_define_method(mrb, c, "length", cstream_len, MRB_ARGS_NONE());
  mrb_define_alias(mrb, c, "size", "length");
  RClass *cmod = mrb_define_module(mrb, "CMathMod");
  mrb_define_module_function(mrb, cmod, "half", cstream_half, MRB_ARGS_REQ(1));
  mrb_define_class_under(mrb, cmod, "Err", E_STANDARD_ERROR);
  RClass *io = mrb_define_class(mrb, "IO", mrb->object_class);
  mrb_define_const(mrb, io, "SEEK_SET", mrb_fixnum_value(0));
}
