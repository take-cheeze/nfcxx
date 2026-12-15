/* The values of the Squirrel 3.2 subset the lowered IR (tools/squirrelbc/sq_lower.cpp) computes on, and the helpers the IR
 * calls for the slow paths. The layout is the IR's: 16 bytes, the tag (a Squirrel object type word, sqobject.h) at offset 0
 * and the payload at offset 8. An integer or a boolean is its value; a string, table or closure is a pointer to its object
 * (sqbcrt.c). Objects are reference counted (sqbcrt.c's header comment). */
#ifndef NFCXX_SQBCRT_H
#define NFCXX_SQBCRT_H

#include <stddef.h>
#include <stdint.h>

typedef struct SQV {
  uint32_t tag;
  uint32_t pad;
  int64_t i; /* integer, boolean (0 or 1), 0 for null, or the pointer of a string, table, closure or native closure */
} SQV;

/* sqobject.h's object type words (squirrel.h: OT_NULL, OT_INTEGER, OT_BOOL, OT_STRING, OT_TABLE, OT_CLOSURE,
 * OT_NATIVECLOSURE). */
#define SQBC_TAG_NULL 0x01000001u
#define SQBC_TAG_INTEGER 0x05000002u
#define SQBC_TAG_BOOL 0x01000008u
#define SQBC_TAG_FLOAT 0x05000004u
#define SQBC_TAG_STRING 0x08000010u
#define SQBC_TAG_TABLE 0x0A000020u
#define SQBC_TAG_ARRAY 0x08000040u
#define SQBC_TAG_CLOSURE 0x08000100u
#define SQBC_TAG_NATIVE 0x08000200u
#define SQBC_TAG_CLASS 0x08004000u
#define SQBC_TAG_INSTANCE 0x0A008000u

/* Helper operands: the Squirrel opcode numbers of the operator (sqopcodes.h), and CmpOP (CMP_G, CMP_GE, CMP_L, CMP_LE). */
#define SQBC_OP_ADD 0x11
#define SQBC_OP_SUB 0x12
#define SQBC_OP_MUL 0x13
#define SQBC_OP_DIV 0x14
#define SQBC_OP_MOD 0x15
#define SQBC_CMP_G 0
#define SQBC_CMP_GE 2
#define SQBC_CMP_L 3
#define SQBC_CMP_LE 4

/* The lowered program's entry point (sq_fn_0 of the main prototype; no closure). Every other prototype takes the closure
 * it runs for (its outer variables are read through it). */
void sq_fn_0(SQV *ret, SQV *base, const SQV *clo);

/* The dispatcher the IR defines: runs prototype FN (the index of the module's prototypes, main first) on the frame. */
void sq_dispatch(int fn, SQV *ret, SQV *frame, const SQV *clo);

/* Sets up the stack of NSLOTS values at BASE and the root table, which is the `this` of the main function (base[0]). */
void sqbc_rt_init(SQV *base, size_t nslots);
/* The main function starts: its frame at BASE has STACKSIZE values, and the callbacks it calls are built above them. */
void sqbc_rt_enter(SQV *base, int stacksize);

/* The helpers the IR calls. A runtime error prints `error: MESSAGE` on stdout and exits with status 1. */
void sqbc_rt_arith(int op, SQV *dst, SQV *a, SQV *b);
void sqbc_rt_neg(SQV *dst, SQV *a);
int sqbc_rt_compare(int op, SQV *a, SQV *b);
/* IsEqual (sqvm.cpp) of two values: 1 when equal. Floats and numbers of different types compare as floats. */
int sqbc_rt_equal(const SQV *a, const SQV *b);
/* NEWOBJ of a class: a class in dst, extending BASE when BASE is not NULL (it must be a class), with the class attributes
 * ATTRS (NULL: none, which is null). NEWSLOTA adds a member of a class (BSTATIC: the NEW_SLOT_STATIC_FLAG) with the member
 * attributes ATTRS (NULL when the NEW_SLOT_ATTRIBUTES_FLAG is not set); CALL of a class makes an instance (sqbc_rt_call). */
void sqbc_rt_newclass(SQV *dst, const SQV *base, const SQV *attrs);
void sqbc_rt_newslota(const SQV *self, const SQV *key, const SQV *val, int bstatic, const SQV *attrs);
/* GETBASE: the class that the running closure's class extends (CLO is the running closure), or null. */
void sqbc_rt_getbase(SQV *dst, const SQV *clo);
/* The float value of a float is zero (+0.0 or -0.0): IsFalse of a float. Only called for a float. */
int sqbc_rt_float_zero(const SQV *v);
void sqbc_rt_loadstr(SQV *dst, const char *s, int64_t len);
void sqbc_rt_newtable(SQV *dst);
/* NEWOBJ of an array: an empty array with room for RESERVE values. APPENDARRAY: VAL is appended to ARR. */
void sqbc_rt_newarray(SQV *dst, int reserve);
void sqbc_rt_append(const SQV *arr, const SQV *val);
/* CLOSURE_OP's default values: sqbc_rt_default_stash takes default parameter I (the value of its register, before the
 * closure register is set), and sqbc_rt_closure makes the closure with the NDEF values stashed. VARPARAMS: the prototype's
 * vararg flag. */
void sqbc_rt_default_stash(int i, const SQV *val);
void sqbc_rt_closure(SQV *dst, int fn, int nparams, int stacksize, const SQV *env, int nouters, int varparams, int ndef);
/* Binds outer variable IDX of the closure at dst: a local (the stack value SLOT of the creating frame), or the outer
 * variable SRC of the running closure CUR (the closure that creates it). */
void sqbc_rt_outer_local(SQV *dst, int idx, SQV *slot);
void sqbc_rt_outer_outer(SQV *dst, int idx, const SQV *cur, int src);
void sqbc_rt_getouter(SQV *dst, const SQV *clo, int idx);
void sqbc_rt_setouter(const SQV *clo, int idx, const SQV *val);
/* CLOSE: the outer variables of the stack from FROM on are closed (their values move into the outer objects). */
void sqbc_rt_close(SQV *from);
void sqbc_rt_get(SQV *dst, const SQV *self, const SQV *key, int root_fallback);
void sqbc_rt_set(const SQV *self, const SQV *key, const SQV *val, int root_fallback);
void sqbc_rt_newslot(const SQV *self, const SQV *key, const SQV *val);
void sqbc_rt_call(const SQV *callee, SQV *ret, SQV *frame, int nargs);

/* The text of a string value (NUL-terminated, the bytes of the Squirrel string). */
const char *sqbc_rt_text(const SQV *v);

/* The lowered code's register writes (sqbcrt.c, the reference counts): PUT stores an immediate (a tag and a payload) into DST,
 * MOVE copies SRC into DST, TAKE moves SRC (a scratch value, the rv of a Get) into DST and clears SRC, CLEAR releases a
 * slot. Each one gives DST its own holder of the value and releases the one it had. */
void sqbc_rt_put(SQV *dst, uint32_t tag, int64_t pay);
void sqbc_rt_move(SQV *dst, const SQV *src);
void sqbc_rt_take(SQV *dst, SQV *src);
void sqbc_rt_clear(SQV *slot);
void sqbc_rt_null(SQV *slot);
/* The end of a run: the stack, the root table and the pool are released, then the cycle collector frees the cycles left
 * (SQBC_GC=0 turns the collector off). */
void sqbc_rt_shutdown(void);

#endif /* NFCXX_SQBCRT_H */
