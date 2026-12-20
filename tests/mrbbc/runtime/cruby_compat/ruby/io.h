/* CRuby's ruby/io.h over the mrbbc runtime: IO objects through their Ruby methods. An IO's C struct is only its descriptor:
 * GetOpenFile makes an rb_io_t of the object's fileno (a fresh one per call, so it lives as long as the block that
 * made it). The runtime's IO has no descriptor of its own to select on, so an extension that waits on one raises. */
#ifndef NFCX_CRUBY_IO_H
#define NFCX_CRUBY_IO_H
#include "ruby.h"
#include "ruby/encoding.h" /* CRuby's ruby/io.h includes it: zlib.c names rb_encoding with only <ruby.h> and <ruby/io.h> */
#ifdef __cplusplus
extern "C" {
#endif
typedef struct rb_io { int fd; } rb_io_t;
#define GetOpenFile(obj, fp) ((fp) = &(rb_io_t){ .fd = rb_io_descriptor(obj) })
int rb_io_descriptor(VALUE io);
void rb_io_set_nonblock(rb_io_t *fptr);
void rb_eof_error(void) __attribute__((noreturn));
VALUE rb_io_getbyte(VALUE io);
VALUE rb_io_gets(VALUE io);
VALUE rb_io_close(VALUE io);
VALUE rb_io_flush(VALUE io);
VALUE rb_io_print(int argc, const VALUE *argv, VALUE out);
VALUE rb_io_addstr(VALUE io, VALUE str);
VALUE rb_io_printf(int argc, const VALUE *argv, VALUE out);
VALUE rb_file_open_str(VALUE fname, const char *modestr);
#define RB_WAITFD_IN 1
#define RB_WAITFD_PRI 2
#define RB_WAITFD_OUT 4
#ifdef __cplusplus
}
#endif
#endif
