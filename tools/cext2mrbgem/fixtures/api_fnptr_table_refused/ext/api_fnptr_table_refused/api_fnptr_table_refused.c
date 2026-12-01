#include <ruby.h>
/* A helper that needs the state (rb_str_dup) stored in a table whose element type is a function-pointer typedef. The
 * table is called from a function with no state in scope (plain_apply, which no registered method reaches), so the
 * typedef cannot take mrb and the helper's use in the table is refused, not threaded. */
static VALUE mFnptrTable;
typedef VALUE (*Conv)(VALUE);
static VALUE conv_str(VALUE v) { return rb_str_dup(v); }
static Conv conv_table[] = { conv_str };
static VALUE plain_apply(VALUE v) { return conv_table[0](v); }
static VALUE fnt_run(VALUE self, VALUE v) { return rb_str_dup(v); }
void Init_api_fnptr_table_refused(void) {
    mFnptrTable = rb_define_module("FnptrTableRefused");
    rb_define_module_function(mFnptrTable, "run", fnt_run, 1);
}
