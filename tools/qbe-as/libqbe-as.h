/* qbe-as as a library, build/qbe-as/libqbe-as.so (scripts/qbe-as.rb --lib): x86-64 assembly text to an ELF object in
   memory. The library has its own C++ runtime inside and exports only this function, so a C host can dlopen it. */
#ifndef LIBQBE_AS_H
#define LIBQBE_AS_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* The object the system's assembler would write for TEXT (ELF, or Mach-O on macOS), for the caller to free(), its size in *N. 0: something in TEXT is not
   supported (or there is no memory), said in ERR with NAME and the line; another assembler may take it. Any number of
   threads may call it. */
unsigned char *qbe_as_object(const char *text, size_t len, const char *name, size_t *n, char *err, size_t nerr);
typedef unsigned char *(*QbeAsObject)(const char *, size_t, const char *, size_t *, char *, size_t);
#ifdef __cplusplus
}
#endif
#endif
