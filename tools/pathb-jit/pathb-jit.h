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
/* Before the first unit: each exported function is reached through a slot, so that pathb_jit_update can give it other code. A call of it
   from the units' code, a pointer to it and pathb_jit_sym all have the address of a stub, which jumps to what the slot holds. With 2 the functions
   that a unit does not export have a slot too: no other unit can give them other code, but pathb_jit_tier can. A function's address says nothing
   of where its code is then: code that looks for a return address behind the address of a static function does not find it. */
void pathb_jit_slots(PathbJit *, int on);
/* After pathb_jit_link: one more unit, compiled and loaded now. It may name what the earlier units export. An exported function of it that an
   earlier unit exports as well is new code for that function, which needs pathb_jit_slots: one store to the slot, and every later call runs the new
   code; a frame that is in the old code stays there. Other threads may run the code meanwhile. What else an earlier unit has defined, the
   unit may define weakly (the earlier one is used) and not otherwise. After pathb_jit_init its constructors run here.
   The unit's number (1 or more), or -1 (pathb_jit_error), and then nothing has changed. */
int pathb_jit_update(PathbJit *, const char *name, const char *text, size_t len);
/* Frees a unit of pathb_jit_update: its code, data, unwind tables and what a debugger was told, after its destructors. The caller promises that
   no thread is in its code and that no address of its code or data is kept (the address of a function that an earlier unit exported is not one).
   0; or -1 (pathb_jit_error), and it stays: a slot of an earlier unit has its code, or a later unit names something that it exports. */
int pathb_jit_remove(PathbJit *, int unit);
/* The same for every unit that exports no name of its own and whose code no slot has any more: what pathb_jit_update replaced. How many went. */
int pathb_jit_collect(PathbJit *);
/* How many units of pathb_jit_update there are, and (BYTES, if not null) the memory of all code and data of the context. */
size_t pathb_jit_units(PathbJit *, size_t *bytes);
/* A profile of the code that is compiled from now on (before the first unit, or between units of pathb_jit_update); PERIOD 0: none.
   Each function has a count, which starts at PERIOD and goes down by one at each entry; with PATHB_JIT_LOOPS also at the end of each round
   of a loop. When it is used up, the code calls HOT with the function's name (as pathb_jit_sym takes it), and goes on when HOT returns:
   with a count of what HOT returns, or (0) without another call for this function. With PATHB_JIT_SITES a function also records what its
   indirect calls call: SITES has one entry for each of its first 16, in the order of the IL: the last callee (null: none yet) and how many
   times the callee was not the one before, the first call included.
   Nothing is locked: threads lose counts, and HOT may run in several threads at once, in the thread of the code, which may call the context's
   functions from there (pathb_jit_update) one thread at a time. HOT must not throw. */
typedef struct {
  void *callee;
  unsigned long long changes;
} PathbJitSite;
typedef long long (*PathbJitHot)(void *user, const char *function, const PathbJitSite *sites, size_t n);
enum { PATHB_JIT_LOOPS = 1, PATHB_JIT_SITES = 2 };
void pathb_jit_profile(PathbJit *, long long period, int what, PathbJitHot hot, void *user);
/* The name that a unit exports ADDRESS under (a function with a slot: its stub's), or null. */
const char *pathb_jit_name(PathbJit *, void *address);
/* Compiles the exported function NAME (with pathb_jit_slots(j, 2) also one that is not, as pathb_jit_sym finds it) again and gives it the new
   code, as pathb_jit_update does (it needs pathb_jit_slots, and the profile on when the function's unit was compiled: its IL is kept then). The
   new code has no counts. With SIZE above 0 its calls of functions of its unit that have at most SIZE instructions and blocks are inlined, two
   levels deep, and a call of a temporary that the profile saw one such callee of (PATHB_JIT_SITES) becomes a test for that callee and its inlined
   code. When an inlined function gets other code from pathb_jit_update, NAME goes back to the code that it had. The unit's number, or -1
   (pathb_jit_error). pathb_jit_tier_stats: how many functions, inlined calls and tests so far. With a code cache (pathb_jit_cache) the code comes
   from there when the same function of the same unit was compiled again with the same SIZE, the same callees seen and the same functions changed:
   pathb_jit_tier_cached says how often, the continuations of pathb_jit_osr included. */
int pathb_jit_tier(PathbJit *, const char *name, int size);
void pathb_jit_tier_stats(PathbJit *, size_t *functions, size_t *calls, size_t *guards);
size_t pathb_jit_tier_cached(PathbJit *);
/* On-stack replacement, before the first unit; SIZE below 0: none. It needs the profile with PATHB_JIT_LOOPS. The count is then tested at the start
   of each round of a loop as well. When it runs out there, the frame leaves the counting code: the library compiles the function's continuation
   at that block (the function from that block on, without counts, with the inlining of pathb_jit_tier and SIZE), the frame calls it with its
   live values and returns what it returns. HOT is not called then, but at the function's next entry. A function that cannot be left (variadic,
   a structure or a vector as its result, room on the stack that is not a constant, setjmp, its frame's address) has no such test: its loops
   count as without this. The continuations are units of the context: pathb_jit_collect frees those that no frame is given any more, pathb_jit_remove those of
   the unit that it frees. With it the code may call the library from any thread, so the context's other functions may be called while code runs,
   one thread at a time as before. pathb_jit_osr_stats: continuations made, refused, and frames that left. */
void pathb_jit_osr(PathbJit *, int size);
void pathb_jit_osr_stats(PathbJit *, size_t *made, size_t *refused, size_t *entered);
/* All of that by itself, before the first unit: pathb_jit_slots(j, 2), a profile, pathb_jit_osr, and pathb_jit_tier for each function whose count runs out,
   with a period and a size that were chosen by measuring (docs/notes/pathb-jit.md, "By itself"). No HOT is called; pathb_jit_profile after it sets
   another period. With THREAD not 0 a thread of the context compiles, and the code goes on in what it has until that is done; pathb_jit_fini and
   pathb_jit_free, and the exit of the process, wait for what it is at. A child of fork has no such thread: nothing more is compiled again there, and it
   must not call the library on the context. 0, or -1 (pathb_jit_error). */
int pathb_jit_auto(PathbJit *, int thread);
const char *pathb_jit_error(PathbJit *);
/* Frees the context and its code; after pathb_jit_init it does pathb_jit_fini first, and frees nothing when that refuses. */
void pathb_jit_free(PathbJit *);

#pragma GCC visibility pop
#ifdef __cplusplus
}
#endif
#endif
