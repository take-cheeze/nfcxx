#include <ruby.h>

/* A VALUE used as a C truth value (the hint macro, or a ?: condition) is refused: the fork's VALUE is a struct. An integer
 * condition is converted, and memcpy (declared by CRuby's ruby.h in the original) gets its header. */
typedef struct {
	VALUE name;
	int count;
} vt_state;

static VALUE vt_check(VALUE self, VALUE obj)
{
	vt_state st;
	char buf[4];
	memcpy(buf, "abc", 4);
	st.name = obj;
	st.count = 1;
	if (RB_UNLIKELY(st.name))
		st.count = 2;
	if (RB_UNLIKELY(st.count))
		st.count = 3;
	return st.name ? st.name : Qnil;
}

void Init_api_value_truth(void)
{
	VALUE mod = rb_define_module("ValueTruth");
	rb_define_module_function(mod, "check", vt_check, 1);
}
