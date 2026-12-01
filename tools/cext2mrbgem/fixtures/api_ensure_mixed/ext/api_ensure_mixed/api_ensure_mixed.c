#include <ruby.h>

/* rb_ensure whose body is a function-pointer parameter (nio4r's NIO_Selector_synchronize shape). The body and the
 * ensure callback keep CRuby's C shape; run_ensured is called with body_cb, which needs the state (rb_funcall), so it
 * runs through the file-scope state (the global path). The ensure callback unlock_cb also needs the state. */
static VALUE unlock_cb(VALUE self)
{
	rb_funcall(self, rb_intern("unlock"), 0);
	return Qnil;
}

static VALUE body_cb(VALUE arg)
{
	return rb_funcall(arg, rb_intern("call"), 0);
}

static VALUE run_ensured(VALUE (*func)(VALUE arg), VALUE arg, VALUE self)
{
	return rb_ensure(func, arg, unlock_cb, self);
}

static VALUE m_run(VALUE self, VALUE blk)
{
	return run_ensured(body_cb, blk, self);
}

void Init_api_ensure_mixed(void)
{
	VALUE mod = rb_define_module("EnsureMixed");
	rb_define_module_function(mod, "run", m_run, 1);
}
