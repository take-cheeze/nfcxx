/* mini_racer_loader in a closed program: the gem's loader opens mini_racer_extension.so with dlopen (its symbols kept apart from the
 * process's own); here the extension is linked in, so MiniRacer::Loader.load does not read the path and runs the extension's Init. */
#include "ruby.h"
void Init_mini_racer_loader(void);
static VALUE loader_load(VALUE self, VALUE path) {
  (void)self;
  Check_Type(path, T_STRING);
  return rb_require("mini_racer_extension");
}
void Init_mini_racer_loader(void) {
  VALUE loader = rb_define_module_under(rb_define_module("MiniRacer"), "Loader");
  rb_define_singleton_method(loader, "load", loader_load, 1);
}
