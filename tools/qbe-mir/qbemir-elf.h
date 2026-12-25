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

/* ---- for the object loaders (qbemir-asm.c) ---- */
/* the text's object file, to free(), its size in *n; 0 with a message in err */
unsigned char *asm_assemble(const char *text, size_t len, const char *cachedir, size_t *n, char *err, size_t nerr);
void asm_err(char *err, size_t nerr, const char *fmt, ...);
/* the assembler's own options (in a shell command line; qbemir-<arch>.c) */
extern const char qarch_asm_cc[];

/* ---- per target (qbemir-<arch>.c, qbemir-arch.h) ---- */
#ifndef __APPLE__   /* (there qbemir-macho.c has all of the above) */
#include <elf.h>
extern const unsigned qarch_elf_machine;   /* e_machine of the debugger's objects and of the assembler's */
extern const char qarch_elf_name[];        /* for messages */
/* MIR's prologue at code: its length, or 0 when the code does not start with it (GDB's rules start after it) */
size_t qarch_prologue(const uint8_t *code);
/* the CIE (after its length and id) of the FDEs that describe a function without unwind tables as a leaf */
extern const unsigned char qarch_leafcie[];
extern const size_t qarch_leafcielen;
/* the inline asm object: the bytes of a stub for a far call */
extern const size_t qarch_asm_stubsize;
/* the stubs and GOT slots a relocation of this type may need; whether it reaches an (undefined, not function)
   symbol by a 32-bit displacement from the code, so the mapping is asked for near it; the bytes it changes */
void qarch_asm_count(unsigned type, size_t *nstub, size_t *ngot);
int qarch_asm_near(unsigned type);
size_t qarch_asm_relsize(unsigned type);
/* one relocation applied, rel[r] of a section loaded at base: S its symbol's address, func whether the symbol is a
   function. 0, or -1 with a message in err */
typedef struct AsmRel {
	unsigned char *mem;   /* the mapping: the stubs at mem + stubs, the GOT slots at mem + got */
	size_t stubs, got, nst, ngt;
	Elf64_Rela *rel;      /* the section's relocations */
	size_t nrel;
	unsigned char *base;  /* the section they apply to */
	uintptr_t *addr;      /* each symbol's address */
	size_t nsym;
	int64_t *val;         /* by relocation, a value the target keeps (riscv64: a HI20's, for its LO12), when has[r] */
	char *has;
	char *err;
	size_t nerr;
} AsmRel;
int qarch_asm_reloc(AsmRel *c, size_t r, int64_t S, const char *nm, int func);
#endif

#endif
