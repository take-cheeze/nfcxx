#include <ruby.h>
#include <ruby/io.h>

static VALUE io_path(VALUE self, VALUE io)
{
	rb_io_t *fptr;
	GetOpenFile(io, fptr);
	return fptr->pathv;
}

static VALUE io_fd(VALUE self, VALUE io)
{
	rb_io_t *fptr;
	GetOpenFile(io, fptr);
	return INT2NUM(fptr->fd);
}

void Init_api_io_field(void)
{
	VALUE mod = rb_define_module("ApiIoField");
	rb_define_module_function(mod, "path", io_path, 1);
	rb_define_module_function(mod, "fd", io_fd, 1);
}
