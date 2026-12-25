/* qbemir: QBE IL compiled to machine code in memory by MIR (https://github.com/vnmakarov/mir), in this process:
   no assembler, no linker, no dlopen. docs/notes/qbe-mir.md.

   One QbeMir is one MIR context. Add QBE IL units (and, for tests and drivers, C units through c2mir), then link
   once; symbols are then addresses of machine code or data. QBE's parser keeps global state, so IL units are added
   from one thread at a time (one QbeMir at a time). */
#ifndef QBEMIR_H
#define QBEMIR_H

#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct QbeMir QbeMir;

/* opt: MIR's optimization level (0..3; 2 is MIR's default). Null when MIR cannot be set up. */
QbeMir *qbemir_new(int opt);
/* A unit of QBE IL text. 0 on success; otherwise -1 and qbemir_error says why (nothing of the unit is kept). With a
   code cache (qbemir_cache) the unit is only kept and hashed: it is parsed at qbemir_link, and only when the cache has
   no image for the context, so an error in it is qbemir_link's. */
int qbemir_add_il(QbeMir *, const char *name, const char *text, size_t len);
/* A unit of C, compiled by c2mir into the same context (MIR's own C front end; for test drivers). */
int qbemir_add_c(QbeMir *, const char *name, const char *text, size_t len);
/* Load and link every unit added. lazy: each function is compiled on its first call (otherwise all now).
   Undefined symbols are looked up with dlsym in this process. */
int qbemir_link(QbeMir *, int lazy);
/* The address of a function or data object after qbemir_link: an exported one, or a local one of any unit. A
   thread-local object's is its address in the calling thread (as dlsym gives it). */
void *qbemir_sym(QbeMir *, const char *name);
/* Run the IL units' constructors (Path B's `# pathb-startup .init_array` functions) and register their destructors
   (`.fini_array`) with atexit, after qbemir_link and before the program's main. */
void qbemir_init(QbeMir *);
/* Runs the destructors qbemir_init registered and those the code registered with __cxa_atexit (C++ static objects),
   newest first, as a dlclose would; they do not run again at exit. The caller promises that nothing will use the code
   or its data again (no pointer to them is left, no thread is in them). 0 on success, also when there is nothing to
   run; -1 (qbemir_error says why) when the code imports a way to register a handler that cannot be run early (atexit,
   on_exit, a thread_local object's destructor): its context must then live until the process exits. */
int qbemir_fini(QbeMir *);
/* A code cache in directory dir (which must exist), set before any unit is added: qbemir_link puts the machine code
   saved there for the same units (same text, order, optimization level and qbemir build) in place of compiling it, and
   saves the code it compiles. The code is made relocatable, which costs a little speed (no address in an immediate).
   With lazy linking the functions compiled later are saved by qbemir_cache_save (call it before the process exits),
   which also has MIR compile the functions not called yet so that the file holds the whole image; eager linking saves
   at once. The code tiering made for hot sljit functions is saved too. 0 on success.
   The directory is kept within a bound, QBEMIR_CACHE_MAX bytes (K, M or G suffix; 0 for none; default 256 MiB): each
   write deletes the least recently used cache files (by mtime; a hit refreshes it hourly) past it, down to 3/4 of it.
   Only the cache's own files are deleted; other files in dir are not touched. */
int qbemir_cache(QbeMir *, const char *dir);
/* Write the cache file if this process compiled code it did not have, then keep dir within its bound. 0 on success or
   nothing to write. */
int qbemir_cache_save(QbeMir *);
/* Trim the cache directory dir as a write does: to max bytes, or (max 0) QBEMIR_CACHE_MAX's bound. 0, or -1 when dir
   cannot be read. */
int qbemir_cache_trim(const char *dir, unsigned long long max);
/* How many functions qbemir_link took from the cache (MIR's and sljit's), and how many MIR compiled into it. */
void qbemir_cache_stats(QbeMir *, size_t *loaded, size_t *made);
/* After qbemir_link with a cache: 1 when the whole context came from the cache file's image (no unit parsed or
   translated, no MIR module, nothing compiled), else 0; *parsed, the units parsed and translated; *tiered, the
   functions whose tiered code (MIR's, made for a hot sljit function by an earlier run) came from the cache. */
