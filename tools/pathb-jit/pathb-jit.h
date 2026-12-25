/* pathb-jit: Path B's IL compiled to machine code in memory, in this process (docs/notes/pathb-jit.md): tools/pathb-cg makes the
   assembly, tools/qbe-as the objects, and a loader puts them into memory. No child process, file or dlopen.

   One PathbJit holds the code of its units. Add them, link once, and its symbols are addresses. Any number of contexts may be in use in
   any number of threads, each in one thread at a time. */
#ifndef PATHB_JIT_H
#define PATHB_JIT_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif
#pragma GCC visibility push(default)

typedef struct PathbJit PathbJit;

/* Null: no memory. */
PathbJit *pathb_jit_new(void);
/* A unit of IL text, NAME in messages. 0, or -1 (no memory; after the link). Nothing of it is read yet. */
int pathb_jit_add_il(PathbJit *, const char *name, const char *text, size_t len);
/* Compiles the units (in several threads when there is enough to do: pathb_jit_threads) and loads their code. What they do not define is
   looked up with dlsym. 0; or -1, and pathb_jit_error says why: an error in the IL with the unit's name and the line. */
int pathb_jit_link(PathbJit *);
/* The address of a function or of data, exported or local to a unit; of a thread-local variable, the calling thread's one. Null: none. */
void *pathb_jit_sym(PathbJit *, const char *name);
/* Runs the units' constructors (`# pathb-startup .init_array`) and registers their destructors, between pathb_jit_link and the first use of
   the code. */
void pathb_jit_init(PathbJit *);
/* Runs the destructors that pathb_jit_init registered and those that the code registered with __cxa_atexit, the last first, as a dlclose
   does; they do not run again at exit. The caller promises that nothing uses the code or its data any more. 0, also when there are none;
   -1 (pathb_jit_error) when the code imports a function that registers a handler which cannot run early (atexit, on_exit, the destructor
   of a thread_local object): the context then has to live until the process exits. */
int pathb_jit_fini(PathbJit *);
/* A code cache in the directory DIR, which must exist; before any unit is added. pathb_jit_link takes the code from there that the same build
   of this library made of the same units, or keeps there what it compiled. The directory is kept within PATHB_JIT_CACHE_MAX bytes (K, M or G
   behind it; 0: no bound; 256M when it is not set): a write removes the files that were used least recently, down to 3/4 of the bound. Files
   that are not the cache's stay. 0 on success. */
int pathb_jit_cache(PathbJit *, const char *dir);
/* The same trimming, to MAX bytes, or (0) PATHB_JIT_CACHE_MAX. 0, or -1: DIR cannot be read. */
int pathb_jit_cache_trim(const char *dir, unsigned long long max);
/* How many functions the context has, and whether they came from the cache. */
size_t pathb_jit_functions(PathbJit *, int *cached);
/* At most so many threads compile (0, the default: one per processor, up to 4). */
void pathb_jit_threads(PathbJit *, int n);
/* Whether debuggers are told of the code (GDB's JIT interface), before pathb_jit_link. By default when PATHB_JIT_GDB=1 is in the environment, or
   the process is traced and it is not 0. */
void pathb_jit_gdb(PathbJit *, int on);
const char *pathb_jit_error(PathbJit *);
/* Frees the context and its code; after pathb_jit_init it does pathb_jit_fini first, and frees nothing when that refuses. */
void pathb_jit_free(PathbJit *);

#pragma GCC visibility pop
#ifdef __cplusplus
}
#endif
#endif
