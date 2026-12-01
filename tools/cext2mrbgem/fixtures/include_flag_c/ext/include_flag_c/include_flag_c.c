#include <ruby.h>
#include "../side/side_impl.c"

static VALUE side_get(VALUE self)
{
	return INT2NUM(side_value());
}

void Init_include_flag_c(void)
{
	VALUE mod = rb_define_module("IncludeFlagC");
	rb_define_module_function(mod, "get", side_get, 0);
}
