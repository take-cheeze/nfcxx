#include <ruby.h>

/* Each #if branch opens its own "if (...) {" and they share one closing brace, so the braces of the body balance only when one
 * branch is compiled. The converter does not know which (no --define), so the body cannot be replaced: an #error marks it. */
static void ub_check(long len, VALUE v)
{
#ifdef HAVE_UB_FAST
  if (len > 8) {
#else
  if (len > 4) {
#endif
    rb_raise(rb_eRangeError, "too long");
  }
}

static VALUE ub_m(VALUE self, VALUE v)
{
  ub_check(1, v);
  return Qnil;
}

void Init_api_unbalanced_if(void)
{
  VALUE mod = rb_define_module("UnbalancedIf");
  rb_define_module_function(mod, "m", ub_m, 1);
}
