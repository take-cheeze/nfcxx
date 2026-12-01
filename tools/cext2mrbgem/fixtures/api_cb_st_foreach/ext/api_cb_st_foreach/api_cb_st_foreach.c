#include <ruby.h>
#include <st.h>

/* st_foreach calls its callback synchronously and does not keep it (raindrops' `st_foreach(t, c ? st_to_hash : st_AND_hash, rv)`):
 * both callbacks call into Ruby, and both arms are helpers of the gem. The Ruby array is a file-scope VALUE, not the callback's
 * argument: a VALUE passed through st_data_t and cast back is refused (the api_st_foreach_mrb fixture). */
static VALUE sink;

static int collect(st_data_t key, st_data_t value, st_data_t arg)
{
	rb_funcall(sink, rb_intern("push"), 1, rb_str_new_cstr("x"));
	return ST_CONTINUE;
}

static int collect_all(st_data_t key, st_data_t value, st_data_t arg)
{
	rb_funcall(sink, rb_intern("push"), 1, rb_str_new_cstr("y"));
	return ST_CONTINUE;
}

static VALUE tally(VALUE self, VALUE sel, VALUE out)
{
	st_table *t = st_init_numtable();
	sink = out;
	st_insert(t, 1, 2);
	st_foreach(t, RTEST(sel) ? collect : collect_all, 0);
	st_free_table(t);
	return out;
}

void Init_api_cb_st_foreach(void)
{
	VALUE mod = rb_define_module("CbStForeach");
	rb_define_module_function(mod, "tally", tally, 2);
}
