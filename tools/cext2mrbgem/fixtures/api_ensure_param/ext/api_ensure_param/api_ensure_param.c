#include <ruby.h>

/* rb_ensure whose body is a function-pointer parameter (nio4r's NIO_Selector_synchronize shape). Both callbacks keep CRuby's
 * C shape: body_cb needs no state, and unlock_cb runs through the file-scope state (the global path). */
static VALUE unlock_cb(VALUE self)
{
	rb_funcall(self, rb_intern("unlock"), 0);
	return Qnil;
}

static VALUE body_cb(VALUE arg)
{
	return arg;
}

static VALUE run_ensured(VALUE (*func)(VALUE arg), VALUE arg, VALUE self)
{
	return rb_ensure(func, arg, unlock_cb, self);
}

static VALUE m_run(VALUE self, VALUE blk)
{
	return run_ensured(body_cb, blk, self);
}

void Init_api_ensure_param(void)
{
	VALUE mod = rb_define_module("EnsureParam");
	rb_define_module_function(mod, "run", m_run, 1);
}
