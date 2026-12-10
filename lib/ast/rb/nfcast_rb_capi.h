/* nfcast-rb's World behind a C interface (docs/notes/nfcast-rb.md, "Several modules and run-time definitions"), for a host
 * that is not built with the compiler of the World: nfcpoly's Ruby language (lib/poly/nfcpoly_rb.cpp) is compiled by nfcxx,
 * whose C++ objects and exceptions are not those of the system's C++ compiler. scripts/setup-poly-rb.rb builds this file
 * with the World, the interpreter and the mrbbc runtime into one shared library (build/poly-rb/libnfcrb.so), so the
 * library's C++ (and its standard library) stays inside it. The host uses the runtime's C functions (tests/mrbbc/runtime/
 * mrbrt.h, exported by the library) and these.
 *
 * Nothing here throws, and only nfcast_rb_send raises (the runtime's raise: a longjmp to the protection around it). */
#ifndef NFCAST_RB_CAPI_H
#define NFCAST_RB_CAPI_H

#include <stddef.h>

#include "mrbrt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* An error of an eval: the class of the exception ("SyntaxError" for source that does not parse, "ScriptError" for a
 * construct the compile refuses or a compile step that failed), its message (cut to fit), and the exception object when the
 * runtime made one (nil otherwise; not kept alive: register it to keep it past the next run). */
typedef struct NfcastRbError {
  char kind[96];
  char message[2048];
  int syntax;   /* the source does not parse */
  int compile;  /* the compile step failed */
  MV exception;
} NfcastRbError;

/* Start the process's World (one per process) and load its prelude. The compile step is MRBC_COMMAND (a shell command,
 * `ruby .../mrbc_rb`) and LOWER_PATH (an mrbbc_lower); NULL takes $NFCAST_RB_MRBC or $NFCAST_RB_LOWER, else the paths the
 * library was built with. 1 when the World runs (also when it already did), else 0 with the reason in err. */
int nfcast_rb_open(const char *mrbc_command, const char *lower_path, char *err, size_t errlen);
/* Compile SRC as the World's next module and run its top level (World::eval): 1 with its value in *ret, else 0 with the
 * error in *err. A raise in the top level is an error here; it does not raise. */
int nfcast_rb_eval(const char *src, size_t len, const char *filename, MV *ret, NfcastRbError *err);
/* recv.name(*argv) with the block *blk (NULL for none), unprotected (World::send): a program or native method of the name,
 * else the runtime's builtin. A raise inside goes on to the protection around the call. */
void nfcast_rb_send(const MV *recv, const char *name, long argc, const MV *argv, const MV *blk, MV *ret);
/* A collection now, as a run of its own (the collector runs only inside a run): the objects nothing holds are freed and
 * their release callbacks run. */
void nfcast_rb_collect(void);

#ifdef __cplusplus
}
#endif

#endif
