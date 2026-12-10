/* qbemir's ELF pieces (qbemir-elf.c), for qbemir.c only: GDB's JIT interface, and the object of a unit's assembly text
   (Path B's inline asm helpers, `# pathb-text`), assembled by the system's assembler and loaded in process. */
#ifndef QBEMIR_ELF_H
#define QBEMIR_ELF_H

#include <stddef.h>
#include <stdint.h>

/* ---- GDB's JIT interface ---- */
/* whether functions should be registered with a debugger: QBEMIR_GDB=1 (or 0) in the environment, else whether one
   traces this process (asked once) */
int qbemir_gdb_wanted(void);
/* an in-memory ELF object naming n functions (name, code, len), registered with __jit_debug_register_code; 0 if it
   could not be made. frame[i], when not 0, is the .eh_frame entries (a CIE, an FDE with absolute addresses, a zero
   word) qbemir registered for the function, copied in for the debugger's unwinder; a function without them is
   described as a leaf (the return address at the stack pointer throughout). With frame 0 there is no .eh_frame: the
   debugger analyses the prologues. */
void *qbemir_gdb_add(size_t n, const char *const *name, uint8_t *const *code, const size_t *len,
                     const unsigned char *const *frame);
void qbemir_gdb_remove(void *);

/* ---- assembly text loaded in process ---- */
typedef struct AsmObj AsmObj;
/* assemble text (cc -c; the object is kept in cachedir, when given, under a hash of the text) and load it: its
   undefined symbols are looked up with look(arg, name), then dlsym. gdb: register its functions with GDB's JIT
   interface. 0 with a message in err on failure */
AsmObj *asmobj_load(const char *text, size_t len, const char *cachedir, void *(*look)(void *, const char *), void *arg,
                    int gdb, char *err, size_t nerr);
/* a symbol the object defines (local ones too: the helpers are local or weak) */
void *asmobj_sym(AsmObj *, const char *name);
void asmobj_free(AsmObj *);

#endif
