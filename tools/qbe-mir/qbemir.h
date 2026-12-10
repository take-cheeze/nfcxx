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
/* on: functions with exception tables (C++ landing pads) are translated without them, as with -fno-exceptions where
   nothing throws. MIR's code has no unwind information, so an exception that reaches a frame of it ends the program
   (std::terminate). Off by default: such functions are refused. Applies to the units added after it. */
void qbemir_eh_terminate(QbeMir *, int on);
/* A unit of QBE IL text. 0 on success; otherwise -1 and qbemir_error says why (nothing of the unit is kept). */
int qbemir_add_il(QbeMir *, const char *name, const char *text, size_t len);
/* A unit of C, compiled by c2mir into the same context (MIR's own C front end; for test drivers). */
int qbemir_add_c(QbeMir *, const char *name, const char *text, size_t len);
/* Load and link every unit added. lazy: each function is compiled on its first call (otherwise all now).
   Undefined symbols are looked up with dlsym in this process. */
int qbemir_link(QbeMir *, int lazy);
/* The address of a function or data object after qbemir_link: an exported one, or a local one of any unit. */
void *qbemir_sym(QbeMir *, const char *name);
/* Run the IL units' constructors (Path B's `# pathb-startup .init_array` functions) and register their destructors
   (`.fini_array`) with atexit, after qbemir_link and before the program's main. */
void qbemir_init(QbeMir *);
/* (After qbemir_init, or once the code has registered anything with atexit or __cxa_atexit, as C++ static objects do,
   the context must live until the process exits: qbemir_free frees the code those handlers are in.) */
/* The MIR text of every module (before qbemir_link). */
void qbemir_dump(QbeMir *, FILE *);
const char *qbemir_error(QbeMir *);
void qbemir_free(QbeMir *);

#ifdef __cplusplus
}
#endif
#endif
