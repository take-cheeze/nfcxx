#include <ruby.h>

/* A macro whose body has a refused use (rb_no_such_api_xyz has no entry in the API map): its expansions name the macro, not the
 * CRuby call, so each expansion fails with the macro's name and the reason in REFUSALS.txt. */
#define RM_WIDE(v) rb_no_such_api_xyz(v)

static VALUE rm_value(VALUE self, VALUE v)
{
	return ULONG2NUM(RM_WIDE(v));
}

void Init_api_refused_macro(void)
{
	VALUE mod = rb_define_module("RefusedMacro");
	rb_define_module_function(mod, "value", rm_value, 1);
}
