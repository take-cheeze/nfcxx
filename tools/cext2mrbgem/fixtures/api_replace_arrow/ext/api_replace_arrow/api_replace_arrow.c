#include <ruby.h>

/* --replace with an OLD that has '=' (an assignment): OLD=>NEW splits at the '=>' */
static VALUE ra_value(VALUE self, VALUE v)
{
	int x = 0;
	x = NUM2INT(v) + 1;
	return INT2NUM(x);
}

void Init_api_replace_arrow(void)
{
	VALUE mod = rb_define_module("ReplaceArrow");
	rb_define_module_function(mod, "value", ra_value, 1);
}
