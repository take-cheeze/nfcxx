#include <ruby.h>
#include <ruby/io.h>

/* rb_io_set_nonblock on an IO argument (nio4r's selector puts its sockets in non-blocking mode the same way) */
static VALUE io_nonblock(VALUE self, VALUE io)
{
	rb_io_t *fptr;
	GetOpenFile(io, fptr);
	rb_io_set_nonblock(fptr);
	return Qnil;
}

void Init_api_io_nonblock(void)
{
	VALUE mod = rb_define_module("IoNonblock");
	rb_define_module_function(mod, "nonblock!", io_nonblock, 1);
}
