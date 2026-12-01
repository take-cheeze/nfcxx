#include <ruby.h>

/* The same ternary argument, but the callee keeps the pointer in a file-scope variable: the callback must be refused. */
typedef void (*cb_fn_t)(const char *text, void *payload);

static cb_fn_t saved;

static void remember(cb_fn_t cb)
{
	saved = cb;
}

static void notify(const char *text, void *payload)
{
	VALUE v = rb_str_new_cstr(text);
	rb_funcall(*(VALUE *)payload, rb_intern("call"), 1, v);
}

static VALUE cb_keep(VALUE self, VALUE blk)
{
	remember(RTEST(blk) ? notify : NULL);
	return Qnil;
}

void Init_api_cb_ternary_kept(void)
{
	VALUE mod = rb_define_module("CbTernaryKept");
	rb_define_module_function(mod, "keep", cb_keep, 1);
}
