#include <ruby.h>

/* rb_enc_str_coderange on a string (the coderange the rinku gem tests for an invalid byte sequence) */
static VALUE broken_p(VALUE self, VALUE str)
{
	return rb_enc_str_coderange(str) == ENC_CODERANGE_BROKEN ? Qtrue : Qfalse;
}

static VALUE enc_name(VALUE self, VALUE str)
{
	return rb_str_new_cstr(rb_enc_name(rb_enc_get(str)));
}

void Init_api_enc_coderange(void)
{
	VALUE mod = rb_define_module("EncCoderange");
	rb_define_module_function(mod, "broken?", broken_p, 1);
	rb_define_module_function(mod, "name", enc_name, 1);
}
