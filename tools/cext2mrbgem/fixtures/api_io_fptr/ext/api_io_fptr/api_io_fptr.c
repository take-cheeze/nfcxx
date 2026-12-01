#include <ruby.h>
#include <ruby/io.h>

/* GetOpenFile on an IO argument and the descriptor (nio4r's monitor.c reads fptr->fd the same way) */
static VALUE io_fd(VALUE self, VALUE io)
{
	rb_io_t *fptr;
	GetOpenFile(io, fptr);
	return INT2NUM(fptr->fd);
}

void Init_api_io_fptr(void)
{
	VALUE mod = rb_define_module("IoFptr");
	rb_define_module_function(mod, "fd", io_fd, 1);
}
