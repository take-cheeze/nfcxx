#include <ruby.h>

/* a refused statement in Init (the fatal-error class: the fork has no exception class of that name): it is dropped as a no-op, and the gem loads */
void
Init_api_init_drop(void)
{
    VALUE c = rb_define_class("InitDrop", rb_cObject);
    (void)rb_eFatal;
}
