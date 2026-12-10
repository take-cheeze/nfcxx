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
/* what qbemir_gdb_addx adds to qbemir_gdb_add's object, each part optional (0):
   - ehf: a whole .eh_frame section as the code's unwinder has it (nehf bytes, without its zero word, at its own
     address in memory: its pointers may be pc-relative), put first in the object's .eh_frame;
   - lines: a .debug_line of nline rows (a code address, a file by its index in files, a line), in order of address
     within each function; a row's line holds up to the next row of the function, or to the function's end */
typedef struct QbemirGdbLine { uintptr_t addr; uint32_t file, line; } QbemirGdbLine;
typedef struct QbemirGdbExtra {
	const unsigned char *ehf;
	size_t nehf;
	const char *const *files;
	size_t nfile;
	const QbemirGdbLine *lines;
	size_t nline;
} QbemirGdbExtra;
void *qbemir_gdb_addx(size_t n, const char *const *name, uint8_t *const *code, const size_t *len,
                      const unsigned char *const *frame, const QbemirGdbExtra *x);
void qbemir_gdb_remove(void *);

/* ---- assembly text loaded in process ---- */
typedef struct AsmObj AsmObj;
/* assemble text (cc -c; the object is kept in cachedir, when given, under a hash of the text) and load it: its
   undefined symbols are looked up with look(arg, name), then dlsym; its .eh_frame (from .cfi_* directives) is
   registered with the unwinder. gdb: register its functions (and that .eh_frame) with GDB's JIT interface. 0 with a
   message in err on failure */
AsmObj *asmobj_load(const char *text, size_t len, const char *cachedir, void *(*look)(void *, const char *), void *arg,
                    int gdb, char *err, size_t nerr);
/* a symbol the object defines (local ones too: the helpers are local or weak) */
void *asmobj_sym(AsmObj *, const char *name);
void asmobj_free(AsmObj *);

#endif
