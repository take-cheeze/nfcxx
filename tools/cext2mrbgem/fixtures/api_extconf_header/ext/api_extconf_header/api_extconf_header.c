#include <ruby.h>
#include "extconf.h"

/* extconf.h is the build's configuration, written by running extconf.rb: it is not in the gem, and its defines are corpus flags */
#ifdef HAVE_FFI_PREP_CIF_VAR
#define HAS_VAR 1
#else
#define HAS_VAR 0
#endif

static VALUE has_var(VALUE self)
{
	(void)self;
	return INT2NUM(HAS_VAR);
}

void Init_api_extconf_header(void)
{
	VALUE mod = rb_define_module("ExtconfHeader");
	rb_define_module_function(mod, "has_var", has_var, 0);
}
