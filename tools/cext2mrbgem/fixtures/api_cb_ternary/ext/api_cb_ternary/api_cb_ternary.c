#include <ruby.h>

/* A callback passed as `RTEST(blk) ? notify : NULL` to a function that only calls it or tests it (rinku's
 * autolink shape). The callee does not keep the pointer, so notify, which calls into Ruby, is converted. */
typedef void (*cb_fn_t)(const char *text, void *payload);

static void run_each(const char *text, cb_fn_t cb, void *payload)
{
	if (cb)
		cb(text, payload);
}

static void notify(const char *text, void *payload)
{
	VALUE v = rb_str_new_cstr(text);
	rb_funcall(*(VALUE *)payload, rb_intern("call"), 1, v);
}

static VALUE cb_each(VALUE self, VALUE blk, VALUE text)
{
	VALUE data = blk;
	run_each(StringValueCStr(text), RTEST(blk) ? notify : NULL, &data);
	return Qnil;
}

void Init_api_cb_ternary(void)
{
	VALUE mod = rb_define_module("CbTernary");
	rb_define_module_function(mod, "each", cb_each, 2);
}
