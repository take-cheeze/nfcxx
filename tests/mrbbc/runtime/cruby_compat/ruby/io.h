/* CRuby's ruby/io.h over the mrbbc runtime: IO objects through their Ruby methods; there is no rb_io_t (an IO's C struct) */
#ifndef NFCX_CRUBY_IO_H
#define NFCX_CRUBY_IO_H
#include "ruby.h"
#ifdef __cplusplus
extern "C" {
#endif
void rb_eof_error(void) __attribute__((noreturn));
VALUE rb_io_getbyte(VALUE io);
VALUE rb_io_gets(VALUE io);
VALUE rb_io_close(VALUE io);
VALUE rb_io_flush(VALUE io);
VALUE rb_io_print(int argc, const VALUE *argv, VALUE out);
#define RB_WAITFD_IN 1
#define RB_WAITFD_PRI 2
#define RB_WAITFD_OUT 4
#ifdef __cplusplus
}
#endif
#endif