int qbemir_cache_whole(QbeMir *, size_t *parsed, size_t *tiered);
/* Describe each function's code to a debugger through GDB's JIT interface (__jit_debug_register_code), so that a
   backtrace names the functions and a breakpoint by name finds them; set before qbemir_link. On by default when
   QBEMIR_GDB=1 is in the environment or a debugger traces the process (QBEMIR_GDB=0: off); otherwise nothing is done. */
void qbemir_gdb(QbeMir *, int on);
/* The sljit baseline tier (docs/notes/qbe-mir.md, "sljit tier"), set before any unit is added (or QBEMIR_TIER=sljit in
   the environment at qbemir_new): each function sljit can take is compiled by sljit when its unit is added, with no
   optimization, and the rest by MIR as usual; hot ones are compiled again by MIR as they run (qbemir_tierup). 0 on
   success. */
int qbemir_sljit(QbeMir *, int on);
/* How many functions sljit compiled, how many it left to MIR, and its time (ms). */
void qbemir_sljit_stats(QbeMir *, size_t *made, size_t *refused, double *ms);
/* Tiering from the sljit tier to MIR (docs/notes/qbe-mir.md, "sljit tier", "Tiering"), set before any unit is added:
   an sljit function whose entries and loop iterations reach count is compiled by MIR (at the context's level) in the
   thread that runs it, and every later call runs MIR's code. 0: no tiering (sljit's code only). The default is
   QBEMIR_TIERUP from the environment at qbemir_new, or 100000. 0 on success. */
int qbemir_tierup(QbeMir *, long count);
/* Tiering in the background, set before any unit is added: on (1), a hot function is compiled by a helper thread of
   the context while the thread that ran it goes on in sljit's code, and calls run MIR's code once it is made (the
   thread is stopped by qbemir_free). The default is QBEMIR_TIERBG from the environment at qbemir_new, or off. 0 on
   success. */
int qbemir_tierbg(QbeMir *, int on);
/* How many functions tiering compiled with MIR so far (in the background: those finished), and its time (ms). */
void qbemir_tier_stats(QbeMir *, size_t *tiered, double *ms);
/* On-stack replacement (docs/notes/qbe-mir.md, "On-stack replacement"), with tiering, set before any unit is added:
   on (1), an sljit frame whose count runs out at the end of a loop calls the function's continuation at that block,
   made by MIR then, and returns its result, so the rest of that call runs MIR's code (2: the function itself is
   made then as well, not at its next entry). The default is QBEMIR_OSR from the environment at qbemir_new, or off.
   0 on success. */
int qbemir_osr(QbeMir *, int on);
/* How many continuations on-stack replacement made, how many it refused or failed to make (the frame went on in
   sljit's code), how many frames entered one, and the time making them took (ms). */
void qbemir_osr_stats(QbeMir *, size_t *made, size_t *refused, size_t *entered, double *ms);
/* What the sljit tier's profile did in those tier-ups (docs/notes/qbe-mir.md, "Profile-guided tier-up"): the calls of
   the unit's own functions inlined into hot functions, and the hot functions that had some (QBEMIR_TIERINLINE=N in
   the environment: a callee of at most N IL instructions is inlined, 0 for none); the indirect calls that test for
   the target the sljit code saw and inline it (QBEMIR_TIERDEVIRT=0: none, and the sljit code records no targets);
   the hot functions with a version for the values their integer arguments had, entered through a test of the
   arguments (only with QBEMIR_TIERVALUES=1: off by default, and the sljit code then samples no arguments). */
void qbemir_prof_stats(QbeMir *, size_t *inlined, size_t *inlfns, size_t *devirt, size_t *versions);
/* The MIR text of every module (before qbemir_link). */
void qbemir_dump(QbeMir *, FILE *);
const char *qbemir_error(QbeMir *);
/* Frees the context and its code. After qbemir_init it runs qbemir_fini first; if that refuses, it frees nothing (the
   handlers would run freed code at exit), and the context stays until the process exits. */
void qbemir_free(QbeMir *);

#ifdef __cplusplus
}
#endif
#endif
