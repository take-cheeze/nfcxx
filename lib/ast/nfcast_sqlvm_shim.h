/* nfcast's SQLite bytecode machine: the C side (docs/notes/ast.md, "SQLite bytecode").
 *
 * lib/ast/nfcast_sqlvm_shim.c is SQLite itself (the amalgamation that scripts/setup-sqlvm.sh generates, with nfcsqExec1, a copy of
 * the bytecode interpreter that runs one instruction) plus these functions, which give lib/ast/nfcast_sqlvm.cpp what it needs of a
 * prepared statement's internals: its program, with the registers each instruction reads and writes; the start and the end of a
 * run as sqlite3_step does them; one instruction run by SQLite's own code; and the registers (aMem) read and written as values.
 * The C++ machine keeps the registers as nfcast values and runs the common instructions itself; SQLite runs the others. */
#ifndef NFCAST_SQLVM_SHIM_H
#define NFCAST_SQLVM_SHIM_H

/* No #include "sqlite3.h": the shim includes this header before the amalgamation, which must define sqlite3.h itself (its
 * sqlite3_version[] is behind the header's guard). The prototypes name the structures. */

#ifdef __cplusplus
extern "C" {
#endif

struct sqlite3_stmt;
struct sqlite3_value;

/* What nfcsqExec1 keeps between instructions (the locals of sqlite3VdbeExec that outlive one instruction). */
struct nfcsq_carry {
  int iCompare;
  unsigned colCacheCtr;
  unsigned char resetSchemaOnFault;
  unsigned long long frame_steps; /* instructions run inside sub-programs (triggers, foreign key actions), summed */
  /* Between two instructions of the program (not of a sub-program): go on with the instruction at PC? The caller syncs the registers
   * for it and says yes when it is SQLite's to run too. Null: one instruction per call. */
  int (*cont)(void *ctx, int pc);
  void *ctx;
  void *frame0; /* the statement's frame when the call started (nfcsq_step1 sets it) */
  /* The bytes of a count build (docs/notes/ast.md, "The SQL machine"); unused otherwise. */
  unsigned long long lb, sb; /* loaded and stored, added by nfcsq_count and by sub; the caller takes them */
  void (*sub)(void *vdbe, const void *op, struct nfcsq_carry *carry); /* before each instruction of a sub-program: nfcsq_count_sub */
  const void *sub_prev; /* the sub-program instruction sub saw last */
};

/* A register's value as the C++ side sees it. TEXT and BLOB point into the register (valid until it changes). CLEARED is the NULL
 * that OP_Null with P1 makes (it compares unequal to another NULL under SQLITE_NULLEQ). EXOTIC is anything else: an aggregate
 * accumulator, a value with a subtype or a pointer, a RowSet, a zero-filled blob, a REAL kept as an integer, an undefined register;
 * the C++ side never holds one, it leaves the instruction to SQLite. */
enum { NFCSQ_NULL = 0, NFCSQ_INT = 1, NFCSQ_REAL = 2, NFCSQ_TEXT = 3, NFCSQ_BLOB = 4, NFCSQ_CLEARED = 5, NFCSQ_EXOTIC = 6 };
typedef struct nfcsq_val {
  int type;
  long long i;
  double r;
  const char *z;
  int n;
} nfcsq_val;

/* The instructions the C++ side runs itself (when the operands are of the kinds it handles; otherwise SQLite runs them too). */
enum {
  NFCSQ_K_GENERIC = 0, /* SQLite runs it */
  NFCSQ_K_GOTO, NFCSQ_K_GOSUB, NFCSQ_K_RETURN, NFCSQ_K_INITCO, NFCSQ_K_ENDCO, NFCSQ_K_YIELD,
  NFCSQ_K_INTEGER, NFCSQ_K_INT64, NFCSQ_K_REAL, NFCSQ_K_STRING, NFCSQ_K_NULL, NFCSQ_K_VARIABLE,
  NFCSQ_K_MOVE, NFCSQ_K_COPY, NFCSQ_K_SCOPY, NFCSQ_K_INTCOPY, NFCSQ_K_RESULTROW,
  NFCSQ_K_CONCAT, NFCSQ_K_ADD, NFCSQ_K_SUB, NFCSQ_K_MUL, NFCSQ_K_DIV, NFCSQ_K_REM,
  NFCSQ_K_BITAND, NFCSQ_K_BITOR, NFCSQ_K_SHL, NFCSQ_K_SHR, NFCSQ_K_BITNOT, NFCSQ_K_ADDIMM, NFCSQ_K_MUSTBEINT, NFCSQ_K_REALAFF,
  NFCSQ_K_EQ, NFCSQ_K_NE, NFCSQ_K_LT, NFCSQ_K_LE, NFCSQ_K_GT, NFCSQ_K_GE, NFCSQ_K_ELSEEQ, NFCSQ_K_JUMP,
  NFCSQ_K_AND, NFCSQ_K_OR, NFCSQ_K_ISTRUE, NFCSQ_K_NOT, NFCSQ_K_IF, NFCSQ_K_IFNOT, NFCSQ_K_ISNULL, NFCSQ_K_NOTNULL,
  NFCSQ_K_ZEROORNULL, NFCSQ_K_IFPOS, NFCSQ_K_IFNOTZERO, NFCSQ_K_DECRJZ, NFCSQ_K_FUNCTION, NFCSQ_K_NOOP,
  NFCSQ_K_COUNT_ /* the number of kinds */
};

/* P5 bits of the comparisons (checked against SQLite's own macros in the shim). */
#define NFCSQ_JUMPIFNULL 0x10
#define NFCSQ_NULLEQ 0x80

/* One instruction of the program. The register sets are what the instruction reads (before SQLite runs it, those of them that the
 * C++ side changed are written back to aMem) and writes (after it ran, the C++ side reads them again when it next needs them):
 * up to three ranges [lo, hi] each; nr or nw == -1 means every register. */
typedef struct nfcsq_op {
  int kind;
  int opcode;
  int p1, p2, p3;
  unsigned p5;
  long long i64;         /* Int64: the value; Real: the bits */
  const char *z;         /* String8, String: P4 (stays valid while the statement lives) */
  int zn;                /* its length */
  int text_cmp;          /* the comparisons: text against text may be compared by memcmp here (BINARY, no numeric affinity) */
  void *fn;              /* Function, PureFunc: the function (xSFunc) and its user data, and the number of arguments */
  void *fn_data;
  int argc;
  int nr, nw;
  int r_lo[3], r_hi[3], w_lo[3], w_hi[3];
  const char *name;      /* the opcode's name */
} nfcsq_op;

/* The program of ST: *OPS (free with nfcsq_prog_free) of *NOP instructions, *NMEM registers (aMem[0 .. nmem]), *NVAR parameters.
 * Returns SQLITE_OK, or SQLITE_ERROR with *REFUSE naming what the machine does not run (a static string): an EXPLAIN statement, a
 * database whose text encoding is not UTF-8, OP_Program (a trigger or a foreign key action, which runs a sub-program in its own
 * registers). */
int nfcsq_prog(struct sqlite3_stmt *st, nfcsq_op **ops, int *nop, int *nmem, int *nvar, const char **refuse);
void nfcsq_prog_free(nfcsq_op *ops);

/* The start of a run, as sqlite3_step does it for a statement that is not running yet (enters the connection's mutex, which
 * nfcsq_end leaves; resets a statement that ran to its end). SQLITE_OK, or an error code (SQLITE_SCHEMA: expired, reprepare). */
int nfcsq_begin(struct sqlite3_stmt *st);
/* Runs the instruction at PC with SQLite's own code, and the ones after it while CARRY->cont agrees (a sub-program, which OP_Program
 * enters, runs to its end). NFCSQ_STEPPED_RC with *NEXT set; SQLITE_DONE (it halted); SQLITE_ROW (an
 * OP_ResultRow, which the C++ side normally runs itself); SQLITE_ERROR (the statement was aborted: nfcsq_errmsg, nfcsq_rc). */
#define NFCSQ_STEPPED_RC 1000
int nfcsq_step1(struct sqlite3_stmt *st, struct nfcsq_carry *carry, int pc, int *next);
/* Halt 0 0: the end of a program that ran past its last instruction. SQLITE_DONE or SQLITE_ERROR. */
int nfcsq_halt0(struct sqlite3_stmt *st);
/* An error found by the C++ side (a type mismatch, an error of a script function): aborts the statement as SQLite aborts it. */
void nfcsq_fail(struct sqlite3_stmt *st, int rc, const char *msg);
/* The end of a run: what sqlite3_step does after the program halted, then sqlite3_reset; leaves the mutex. Returns the result of
 * sqlite3_reset. */
int nfcsq_end(struct sqlite3_stmt *st, int rc);
/* The statement's result code and error message after an SQLITE_ERROR (p->rc, p->zErrMsg or the connection's message). */
int nfcsq_rc(struct sqlite3_stmt *st);
const char *nfcsq_errmsg(struct sqlite3_stmt *st);
/* sqlite3Reprepare: a new program for the same SQL (after SQLITE_SCHEMA). SQLITE_OK or an error (the message is the connection's). */
int nfcsq_reprepare(struct sqlite3_stmt *st);
/* Has sqlite3_interrupt been called on the connection. */
int nfcsq_interrupted(struct sqlite3_stmt *st);

/* Register REG (aMem[REG]) as a value; EXOTIC when it is not one of the plain kinds (see above). */
void nfcsq_get(struct sqlite3_stmt *st, int reg, nfcsq_val *out);
/* The same for a result column: what sqlite3_column_* would give (a subtype is dropped, a REAL kept as an integer is a REAL, a
 * pointer is NULL, a zero-filled blob is expanded). Never EXOTIC. */
void nfcsq_get_result(struct sqlite3_stmt *st, int reg, nfcsq_val *out);
/* Stores V in register REG (text and blobs are copied). */
void nfcsq_set(struct sqlite3_stmt *st, int reg, const nfcsq_val *v);

/* Adds to CARRY the record, column and key bytes of the program's instruction at PC: AFTER 0, before SQLite runs it (what it is
 * given: the keys, arguments and the row it deletes), its registers written back; AFTER 1, what it read or wrote. */
void nfcsq_count(struct sqlite3_stmt *st, int pc, int after, struct nfcsq_carry *carry);
/* The same for the instructions of sub-programs (triggers, foreign key actions): for nfcsq_carry::sub. */
void nfcsq_count_sub(void *vdbe, const void *op, struct nfcsq_carry *carry);

/* For a function (sqlite3_value*) as an nfcsq_val (EXOTIC never: like nfcsq_get_result). */
void nfcsq_value(struct sqlite3_value *v, nfcsq_val *out);

#ifdef __cplusplus
}
#endif

#endif
