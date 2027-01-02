/* mrbrt: the runtime of the mruby bytecode producer (tools/mrbbc). A register is an MV, in one of three layouts that the
 * lowering and this runtime agree on (mrbbc_lower --value=..., MRBBC_VALUE here; docs/notes/mrbbc-pathb.md, "Values"):
 *   MRBBC_VALUE 8 (the default): a 64-bit word. An integer of the small range (63 bits) is (i << 1) | 1, a symbol is
 *     (index << 3) | 2, false, nil and true are the words 0, 4 and 20 (CRuby's), most Floats are a word ending in 110 (FLONUM
 *     below), and any other value is the address of an object,
 *     whose header holds its tag. An integer outside the small range is a boxed object of tag MRBBC_INT.
 *   MRBBC_VALUE 4: the same with a 32-bit word (31-bit small integers). On a 64-bit host the objects are in an arena below
 *     2 GB, so their addresses fit.
 *   MRBBC_VALUE 16: the tag byte at offset 0 and an int64 (or a pointer) at offset 8.
 * Integers are exact to 64 bits in every layout. The rest of the runtime reads and makes values only through the accessors
 * at the top of mrbrt.c (tag_of, int_of, ptr_of, int_value, ...); never through the fields of MV.
 *
 * The heap values are strings, arrays, hashes, objects, classes, closures and boxed integers. A symbol is the index of its
 * interned name (a static string of the module). Heap objects are collected by a mark-and-sweep collector (mrbrt.c, "the
 * collector"): the program runs under mrbbc_run.
 *
 * The helpers do what the VM does for the cases the producer does not inline: integer, string, array and symbol
 * operators with mruby's rules, indexing, the methods of SEND0, and the error exits. Strings are byte strings (this
 * build of mruby has no UTF-8 character handling, so size and [] count bytes). An integer past 64 bits is a Bignum (an
 * MBig, its magnitude in 32-bit limbs, collected like any object): + - * / % << >> & | ^ and the comparisons are exact on
 * it, as they are in mruby. Power and the Bignum-to-Float conversions beyond the double range still raise
 * NotImplementedError, see docs/notes/mrbbc-pathb.md. */
#ifndef MRBBC_MRBRT_H
#define MRBBC_MRBRT_H

#include <stdint.h>

/* An enumerator that scripts/mrbbc-used-builtins.rb's header makes this macro: a builtin code no call passes. It keeps its place in
 * its enum; the runtime's sources, after this header, see a value no code has, so a `case` or a comparison of it is dropped. (A
 * range of the used codes alone would not do: the compiler keeps the cases between them.) */
#define MRBBC_UNUSED_CODE(name, n) MRBBC_UNUSED_##name = n
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

/* MRBBC_HOST_IO=1: the runtime's file, directory, environment and child process calls go to the host layer of
 * mrbrt_uv.h: link one backend, mrbrt_uv.c (libuv), mrbrt_posix.c (POSIX calls), or your own with mrbrt_host_default.c
 * for what it does not define. MRBBC_LIBUV is the older name of the same switch. */
#if defined(MRBBC_HOST_IO) && !defined(MRBBC_LIBUV)
#define MRBBC_LIBUV MRBBC_HOST_IO
#endif

enum mrbbc_tag {
  MRBBC_NIL = 0,
  MRBBC_FALSE = 1,
  MRBBC_TRUE = 2,
  MRBBC_INT = 3,
  MRBBC_STR = 4,
  MRBBC_ARY = 5,
  MRBBC_SYM = 6,
  MRBBC_BLK = 7,
  MRBBC_OBJ = 8, /* an instance of a class the program defines (the int64 is its MObj) */
  MRBBC_CLS = 9, /* a class the program defines, or Object (the int64 is its MClass) */
  MRBBC_HASH = 10, /* a hash: the keyword arguments of a call, and the kdict of a method with keyword parameters */
  MRBBC_FOREIGN = 11, /* an opaque host reference; its release callback runs when collected */
  MRBBC_FLT = 12, /* a Float: an object holding the double in the word layouts, the double's bits in the int64 of the 16-byte one */
  MRBBC_REGEXP = 13, /* a Regexp: its compiled Onigmo pattern (the Ruby syntax), its source and its flags (1, 2, 4) */
  MRBBC_MATCH = 14, /* a MatchData: a copy of the subject and the byte range of each group */
  MRBBC_RANGE = 15, /* an integer/nil bounded Range; endpoints are traced values */
  MRBBC_BIG = 16, /* an Integer past 64 bits: its MBig (the sign and the limbs), collected */
  MRBBC_CPX = 17, /* a Complex: its real and imaginary parts (Integers or Floats), collected */
  MRBBC_TIME = 18 /* a Time: its instant and its zone mode, collected */
};

#ifndef MRBBC_VALUE
#define MRBBC_VALUE 8
#endif
#ifdef __cplusplus
/* the truth of a value (mrb_test): not nil and not false (mrbrt.c) */
int mrbbc_truthy_ptr(const void *v);
#define MRBBC_MV_TRUTH explicit operator bool() const { return mrbbc_truthy_ptr(this) != 0; }
#else
#define MRBBC_MV_TRUTH
#endif
#if MRBBC_VALUE == 16
typedef struct MV {
  uint8_t tag;
  int64_t i;
  MRBBC_MV_TRUTH
} MV;
#elif MRBBC_VALUE == 8 || MRBBC_VALUE == 4
#if MRBBC_VALUE == 8
#define MRBBC_WORD uint64_t
#define MRBBC_SWORD int64_t
#else
#define MRBBC_WORD uint32_t
#define MRBBC_SWORD int32_t
#endif
typedef struct MV {
  MRBBC_WORD w;
  MRBBC_MV_TRUTH
} MV;
/* CRuby's words for false, nil and true (special_consts.h): the zero word is false, as a CRuby VALUE's is */
#define MRBBC_W_FALSE 0u
#define MRBBC_W_NIL 4u
#define MRBBC_W_TRUE 20u
#else
#error "MRBBC_VALUE is 16, 8 or 4"
#endif
/* FLONUM (MRBBC_VALUE 8 only; -DMRBBC_FLONUM=0 turns it off, with mrbbc_lower --no-flonum): most Floats are the word itself,
 * with no object. Such a word ends in the bits 110, and a Symbol's word is then (index << 3) | 2 (without FLONUM,
 * (index << 2) | 2). With t = the double's bits - (896 << 52), the Float is a word when bits 60..62 of t are zero (an
 * exponent of -127 .. 128): the word is (t rotated left by four) | 6, and the bits are (the word rotated right by four)
 * + MRBBC_FLONUM_ADD. Any other Float (0.0, -0.0, huge, tiny, subnormal, infinite, NaN) is an object, as without FLONUM. */
#ifndef MRBBC_FLONUM
#define MRBBC_FLONUM (MRBBC_VALUE == 8)
#endif
#if MRBBC_FLONUM && MRBBC_VALUE != 8
#error "MRBBC_FLONUM needs MRBBC_VALUE 8"
#endif
/* a word is a Symbol's when (w & MRBBC_SYM_MASK) == 2, and its index is w >> MRBBC_SYM_SHIFT */
#if MRBBC_FLONUM
#define MRBBC_SYM_MASK 7u
#define MRBBC_SYM_SHIFT 3
#define MRBBC_FLONUM_BIAS 0x3800000000000000ull /* 896 << 52 */
#define MRBBC_FLONUM_ADD 0xd800000000000000ull  /* MRBBC_FLONUM_BIAS - (6 << 60), the tag rotated */
#else
#define MRBBC_SYM_MASK 3u
#define MRBBC_SYM_SHIFT 2
#endif
typedef char mrbbc_mv_size[sizeof(MV) == MRBBC_VALUE ? 1 : -1];
/* A static initializer of nil (a static MV is the zero word otherwise, which is false in the word layouts, as in CRuby) */
#if MRBBC_VALUE == 16
#define MRBBC_NIL_INIT {MRBBC_NIL, 0}
#else
#define MRBBC_NIL_INIT {MRBBC_W_NIL}
#endif

/* A lowered program calls the one of these that its lowering's value of FLONUM names (the runtime defines that one alone) */
void mrbbc_abi_flonum(void);
void mrbbc_abi_boxed_flt(void);

/* dst = the integer i: a boxed one when i is outside the small range of the layout (the lowering calls it for a constant
 * or a result past that range). */
void mrbbc_int_new(MV *dst, long long i);
/* dst = the Float whose bits (IEEE 754 binary64) are bits: a Float constant of the program (LOADL). */
void mrbbc_flt_new(MV *dst, long long bits);
void mrbbc_flt_lit(MV *dst, MV *cell, long long bits);
void mrbbc_flt_box(MV *dst, double d);
void mrbbc_flt_send0(MV *dst, double d, int m);
/* the bits (IEEE 754 binary64) of a Float: the inverse of mrbbc_flt_new */
long long mrbbc_flt_bits(const MV *v);
/* the live and ever-allocated object counts of each mrb_vtype (13 entries, mruby's order), from the collector */
void mrbbc_gc_type_counts(size_t *live, size_t *allocs);
int mrbbc_int_read(const MV *value, int64_t *out);
/* mrbbc_int_read with no call for an Integer that is in the value itself (the small range of a word layout): for a
 * native's loop over an Array of them. */
static inline int mrbbc_int_read_here(const MV *value, int64_t *out) {
#if MRBBC_VALUE == 8 || MRBBC_VALUE == 4
  if (value->w & 1) {
    *out = (int64_t)((MRBBC_SWORD)value->w >> 1);
    return 1;
  }
#endif
  return mrbbc_int_read(value, out);
}
long long mrbbc_int_require(const MV *value);
/* Host call boundary; ordinary Ruby execution still reports uncaught errors and exits. */
/* The record sits in the frame of every function with a rescue, and in the stack of each protect: a small target shrinks the
 * two buffers (a longer class name or message is cut) and tells the lowering their sum, --call-error-bytes. */
#ifndef MRBBC_ERROR_KIND_BYTES
#define MRBBC_ERROR_KIND_BYTES 96
#endif
#ifndef MRBBC_ERROR_MESSAGE_BYTES
#define MRBBC_ERROR_MESSAGE_BYTES 256
#endif
typedef struct MrbbcCallError { char kind[MRBBC_ERROR_KIND_BYTES], message[MRBBC_ERROR_MESSAGE_BYTES]; MV exception; } MrbbcCallError;
typedef char mrbbc_call_error_size[sizeof(MrbbcCallError) == MRBBC_ERROR_KIND_BYTES + MRBBC_ERROR_MESSAGE_BYTES + MRBBC_VALUE ? 1 : -1];
int mrbbc_protect(void (*body)(void *), void *data, MrbbcCallError *error);
/* The lowering's rescue with --gc-split (mrb_lower.cpp's err_slot): the record is a slot of one pointer, NULL until a raise gives
 * it a malloc'd record that the frame's exit (or a raise past it) frees. */
int mrbbc_protect_p(void (*body)(void *), void *data, MrbbcCallError **slot);
void mrbbc_rescue_class_p(MV *dst, MrbbcCallError **slot);
void mrbbc_reraise_p(MrbbcCallError **slot) __attribute__((noreturn));
/* Method-level rescue (the lowering's protected region, mrb_lower.cpp): EXCEPT loads the class of the error mrbbc_protect
 * recorded into dst; RESCUE sets dst to true when exc_class is klass or one of its subclasses (both are class values; a
 * non-class is no match); RAISEIF raises the recorded error again. */
void mrbbc_rescue_class(MV *dst, MrbbcCallError *error);
void mrbbc_rescue_match(MV *dst, const MV *exc_class, const MV *klass);
void mrbbc_reraise(const MrbbcCallError *error) __attribute__((noreturn));
/* $! (mrb_lower.cpp): a rescue clause pushes its exception when it starts (EXCEPT) and pops on each edge that leaves it; $!
 * reads the current one (nil outside a clause). A bare raise outside a clause re-raises it. */
void mrbbc_errinfo_get(MV *dst);
void mrbbc_errinfo_push(const MV *exc);
void mrbbc_errinfo_pop(void);
void mrbbc_ensure_flag(MV *dst, const MrbbcCallError *error);
void mrbbc_ensure_enter(MV *dst, MrbbcCallError *error);
void mrbbc_ensure_reraise(const MV *pending, const MrbbcCallError *error);
/* An ensure of several in one function (mrb_lower.cpp's several_ensures) whose body raised: the error is copied to the ensure's
 * own record (dst; root holds its exception, a collector root) and flag, the clause's EXCEPT register, is true. */
void mrbbc_ensure_save(MV *flag, MV *root, MrbbcCallError *dst, const MrbbcCallError *src);
void mrbbc_copy_error(MrbbcCallError *dst, const MrbbcCallError *src);
/* Class variables (mrb_lower.cpp: GETCV, SETCV and defined?(@@x) through class_variable_defined?): self is the class. */
void mrbbc_cvar_scope(MV *dst, const MV *self, const char *scope);
void mrbbc_cvar_scope_i(MV *dst, const MV *self, int scope);
void mrbbc_getcv(MV *dst, const MV *self, const char *name);
void mrbbc_setcv(const MV *self, const char *name, const MV *val);
void mrbbc_cvar_defined(MV *dst, const MV *scope, const MV *name);

/* The tag of a value (enum mrbbc_tag), for code outside the runtime that tests a value (a boxed integer's is MRBBC_INT). */
int mrbbc_tag(const MV *v);

/* The collector's roots (precise, the default; -DMRBBC_GC_CONSERVATIVE=1 scans the C stack instead). Every lowered function
 * registers its frame, the n values that are its registers and its slots, on entry (mrbbc_gc_enter sets them to nil) and
 * takes it off before it returns (mrbbc_gc_leave). The record is a slot of the function (MRBBC_GCFRAME_BYTES, the
 * lowering's kGcFrameBytes); pin is the argument vector of the frame's last splat call. Code outside the lowering that holds
 * values across an allocation registers them the same way (runtime/gc_test.c). */
#ifndef MRBBC_GC_CONSERVATIVE
#define MRBBC_GC_CONSERVATIVE 0
#endif
/* -DMRBBC_GC_MMTK=1: the objects are MMTk's (tools/mmtk-mrbbc, a non-moving plan; docs/notes/mrbbc-mmtk.md), traced by the
 * same code with the same precise roots. */
#ifndef MRBBC_GC_MMTK
#define MRBBC_GC_MMTK 0
#endif
/* MRBBC_GC_SPLIT=1 (with mrbbc_lower --gc-split): a MrbbcGCFrame is its first five words (prev .. alias_owner); only a frame with a
 * heap frame, an open closure list or a rescue has the tail after them (MrbbcGCFrameFull: own .. saved_error), and n says so
 * (MRBBC_GCF_TAIL; mrbbc_gc_enter_heap, mrbbc_gc_tail and mrbbc_error_roots set it). With source positions their two words come
 * before the tail. The lowering gives the others five words (seven)
 * and a record that code outside the lowering makes and gives to one of those calls is a MrbbcGCFrameFull. Without it every record
 * has all of its nine words (eleven with source positions). */
#ifndef MRBBC_GC_SPLIT
#define MRBBC_GC_SPLIT 0
#endif
#define MRBBC_GCF_TAIL (1L << 30)
typedef struct MrbbcGCFrame {
  struct MrbbcGCFrame *prev;
  MV *base;
  long n;
  void *pin;
  void *alias_owner; /* lookup class of an aliased invocation; NULL for an ordinary definition */
#if !MRBBC_GC_SPLIT
  void *own;         /* the heap frame's owner (mrbbc_gc_enter_heap), NULL for a frame on the stack */
  void *clo;         /* a block's closure, kept while its heap frame runs (mrbbc_gc_enter_block), NULL otherwise */
  MrbbcCallError *error, *saved_error; /* exception objects held by protected regions */
#endif
#if MRBBC_SOURCE_POSITIONS
  /* a lowered function's module's file names (NUL-separated) and the register holding its last call's file index and
   * line (mrbbc_lower --source-positions, see mrbbc_source_positions); NULL for any other record */
  const char *pos_file;
  MV *pos_line;
#endif
} MrbbcGCFrame;
#if MRBBC_GC_SPLIT
typedef struct MrbbcGCFrameFull {
  MrbbcGCFrame head;
  void *own, *clo;
  MrbbcCallError *error, *saved_error;
} MrbbcGCFrameFull;
#else
typedef MrbbcGCFrame MrbbcGCFrameFull;
#endif
/* the record has its tail (own, clo, error, saved_error), all NULL: its slot is the full size (mrb_lower.cpp's frame_needs_tail) */
void mrbbc_gc_tail(MrbbcGCFrame *f);
/* mrb_lower.cpp (gc_frame_slot) reserves nine pointer-sized words for this record (eleven with source positions) */
#if MRBBC_SOURCE_POSITIONS
typedef char mrbbc_gc_frame_size[sizeof(MrbbcGCFrameFull) == 11 * sizeof(void *) ? 1 : -1];
/* Where the program is, innermost first: the file and line of each lowered frame that keeps one (a program lowered with
 * --source-positions), at most max of them. */
long mrbbc_source_positions(const char **files, long *lines, long max);
void mrbbc_cov_hit(int id);
/* The frame records differ in size with the flag, so the runtime and the lowered code must agree on it: the top level of a
 * program lowered with --source-positions calls this name instead of mrbbc_main_object, and a runtime with the flag
 * defines only this one, so a mismatch fails to link (or to resolve, for nfcast-rb) rather than corrupting the stack. */
#if MRBBC_GC_SPLIT
#define mrbbc_main_object mrbbc_main_object_srcpos_split
#else
#define mrbbc_main_object mrbbc_main_object_srcpos
#endif
#else
typedef char mrbbc_gc_frame_size[sizeof(MrbbcGCFrameFull) == 9 * sizeof(void *) ? 1 : -1];
#endif
/* where a frame of mrbbc_method_enter_bind4 starts after its record (mrb_lower.cpp gcf_frame_offset) */
#define MRBBC_GCF_FRAME_OFFSET ((sizeof(MrbbcGCFrame) + sizeof(MV) - 1) / sizeof(MV) * sizeof(MV))
/* Keep error records alive across allocations until their owning frame leaves. */
void mrbbc_error_roots(MrbbcGCFrame *f, MrbbcCallError *error, MrbbcCallError *saved_error);
void mrbbc_error_roots_p(MrbbcGCFrame *f, MrbbcCallError **slot, MrbbcCallError **saved_slot);
void mrbbc_gc_enter(MrbbcGCFrame *f, MV *frame, long n);
/* A frame on the heap of n values, nil-filled: it is registered like mrbbc_gc_enter and its owner is kept by the record, so a
 * closure made in it (mrbbc_clo_own_top) can outlive the call. Returns the frame. */
MV *mrbbc_gc_enter_heap(MrbbcGCFrame *f, long n);
/* The closure blk keeps the frame of the innermost record, when that record is the frame blk was made in. */
void mrbbc_clo_own_top(const MV *blk);
/* A block's heap frame: as mrbbc_gc_enter_heap, and the record keeps the closure entered last by mrbbc_blk_enter. */
MV *mrbbc_gc_enter_block(MrbbcGCFrame *f, long n);
void mrbbc_blk_enter(const MV *blk);
/* A block made by a block, with its owners taken from the running block (the record's closure): the frame of the record,
 * the running block's home and frame, and its disp owners (nd of them). */
void mrbbc_clo_own_nested(const MV *blk, long nd);
void mrbbc_gc_leave(MrbbcGCFrame *f);
/* mrbbc_gc_leave with the unwind flag (mrbbc_unwinding) as the result: what a method's function returns */
int mrbbc_gc_leave_u(MrbbcGCFrame *f);
/* mrbbc_unwind_check of the frame f records, then mrbbc_gc_leave_u: the one exit of a function whose calls are checked */
int mrbbc_gc_leave_take(MrbbcGCFrame *f, MV *ret);
/* A register copy's word counted (the lowering's --rc-counts, for a runtime built with MRBBC_RC_VERIFY). */
#ifdef MRBBC_WORD /* the word layouts only (value 8 and 4) */
void mrbbc_rc_inc_word(MRBBC_WORD w);
/* Register overwrites (mrb_lower.cpp's rc_overwrites): a store that releases the value it replaces, and the release after a
 * call that wrote the register (old: the word before the call). */
void mrbbc_rc_store_word(void *slot, MRBBC_WORD w);
void mrbbc_rc_after_call(void *slot, MRBBC_WORD old);
/* the same after a call of a lowered method (its result register): released even when the word is the same */
void mrbbc_rc_after_ret(void *slot, MRBBC_WORD old);
#endif
/* The arena of the native methods (mruby_compat, a counting runtime): keep takes the count a runtime call gave a value in a C
 * local; restore releases the values kept since save. Without counting, under the precise roots, a kept value is a root until
 * the restore (mruby's GC arena); under the conservative collector they do nothing. */
void mrbbc_arena_keep(const MV *v);
long mrbbc_arena_save(void);
void mrbbc_arena_restore(long n);
/* The counts a frame's slots hold, released when it is left (the lowering's --rc-counts; keep: a heap frame's locals). */
void mrbbc_rc_leave(MrbbcGCFrame *f, long keep);
/* A frame on the stack whose closures a call may keep (mrb_lower.cpp's iter_open_frame): mrbbc_clo_open lists the block, unless
 * recv's map, select or reject keeps no block; when the frame goes (mrbbc_gc_leave_open, or a raise past it) the closures it
 * lists take a heap copy of the frame. */
void mrbbc_clo_open(const MV *blk, const MV *recv);
/* The same for a closure a block makes (its frame, home and nd disp frames): listed on the record of each of those frames
 * that is on the stack, and owning each that is on the heap. */
void mrbbc_clo_open_nested(const MV *blk, const MV *recv, long nd);
void mrbbc_gc_leave_open(MrbbcGCFrame *f);
/* Attach the last lookup's alias context to a method invocation; NULL clears it for a frameless accessor. */
void mrbbc_method_frame(MrbbcGCFrame *f);
void mrbbc_method_enter(MrbbcGCFrame *f, MV *frame, long n, const MV *argv);
/* mrbbc_method_enter, then mrbbc_bind of R(1) (frame + 1): desc is the bind's shape (bits 0-21) and the frame's size n
 * (from bit 22). Returns mrbbc_bind's count. */
long mrbbc_method_enter_bind(MrbbcGCFrame *f, MV *frame, const MV *argv, long argc, long kw, long desc);
/* mrbbc_method_enter_bind of the frame MRBBC_GCF_FRAME_OFFSET after f, argc_kw the count and the keyword flag (argc << 2 | kw):
 * four arguments, so a method's call of it passes none on the stack */
long mrbbc_method_enter_bind4(MrbbcGCFrame *f, const MV *argv, long argc_kw, long desc);
/* The same for a block (mrbbc_gc_enter, self, mrbbc_bind with no keywords) */
long mrbbc_block_enter_bind4(MrbbcGCFrame *f, const MV *argv, long argc, long desc);
void mrbbc_frame_link(MrbbcGCFrame *f, MV *frame, long n);
/* FAST_ENTRY: takes back the writes a method's fast code logged before it left, last first (the log: a count, then an
 * address and the word it held for each write), for a caller that then makes the call as it was (fe_wrap). */
void mrbbc_fe_undo(void *log);
/* The runtime's state that the lowered code reads and writes by name (the lowering's RT_DIRECT, mrb_lower.cpp), so that its
 * commonest steps are loads and stores instead of calls: the innermost registered frame (mrbbc_frame_link, mrbbc_gc_leave),
 * the alias owner a lookup leaves for the next frame, the pending exit (mrbbc_unwinding), and the epochs the inline caches
 * compare (an ivar cell's, a send cell's). Inside the runtime they are gc_top, pending_alias_owner, unwind_pending,
 * ivar_epoch and meth_epoch (mrbrt_internal.h). An epoch starts at 1 and only grows, so a zeroed cell never matches. */
/* MRBBC_THREADS=1: the state of one thread of execution (what a fiber switch saves, the lookup caches, the scratch values) is
 * the thread's own (RT_TLS), for threads that run lowered code side by side. The lowered code then reaches this state through
 * the runtime's functions (the lowering's --no-rt-direct): its loads and stores by name are of plain globals. */
#ifndef MRBBC_THREADS
#define MRBBC_THREADS 0
#endif
#if MRBBC_THREADS
#define RT_TLS __thread
#else
#define RT_TLS
#endif
extern RT_TLS MrbbcGCFrame *mrbbc_rt_gc_top;
extern RT_TLS struct MClass *mrbbc_rt_alias_owner;
extern struct MClass *mrbbc_rt_pkarr;
extern RT_TLS int mrbbc_rt_unwind_pending;
extern unsigned long mrbbc_rt_ivar_epoch, mrbbc_rt_meth_epoch;
/* IVAR_DIRECT: the object of a failed guard, frozen and with every slot unset (mrbrt.c) */
extern unsigned char *mrbbc_rt_iv_poison;
/* CASE_GUARD: 0 while the == and the === of a Symbol, String, Integer, nil, true and false are the core's, 1 when a method table
 * changed since that was last looked up, 2 when the program has one of its own. Lowered code tests a literal in place only at 0. */
extern int mrbbc_rt_case_eq;
/* and the unboxed Float return's request, given flag and double (mrbbc_fret_ask, _take, _give, _got and _slot) */
extern RT_TLS long mrbbc_rt_fret_req, mrbbc_rt_fret_given;
extern RT_TLS long mrbbc_rt_esc_epoch; /* (ESC_INLINE: the escape epoch, "Objects that do not escape") */
extern RT_TLS double mrbbc_rt_fret_d;

#if MRBBC_THREADS
/* Worker threads (mrbrt.c, "Worker threads"): fn runs on a thread of its own with data, and leaves its value in *ret.
 * mrbbc_worker_join waits for it: 1 with the value, 0 with the error it raised. mrbbc_workers_available: whether this build's
 * collector has them. */
typedef struct MrbbcWorker MrbbcWorker;
typedef void (*MrbbcWorkerFn)(MV *ret, void *data);
int mrbbc_workers_available(void);
MrbbcWorker *mrbbc_worker_start(MrbbcWorkerFn fn, void *data);
int mrbbc_worker_join(MrbbcWorker *w, MV *ret, MrbbcCallError *error);
#endif

/* The program's methods (TDEF). mrbbc_def adds a top-level method (on Object) with the lowered body's number, its counts
 * of arguments, min (the required and post parameters) to max (the ones before the rest parameter and the optional ones;
 * -1 with a rest parameter), and flags (bit 0: it has keyword parameters; bit 1: it has only required parameters, the fast
 * path of vm.c's ENTER); mrbbc_def_in adds one to the class cls (the self of a class body). A call's count argc is its
 * positional arguments; kw is 1 when the call gave keyword arguments, whose hash is the call's last argument (a method
 * without keyword parameters takes it as a positional one, as vm.c does), and 2 for an empty `**h` splat (positional only
 * on the fast path, see mrbbc_kw_flag).
 * mrbbc_find returns the number of the body a self call of self runs, or raises ArgumentError (wrong count) or
 * NoMethodError (no such method). mrbbc_find_send is an explicit receiver's call: it returns -1 when the method is not
 * the receiver's class's (the builtin path then runs), and raises NoMethodError for a top-level method, which is private.
 * mrbbc_find_init is the initialize of a new object (-1 when there is none and no argument was given). */
/* Copy the currently visible instance method; preserve its body and arity, and record the installing class for super. */
void mrbbc_alias(const MV *target, const char *name, const char *old);
void mrbbc_alias_singleton(const MV *target, const char *name, const char *old);
void mrbbc_def(const char *name, int id, long min, long max, int flags);
void mrbbc_def_mode(const char *name, int id, long min, long max, int flags, const MV *mode);
void mrbbc_def_in_mode(const MV *cls, const char *name, int id, long min, long max, int flags, const MV *mode);
void mrbbc_def_table(const MV *cls, const char *const *names, const unsigned char *info, long n, const MV *mode, int how);
/* Both arrays have static lifetime. start and n count rows (one name and four info bytes per row). */
void mrbbc_def_table_slice(const MV *cls, const char *const *names, const unsigned char *info, long start, long n,
                           const MV *mode, int how);
/* A def table's rows as part of a run of the program's static data (the lowering's DEF_ROM, def_rom_data): node is the record
 * of the group of tables the run holds, whose run (an MRun) starts MRBBC_ROM_HDR bytes in, behind the end of its GCHdr; off
 * and n are this table's rows in it, vis the visibility of the body there as the lowering saw it. */
#define MRBBC_ROM_HDR 8
void mrbbc_def_rom(const MV *cls, const void *node, const MV *mode, int how, long off, long n, int vis);
/* Constants as nodes of the static data (the lowering's CONST_ROM): table holds n MConst records of the given stride and
 * field offsets (a runtime of another layout takes none of them), each linked in place by the set of its constant
 * (mrbbc_setconst_rom, the lit run's SETCONST_ROM ops) when the class's list is the one it follows and the value is its. */
void mrbbc_crom_init(const void *table, long n, long stride, long val_off, long next_off, const long *layout);
void mrbbc_setconst_rom(const MV *target, int name, MV *val, long node);
/* the opcodes of mrbbc_lit_run (the lowering's lit_run writes them) */
enum { MRBBC_LIT_END, MRBBC_LIT_SYM, MRBBC_LIT_I8, MRBBC_LIT_I32, MRBBC_LIT_NIL, MRBBC_LIT_TRUE, MRBBC_LIT_FALSE, MRBBC_LIT_STR,
       MRBBC_LIT_FSTR, MRBBC_LIT_MOVE, MRBBC_LIT_HASH, MRBBC_LIT_ARRAY, MRBBC_LIT_ARYPUSH, MRBBC_LIT_HASHADD,
       MRBBC_LIT_SETCONST, MRBBC_LIT_SETCONST_OBJ, MRBBC_LIT_SETCONST_ROM, MRBBC_LIT_SETCONST_OBJ_ROM,
       MRBBC_LIT_CSLOT /* the constant slot (mrbbc_cslot_set) of the SETCONST before */ };
void mrbbc_lit_run(MV *r, const unsigned char *code, const char *const *names, MV *tmp);
void mrbbc_visibility(MV *dst, const MV *self, MV *mode, MV *argv, long argc, int visibility);
void mrbbc_visibility_splat(MV *dst, const MV *self, MV *mode, const MV *ary, int visibility, int singleton);
void mrbbc_visibility_singleton(MV *dst, const MV *self, MV *argv, long argc, int visibility);
void mrbbc_undef(const MV *target, const char *name, int singleton);
void mrbbc_def_in(const MV *cls, const char *name, int id, long min, long max, int flags);
void mrbbc_def_singleton(const MV *recv, const char *name, int id, long min, long max, int flags); /* def recv.name (SDEF) */
void mrbbc_def_singleton_mode(const MV *recv, const char *name, int id, long min, long max, int flags, const MV *mode); /* a def in a class << body */
int mrbbc_find(const MV *self, const char *name, long argc, long kw);
int mrbbc_find_send(const MV *recv, const char *name, long argc, long kw);
int mrbbc_find_send_self(const MV *self, const MV *recv, const char *name, long argc, long kw);
/* A shared send site's lookup (--shared-dispatch without inline caches): finder 0 is mrbbc_find_any's of recv, 1
 * mrbbc_find_send_self's, any other mrbbc_find's of self. name is the site's static string. -DMRBBC_SEND_CACHE=entries keeps
 * each answer in a table of that many send inline caches keyed by the receiver's class and name (none by default). */
int mrbbc_find_shared(long finder, const MV *self, const MV *recv, const char *name, long argc, long kw);
int mrbbc_find_init(const MV *obj, long argc, long kw);
/* SUPER: the method of the superclass of the class method number `method` is defined in, called on self (the name is
 * the one the TDEF gave). home identifies the defining invocation, also for a SUPER in its block; an alias uses that
 * invocation's installing class. It returns -1 for the builtin initialize, which mrbbc_super_builtin answers with nil. */
int mrbbc_find_super(const MV *self, int method, const char *name, long argc, long kw, const MV *home);
int mrbbc_find_super_of(const MV *self, const MV *target, int singleton, const char *name, long argc, long kw);
void mrbbc_no_super(void) __attribute__((noreturn));

/* A call of the program's method number id from the runtime (the operators, to_s and inspect of an instance of a program
 * class), with argc arguments in argv[1..argc]. The lowered module defines it: one branch per method, as a self call has. */
void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc);
/* A call no method answered in a program that defines method_missing: the receiver's method_missing(:name, *argv[1..argc]),
 * or NoMethodError */
void mrbbc_method_missing(MV *ret, const MV *argv, MV *blk, long argc, const char *name);
void mrbbc_method_missing_kw(MV *ret, const MV *argv, MV *blk, long argc, long kw, const char *name);
/* Native methods (a C function a native gem registers, see mruby_compat): their ids start at MRBBC_NATIVE_ID_BASE, above the
 * program's method numbers. The lowered mrbbc_user_call hands an id it does not know to mrbbc_native_user_call, which calls the
 * hook the gem installed. The hook returns 0 when it has no body for the id. A program has fewer methods than the base (the
 * lowerer refuses one that does not). */
#define MRBBC_NATIVE_ID_BASE (1 << 20)
/* The runtime's own methods of its host objects (a File read whole: mrbrt.c's FILE_READ_IO), above every native id. */
#define MRBBC_FILE_IO_ID_BASE (1 << 28)
/* An alias of a builtin method (mrbbc_alias): the id is this + an index of the runtime's table of the old names. */
#define MRBBC_ALIAS_ID_BASE ((1 << 28) + (1 << 16))
/* A call that a WeakRef passes to its object: the id is this + an index of the runtime's table of the names. */
#define MRBBC_WEAKREF_ID_BASE (1 << 29)
/* A hook reads its arguments before it writes *ret: ret may be argv[0] (a lowered call passes its registers, R[a] its
 * receiver and its result). */
typedef int (*MrbbcNativeHook)(int id, MV *ret, MV *argv, MV *blk, long argc);
void mrbbc_set_native_hook(MrbbcNativeHook hook);
/* the hook installed now (NULL when none is): a layer that installs its own passes the ids it does not know on to it */
MrbbcNativeHook mrbbc_native_hook_get(void);
void mrbbc_native_user_call(int id, MV *ret, MV *argv, MV *blk, long argc);
/* n rows of a native gem's static method table, defined as mrbbc_def_in (singleton: mrbbc_def_singleton) of each row would be:
 * row i, at (const char *)rows + i * stride, is the method id_base + i named names[*(const long *)(row + key_off)], of the
 * arity shape gives (it must not raise). The rows and fmt stay where they are: a row costs no RAM until something changes it. */
typedef struct MrbbcRowFormat {
  unsigned stride, key_off;
  const char *const *names;
  void (*shape)(const void *row, long *min, long *max);
} MrbbcRowFormat;
void mrbbc_def_rows(const MV *target, int singleton, const MrbbcRowFormat *fmt, const void *rows, long n, int id_base);
/* dup and clone of an object whose class an extension gives an allocator (the CRuby layer's rb_define_alloc_func): the hook
 * makes a new object of recv's class in made and returns 1, and the runtime then copies recv's ivars the made object does not
 * have and runs initialize_copy; 0 (no allocator) is the plain copy. NULL when no layer installs one. */
typedef int (*MrbbcDupAllocHook)(MV *made, const MV *recv);
void mrbbc_set_dup_alloc_hook(MrbbcDupAllocHook hook);
/* The same call with the keyword flag of the call site (kw: 1 when it gave keywords, their hash in argv[argc+1]; 2 for an empty
 * `**h` splat, which gives none): the hash is the last of argc + 1 arguments, as mruby's C API passes keywords to a function
 * whose mrb_get_args format has no ':' (and as the arity check counts them). */
void mrbbc_native_user_call_kw(int id, MV *ret, MV *argv, MV *blk, long argc, long kw);
/* Several modules in one runtime (nfcast-rb's World; docs/notes/nfcast-rb.md, "Several modules and run-time definitions"):
 * each lowered with mrbbc_lower --module=BASE,..., so their method numbers are apart, all below MRBBC_NATIVE_ID_BASE. A
 * module's dispatch hands a number outside its own to mrbbc_native_user_call (or _kw); with the hook set, a number below
 * MRBBC_NATIVE_ID_BASE goes to the hook, which runs it in the module that has it (kw as mrbbc_user_call_kw's: 1 when the call
 * gave keywords, their hash then in argv[argc+1]). Without it such a number is ignored, as a closed program's dispatch wants. */
typedef void (*MrbbcModuleHook)(int id, MV *ret, MV *argv, MV *blk, long argc, long kw);
void mrbbc_set_module_hook(MrbbcModuleHook hook);
/* fn(name, data) for each method of each class and module (instance and singleton methods; a name may come more than once):
 * the names a module lowered later looks up at run time (mrbbc_lower --native-methods) */
void mrbbc_each_method_name(void (*fn)(const char *name, void *data), void *data);
/* The lowered module's block dispatcher. mrbbc_yield supplies the closure's self in argv[0]. */
void mrbbc_user_yield(MV *ret, const MV *blk, MV *argv, long argc);
void mrbbc_yield(MV *ret, const MV *blk, MV *argv, long argc);
/* A block value whose body is a C function: a yield of it (mrbbc_yield: yield, call, a block given to a method) calls
 * fn(ret, blk, argv, argc, passed) with the values in argv[1..argc] and passed the block given to the yield (nil for none).
 * data is kept (marked) with the block; mrbbc_cblock_data reads it. lambda makes it a lambda (Proc#lambda?), of any arity. */
typedef void (*MrbbcCBlockFn)(MV *ret, const MV *blk, MV *argv, long argc, const MV *passed);
void mrbbc_cblock(MV *dst, MrbbcCBlockFn fn, const MV *data, int lambda);
void mrbbc_sym_lambda(MV *dst, const MV *sym);
void mrbbc_cblock_data(MV *dst, const MV *blk);
void mrbbc_call_any(MV *ret, const MV *recv, MV *argv, long argc);
/* recv.method(name) and method(name) (Kernel#method): a Method value, a block value (MRBBC_BLK, class Method) that keeps the
 * receiver and the body the lookup found (a program method, private ones included, or one of the few builtins the runtime
 * lists: Array#[] and []=, Hash#[] and []=, String#[]). Yielding it (call, [], .(), &m) calls the method. NameError for a name
 * nothing answers, NotImplementedError for a builtin the runtime does not list. */
void mrbbc_method_new(MV *dst, const MV *recv, const MV *name);
void mrbbc_instance_method(MV *dst, const MV *cls, const MV *name, int pub);
void mrbbc_method_unbind(MV *dst, const MV *m);
void mrbbc_method_bind(MV *dst, const MV *um, const MV *obj);
void mrbbc_method_bind_call(MV *dst, MV *argv, long argc, long kw);
void mrbbc_method_bind_call_blk(MV *dst, MV *argv, long argc, const MV *blk, long kw);
void mrbbc_combination(MV *dst, const MV *recv, const MV *num, const MV *blk);
void mrbbc_list_all_objects(void);
/* the socket calls of closed_world_prelude.rb (a host runtime only: MRBBC_LIBUV) */
void mrbbc_sock(MV *dst, MV *argv, long argc);
void mrbbc_thread(MV *dst, MV *argv, long argc);
void mrbbc_each_object(MV *dst, const MV *recv, const MV *mod, long argc, const MV *blk);
/* the block value of `call(&obj)`, in place: an object with a to_proc of its own becomes the Proc it gives */
void mrbbc_blk_pass(MV *blk);
void mrbbc_to_enum(MV *ret, MV *argv, long argc);
/* the answer of an alias of block_given? for the calling frame */
void mrbbc_note_block(const MV *self, const char *name, const MV *given);
long mrbbc_enum_kept(MV *recv, const char *name);
long mrbbc_enum_site(MV *ret, MV *argv, long argc, const char *name);
/* a call of one of Enumerable's methods, in a program that names Enumerable: an object of a class that includes it, with no
 * method of its own by the name, becomes the Enumerator of its each (1); 0 and nothing changed for any other receiver */
long mrbbc_enum_wrap(MV *recv, const char *name);
/* CORE_REDEF_LOWER (a program that defines a method of the core again; the lowering says which first) */
void mrbbc_redef_enum(const char *list);
void mrbbc_redef_each(int mask);
long mrbbc_each_wrap(MV *recv, const char *name);
void mrbbc_to_enum_kw(MV *ret, MV *argv, long argc);
void mrbbc_to_enum_kw_size(MV *ret, MV *argv, long argc, const MV *blk);
/* to_enum(:m, args) { size }: the enumerator keeps the block, which Enumerator#size calls */
void mrbbc_to_enum_size(MV *ret, MV *argv, long argc, const MV *blk);
void mrbbc_enum_each(MV *ret, MV *argv, long argc, const MV *blk);
void mrbbc_enum_map(MV *ret, MV *argv, long argc, const MV *blk);
/* a builtin call of a name the program does not define, in a program with method_missing: 1 when the receiver's method_missing answers */
int mrbbc_mm_wanted(const MV *recv, const char *name);
int mrbbc_mm_wanted_self(const MV *recv, const char *name);
int mrbbc_mm_try(MV *argv, MV *blk, long argc, const char *name);
int mrbbc_mm_try_self(MV *argv, MV *blk, long argc, const char *name);
int mrbbc_send_ic(long meta, const MV *self, MV *argv, const char *name, void *cell);
int mrbbc_send_ic_blk(long meta, const MV *self, MV *ret, MV *argv, MV *blk, const char *name, void *cell);
int mrbbc_id_in(int id, const char *tbl, long n);
/* send(name, ...) of a name known only at run time (no program method of it): 1 when the runtime's tables answered */
int mrbbc_send_zero_dyn(MV *ret, const MV *recv, const MV *name);
int mrbbc_send1_dyn(MV *dst, const MV *recv, const MV *name, const MV *arg);
int mrbbc_enum_named(MV *ret, const MV *recv, const MV *name, const MV *blk);
int mrbbc_is_nil_value(const MV *v);
/* Method#arity, owner and receiver, and to_proc (a Method or a Proc itself). */
enum mrbbc_method_query { MRBBC_MQ_ARITY, MRBBC_MQ_OWNER, MRBBC_MQ_RECEIVER, MRBBC_MQ_TO_PROC, MRBBC_MQ_SOURCE_LOCATION };
void mrbbc_to_block(MV *slot);
void mrbbc_method_query(MV *dst, const MV *recv, int which);
/* Proc#arity (which 0), parameters (1) and lambda? (2), and Method#arity and parameters, from the lowered module's parameter
 * lists (bshapes: mrbbc_blk_shapes, a line per block; mshapes: mrbbc_meth_shapes, a line per method; mrb_lower.cpp's
 * param_shape). */
void mrbbc_proc_query(MV *dst, const MV *recv, int which, const char *bshapes, const char *mshapes);
/* Proc#curry(count) (count nil: the arity's required arguments), with the shapes mrbbc_proc_query reads */
void mrbbc_curry(MV *dst, const MV *recv, const MV *count, const char *bshapes, const char *mshapes);
/* argv[0][] and argv[0][argv[1], ..., argv[argc]] for a count no builtin [] takes (0, or 3 and more): a Proc's or a Method's
 * call; ArgumentError for an Array, a String or a Hash, NoMethodError for any other value. */
void mrbbc_aref_any(MV *dst, MV *argv, long argc);
/* A heap frame of n values (see mrbbc_frame_alloc in mrbrt.c): its owner, whose data are the frame. mrbbc_clo_own records the
 * owners a block value keeps: its frame and home and its disp frames (nd). */
void *mrbbc_frame_alloc(long n);
/* FRAME_REUSE: at the exit of a function whose frame is on the heap (mrbbc_gc_enter_heap), before its record is unlinked: a
 * frame that no closure took goes to the next heap frame of its size. */
void mrbbc_frame_done(MrbbcGCFrame *f);
void mrbbc_blk_promote_iter(MV *blk, const MV *recv, int method);
void mrbbc_block_rec_nested(MV *dst, void *rec, long id, const MV *self, MV *frame, MV *home, MV *outer, const MV *pdisp,
                            long nd, int own);
void mrbbc_blk_rec_drop(MV *reg);
void mrbbc_kw_direct(const char *table);
int mrbbc_send_ic_kw(long meta, const MV *self, MV *ret, MV *argv, MV *blk, const char *name, void *cell, const MV *pairs, long k);
void mrbbc_clo_own(const MV *blk, void *frame_o, void *home_o, void *const *disp_o, long nd);
void mrbbc_lambda(MV *dst, void *clo, long id, const MV *self, long min, long max);
void mrbbc_call_block(MV *ret, const MV *blk, MV *argv, long argc);
/* Borrow argv for the lifetime of mrbbc_run. ARGV is made lazily and remains a GC root. */
void mrbbc_set_args(int argc, char **argv);
void mrbbc_getglobal(MV *dst, const char *name);
void mrbbc_getglobal_plain(MV *dst, const char *name);
/* argv[0].name(argv[1..argc]) for the host's objects: the standard streams' write, print, puts, << and flush (through
 * stdio, or libuv with MRBBC_LIBUV=1), and the optional hosted adapter's File, Dir and IO calls and $stdin.read
 * (MRBBC_LIBUV=1; without it they raise NotImplementedError, never silently use libc file I/O). */
void mrbbc_host_send(MV *dst, MV *argv, long argc, const char *name);
void mrbbc_pathname_send(MV *dst, MV *argv, long argc, const char *name);
void mrbbc_kernel_pathname(MV *dst, MV *argv, long argc);
/* argv[0].name(argv[1..argc]) of File, Dir, FileUtils, Base64 or SecureRandom itself (the lowering's host_class_method names). */
void mrbbc_host_const_send(MV *dst, MV *argv, long argc, const char *name);
void mrbbc_host_const_send_kw(MV *dst, MV *argv, long argc, const MV *kw_key, const MV *kw_val, const char *name);
/* URI (CRuby's uri library): Kernel#URI (argv[0] self, argv[1] the argument), and the URI builtins by name (argv[0] the
 * receiver, argv[1..argc] the arguments): URI.parse and the module's methods, URI::DEFAULT_PARSER's, a URI's readers and
 * setters */
void mrbbc_kernel_uri(MV *dst, MV *argv, long argc);
void mrbbc_uri_send(MV *dst, MV *argv, long argc, const char *name);

/* Classes (CLASS, EXEC's class body, TCLASS, GETCONST) and objects. mrbbc_class defines the class name (a nil superclass
 * only) under cbase when it is a class, else under target when that is a class, else Object; an existing class of the
 * name is reopened. mrbbc_object_class is Object (TCLASS at the top level). mrbbc_getconst reads a class by its name, or
 * raises NameError. mrbbc_alloc makes an instance of cls (new). mrbbc_getiv and mrbbc_setiv read and write an instance
 * variable of self (an object or a class; nil for another value). */
void mrbbc_class(MV *dst, const MV *cbase, const MV *super, const char *name, const MV *target);
/* mrbbc_class and mrbbc_module with the lowering's guess of the full name (A::B, a static string): a new class whose outer
 * scope's name makes that full name keeps the string instead of building its own */
void mrbbc_class_in(MV *dst, const MV *cbase, const MV *super, const char *name, const MV *target, const char *full);
void mrbbc_module_in(MV *dst, const MV *cbase, const char *name, const MV *target, const char *full);
void mrbbc_class_lex(MV *dst, const MV *cbase, const MV *super, const char *name, const char *scope);
void mrbbc_module_lex(MV *dst, const MV *cbase, const char *name, const char *scope);
void mrbbc_native_class(MV *dst, const MV *cbase, const MV *super, const char *name, const MV *target);
/* A superclass must be a class (TypeError otherwise), and a reopened class must have the superclass it was made with. */
void mrbbc_object_class(MV *dst);
void mrbbc_getconst(MV *dst, const char *name);
/* A constant read in a lexical scope ("Outer::Inner", "" at the top level), innermost first, then as mrbbc_getconst. */
void mrbbc_getconst_lex(MV *dst, const char *scope, const char *name);
/* CONST_SITE: the same read with the site's cell (32 zero bytes), which the lowered code tests before it calls */
void mrbbc_getconst_lex_c(MV *dst, const char *scope, const char *name, void *cell);
/* SCOPE_BODY: the class body number id of the program opens the class (a scope "Outer::Item#3,1" reads the classes of the
 * bodies 3 and 1 by them, whatever class has the name now; "^3" is the singleton class of body 3's) */
void mrbbc_scope_body(const MV *cls, int id);
/* STATIC_CONST (the lowering's --static-const): the slots of the constants the program defines (mrbbc_cslots_init, n of them,
 * zeroed), a CLASS, MODULE or SETCONST writing its constant's (mrbbc_cslot_set), and the reads of a slot (mrbbc_getconst_ds
 * in a lexical scope, _ds0 at the top level): a slot with no value takes the read through mrbbc_getconst_lex or mrbbc_getconst. */
void mrbbc_cslots_init(MV *slots, int n);
void mrbbc_cslot_set(int slot, const MV *val);
void mrbbc_getconst_ds(MV *dst, int slot, const char *scope, const char *name);
void mrbbc_getconst_ds0(MV *dst, int slot, const char *name);
void mrbbc_getmcnst_ds(MV *dst, int slot, const char *name); /* GETMCNST of a constant the program proves is the slot's */
void mrbbc_setconst_lex(const char *scope, const char *name, const MV *val);
void mrbbc_alloc(MV *dst, const MV *cls);
/* Regexp.compile (the form a regex literal is compiled to): the receiver must be the builtin Regexp, else NoMethodError. */
void mrbbc_regexp_compile_check(const MV *cls);
void mrbbc_getiv(MV *dst, const MV *self, const char *name);
/* dst = the main object (self of the top level), which the lowered entry takes as R(0). */
void mrbbc_main_object(MV *dst);
/* a global of the program ($name, unset globals read as nil); mrbbc_getglobal also reads $stdin, $stdout, $stderr, $0 */
void mrbbc_setglobal(const char *name, const MV *val);
void mrbbc_setiv(const MV *self, const char *name, const MV *v);
void mrbbc_setiv_hidden(const MV *self, const char *name, const MV *v);
/* The same at a site of the lowered code with an inline cache, ic: a zeroed static cell of MRBBC_IVAR_IC_BYTES the site
 * owns (it holds the ivar list and the node the last lookup found there, while no collection has run since). name is the
 * site's own name string. */
#if MRBBC_VALUE == 16
#define MRBBC_IVAR_IC_BYTES 56
#else
#define MRBBC_IVAR_IC_BYTES 48
#endif
/* IVAR_DIRECT: the class the last mrbbc_ivl_static (or _k) gave its layout takes the family number fam of that layout.
 * _k: the layout was _k's and the program's sites name their variables by symbol table index, as it does. */
void mrbbc_ivl_family(const MV *cls, int fam);
void mrbbc_ivl_family_k(const MV *cls, int fam);
void mrbbc_getiv_ic(MV *dst, const MV *self, const char *name, void *ic);
void mrbbc_setiv_ic(const MV *self, const char *name, const MV *v, void *ic);
/* the data of the foreign object of domain that self's variable name holds, or NULL: with n (a power of two) such cells,
 * one chosen by self's class */
void *mrbbc_ivar_foreign(const MV *self, const char *name, const void *domain, void *cells, unsigned n);
void mrbbc_getiv_ic_i(MV *dst, const MV *self, int sym, void *ic);
void mrbbc_setiv_ic_i(const MV *self, int sym, const MV *v, void *ic);
/* mrbbc_find (finder 0), mrbbc_find_send (1) or mrbbc_find_any (2) at a send site with an inline cache, ic: a zeroed static
 * cell of MRBBC_SEND_IC_BYTES the site owns (the class of the last object receiver and the method found on it, while no
 * method table has changed). name is the site's own name string. */
#if MRBBC_VALUE == 16
#define MRBBC_SEND_IC_BYTES 80
#else
#define MRBBC_SEND_IC_BYTES 64
#endif
int mrbbc_find_ic(int finder, const MV *recv, const char *name, long argc, long kw, void *ic);
/* mrbbc_find_ic(1, ...) of an explicit receiver's call made in a method or block whose self is self: a protected method is
 * found when self is a kind of the method's owner (CRuby's rule, and mruby 4.1's), and is a NoMethodError otherwise. */
int mrbbc_find_ic_self(const MV *self, const MV *recv, const char *name, long argc, long kw, void *ic);
void mrbbc_attr_site_learn(void *site, void *ic, const MV *recv, const char *ivar, int id);
/* ATTR_CLEAR: the same for a cell whose code does not test the method epoch; a change of the epoch clears it */
void mrbbc_attr_site_learn_clear(void *site, void *ic, const MV *recv, const char *ivar, int id);

/* mrbgem layers (tools/mrbbc/mrb_gems.hpp): a send site of a name a gem the build leaves out defines (NoMethodError for a
 * receiver that finds it only there; tokens lists those receivers, " C D. "); and, once at the start of the program, the
 * lowering's static tables, each sorted by strcmp: the classes of those gems (their constants NameError), and the program's
 * symbols that name their methods with the tokens of each (for dynamic sends and respond_to?). The runtime keeps the
 * tables' pointers. */
void mrbbc_gem_guard(const MV *recv, const char *name, const char *tokens);
void mrbbc_gem_tables(const char *const *hidden, long nhidden, const char *const *names, const char *const *tokens,
                      long nlayers);

/* NoMethodError for a name the receiver does not have (the builtin path of a call the program also defines). */
void mrbbc_no_method(const MV *recv, const char *name) __attribute__((noreturn));
/* raise and fail of a self call (0-2 positional arguments): an uncaught exception of RuntimeError for a String first
 * argument or the default protocol of an exposed exception class/subclass. Custom hooks/objects are refused;
 * a non-exception class retains "exception object expected", and other first arguments give TypeError. */
void mrbbc_raise_call(const MV *first, long n, const MV *second);
void mrbbc_raise_bt(const MV *first, const MV *second, const MV *backtrace);
void mrbbc_raise_splat(const MV *args);

/* The parameters of a method (strict) or a block (not strict), as vm.c's ENTER binds them. R(1) is r1: the required (m1),
 * optional (o), rest (r, 0 or 1) and post (m2) parameters fill R(1..m1+o+r+m2) in order, the rest one with an array, and
 * the keyword hash (kd = 1) is R(m1+o+r+m2+1): the call's kw hash, or a new empty one. argv[0] is self and argv[1..argc]
 * the positional arguments (argv[argc+1] the keyword hash when kw is 1 and kd is 0, which then counts as positional). A
 * block of two or more parameters takes one array argument splatted (not strict). Returns the number of optional
 * parameters the call gave, which the body's jumps choose the defaults by. Nothing is checked here: the count is checked by
 * mrbbc_find. */
long mrbbc_bind(MV *r1, const MV *argv, long argc, long kw, long shape);
/* Rest parameters that do not escape (mrbrt.c): mrbbc_vrest_bind is mrbbc_bind of a method (strict) that leaves the count of
 * the rest arguments in R(rest) and copies them to ext[1..n] (or makes the Array past MRBBC_VREST_MAX).
 * R(rest), and a copy of it, then holds the count or the Array: force makes the Array, getidx, getidx0 and send0 (size
 * or length 0, empty? 1, first 2, last 3) read either, and arycat, argv, argv_kw and argc pass it on to a splat call. */
long mrbbc_vrest_bind(MV *r1, MV *ext, const MV *argv, long argc, long kw, long shape);
void mrbbc_vrest_force(MV *rest, const MV *ext);
void mrbbc_vrest_getidx(MV *dst, const MV *recv, const MV *idx, MV *rest, const MV *ext);
void mrbbc_vrest_getidx0(MV *dst, const MV *rest, const MV *ext);
void mrbbc_vrest_send0(MV *dst, const MV *recv, const MV *ext, long code);
void mrbbc_vrest_arycat(MV *dst, MV *src);
MV *mrbbc_vrest_argv(const MV *self, const MV *rx, MV *ext);
MV *mrbbc_vrest_argv_kw(const MV *self, const MV *rx, MV *ext, const MV *kw);
long mrbbc_vrest_argc(const MV *rx);
void mrbbc_ary_elt(MV *dst, const MV *ary, long i);

/* Keyword parameters (vm.c's KEY_P, KARG and KEYEND) on the kdict of a method: whether it has the key, its value (the key is
 * removed from the hash; "missing keyword" when it has none), and "unknown keyword" when keys are left over. */
void mrbbc_key_p(MV *dst, const MV *kdict, const char *name);
void mrbbc_karg(MV *dst, const MV *kdict, const char *name);
void mrbbc_keyend(const MV *kdict);
void mrbbc_nokey(const MV *kdict); /* a body with `**nil` was given keywords */
void mrbbc_karg_req(MV *dst, const MV *kdict, const char *name, long body);
void mrbbc_reqkw(const char *table);

/* Hashes (HASH: dst = a new hash of the cap pairs to be set by mrbbc_hash_set; a key that is set again takes the new
 * value). Keys are compared by their value for symbols, integers and strings, and by identity otherwise. */
void mrbbc_hash_new(MV *dst, long cap);
void mrbbc_hash_set(MV *hash, const MV *key, const MV *value);
/* HASH in one call: tmp (a root) = a new hash of the n pairs at pairs (key, value), then dst = tmp; dst may be pairs[0]. */
void mrbbc_hash_lit(MV *dst, MV *tmp, const MV *pairs, long n);
/* HASHCAT (`**h`): the pairs of a hash set into hash; any other value is a TypeError. mrbbc_kw_flag is the keyword flag of a
 * `**h` call: 1 when the hash has a key, 0 when it is empty (no argument at all). */
void mrbbc_hash_cat(MV *hash, const MV *src);
void mrbbc_hash_set_default(const MV *hash, const MV *value);
/* HASHCAT of a program that defines to_hash: an object with a program to_hash is converted with it (CRuby's `**obj`). */
long mrbbc_kw_flag(const MV *h);
/* OP_AREF (`a, b = x`): an array's element i, or for a value that is not an array, the value at 0 and nil otherwise. */
void mrbbc_aref(MV *dst, const MV *v, long i);
void mrbbc_apost_elt(MV *dst, const MV *src, long pre, long post, long k);
void mrbbc_apost_rest(MV *dst, const MV *src, long pre, long post);

/* Blocks. mrbbc_block makes the closure of a BLOCK at dst: it stores the block's number, a copy of self, the frame the
 * block was made in and its home (the frame of the method a return leaves) (the layout of Clo in mrbrt.c). The helpers read a block value: its number, its frame, its home, and argv[0] =
 * its self; mrbbc_blk_load copies the method's block (a nil one raises "unexpected yield"); mrbbc_blk_given writes true
 * or false for block_given?. A return out of a block is pending (mrbbc_return_block) until its home takes it. */
/* Blocks nested deeper than MRBBC_MAX_DEPTH are not lowered (their closure keeps that many frames). The closure is an object
 * of the heap; the slot clo that the lowering passes is not used. A block made by a block (mrbbc_block_nested) gets the frames of
 * its creators: outer is the creator's %3 and pdisp its disp, of nd entries; mrbbc_blk_disp is a block's disp array, and
 * mrbbc_upframe(disp, k) the frame at upvar level k+1 of a block with that disp. */
#ifndef MRBBC_MAX_DEPTH
#define MRBBC_MAX_DEPTH 16
#endif
void mrbbc_block(MV *dst, void *clo, long id, const MV *self, MV *frame, MV *home);
void mrbbc_clo_recycle(MV *slot);
void mrbbc_block_nested(MV *dst, void *clo, long id, const MV *self, MV *frame, MV *home, MV *outer, const MV *pdisp,
                        long nd);
/* Blocks given to program methods that do not let them escape (mrb_lower.cpp, pblk_sites): the closure is a record in the
 * caller's C frame (rec, MRBBC_BLK_REC_BYTES, not a root: the collector never marks or frees it), as mrbbc_block would fill a
 * heap one. mrbbc_blk_promote replaces such a record in *blk by a closure of the heap (owning the caller's heap frame, as
 * mrbbc_clo_own_top), for a call that may keep the block; any other block value is left as it is. */
/* 80 pointer-sized words at the default depth, as mrb_lower.cpp's blk_rec_bytes reserves (--max-depth is MRBBC_MAX_DEPTH) */
#define MRBBC_BLK_REC_BYTES ((48 + 2 * MRBBC_MAX_DEPTH) * sizeof(void *))
void mrbbc_block_rec(MV *dst, void *rec, long id, const MV *self, MV *frame, MV *home);
void mrbbc_blk_promote(MV *blk);
int mrbbc_blk_fwd_safe(int id, const MV *recv, int kind);
MV *mrbbc_blk_disp(const MV *blk);
MV *mrbbc_upframe(const MV *disp, long k);
long mrbbc_blk_id(const MV *blk);
MV *mrbbc_blk_frame(const MV *blk);
MV *mrbbc_blk_home(const MV *blk);
void mrbbc_lambda_returns(MV *dst, const MV *blk);
/* A block's &b parameter (its prologue): the block the yield that runs it was handed (mrbbc_call_any_blk), else nil. */
void mrbbc_blk_param(MV *dst);
/* recv.call(args) { ... } for a name the program does not define: the block value recv is yielded and handed blk (its &b). */
void mrbbc_call_any_blk(MV *ret, const MV *recv, MV *argv, long argc, const MV *blk);
/* A `->` lambda made as a block (it reads its creator's frame): the lambda's arity, as mrbbc_lambda's (max -1 for a rest). */
void mrbbc_lambda_arity(const MV *blk, long min, long max, long kd);
void mrbbc_blk_args(MV *argv, const MV *blk);
void mrbbc_blk_load(MV *dst, const MV *blk);
void mrbbc_blk_given(MV *dst, const MV *blk);
/* `&nil` in a parameter list: a block given to the method raises ArgumentError "no block accepted". */
void mrbbc_noblock(const MV *blk);
void mrbbc_return_block(const MV *value, MV *home);
/* A return in a block whose home is a class body (not in a lambda { }): CRuby's LocalJumpError "unexpected return". */
void mrbbc_return_unexpected(void);
void mrbbc_break(const MV *value, MV *home);
int mrbbc_unwinding(void);
/* the alias owner a lookup left for the next frame is dropped (the lowered code's store by name, as a call: --no-rt-direct) */
void mrbbc_alias_owner_clear(void);
void mrbbc_unwind_take(MV *ret, MV *frame);
void mrbbc_unwind_top(MV *ret, MV *frame);
int mrbbc_unwind_check(MV *ret, MV *frame);
int mrbbc_unwind_top_check(MV *ret, MV *frame);
int mrbbc_top_exited(void);
int mrbbc_break_take(MV *dst, MV *frame);
/* After a call given a block: 0 when nothing is pending, 1 when it took a break whose home is frame (dst has its value),
 * -2 when another exit is pending. */
int mrbbc_block_site(MV *dst, MV *frame);
/* A block's pending return or break across its protected region (mrb_lower.cpp): held while the region ends and its ensure
 * clause runs, then put back. */
void mrbbc_unwind_hold(long *status, MV *value, MV **home);
void mrbbc_unwind_release(long kind, const MV *value, MV **home);

/* The operators the binop helper takes (the opcode names of mruby's ops.h; NEQ is the SEND of "!="). */
enum mrbbc_op {
  MRBBC_OP_ADD,
  MRBBC_OP_SUB,
  MRBBC_OP_MUL,
  MRBBC_OP_DIV,
  MRBBC_OP_LT,
  MRBBC_OP_LE,
  MRBBC_OP_GT,
  MRBBC_OP_GE,
  MRBBC_OP_EQ,
  MRBBC_OP_NEQ,
  MRBBC_OP_POW, MRBBC_OP_MOD, MRBBC_OP_AND, MRBBC_OP_OR, MRBBC_OP_XOR, MRBBC_OP_CMP, MRBBC_OP_SHR
};

/* The methods of SEND0 that the producer lowers (the codes of mrb_lower.cpp). */
enum mrbbc_method { MRBBC_M_TO_S, MRBBC_M_SIZE, MRBBC_M_LENGTH, MRBBC_M_NOT, MRBBC_M_INSPECT,
                    MRBBC_M_FIRST, MRBBC_M_JOIN, MRBBC_M_NAME, MRBBC_M_SUPERCLASS, MRBBC_M_CLASS, MRBBC_M_FROZEN,
                    MRBBC_M_TO_I, MRBBC_M_ORD, MRBBC_M_OBJECT_ID,
                    MRBBC_M_SOURCE, MRBBC_M_CAPTURES, MRBBC_M_PRE_MATCH, MRBBC_M_POST_MATCH, MRBBC_M_ABS, MRBBC_M_FREEZE, MRBBC_M_DUP, MRBBC_M_CLONE, MRBBC_M_NIL_P, MRBBC_M_EMPTY_P, MRBBC_M_TO_SYM, MRBBC_M_INTERN, MRBBC_M_POP, MRBBC_M_BYTESIZE, MRBBC_M_MAX, MRBBC_M_BINARY, MRBBC_M_RANGE_BEGIN, MRBBC_M_RANGE_END, MRBBC_M_RANGE_EXCLUDE, MRBBC_M_LAST,
                    MRBBC_M_REVERSE, MRBBC_M_MESSAGE,
                    MRBBC_M_POSITIVE_P, MRBBC_M_NEGATIVE_P, MRBBC_M_NONZERO_P,
                    MRBBC_M_TO_A, MRBBC_M_VALID_ENCODING_P, MRBBC_M_INVERT, MRBBC_M_ENCODING, MRBBC_M_ZERO_P, MRBBC_M_TO_F, MRBBC_M_INFINITE_P, MRBBC_M_UMINUS, MRBBC_M_NAN_P, MRBBC_M_TRUNCATE, MRBBC_M_CLEAR, MRBBC_M_SHIFT, MRBBC_M_KEYS, MRBBC_M_VALUES, MRBBC_M_SORT, MRBBC_M_TALLY, MRBBC_M_UNIQ, MRBBC_M_EVEN_P, MRBBC_M_ODD_P,
                    MRBBC_M_CHR, MRBBC_M_MIN, MRBBC_M_FLATTEN, MRBBC_M_COMPACT, MRBBC_M_CHARS, MRBBC_M_BYTES, MRBBC_M_UPLUS, MRBBC_M_COUNT,
                    MRBBC_M_CURRENT, MRBBC_M_STAT, MRBBC_M_HASH, MRBBC_M_EACH_INDEX, MRBBC_M_BIT_LENGTH, MRBBC_M_SPLIT,
                    MRBBC_M_ANCESTORS,
                    MRBBC_M_HASH_INVERT, MRBBC_M_UNIQ_BANG,
                    /* the Complex (and Numeric) parts: real, imaginary, conjugate, arg, abs2, rectangular, polar, real? */
                    MRBBC_M_REAL, MRBBC_M_IMAG, MRBBC_M_CONJ, MRBBC_M_ARG, MRBBC_M_ABS2, MRBBC_M_RECT, MRBBC_M_POLAR,
                    MRBBC_M_REAL_P, MRBBC_M_COMPARE_BY_IDENTITY, MRBBC_M_SUM, MRBBC_M_PATH, MRBBC_M_MINMAX, MRBBC_M_SVALUE, MRBBC_M_TO_INT,
                    MRBBC_M_ASCII_ONLY_P, MRBBC_M_TIMES_ARY, MRBBC_M_SUCC, MRBBC_M_ID2NAME, MRBBC_M_START,
                    MRBBC_M_TO_R, MRBBC_M_NUMERATOR, MRBBC_M_DENOMINATOR, MRBBC_M_SINGLETON_CLASS_P, MRBBC_M_PEEK, MRBBC_M_REWIND, MRBBC_M_EACH,
                    MRBBC_M_NEXT, MRBBC_M_TO_STR };
/* The one-argument String (and Array) builtins (mrbbc_str_one; the codes of mrb_lower.cpp). */
enum mrbbc_str_one { MRBBC_S_INCLUDE, MRBBC_S_DEL_PREFIX, MRBBC_S_DEL_SUFFIX, MRBBC_S_PARTITION,
                  MRBBC_S_RPARTITION, MRBBC_S_CASECMP, MRBBC_S_CASECMP_P, MRBBC_S_EQUAL, MRBBC_S_GETBYTE,
                  MRBBC_S_DEL_PREFIX_BANG, MRBBC_S_DEL_SUFFIX_BANG,
                  MRBBC_S_ANYBITS, MRBBC_S_ALLBITS, MRBBC_S_NOBITS, MRBBC_S_FORCE_ENCODING, MRBBC_S_ENCODE,
                  MRBBC_S_ENCODE_BANG };
/* dst = recv.name(arg) for the one-argument String (and Array) builtins above; start_with? and end_with? take their
 * prefixes from argv[1..argc-1] (argv[0] is the receiver). dst may alias recv. */
void mrbbc_str_one(MV *dst, const MV *recv, const MV *arg, int which);
void mrbbc_str_any(MV *dst, const MV *argv, long argc, int which);
void mrbbc_str_any_splat(MV *dst, const MV *recv, const MV *ary, int which);
void mrbbc_str_squeeze(MV *dst, const MV *argv, long argc, int bang);
void mrbbc_str_codepoints(MV *dst, const MV *recv);
void mrbbc_str_grapheme_clusters(MV *dst, const MV *recv);
/* The chomp family (mrbbc_str_chomp; the codes of mrb_lower.cpp): chomp, chomp!, chop and chop! of recv, with the
 * separator arg when n is 1. The no-argument strip/lstrip/rstrip and case mappings, and their bang forms, are
 * mrbbc_str_mut; byteslice, index and rindex (one or two arguments) are mrbbc_str_idx. dst may alias recv. */
enum mrbbc_str_chomp { MRBBC_S_CHOMP, MRBBC_S_CHOMP_BANG, MRBBC_S_CHOP, MRBBC_S_CHOP_BANG };
enum mrbbc_str_mut { MRBBC_S_STRIP, MRBBC_S_LSTRIP, MRBBC_S_RSTRIP, MRBBC_S_STRIP_BANG, MRBBC_S_LSTRIP_BANG,
                     MRBBC_S_RSTRIP_BANG, MRBBC_S_DOWNCASE, MRBBC_S_UPCASE, MRBBC_S_CAPITALIZE, MRBBC_S_SWAPCASE,
                     MRBBC_S_DOWNCASE_BANG, MRBBC_S_UPCASE_BANG, MRBBC_S_CAPITALIZE_BANG, MRBBC_S_SWAPCASE_BANG };
enum mrbbc_str_idx { MRBBC_S_BYTESLICE, MRBBC_S_INDEX, MRBBC_S_RINDEX, MRBBC_S_FIND_INDEX };
/* center, ljust and rjust (mrbbc_str_justify; the codes of mrb_lower.cpp): n is 1 (the width) or 2 (the width and a pad) */
enum mrbbc_str_just { MRBBC_S_CENTER, MRBBC_S_LJUST, MRBBC_S_RJUST };
void mrbbc_str_justify(MV *dst, const MV *recv, const MV *first, long n, const MV *second, int which);
void mrbbc_str_chomp(MV *dst, const MV *recv, const MV *arg, long n, int which);
void mrbbc_str_mut(MV *dst, const MV *recv, int which);
/* String#each_char without a block: an Array of the one-byte Strings of recv */
void mrbbc_str_chars(MV *dst, const MV *recv);
/* CRuby's UTF-8 Strings from here on: lengths and indices in characters, inspect and case mappings by Unicode (the
 * closed-world prelude's __utf8_strings) */
void mrbbc_utf8_strings(void);
/* the prelude's unicode_normalize (argv: the String, the form's number, whether only to ask) */
void mrbbc_normalize(MV *dst, const MV *argv, long argc);
void mrbbc_str_lines(MV *dst, const MV *recv);
/* the case mappings with CRuby option arguments (argv: the receiver and argc - 1 options; which: enum mrbbc_str_mut) */
void mrbbc_str_case_opts(MV *dst, const MV *argv, long argc, int which);
void mrbbc_str_idx(MV *dst, const MV *recv, const MV *first, long n, const MV *second, int which);
/* UTF-8 scrub with the default replacement (n=0) or a String/nil replacement (n=1); no block/coercion. */
void mrbbc_str_scrub(MV *dst, const MV *recv, const MV *replacement, long n);
/* scrub! of the receiver in place (the replacement as scrub takes it); gives the receiver */
void mrbbc_str_scrub_bang(MV *dst, const MV *recv, const MV *replacement, long n);
/* encode(to, **opts) and encode!(to, **opts) (opts: the keyword hash, or NULL; bang: the in-place form) */
void mrbbc_str_encode_opts(MV *dst, const MV *recv, const MV *arg, const MV *opts, int bang);
/* encode([to[, from]], **opts) and encode!: to_arg/from_arg may be nil (UTF-8 / receiver's encoding); opts may be nil */
void mrbbc_str_encode2(MV *dst, const MV *recv, const MV *to_arg, const MV *from_arg, const MV *opts, int bang);
/* setbyte writes the byte value into recv at the index and gives the written byte. */
void mrbbc_str_setbyte(MV *dst, const MV *recv, const MV *at, const MV *value);
void mrbbc_str_bytesplice(MV *dst, const MV *recv, const MV *at, const MV *count, const MV *value);
/* The class-or-module reflection builtins (mrbbc_mod_query; the codes of mrb_lower.cpp): method_defined? and
 * const_defined? (the latter with the inherit flag when given). */
enum mrbbc_mod_query { MRBBC_S_METHOD_DEFINED, MRBBC_S_CONST_DEFINED, MRBBC_S_PRIVATE_METHOD_DEFINED,
                       MRBBC_S_PROTECTED_METHOD_DEFINED, MRBBC_S_PUBLIC_METHOD_DEFINED };
void mrbbc_mod_query(MV *dst, const MV *recv, const MV *arg, long n, const MV *second, int which);
/* tap (lower_send's tap): yields the receiver to the block and gives the receiver. */
void mrbbc_tap(MV *dst, const MV *recv, const MV *blk);
/* then and yield_self (lower_send's then): give the block's value for the receiver. */
void mrbbc_instance_eval(MV *dst, const MV *recv, const MV *blk);
void mrbbc_instance_exec(MV *dst, MV *argv, long argc, const MV *blk);
/* instance_exec with keyword arguments (argv[argc+1] is their hash, kw the flag): the block runs and -1 is returned, or, for a
 * Method of a program method, the number of the method to call with the keywords (mrbbc_user_call_kw). bshapes is the
 * lowering's mrbbc_blk_shapes. */
int mrbbc_instance_exec_kw(MV *dst, MV *argv, long argc, const MV *blk, long kw, const char *bshapes);
/* recv.call(args, **kw) of a block value or a Method: as mrbbc_instance_exec_kw, with the block's own self. */
int mrbbc_call_kw(MV *dst, MV *argv, long argc, const MV *recv, long kw, const char *bshapes);
int mrbbc_call_kw_blk(MV *dst, MV *argv, long argc, const MV *recv, long kw, const char *bshapes, const MV *given);
/* Array#sort! of no block (in place; *dst gets the receiver), Array#push(*ary), Kernel#rand (argv[1..argc]) and Array#sample
 * (argv[1..argc]: none or a count). */
void mrbbc_ary_sort_bang(MV *dst, const MV *recv);
void mrbbc_ary_push_splat(MV *dst, const MV *recv, const MV *ary);
/* class_variable_get (which 0), class_variable_set (1) and class_variable_defined? (2): argv[0] the class, argv[1] the name,
 * argv[2] the value of set. */
void mrbbc_cvar_call(MV *dst, const MV *argv, int which);
void mrbbc_then(MV *dst, const MV *recv, const MV *blk);
/* loop (lower_send's loop): yields forever; a break takes its value, any other pending exit passes through. */
void mrbbc_loop(MV *dst, const MV *blk);
/* catch(tag) { |tag| } (n arguments: 0 or 1; without a tag the block gets a new Object) and throw(tag[, value]) (n is the
 * count): the thrown value is the catch's, a throw with no catch of its tag (by identity) is UncaughtThrowError. */
void mrbbc_catch(MV *dst, const MV *tag, long n, const MV *blk);
void mrbbc_throw(const MV *tag, long n, const MV *value);
/* The metaprogramming declarations of the main program or a class body (mrbbc_metadef; the codes of mrb_lower.cpp). */
enum mrbbc_metadef { MRBBC_S_META_ALIAS, MRBBC_S_META_MODULE_FUNC, MRBBC_S_META_PRIVATE_CLASS, MRBBC_S_META_REMOVE, MRBBC_S_META_UNDEF };
void mrbbc_metadef(MV *dst, const MV *recv, const MV *argv, long argc, int which);
/* singleton_class as a value: the singleton class value of a class, a module or an object (the same one each time; it prints as
 * #<Class:Foo>, is a Class, and its reflective calls are the owner's singleton operations: see mrbbc_mod_op). */
void mrbbc_singleton_class(MV *dst, const MV *recv);
/* The Module methods of a class or module value and of a singleton class value, called with an explicit receiver or as a self
 * call (the codes of mrb_lower.cpp's mod_op_method): argv[0] is the receiver, argv[1..argc] the arguments. rid and wid are the
 * program's run-time reader and writer numbers (attr_*), shadow the builtin names it calls without a lookup (mrbbc_attr_dyn). */
enum mrbbc_modop { MRBBC_MO_SINGLETON_P, MRBBC_MO_ATTR_READER, MRBBC_MO_ATTR_WRITER, MRBBC_MO_ATTR_ACCESSOR,
                   MRBBC_MO_ALIAS_METHOD, MRBBC_MO_REMOVE_METHOD, MRBBC_MO_UNDEF_METHOD, MRBBC_MO_PRIVATE, MRBBC_MO_PUBLIC,
                   MRBBC_MO_PROTECTED };
/* undef_method of names in a `class << obj` body (argv[0] obj, argv[1..argc] the names) */
void mrbbc_undef_singleton(MV *dst, MV *argv, long argc);
void mrbbc_mod_op(MV *dst, const MV *recv, MV *argv, long argc, int op, int rid, int wid, const char *shadow);
/* The methods of a Regexp or a MatchData that take one argument (enum mrbbc_regex): =~, ===, match? and match. */
enum mrbbc_regex { MRBBC_RX_MATCH_OP, MRBBC_RX_EQQ, MRBBC_RX_MATCH_P, MRBBC_RX_MATCH, MRBBC_RX_SPLAT_EQQ /* `when *list` */ };
/* recv OP arg for those methods: a Regexp receiver (any String or Symbol argument, nil for =~ and match), or a String
 * receiver with a Regexp argument for =~, match and match?. Any other receiver of === is == (or kind_of? for a class). */
void mrbbc_regex_send(MV *dst, const MV *recv, const MV *arg, int which);
void mrbbc_regex_send_at(MV *dst, const MV *recv, const MV *arg, const MV *pos, int which);

/* String#sub and #gsub (global 1) of recv with a pattern (a Regexp, or a String matched literally) and a String repl, #scan
 * and #split (no limit) of recv with a pattern. A block or a Hash replacement is not lowered. */
void mrbbc_str_sub(MV *dst, const MV *recv, const MV *pat, const MV *repl, int global);
void mrbbc_str_scan(MV *dst, const MV *recv, const MV *pat);
void mrbbc_str_split(MV *dst, const MV *recv, const MV *pat);
void mrbbc_str_split_limit(MV *dst, const MV *recv, const MV *pat, const MV *limit);
/* The one-argument reflection methods (mrbbc_reflect): is_a? and kind_of?, respond_to? and instance_of?. */
enum mrbbc_reflection { MRBBC_R_IS_A, MRBBC_R_RESPOND_TO, MRBBC_R_INSTANCE_OF };
enum mrbbc_iterator { MRBBC_I_MAP, MRBBC_I_FIND, MRBBC_I_EACH, MRBBC_I_REJECT, MRBBC_I_MAP_BANG, MRBBC_I_FILTER, MRBBC_I_FLAT_MAP, MRBBC_I_FILTER_MAP, MRBBC_I_EACH_BYTE, MRBBC_I_EACH_OBJ, MRBBC_I_EACH_CHAR, MRBBC_I_SELECT, MRBBC_I_ANY, MRBBC_I_GROUP_BY, MRBBC_I_TRANSFORM_VALUES, MRBBC_I_TO_H, MRBBC_I_ALL, MRBBC_I_TAKE_WHILE, MRBBC_I_EACH_KEY, MRBBC_I_EACH_VALUE, MRBBC_I_EACH_INDEX, MRBBC_I_REJECT_BANG, MRBBC_I_TRANSFORM_VALUES_BANG, MRBBC_I_DETECT, MRBBC_I_FIND_ALL, MRBBC_I_TRANSFORM_KEYS, MRBBC_I_DROP_WHILE, MRBBC_I_SLICE_WHEN, MRBBC_I_CHUNK };
/* Builtin Array/String append, Array/Hash iteration, and String each_byte/each_char with an explicit block. dst may alias recv. */
void mrbbc_append(MV *dst, const MV *recv, const MV *value);
/* dst = recv.push(value) for an Array receiver (NoMethodError for any other); dst may alias recv. */
void mrbbc_push(MV *dst, const MV *recv, const MV *value);
void mrbbc_iter(MV *dst, const MV *recv, const MV *blk, int method);
/* each_with_object yields the element/pair with extra and returns extra. Lowered closure blocks are supported;
 * Symbol blocks and blockless enumeration remain unsupported. */
void mrbbc_iter2(MV *dst, const MV *recv, const MV *blk, const MV *extra, int method);
/* The Hash and Array accessor builtins (enum mrbbc_access): Hash#fetch (a key and an optional default; a missing key
 * without one is KeyError "key not found: ...", as the hash-ext fetch gives) and Hash#delete (the value, nil when
 * missing; a frozen hash cannot be modified, as hash_modify gives), each without a block; Array#fetch (an index and
 * an optional default, IndexError "index %i outside of array bounds: ..." without one, as __fetch gives) and
 * Array#delete (the last matching element, nil when none; == comparison, no frozen check, as mrb_ary_delete gives);
 * and two-argument Array#[] (mrb_ary_aget: beg and len, Integer-coerced). The receiver must be a Hash or an Array
 * (NoMethodError otherwise); a non-Integer slice index is "no implicit conversion of X into Integer" (TypeError) and a Float
 * one truncates (RangeError out of range, as mrb_as_int gives). No program code runs in these. */
enum mrbbc_access { MRBBC_A_FETCH, MRBBC_A_DELETE, MRBBC_A_SLICE, MRBBC_A_DROP };
void mrbbc_acc_fn(MV *dst, const MV *recv, const MV *args, long argc, int which);
/* Array#join of recv with the separator sep (nil for none, else a String, as mrb_get_args "|S!" gives). */
void mrbbc_join(MV *dst, const MV *recv, const MV *sep);

/* dst = a OP b. Anything the runtime does not implement for these operands is an error, never a wrong value. Never
 * returns on an error. dst may alias a or b. */
void mrbbc_binop(int op, MV *dst, const MV *a, const MV *b);
/* mrbbc_binop(op, a, a, a + 1): the VM's R[a] = R[a] OP R[a+1] */
void mrbbc_binop_at(int op, MV *a);

/* dst = an Integer/nil bounded Range; endpoints remain traced even when dst aliases first or last. */
void mrbbc_range_new(MV *dst, const MV *first, const MV *last, int exclude_end);
/* dst = a new string of the n bytes at p (a copy). */
void mrbbc_str_new(MV *dst, const char *p, long n);
/* the same with room for cap bytes, for a String that is appended to next (the lowering's STR_ROOM) */
void mrbbc_str_new_room(MV *dst, const char *p, long n, long cap);
/* dst = a String of the n bytes at p, which it does not copy: p must stay valid and unchanged (ROM, a mapped file). Its first
 * mutation copies the bytes. */
void mrbbc_str_new_static(MV *dst, const char *p, long n);
/* whether v is a String that borrows its bytes (mrbbc_str_new_static and the long slices of one): mruby's NOFREE, bytes
 * that stay valid for the run, which a native may keep a pointer into */
int mrbbc_str_borrowed(const MV *v);
/* BORROWED_WALK: after a collection (none outside mrbbc_run, so dead objects may be reported too), str(p, n, ctx) for each
 * String that borrows bytes (mrbbc_str_new_static and the long slices of one), and foreign(data, ctx) for each foreign value
 * of domain, whose borrowed bytes only its owner knows. What a platform asks before it reuses the memory under a borrow. */
void mrbbc_each_borrowed(void (*str)(const char *p, long n, void *ctx), const void *domain,
                         void (*foreign)(void *data, void *ctx), void *ctx);
/* A native is about to write v's bytes (mruby's mrb_str_modify): FrozenError for a frozen String, and a borrowed one
 * takes a copy of its bytes first. */
void mrbbc_str_modify(const MV *v);
/* v's bytes as a C string: NUL-terminated in place when its buffer has room, else NULL */
const char *mrbbc_str_cstr_inplace(const MV *v);
int mrbbc_str_view(const MV *value, const char **data, long *size);
/* path, made size bytes long and mapped for writing, as a binary String in dst that cannot grow; 0 where it cannot be */
int mrbbc_str_map_file(MV *dst, const char *path, long long size);
/* a String's encoding (MRBBC_ENC_UTF8 0, BINARY 1, US-ASCII 2), -1 for another value; and its change (a byte-level relabel, as
 * force_encoding) */
int mrbbc_str_enc(const MV *value);
void mrbbc_str_set_enc(MV *value, int enc);
/* dst = the superclass of the class cls (nil for Object, a module, or another value); mrbbc_is_module: 1 for a module */
void mrbbc_superclass(MV *dst, const MV *cls);
int mrbbc_is_module(const MV *cls);
void mrbbc_set_nil(MV *dst);
/* Ownership transfers only on successful return; domain prevents interpreting another embedder's payload. */
void mrbbc_foreign_new(MV *dst, const void *domain, void *data, void (*release)(void *));
void *mrbbc_foreign_data(const MV *value, const void *domain);
/* as mrbbc_foreign_new, with mark: called by the collector while it marks, to mark the values data holds (mrbbc_gc_mark) */
void mrbbc_foreign_new_marked(MV *dst, const void *domain, void *data, void (*release)(void *), void (*mark)(void *));
void mrbbc_gc_mark(const MV *v);
/* WeakRef (docs/notes/mrbbc-weakref.md): dst is a weak reference to target, which does not keep it alive (an immediate
 * target is held strongly). mrbbc_weakref_get sets dst to the object and returns 1, or to nil and returns 0 once it is
 * collected; mrbbc_weakref_alive is the second. A value that is not a WeakRef raises TypeError. */
void mrbbc_weakref_new(MV *dst, const MV *target);
int mrbbc_weakref_get(MV *dst, const MV *ref);
int mrbbc_weakref_alive(const MV *ref);
/* the Ruby WeakRef (an instance of the builtin class WeakRef, whose reference is weak): WeakRef.new(target) is
 * mrbbc_class_new; __getobj__ (WeakRef::RefError once collected) and weakref_alive? are the other two, on recv. */
void mrbbc_weakref_make(MV *dst, const MV *target);
void mrbbc_weakref_getobj(MV *dst, const MV *recv);
void mrbbc_weakref_alive_p(MV *dst, const MV *recv);
/* the word marked when it is the address of an object (the conservative collector's test; nothing under precise roots) */
void mrbbc_gc_mark_maybe(uintptr_t w);

/* dst = the symbol with the name p (static storage; the pointer is the symbol's identity). */
void mrbbc_sym(MV *dst, const char *name);
/* The same calls with the name as an index into the module's name table (mrbbc_lower --sym-ids), which the module
 * hands over with mrbbc_symtab_init before its other code runs: a small index is an immediate at the call site where a
 * name's address takes a literal-pool word. */
/* n names; sorted: their indexes in byte order of the names, as little-endian 16-bit numbers, or (const unsigned char
 * *)names when names[0, MRBBC_SYMTAB_HEAD) and the rest are each in byte order, so they need no index (NULL: no ROM
 * symbols, every name is interned at run time). The head is the indexes a two-byte Thumb instruction can load. */
#define MRBBC_SYMTAB_HEAD 256
void mrbbc_symtab_init(const char *const *names, long n, const unsigned char *sorted);
/* The 3-byte def rows' tables (mrbbc_lower --def-rows3, the runtime built -DMRBBC_DEF_ROWS3=1). */
void mrbbc_def_compact(const void *rows, const void *pal, const void *segs, long nsegs);
/* The two runs as one blob of names and a 16-bit offset for each of the n indexes (mrb_lower.cpp's pack_names). */
void mrbbc_symtab_init_blob(const char *names, const unsigned char *offs, long n, long split, long high);
void mrbbc_symtab_extra(long total);
/* the module's static names (sorted), handed over before its other code runs; see mrbbc_find_dyn */
/* --static-mixins: a computed send of include, extend or prepend is refused */
void mrbbc_static_mixins(void);
void mrbbc_core_first_name(const char *name);
void mrbbc_static_names_init(const char *const *names, long n);
/* COMPUTED_SEND_GUARD: the names a computed send may not select, each between spaces: strict whatever the receiver's
 * method is, own when the receiver has no method of the program's of the name (the lowering's flow_guard_names) */
void mrbbc_send_guard_init(const char *strict, const char *own);
int mrbbc_find_shared_i(long finder, const MV *self, const MV *recv, int sym, long argc, long kw);
int mrbbc_find_any_i(const MV *self, int sym, long argc, long kw);
int mrbbc_find_send_self_i(const MV *self, const MV *recv, int sym, long argc, long kw);
int mrbbc_find_ic_i(int finder, const MV *recv, int sym, long argc, long kw, void *ic);
int mrbbc_find_ic_self_i(const MV *self, const MV *recv, int sym, long argc, long kw, void *ic);
void mrbbc_no_method_i(const MV *recv, int sym) __attribute__((noreturn));
void mrbbc_send_fail_i(const MV *recv, int sym, int pub) __attribute__((noreturn));
void mrbbc_sym_i(MV *dst, int name);
void mrbbc_sym_cells(MV *cells, const char *ids, long n); /* the words of the program's Symbol literals */
void mrbbc_getiv_i(MV *dst, const MV *self, int name);
void mrbbc_setiv_i(const MV *self, int name, const MV *v);
/* the same where the lowering expects the name in slot j of self's class's layout (IVAR_LAYOUT) */
void mrbbc_getiv_s(MV *dst, const MV *self, int name, int j);
void mrbbc_setiv_s(const MV *self, int name, const MV *val, int j);
void mrbbc_getiv_f(MV *dst, const MV *self, int j);
void mrbbc_setiv_f(const MV *self, const MV *val, int j);
/* IVAR_LAYOUT: the layout of a program class's instances, given before its body runs: the n names' strings, or (--sym-ids)
 * their two-byte indexes in the module's symbol table */
void mrbbc_ivl_static(const MV *cls, const char *const *names, long n);
void mrbbc_ivl_static_k(const MV *cls, const unsigned char *keys, long n);
void mrbbc_getconst_i(MV *dst, int name);
void mrbbc_getconst_lex_i(MV *dst, int scope, int name);
void mrbbc_getconst_lex_c_i(MV *dst, int scope, int name, void *cell);
void mrbbc_getconst_ds_i(MV *dst, int slot, int scope, int name);
void mrbbc_getconst_ds0_i(MV *dst, int slot, int name);
void mrbbc_getmcnst_ds_i(MV *dst, int slot, int name);
void mrbbc_getmcnst_i(MV *dst, const MV *cbase, int name);
void mrbbc_setconst_i(const MV *target, int name, const MV *val);
void mrbbc_setmcnst_i(const MV *target, int name, const MV *val);
void mrbbc_def_in_mode_i(const MV *cls, int name, int id, long min, long max, int flags, const MV *mode);
void mrbbc_getglobal_i(MV *dst, int name);
void mrbbc_getglobal_plain_i(MV *dst, int name);
/* Intern an owned copy of a String name; NUL-bearing names are explicitly refused. */
void mrbbc_intern(MV *dst, const MV *string);

/* dst = a new empty array with room for cap elements. */
void mrbbc_ary_new(MV *dst, long cap);
/* ARRAY in one call: dst = a new array of the n values at src, in one allocation; dst may be in src. */
void mrbbc_ary_lit(MV *dst, const MV *src, long n);
void mrbbc_vals_minmax(MV *dst, const MV *src, long n, int max);
void mrbbc_vals_sum(MV *dst, const MV *src, long n);
void mrbbc_mret_ask(void);
long mrbbc_mret_take(void);
/* Floats returned unboxed (mrb_lower.cpp's flt_ret) */
void mrbbc_fret_ask(void);
long mrbbc_fret_take(void);
void mrbbc_fret_give(double d);
long mrbbc_fret_got(void);
double *mrbbc_fret_slot(void);
/* Float block results (mrb_lower.cpp's flt_blk) */
void mrbbc_fret_ask_fpin(double d);
double *mrbbc_fpin_slot(void);
void mrbbc_it_push_flt(MV *st, double d);
void mrbbc_flt_box_share(MV *dst, double d, const MV *p, const MV *q);
long mrbbc_flt_same(double a, double b);
/* Float upvars kept in a private box (mrb_lower.cpp's pvf_all) */
void mrbbc_pvf_set(MV *slot, double d);
void mrbbc_pvf_expose(MV *v);
/* Floats kept unboxed in instance variables (mrb_lower.cpp's "Floats across calls") */
void mrbbc_setiv_flt(const MV *self, const char *name, double d, void *cell);
void mrbbc_getiv_ic_give(MV *dst, const MV *self, const char *name, void *cell);
void mrbbc_setiv_flt_i(const MV *self, int sym, double d, void *cell);
void mrbbc_getiv_ic_give_i(MV *dst, const MV *self, int sym, void *cell);
void mrbbc_flt_stage(long i, double d);
/* Float items of Arrays kept unboxed (mrb_lower.cpp's emit_ary_get and emit_ary_set_flt) */
double *mrbbc_ary_fd(void *p);
void mrbbc_ary_fbox(void *p, void *e);
int mrbbc_new_simple_flt(MV *dst, const MV *cls, const MV *args, long n, void *cell, const char *const *table, long fmask);
/* Objects that do not escape (mrb_lower.cpp's esc_*, "Objects that do not escape" in mrbbc-pathb.md): the new of a class
 * whose initialize only sets instance variables from its parameters, with a dead instance of the class reused; the escape
 * epoch; an owned instance that died; and the owned value a method returns to its caller. */
int mrbbc_new_simple(MV *dst, const MV *cls, const MV *args, long n, void *cell, const char *const *table);
long mrbbc_esc_epoch(void);
void mrbbc_esc_bump(void);
void mrbbc_obj_dead(const MV *v, long e0);
void mrbbc_esc_ret(const MV *v, long own, long e0);
int mrbbc_esc_take(const MV *v);
/* Objects kept on the stack (mrb_lower.cpp's stk_*, "Objects kept on the stack" in mrbbc-pathb.md): the simple new of a
 * site whose instance is made in a slot of the caller's C frame (rec, MRBBC_OBJ_REC_BYTES); a stack object that a call
 * may keep moves to the heap (mrbbc_stk_escape: its slot keeps the copy, and the count of moves grows), and a register
 * that held one that moved takes the copy (mrbbc_stk_fix). Any other value is left as it is. */
#define MRBBC_OBJ_REC_BYTES 512
int mrbbc_new_stack(MV *dst, const MV *cls, const MV *args, long n, void *cell, const char *const *table, void *rec);
int mrbbc_new_stack_flt(MV *dst, const MV *cls, const MV *args, long n, void *cell, const char *const *table, long fmask,
                        void *rec);
void mrbbc_stk_escape(MV *v);
void mrbbc_stk_fix(MV *v);
long *mrbbc_stk_counter(void);
/* a caller's slot that the method it calls next makes its returned instance in (NULL: none; mrbbc_new_stack then makes a
 * heap one) */
void mrbbc_sret_ask(void *rec);
void *mrbbc_sret_take(void);
/* the program method an operator of an object calls (-1: mrbbc_binop's path), with a 48-byte cell of the site */
int mrbbc_find_op(const MV *recv, const char *name, void *cell);
void mrbbc_vals_aref(MV *dst, const MV *src, long n, const MV *idx);
/* `[src[0], ..., src[n-1]].include?(arg)` of a literal array that is not made (the lowering's ary_fuse): Array#include?'s
 * loop on the registers. dst may be one of the sources. */
void mrbbc_vals_include(MV *dst, const MV *src, long n, const MV *arg);
/* the same for a literal array of n String literals, none of which is made: tab holds each one as its length (4 bytes, low
 * byte first) and its bytes, one after the other */
void mrbbc_strs_include(MV *dst, const MV *arg, const char *tab, long n);
/* A literal array that is only the right operand of an operator or the argument of a lookup, and is not made (the lowering's
 * ARY_OPERAND): its n items are at src, or String literals in a packed table (tab, as mrbbc_strs_include's). Each answers for
 * the receivers whose method is the core's: the answer goes to *a, the receiver's register, and 1 or 0 is returned (for ==
 * and !=, the answer itself). -1: another receiver; nothing was done, and the caller makes the array and goes on as usual. */
int mrbbc_vals_eq(MV *a, const MV *src, long n, int neg);
int mrbbc_strs_eq(MV *a, const char *tab, long n, int neg);
int mrbbc_vals_key_aref(MV *a, const MV *src, long n);
int mrbbc_vals_add(MV *a, const MV *src, long n);
int mrbbc_vals_concat(MV *a, const MV *src, long n);
int mrbbc_vals_key_p(MV *a, const MV *src, long n, int include);
/* a[0] = a[0][a[1]..a[2]] (... when exclude) and 1, with no Range made (the lowering's RANGE_INDEX), for a String of no
 * program class or an Array and bounds that are Integers or nil; else 0 with nothing done. */
int mrbbc_slice_at(MV *a, int exclude);
/* A String that is only appended or added, not made (the lowering's PIECE): the n bytes at p of a literal, or the byte of
 * a[1].chr. a[0] is the receiver and gets the result; 0 with nothing done unless it is a String of no program class (that is
 * not frozen, to append). mrbbc_strcat_lit is mrbbc_strcat of the literal. */
int mrbbc_append_lit(MV *a, const char *p, long n);
int mrbbc_append_chr(MV *a);
int mrbbc_str_store(const MV *a, int size);
int mrbbc_add_lit(MV *a, const char *p, long n);
/* a[0] + a[1] of two Strings of one encoding or of two Arrays, appended to a[0], which nothing else holds (the lowering's OWN_SUM), and 1;
 * else 0 with nothing done. */
int mrbbc_append_own(MV *a);
void mrbbc_strcat_lit(MV *dst, const char *p, long n);
/* A character of a String that is only compared (the lowering's CHR_EQ), left as its byte: that of a[0][a[1]] and s[0], for a
 * String of no program class and an Integer in range, else -1 with nothing done. mrbbc_chr_include is *a.include? of the
 * String of the byte ch, the answer in *a, for a String or an Array whose items it can compare; -1: the caller makes the
 * String and goes on as usual. */
int mrbbc_chr_at(const MV *a);
int mrbbc_chr_at0(const MV *s);
int mrbbc_chr_include(MV *a, int ch);
/* A character kept in a local as its byte (the lowering's CHR_LOCAL): mrbbc_chr_at's byte with the String's encoding above it,
 * or -1, and the String of such a number. */
int mrbbc_chr_enc_at(const MV *a);
int mrbbc_chr_enc_at0(const MV *s);
void mrbbc_chr_make(MV *dst, int ch);
/* The String literal that is the argument of a core method (the lowering's STR_ARG), whose receiver is dst[-1]: the site's one
 * frozen String, kept in *cell, for an Array (ary: the method is join or pack) or a String of no program class; else a new String. */
void mrbbc_str_new_arg(MV *dst, const char *p, long n, MV *cell, int ary);
/* a[1].join(a[2]) (a[1].join unless sep) appended to a[0], a String nothing else holds, and 1, for an Array of Strings of
 * a[0]'s encoding (the lowering's JOIN_OWN); else 0 with nothing done. */
int mrbbc_join_own(MV *a, int sep);
/* dst = the array of the n String literals of a packed table, frozen Strings when frozen */
void mrbbc_strs_ary(MV *dst, const char *tab, long n, int frozen);
void mrbbc_aref_spread(MV *r, long n);
void mrbbc_vargs_ask(long pos, const MV *items, long n);
long mrbbc_vargs_take(void);
void mrbbc_vargs_fill(MV *dst, long pos, long cap);
void mrbbc_vargs_aref(MV *dst, const MV *slot, const MV *idx);
void mrbbc_vargs_pass(long pos, const MV *slot, long mask, long bit);
void mrbbc_vargs_make(MV *dst, const MV *slot, long mask, long bit);
void mrbbc_vrest_ask(long pos, const MV *arg, const MV *ext);

/* ary.push(v). ary is an array register. */
void mrbbc_ary_push(MV *ary, const MV *v);

/* Splats (vm.c's mrb_ary_splat, see mrbrt.c): dst = splat(v); ARYCAT appends splat(src) to dst (or takes it when dst is nil).
 * A splat call's arguments are the elements of an array: mrbbc_splat_argv gives a vector of self and those elements (its count
 * is mrbbc_ary_len of the array). */
void mrbbc_splat(MV *dst, const MV *v);
void mrbbc_ary_cat(MV *dst, const MV *src);
/* ARYCAT of a splat that only a send, __send__ or public_send reads (the lowering checks the next instruction): an Array
 * splatted alone (dst nil) is passed as it is, since the send copies its elements before anything runs; else mrbbc_ary_cat. */
void mrbbc_ary_cat_arg(MV *dst, const MV *src);
/* ARGARY's rest (vm.c): the elements of src appended to the array dst when src is an Array, nothing otherwise. */
void mrbbc_ary_cat_array(MV *dst, const MV *src);
MV *mrbbc_splat_argv(const MV *self, const MV *ary);
/* The same with keyword arguments: the hash kw after the elements (argv[len + 1], where the callee finds it when the call's
 * keyword flag is set). */
MV *mrbbc_splat_argv_kw(const MV *self, const MV *ary, const MV *kw);
long mrbbc_ary_len(const MV *ary);

/* dst = recv[idx] (GETIDX). dst may alias recv. */
void mrbbc_getidx(MV *dst, const MV *recv, const MV *idx);
void mrbbc_gc_stat(MV *dst, const MV *recv, const MV *key); /* GC.stat(key) */
/* mrbbc_getidx(a, a, a + 1): GETIDX's R[a] = R[a][R[a+1]] */
void mrbbc_getidx_at(MV *a);
void mrbbc_ary_own(MV *v);
/* mrbbc_sym_i of a[1], then a[0] = a[0][a[1]], or a[0] == a[1] */
void mrbbc_getidx_sym_i(MV *a, int name);
void mrbbc_eq_sym_i(MV *a, int name);
/* The whole function of an attribute reader or writer (mrb_lower.cpp's lower_accessor): it returns 0, a method's flag */
int mrbbc_attr_get_i(MV *ret, const MV *argv, int name);
int mrbbc_attr_set_i(MV *ret, const MV *argv, int name);

/* dst = recv[0] (GETIDX0). dst may alias recv. */
void mrbbc_getidx0(MV *dst, const MV *recv);

/* recv[idx] = v (SETIDX; the producer copies v into the result register afterwards). */
void mrbbc_setidx(const MV *recv, const MV *idx, const MV *v);

/* dst = str_cat(dst, to_s(src)) (STRCAT): dst must be a string. dst may alias src. */
void mrbbc_strcat(MV *dst, const MV *src);

/* dst = recv.m() for the methods of enum mrbbc_method (SEND0). dst may alias recv. */
void mrbbc_send0(MV *dst, const MV *recv, int m);
/* The methods only Ruby 4.0's core Set has (add, add?, delete?, subset?, superset?, disjoint?, union, ...), to_set, eql?,
 * Array#union/difference/intersection, and Mutex's and Monitor's (synchronize, lock, unlock, mon_initialize, ...), by name:
 * argv[0] is the receiver and argv[1..argc] the arguments, blk the block (nil for none). dst may alias argv[0]. */
void mrbbc_set_send(MV *dst, MV *argv, long argc, const MV *blk, const char *name);
/* The one-argument builtins of mrbbc_send1_more and the block methods of mrbbc_blk_misc, by code. */
enum mrbbc_send1_more { MRBBC_S1_TO_I, MRBBC_S1_COUNT, MRBBC_S1_TAKE, MRBBC_S1_DELETE_AT, MRBBC_S1_REPLACE, MRBBC_S1_CLOCK_GETTIME,
                       MRBBC_S1_SLICE_BANG, MRBBC_S1_COVER,
                       MRBBC_S1_EACH_SLICE, MRBBC_S1_EACH_CONS, MRBBC_S1_HASH_DEFAULT_EQ,
                       MRBBC_S1_MATCH_BEGIN, MRBBC_S1_MATCH_END, MRBBC_S1_MATCH_OFFSET,
                       MRBBC_S1_ANY_P, MRBBC_S1_NONE_P, MRBBC_S1_ALL_P, MRBBC_S1_DIV, MRBBC_S1_POP_N, MRBBC_S1_FIND,
                       MRBBC_S1_HASH_DEFAULT_PROC_EQ };
void mrbbc_send1_more(MV *dst, const MV *recv, const MV *arg, int which);
enum mrbbc_blk_misc { MRBBC_B_COUNT, MRBBC_B_NONE, MRBBC_B_DELETE_IF, MRBBC_B_SORT, MRBBC_B_SORT_BANG, MRBBC_B_INJECT, MRBBC_B_EACH_CONS,
                      MRBBC_B_STEP, MRBBC_B_EACH_SLICE, MRBBC_B_SUB, MRBBC_B_GSUB, MRBBC_B_SUB_BANG, MRBBC_B_GSUB_BANG, MRBBC_B_SCAN, MRBBC_B_ZIP,
                      MRBBC_B_GREP, MRBBC_B_GREP_V, MRBBC_B_FILL, MRBBC_B_UNIQ, MRBBC_B_UNIQ_BANG, MRBBC_B_REDUCE,
                      MRBBC_B_PARTITION, MRBBC_B_SORT_BY_BANG, MRBBC_B_MAX_BY, MRBBC_B_MIN_BY, MRBBC_B_EACH_PAIR, MRBBC_B_SUM,
                      MRBBC_B_EACH_LINE, MRBBC_B_BSEARCH, MRBBC_B_BSEARCH_INDEX };
void mrbbc_blk_misc(MV *dst, const MV *recv, const MV *blk, const MV *args, long nargs, int which);
/* The builtins of any argument count of mrbbc_send_more, by code (args are R[a+1] on, nargs their count): slice! of a String
 * or an Array, Array#rotate and rotate!, unshift and prepend (UNSHIFT_SPLAT: args[0] is the Array of a splat), tr, tr!,
 * tr_s and tr_s!, Array#zip and transpose, File.extname, File.basename, and sub! and gsub! with a String replacement; dig of
 * a Hash or an Array, Array#at, Hash#except, slice (a Hash's keys, an Array's or a String's [] of one or two), values_at,
 * !~, has_key? and member? of a Hash, Array#flatten! and compact!, Array#intersect?, one? and all? without a block,
 * Hash#to_hash, String#lines, ceil and reverse!. A negative nargs is a splat: args[0] is the Array of the arguments. */
enum mrbbc_send_more { MRBBC_X_SLICE_BANG, MRBBC_X_ROTATE, MRBBC_X_ROTATE_BANG, MRBBC_X_UNSHIFT, MRBBC_X_UNSHIFT_SPLAT, MRBBC_X_TR,
                       MRBBC_X_TR_BANG, MRBBC_X_TR_S, MRBBC_X_TR_S_BANG, MRBBC_X_ZIP, MRBBC_X_TRANSPOSE, MRBBC_X_EXTNAME,
                       MRBBC_X_BASENAME, MRBBC_X_SUB_BANG, MRBBC_X_GSUB_BANG, MRBBC_X_GREP, MRBBC_X_GREP_V, MRBBC_X_FILL,
                       MRBBC_X_CPX_POLAR, MRBBC_X_CPX_RECT,
                       MRBBC_X_STEP, MRBBC_X_INJECT, MRBBC_X_REDUCE, MRBBC_X_DIG, MRBBC_X_AT, MRBBC_X_EXCEPT, MRBBC_X_SLICE,
                       MRBBC_X_VALUES_AT, MRBBC_X_NOT_MATCH, MRBBC_X_HAS_KEY, MRBBC_X_MEMBER, MRBBC_X_FLATTEN_BANG,
                       MRBBC_X_COMPACT_BANG, MRBBC_X_INTERSECT_P, MRBBC_X_ONE_P, MRBBC_X_ALL_P, MRBBC_X_TO_HASH, MRBBC_X_LINES,
                       MRBBC_X_CEIL, MRBBC_X_CONCAT, MRBBC_X_INSERT, MRBBC_X_PRODUCT, MRBBC_X_REVERSE_BANG };
void mrbbc_send_more(MV *dst, const MV *recv, const MV *args, long nargs, int which);
/* Kernel#Complex(a[, b]) of the arguments argv[1..argc] (argv[0] is self): a Complex of Integer or Float parts. */
void mrbbc_kernel_complex(MV *dst, MV *argv, long argc);
/* Kernel#Rational(x[, y]) of the arguments argv[1..argc] (argv[0] is self). */
void mrbbc_kernel_rational(MV *dst, MV *argv, long argc);
/* recv.KIND.with_index(offset) { |x, i| } and recv.KIND.each_with_index { |x, i| } of a blockless map, each, select,
 * filter, reject, filter_map or flat_map (the lowering fuses the two calls; no Enumerator is made): the block gets each
 * element of an Array (a Hash's [key, value] pairs, a Range's Integers) and its index plus the offset (nil: 0). */
enum mrbbc_with_index { MRBBC_WI_MAP, MRBBC_WI_EACH, MRBBC_WI_SELECT, MRBBC_WI_REJECT, MRBBC_WI_FILTER_MAP, MRBBC_WI_FLAT_MAP, MRBBC_WI_EACH_LINE };
void mrbbc_with_index(MV *dst, const MV *recv, const MV *blk, const MV *offset, int kind);
void mrbbc_with_object(MV *dst, const MV *recv, const MV *obj, const MV *blk);
/* The last match of a Regexp ($~ and the globals made from it), which =~, match, ===, and the block forms of sub, gsub,
 * sub!, gsub! and scan set (one state for the program, as mruby-onig-regexp's globals are, not one per frame as CRuby's):
 * which is a group number 0..9 ($& is 0), or one of enum mrbbc_match_global. */
enum mrbbc_match_global { MRBBC_MG_MATCH = -1, MRBBC_MG_PRE = -2, MRBBC_MG_POST = -3, MRBBC_MG_LAST_GROUP = -4 };
void mrbbc_match_global(MV *dst, int which);
/* the last match of a method that reads it, kept in SLOT over the calls the method makes */
void mrbbc_match_hold(MV *slot);
void mrbbc_match_unhold(MV *slot);

/* dst = recv.is_a?(arg), recv.respond_to?(arg) or recv.instance_of?(arg) (which: enum mrbbc_reflection). is_a? takes a
 * class or a module (a module is an ancestor when the class or a superclass includes it, see mrbbc_include); respond_to?
 * answers for a name the program defines (true, as mruby's public top-level defs are) and is an error for any other name,
 * since the builtin names are not listed; instance_of? is the exact class. */
void mrbbc_reflect(MV *dst, const MV *recv, const MV *arg, int which);
void mrbbc_respond_to(MV *dst, const MV *recv, const MV *name, const MV *all, long n);
/* n with this bit: a name that is not in the program's symbol table (one made at run time) is a NotImplementedError, as the table
 * has no string for some of the program's methods (mrbbc_lower --literal-respond-to) */
#define MRBBC_RESPOND_WRITTEN 4
/* mrbbc_regex_send, mrbbc_reflect and mrbbc_respond_to with the unwind flag (mrbbc_unwinding) as the result: a lowered call
 * takes it in place of a call of mrbbc_unwinding after them */
int mrbbc_regex_send_u(MV *dst, const MV *recv, const MV *arg, int which);
int mrbbc_reflect_u(MV *dst, const MV *recv, const MV *arg, int which);
int mrbbc_respond_to_u(MV *dst, const MV *recv, const MV *name, const MV *all, long n);
/* include (which 0) and extend (which 1) of the program modules argv[1..argc] on recv (argv[0]); dst = recv. */
/* the hooks method_added, singleton_method_added and inherited (mrbrt.c, "the hooks of a definition") */
void mrbbc_def_hooks(void);
void mrbbc_const_hooks(void);
/* a super in an aliased method starts from the class that defines the method, as in CRuby, and not from the alias's, as in mruby */
void mrbbc_alias_supers(void);
/* UM_PLAIN: define_method of an UnboundMethod of a plain def makes an entry of the def's own number (the lowering calls whatever
 * number a lookup gives: mrb_lower.cpp um_plain) */
void mrbbc_um_plain(void);
/* mrbbc_lower --attr-link-count: a call ATTR_LINK predicted, and whether the lookup found the predicted method. With
 * MRBBC_ATTR_LINK_STATS set the totals are written to stderr when the program exits. */
void mrbbc_attr_link_count(int hit);
void mrbbc_const_added(void);
void mrbbc_inherit_hooks(void);
void mrbbc_inherited(const MV *cls);
void mrbbc_include(MV *dst, const MV *recv, const MV *argv, long argc, int which);
/* prepend of the program modules argv[1..argc] in front of the class or module recv (argv[0]), Module#prepend; dst = recv. */
void mrbbc_prepend(MV *dst, const MV *recv, const MV *argv, long argc);
/* recv.prepend(args[0..nargs)): a class's or module's (mrbbc_prepend), otherwise Array#prepend (unshift); dst = recv. */
void mrbbc_send_prepend(MV *dst, const MV *recv, const MV *args, long nargs);
/* send, __send__ (pub 0) and public_send (pub 1) of a splat: ary is [name, args...]. The program method of the name on recv
 * runs with the other elements as its arguments and blk as its block, its value in *ret, and the result is 1; 0 when no
 * program method of recv has the name (the caller then tries the builtins, see mrbbc_splat_shift). */
int mrbbc_send_splat(MV *ret, const MV *recv, const MV *ary, MV *blk, int pub);
/* The name of a splat send (ary[0], into *name) and its first argument (ary[1], into *arg1, when there is one); the count of
 * the arguments after the name. An empty splat is mruby's ArgumentError (given 0, expected 1+). */
long mrbbc_splat_shift(MV *name, MV *arg1, const MV *ary);
/* ROW_DISPATCH: the elements of a plain Array of n, else zeros (the lowered code compares each with a predicted row's) */
const MV *mrbbc_row_items(const MV *row, long n);
/* SPLAT_COUNTS (a builtin called with a splat): the Array's elements into regs[0..], when there are no more than max;
 * the count. */
long mrbbc_splat_spread(MV *regs, long max);
/* new with a splat: the instance of cls in *dst (mrbbc_alloc), refusing the builtin classes whose new takes arguments the
 * lowering runs only with a fixed count (Class, Hash, Array). */
void mrbbc_alloc_splat(MV *dst, const MV *cls);

/* Method names known at run time (mrbrt.c, "Method names known only at run time"). mrbbc_name_is is true when the name
 * value (a Symbol or a String, a TypeError for any other) is the name s. mrbbc_find_any is send's lookup: the method of
 * recv's class chain, a top-level one included, or -1 (then the builtin or mrbbc_send_fail runs). mrbbc_send_fail raises
 * the NoMethodError of a name no method answers (pub: public_send, where a top-level def is private), or NotImplementedError
 * for a builtin name. mrbbc_ivar_dyn is instance_variable_get, _set and _defined? (enum mrbbc_ivar_op) of a name value.
 * mrbbc_const_get is mod.const_get of a name value, a path such as A::B allowed. */
enum mrbbc_ivar_op { MRBBC_IVAR_GET, MRBBC_IVAR_SET, MRBBC_IVAR_DEFINED };
int mrbbc_name_is(const MV *name, const char *s);
int mrbbc_find_any(const MV *recv, const char *name, long argc, long kw);
/* the method number of an instance method of the class cls (a program or a native one), -1 for none */
int mrbbc_instance_method_id(const MV *cls, const char *name);
void mrbbc_send_fail(const MV *recv, const char *name, int pub) __attribute__((noreturn));
/* A call to a builtin of one class (String or Array) at a count outside its arity: ArgumentError for that class, NoMethodError for
 * any other receiver (mrbbc_arity_fail in mrbrt.c). */
void mrbbc_arity_fail(const MV *recv, const char *name, long given) __attribute__((noreturn));
/* CORE_RESULTS_CHECK (mrbbc_lower --check-core-results, a test build): see mrbrt.c */
int mrbbc_check_class(const MV *v);
void mrbbc_check_result(const MV *res, int cls, int arg, const char *name, int argc, int mask);
void mrbbc_send_fail_dyn(const MV *recv, const MV *name, int pub) __attribute__((noreturn));
/* The same where the call's count of arguments is known: a count that the builtin's method in the pinned mruby does not take is
 * its ArgumentError (CORE_ARITY, mrbbc_core_arity.inc) in place of the NotImplementedError. */
void mrbbc_send_fail_n(const MV *recv, const char *name, int pub, long given) __attribute__((noreturn));
void mrbbc_send_fail_dyn_n(const MV *recv, const MV *name, int pub, long given) __attribute__((noreturn));
int mrbbc_find_no_name(const MV *recv, const MV *name, int pub);
int mrbbc_ivar_defined(const MV *self, const char *key); /* a stored name: "@a", or a hidden one without the @ */
void mrbbc_ivar_dyn(MV *dst, const MV *self, const MV *name, const MV *val, int op);
/* attr_reader, attr_writer and attr_accessor (kind 0, 1, 2) of names known at run time (argv[1..argc]) on the class self: the
 * accessors are the lowering's run-time reader and writer bodies (rid, wid), whose instance variable the lookup hands to
 * mrbbc_dyn_attr_call. mrbbc_dyn_attr_find is send's lookup of such an accessor by a name value (-1 for none). See mrbrt.c.
 * mrbbc_attr_value is the calls' value: the Array of the names of the methods they define. */
void mrbbc_attr_value(MV *dst, const MV *argv, long argc, int kind);
void mrbbc_attr_dyn(MV *dst, const MV *self, const MV *argv, long argc, int kind, int rid, int wid, const MV *mode,
                    const char *shadow);
void mrbbc_dyn_attr_call(MV *ret, MV *argv, int writer);
int mrbbc_dyn_attr_find(const MV *recv, const MV *name, long argc, int pub);
/* (the top level of a program that computes the name of an attr_* call tells the runtime of the two bodies: mrb_lower.cpp) */
void mrbbc_dyn_attr_ids(int rid, int wid, const char *shadow);
void mrbbc_const_get(MV *dst, const MV *mod, const MV *name);
void mrbbc_const_get2(MV *dst, const MV *mod, const MV *name, const MV *inherit);
/* dst = recv.round(digits) for an Integer or a Float (n is 0 for round with no argument, and digits is then unused; else 1).
 * dst may alias recv. */
void mrbbc_round(MV *dst, const MV *recv, long n, const MV *digits);
/* round(half: mode) and round(digits, half: mode): key and mode are the call's keyword and its value */
void mrbbc_round_half(MV *dst, const MV *recv, long n, const MV *digits, const MV *key, const MV *mode);
/* print of the main object: each argument's to_s, no separator, no newline (or $stdout's print once the program set it;
 * argv[0] is replaced by it) */
void mrbbc_kernel_print(MV *argv, long argc);
void mrbbc_kernel_p(MV *dst, MV *argv, long argc);

/* Writes a boolean to dst (the producer uses it for the result of a comparison). */
void mrbbc_set_bool(MV *dst, int truth);

/* Kernel#puts of argv[1..n] (argv[0] is self, replaced by $stdout once the program set it): see mrbbc_puts in mrbrt.c. */
void mrbbc_puts(MV *argv, long n);
/* Kernel#warn of argv[1..n] (argv[0] is self, replaced by $stderr once the program set it): see mrbbc_warn in mrbrt.c. */
void mrbbc_warn(MV *argv, long n);
void mrbbc_warn_kw(MV *argv, long n);
/* Prints a value the way mruby's p prints it (inspect), then a newline. */
void mrbbc_print(const MV *v);

/* Prints "NAME: MESSAGE (CLASS)" on stderr and exits with status 1, the way the mruby executable reports an uncaught
 * exception (the program name stands where mruby prints file:line; the test compares what follows the last colon). */
void mrbbc_raise(const char *cls, const char *message) __attribute__((noreturn));

/* The program name for the messages (set by the driver). */
extern const char *mrbbc_progname;

/* Runs the program's entry (the lowered mrb_irep_0) under the collector: it records the C stack, calls entry with ret (its
 * result slot, a root while it runs), and turns the collector off when it returns. MRBBC_GC_THRESHOLD=N in the environment
 * forces a collection every N bytes of allocation (1: before every allocation). The collector is off outside mrbbc_run.
 * mrbbc_gc_collect collects now (a no-op outside mrbbc_run), mrbbc_gc_count is the number of objects allocated and not yet
 * swept, and mrbbc_gc_set_threshold forces the threshold to bytes (0 gives it back to the automatic one). */
void mrbbc_run(void (*entry)(MV *ret), MV *ret);
/* mrbbc_run without the exit: for a program that must keep the process (an Arduino sketch's setup() or loop(); see
 * docs/notes/mrbbc-pathb.md, "An Arduino sketch for the Wio"). It returns MRBBC_RUN_OK (1) when the entry returned (*ret is
 * its value), MRBBC_RUN_ERROR (0) when an error was not rescued: nothing is printed, *ret is nil and *error (when not NULL)
 * holds the error's class name (kind) and message, so the caller reports it, runs the program again or halts; and
 * MRBBC_RUN_EXIT (2) when the program called Kernel#exit or exit!: *ret is nil, *error holds "SystemExit" and "exit", and
 * mrbbc_run_exit_status() is the exit's status (exit(3): 3; exit and exit(true): 0; exit(false) and exit!: 1). exit runs
 * the ensure clauses it leaves (no rescue clause takes it); exit! runs none. It may be called again after any of them.
 * mrbbc_run, the hosted drivers' call, prints an error and exits with status 1, and its exit and exit! end the process. */
#define MRBBC_RUN_ERROR 0
#define MRBBC_RUN_OK 1
#define MRBBC_RUN_EXIT 2
int mrbbc_run_status(void (*entry)(MV *ret), MV *ret, MrbbcCallError *error);
int mrbbc_run_exit_status(void);
void mrbbc_gc_collect(void);
/* The conservative collector's pool (MRBBC_GC_CONSERVATIVE, not the walking one): a block of n bytes from one of its free cells,
 * for a program's allocation that malloc could not serve, or NULL; and its free (1 when p was such a block, 0 for malloc's). */
void *mrbbc_pool_native_alloc(size_t n);
int mrbbc_pool_native_free(void *p);
/* The pool's free cells, for a heap probe: out[0] chunks, [1] free bytes on the lists, [2] the unused rest of the current
 * chunk, [3] the biggest free cell, [4..9] free bytes by cell size (to 16, 32, 64, 128, 256, 512 bytes). */
void mrbbc_pool_stats(size_t *out);
long mrbbc_gc_count(void);
void mrbbc_gc_set_threshold(long bytes);
void mrbbc_gc_register(const MV *v);
void mrbbc_gc_unregister(const MV *v);

#ifdef __cplusplus
}
#endif
#ifdef __cplusplus
extern "C" {
#endif
/* accessors for the mruby compatibility layer (tests/mrbbc/runtime/mruby_compat): symbols by index and name, array items,
 * hash entries, the class of a program object and a class's name, and a value's identity word */
long mrbbc_sym_index(const MV *v);
const char *mrbbc_sym_name(long index);
void mrbbc_sym_from_index(MV *dst, long index);
void mrbbc_ary_items(const MV *ary, const MV **items, long *len);
long mrbbc_hash_size(const MV *hash);
void mrbbc_hash_key(MV *dst, const MV *hash, long i);
void mrbbc_hash_val(MV *dst, const MV *hash, long i);
void mrbbc_obj_class(MV *dst, const MV *v);
int mrbbc_obj_is_a_name(const MV *v, const char *cls_name);
long mrbbc_obj_cls_word(const MV *v);
void mrbbc_cls_word_set(long *cell, const MV *cls);
void mrbbc_cls_word_init(long *cell, const char *name);
/* RECV_GUARD_TABLE: a row is a 3-byte compact header (meta_idx:5 | (count-1):3, selector u16 LE; meta_idx < 31 and
 * 1 <= count <= 8, so byte 0 != 0xff) or an 8-byte escape header (0xff, meta u32 LE, selector u16 LE, count u8), then
 * per arm a class name index and a method number (2 bytes each), or for an accessor 0x8000 | writer << 14 | slot + 1
 * and its variable's symbol index. mrbbc_goffs maps a row index (hot rows first) to its 16-bit byte offset in
 * mrbbc_garms; mrbbc_gmetas holds the 32-bit LE meta palette. names[class name index] is the address the class was
 * named with; bit 15 of the index: the arm waits for *loaded.
 * mrbbc_guard_run, on the arm naming recv's exact class: the method number; or -2 once it has run an accessor on recv (a
 * writer's value in recv[1], the result in recv[0]). -1: no arm. */
long mrbbc_guard_off(const char *offs, long idx);
int mrbbc_guard_run(const char *row, const void *names, const char *loaded, MV *recv);
long mrbbc_guard_meta(const char *row, const char *metas);
int mrbbc_guard_selector(const char *row);
const char *mrbbc_guard_selector_str(const char *row, const void *names);
const char *mrbbc_class_name(const MV *cls);
/* the name of a value's type in an error message ("wrong argument type NAME (expected Integer)"): its class, or nil, true
 * and false for those */
const char *mrbbc_type_name(const MV *v);
uintptr_t mrbbc_obj_identity(const MV *v);
long mrbbc_ivar_count(const MV *self);
const char *mrbbc_ivar_name(const MV *self, long i);
void mrbbc_ivar_value(MV *dst, const MV *self, long i);
/* whether a program object's class defines the method (no raise) */
int mrbbc_responds(const MV *recv, const char *name);
void mrbbc_ary_set(MV *ary, long i, const MV *v);
/* classes and modules: a module (MODULE), a constant of a class by path (Foo::X), and constants set in a body or at the top level */
void mrbbc_module(MV *dst, const MV *cbase, const char *name, const MV *target);
void mrbbc_getmcnst(MV *dst, const MV *cbase, const char *name);
/* mrbbc_getmcnst for a name that may not outlive the call (it skips the constant cache) */
void mrbbc_getmcnst_dyn(MV *dst, const MV *cbase, const char *name);
void mrbbc_setconst(const MV *target, const char *name, const MV *val);
void mrbbc_setmcnst(const MV *target, const char *name, const MV *val);
void mrbbc_global_variables(MV *dst);
void mrbbc_setconst_singleton(const MV *target, const char *name, const MV *val);
/* CLASS (is_module 0) and MODULE (1) in a `class << self` body: a class of the singleton class of the class target */
void mrbbc_class_singleton(MV *dst, const MV *cbase, const MV *super, const char *name, const MV *target, long is_module);
void mrbbc_private_constant(MV *dst, const MV *recv, const MV *argv, long argc);
void mrbbc_const_decl_splat(MV *dst, const MV *recv, const MV *ary, int which);
void mrbbc_deprecate_constant(MV *dst, const MV *recv, const MV *argv, long argc);
/* ruby2_keywords (see mrbrt.c): the marks, and what the methods and the splat calls of such a program do */
/* a call of the runtime's own method (__core__NAME in closed_world_prelude.rb): see mrbrt.c */
void mrbbc_core_enter(const MV *recv, const char *name);
void mrbbc_core_leave(void);
void mrbbc_send_core_dyn(MV *ret, MV *argv, MV *blk, long argc, long kw, const MV *name, int pub);
void mrbbc_send_core_named(MV *ret, MV *argv, MV *blk, long argc, long kw, const char *name, int pub);
void mrbbc_send_core(MV *ret, MV *argv, MV *blk, long argc, long kw, const char *name);
void mrbbc_ruby2_keywords(MV *dst, const MV *recv, const MV *argv, long argc);
void mrbbc_ruby2_keywords_singleton(MV *dst, const MV *self, const MV *argv, long argc);
void mrbbc_r2k_hash(MV *dst, const MV *recv, const MV *hash, int ask);
void mrbbc_r2k_enter(MV *argv, long argc, long kw, long id);
long mrbbc_r2k_splat(const MV *ary);
long mrbbc_r2k_vrest(const MV *rx, const MV *ext);
long mrbbc_r2k_argc(const MV *ary, long kw);
int mrbbc_call_r2k(MV *dst, MV *argv, long argc, const MV *recv, long kw, const char *bshapes);
void mrbbc_ruby2_keywords(MV *dst, const MV *recv, const MV *argv, long argc);
void mrbbc_setconst_object(const char *name, const MV *val);
int mrbbc_const_defined(const char *name);
/* a constant of mod or its ancestors (mruby's mrb_const_defined) */
int mrbbc_const_defined_at(const MV *mod, const char *name);
/* a string's length set to n, and bytes appended to it (the storage grows in place) */
void mrbbc_str_resize(MV *s, long n);
/* the capacity of at least capa bytes, the length unchanged; and the length set to n with the bytes already in place (no zeroing):
 * a host writes a string's bytes past its length, then sets the length to them (CRuby's rb_str_buf_new and rb_str_set_len) */
void mrbbc_str_reserve(MV *s, long capa);
void mrbbc_str_set_len(MV *s, long n);
void mrbbc_str_new_frozen(MV *dst, const char *p, long n); /* a frozen string literal (FSTRING) */
void mrbbc_str_new_frozen_ic(MV *dst, const char *p, long n, MV *cell); /* FSTRING, its String kept in the site's cell */
void mrbbc_fstr_ic(MV *dst, const char *p, long n, MV *cell);          /* the same, which reads the cell first */
/* the string literal that is the right operand of an == or != whose left operand is lhs: the literal's frozen String when
 * lhs is a String (the operator only compares it), else a new String (mrbbc_str_new) */
void mrbbc_str_new_cmp(MV *dst, const char *p, long n, const MV *lhs);
/* mrbbc_str_new_cmp with the site's cell, which keeps the frozen String (as mrbbc_str_new_frozen_ic's) */
void mrbbc_str_new_cmp_ic(MV *dst, const char *p, long n, const MV *lhs, MV *cell);
/* EQ of a String literal (`c == "("`), the literal's STRING left to it: a = (a == the n bytes at p). rhs, the literal's
 * register, gets a new String of them when a is not a String (its == runs then, mrbbc_binop) */
void mrbbc_eq_strlit(MV *a, MV *rhs, const char *p, long n);
void mrbbc_eq_fstrlit(MV *a, MV *rhs, const char *p, long n);
int mrbbc_case_str(const MV *v, const char *p, long n); /* 1 or 0: the literal === v; -1: v is an object, the caller sends */
void mrbbc_fstr_lit(MV *dst, MV *cell, const char *p, long n);
void mrbbc_str_append(MV *s, const char *p, long n);

#ifdef __cplusplus
}
#endif

/* Array#reverse_each and Array#each_with_index with a closed or Symbol block; dst = recv (a Hash receiver is refused). */
void mrbbc_reverse_each(MV *dst, const MV *recv, const MV *blk);
void mrbbc_each_with_index(MV *dst, const MV *recv, const MV *blk);
/* dst = recv.key?(key) for a Hash (NoMethodError for any other receiver). */
void mrbbc_hash_has_key(MV *dst, const MV *recv, const MV *key);
void mrbbc_hash_has_value(MV *dst, const MV *recv, const MV *value);
/* Hash.new with a default block or Fiber.new with a body. */
void mrbbc_hash_new_blk(MV *dst, const MV *cls, const MV *blk);
/* new(args) { ... }: NotImplementedError unless cls is a program class (its initialize takes the block) */
void mrbbc_new_blk_check(const MV *cls, const MV *blk);
/* Zero-argument new with a block. Hash and Fiber retain it directly, while Ruby classes pass it to initialize. */
void mrbbc_new_blk(MV *dst, const MV *cls, const MV *blk);
/* Fiber (mrbrt.c, "Fiber"): recv.resume(args), recv.transfer(args) and Fiber.yield(args), argv[0] the receiver and
 * argv[1..argc] the arguments; dst = recv.alive? (Fiber.current is the zero-argument send MRBBC_M_CURRENT) */
void mrbbc_fiber_resume(MV *dst, MV *argv, long argc);
void mrbbc_fiber_transfer(MV *dst, MV *argv, long argc);
void mrbbc_fiber_yield(MV *dst, MV *argv, long argc);
void mrbbc_fiber_alive(MV *dst, const MV *recv);
/* ThreadRactor (mrbrt.c, "ThreadRactor"): value_of(r), make_shareable(v) and shareable?(v); ThreadRactor.new { } is mrbbc_new_blk's */
void mrbbc_ractor_value_of(MV *dst, const MV *recv, const MV *r);
void mrbbc_ractor_value(MV *dst, const MV *recv); /* r.value: dst may be recv; NoMethodError for any other receiver */
void mrbbc_ractor_make_shareable(MV *dst, const MV *recv, const MV *v);
void mrbbc_ractor_shareable(MV *dst, const MV *recv, const MV *v);
void mrbbc_array_new_blk(MV *dst, const MV *cls, const MV *count, const MV *blk);
/* Kernel#Integer(value) or Integer(string, base): argv[0] is self, argv[1] the value, argv[2] the base when given */
void mrbbc_kernel_integer(MV *dst, MV *argv, long argc);
void mrbbc_kernel_conv_kw(MV *dst, MV *argv, long argc, const MV *key, const MV *flag, int which);
void mrbbc_kernel_putc(MV *dst, const MV *arg);
/* Kernel#Float(value): argv[0] is self, argv[1] the value. A String must be a whole decimal number; an out-of-range
 * value (CRuby warns on stderr) and a NaN or infinity word are not lowered. */
void mrbbc_kernel_float(MV *dst, MV *argv, long argc);
/* Kernel#Array(value): argv[0] is self, argv[1] the value. nil is [], an Array itself, a Hash its pairs, an Integer Range its
 * Integers, and any other value [value]; an object of the program with to_ary or to_a is not lowered. */
void mrbbc_kernel_array(MV *dst, MV *argv, long argc);
void mrbbc_kernel_hash(MV *dst, MV *argv, long argc);
void mrbbc_kernel_string(MV *dst, MV *argv, long argc);
/* Kernel#sleep(seconds): argv[1] is the time, an Integer or a Float; the value is the whole seconds slept (mruby's) */
void mrbbc_kernel_sleep(MV *dst, MV *argv, long argc);
void mrbbc_kernel_trap(MV *dst, MV *argv, long argc, const MV *blk);
void mrbbc_signal_send(MV *dst, MV *argv, long argc, const MV *blk, const char *name);
/* Kernel#__dir__: canonicalized directory of the NUL-terminated source filename, or nil */
void mrbbc_kernel_dir(MV *dst, const char *file, long len);
void mrbbc_ary_to_h(MV *dst, const MV *recv);
void mrbbc_any(MV *dst, const MV *recv);
/* recv.call(args) on a block or lambda: argv[0] is the receiver, argv[1..argc] the arguments */
void mrbbc_blk_call(MV *dst, MV *argv, long argc);
void mrbbc_blk_call_blk(MV *dst, MV *argv, long argc, const MV *blk);
void mrbbc_hash_fetch_blk(MV *dst, const MV *recv, const MV *key, const MV *blk);
/* Integer#upto (up != 0) and Integer#downto: the block gets each integer from the receiver to the limit; the result is the receiver */
void mrbbc_int_step(MV *dst, const MV *recv, const MV *limit, const MV *blk, int up);
/* Array#pack and String#unpack / unpack1 for the directives "f", "e", "E" (floats), "C" and "C*" (bytes), "U" and "U*"
 * (UTF-8 code points); other formats are not lowered. */
void mrbbc_pack(MV *dst, const MV *recv, const MV *fmt);
void mrbbc_unpack(MV *dst, const MV *recv, const MV *fmt);
void mrbbc_unpack1(MV *dst, const MV *recv, const MV *fmt);
#ifdef __cplusplus
extern "C" {
#endif
/* exit(status) with the status of the call (an Integer, true or false; a call with no argument passes self, which gives 0) */
void mrbbc_exit(MV *dst, const MV *status);
/* abort(msg) (argc 1) or abort (argc 0): see mrbbc_abort in mrbrt.c */
void mrbbc_abort(MV *dst, const MV *msg, long argc);
/* at_exit { ... }: the block runs when the program ends (see mrbbc_at_exit in mrbrt.c); dst is the block */
void mrbbc_at_exit(MV *dst, const MV *blk);
/* exit!(status) (argc 1) or exit! (argc 0, status unused: 1): see mrbbc_exit_bang in mrbrt.c */
void mrbbc_exit_bang(MV *dst, const MV *status, long argc);
#ifdef __cplusplus
}
#endif
/* Integer#to_s(base): the digits of an Integer receiver in base 2 to 36 */
void mrbbc_int_to_s_base(MV *dst, const MV *recv, const MV *base);
/* Float#floor (no argument): the Integer at or below the receiver */
void mrbbc_floor(MV *dst, const MV *recv);
void mrbbc_floor_digits(MV *dst, const MV *recv, const MV *digits, int which);
/* Integer#divmod(other): [floored quotient, floored remainder] */
void mrbbc_divmod(MV *dst, const MV *recv, const MV *other);
/* Array#sort_by with a block: the elements in the order of the block values */
void mrbbc_ary_sort_by_blk(MV *dst, const MV *recv, const MV *blk);
void mrbbc_blockless(MV *ret, MV *argv, long argc, const char *name);
void mrbbc_struct_new_dyn(MV *dst, MV *argv, long argc, long kw, int rid, int wid, const char *shadow);
void mrbbc_minmax_n(MV *dst, const MV *recv, const MV *count, int max);
void mrbbc_sum_init(MV *dst, const MV *recv, const MV *init, const MV *blk);
void mrbbc_core_named(MV *dst, const MV *recv, const char *name);
void mrbbc_autoload_note(MV *dst, const MV *recv, const MV *name, const MV *path);
void mrbbc_autoload_path(MV *dst, const MV *recv, const MV *name);
void mrbbc_consts_final(void);
void mrbbc_freeze_constants(MV *dst, const MV *recv);
void mrbbc_end_boot(MV *dst, const MV *recv);
/* Float#finite? (which 0), nan? (1) and infinite? (2) */
void mrbbc_flt_pred(MV *dst, const MV *recv, int which);
/* Integer#times with a block: the block gets each integer below the receiver */
void mrbbc_int_times(MV *dst, const MV *recv, const MV *blk);
void mrbbc_int_times_ary(MV *dst, const MV *recv);
/* The builtin iterators run as a loop in the caller (iter_inline): see mrbbc_it_begin. The kinds of a site; each of a Hash
 * or a Range runs as HASH_EACH or RANGE_EACH, and PAIRS2 marks a block of exactly two parameters (Hash#each yields it two). */
enum {
  MRBBC_IT_EACH = 0, MRBBC_IT_MAP = 1, MRBBC_IT_TIMES = 2, MRBBC_IT_UPTO = 3, MRBBC_IT_DOWNTO = 4, MRBBC_IT_EACH_WITH_INDEX = 5,
  MRBBC_IT_SELECT = 6, MRBBC_IT_REJECT = 7, MRBBC_IT_INJECT_INIT = 8, MRBBC_IT_INJECT = 9, MRBBC_IT_SUM = 10, MRBBC_IT_COUNT = 11,
  MRBBC_IT_ANY = 12, MRBBC_IT_ALL = 13, MRBBC_IT_EACH_WITH_OBJECT = 14, MRBBC_IT_STEP1 = 15, MRBBC_IT_STEP2 = 16,
  MRBBC_IT_EACH_PAIR = 17, MRBBC_IT_EACH_KEY = 18, MRBBC_IT_EACH_VALUE = 19, MRBBC_IT_HASH_EACH = 20, MRBBC_IT_RANGE_EACH = 21,
  MRBBC_IT_EACH_INDEX = 22, MRBBC_IT_REVERSE_EACH = 23, /* (an Array's only) */
  MRBBC_IT_PAIRS2 = 256, MRBBC_IT_SLOTS = 10,
  MRBBC_IT_GUARD = 2048 /* (mrbbc_it_begin) the program may define the name on the receiver's class: look first */
};
long mrbbc_it_begin(MV *st, const MV *recv, const MV *args, const MV *self, int kind);
/* ITER_RANGE_TEMP: mrbbc_it_begin of each for the Range first..last (exclude: first...last) that is not made; 0 for bounds
 * that Range's loop is not the site's for (the caller then makes the Range and takes the other path) */
long mrbbc_it_begin_range(MV *st, const MV *first, const MV *last, const MV *self, int exclude);
typedef void (*MrbbcItBlock)(MV *ret, MV *argv, long argc, MV *frame, MV *home, MV *disp);
int mrbbc_it_run(MV *st, MV *dst, long desc, MrbbcItBlock fn, MV *frame, const MV *self, MV *home);
int mrbbc_it_ary(MV *st);
int mrbbc_it_next(MV *st);
int mrbbc_it_each(MV *st);
int mrbbc_it_rev(MV *st);
int mrbbc_it_int(MV *st, int kind);
void mrbbc_it_push(MV *st);
int mrbbc_it_post(MV *st);
void mrbbc_it_sum_set(MV *st, double f, double c);
void mrbbc_it_end(MV *dst, MV *st);
void mrbbc_it_disp(void *disp, MV *outer, const MV *pdisp, long nd);
long mrbbc_it_vbegin(MV *st, const MV *recv, const MV *args, const MV *self, int kind, const MV *ext);
int mrbbc_it_vstep(MV *st, const MV *ext);
void mrbbc_vrest_make(MV *dst, MV *rest, const MV *ext);
/* Array#concat(other) and String#concat(other) of one argument */
void mrbbc_concat(MV *dst, const MV *recv, const MV *other);
/* Kernel#format(fmt, n) with one Integer argument and conversions x, X, d and %% */
void mrbbc_format(MV *dst, const MV *fmt, const MV *arg);
void mrbbc_format_argv(MV *dst, const MV *argv, long argc);
/* Array#first(n) and last(n): the first or last n elements (n of 0 or more; more than the length gives all of them) */
void mrbbc_ary_first(MV *dst, const MV *recv, const MV *count);
void mrbbc_ary_last(MV *dst, const MV *recv, const MV *count);
/* Hash#key(value): the first key (in insertion order) whose value is == value; nil when none is */
void mrbbc_hash_key_of(MV *dst, const MV *recv, const MV *value);
/* Array#insert(index, value) (CRuby's rules: a negative index counts after the last element; a past-the-end index pads) */
void mrbbc_ary_insert(MV *dst, const MV *recv, const MV *index, const MV *value);
void mrbbc_ary_splice(MV *dst, const MV *recv, const MV *start, const MV *length, const MV *value);
void mrbbc_eval_string(MV *dst, const MV *recv, const char *name, const MV *src);
void mrbbc_require(MV *dst, const MV *feature);
/* A host's feature loader, consulted by mrbbc_require before the closed-world rule: it sets *dst and returns 1 when it loads the
 * feature (the CRuby layer's extensions, whose Init runs at require), and returns 0 otherwise. NULL: none. */
typedef int (*MrbbcRequireFn)(MV *dst, const MV *feature);
extern MrbbcRequireFn mrbbc_require_hook;
int mrbbc_find_dyn(const MV *recv, const MV *name, long argc, long kw, int pub);
/* the same, with a zeroed cell of MRBBC_SEND_IC_BYTES the site owns (DYN_SEND_CELL) */
int mrbbc_find_dyn_c(const MV *recv, const MV *name, long argc, long kw, int pub, void *cell);
/* Math.name(x) for the one-argument functions of Math (sqrt, cbrt, exp, log, log2, log10, the trigonometric ones) */
void mrbbc_math1(MV *dst, const MV *recv, const char *name, const MV *arg);
void mrbbc_math2(MV *dst, const MV *recv, const char *name, const MV *a, const MV *b);
void mrbbc_send_unknown_const(const MV *recv, const char *name);
void mrbbc_refused(const char *why);
void mrbbc_self_undefined(const MV *self, const char *name);
/* Time's methods by name (mrbrt.c, "Time"): argv is the receiver then argc arguments, and the keyword hash after them when kw
 * is 1. The receiver is Time (now, at, utc, gm, local, mktime), a Time, or Process (clock_gettime(id, unit)); any other is
 * a NoMethodError. */
void mrbbc_time_send(MV *dst, const MV *argv, long argc, long kw, const char *name);
/* child processes: Kernel#` system spawn, Process.pid wait wait2 waitpid last_status, Open3.capture*, Process::Status; $? */
void mrbbc_process_send(MV *dst, const MV *argv, long argc, long kw, const char *name);
void mrbbc_child_status(MV *dst);
/* IO.popen, IO.pipe and IO.for_fd (argv: the constant, argc arguments, the keyword hash when kw is 1; blk a block or nil),
 * Kernel#fork and Process.fork (recv nil or Process), Kernel#syscall */
void mrbbc_io_open_send(MV *dst, MV *argv, long argc, long kw, const MV *blk, const char *name);
void mrbbc_fork(MV *dst, const MV *recv, const MV *blk);
void mrbbc_fork_send(MV *recv, MV *blk);
void mrbbc_syscall(MV *dst, MV *argv, long argc);
/* json_prelude.rb's primitive: argv is self, the operation and its arguments */
void mrbbc_json(MV *dst, MV *argv, long argc);
/* recv.mtime, atime, file?, directory? or symlink? of no argument (a name the program does not define): File::Stat's;
 * NotImplementedError for a File's, NoMethodError for anything else. */
void mrbbc_stat_send(MV *dst, const MV *recv, const char *name);
/* Hash#merge!(other): each pair of other is set into recv (an existing key keeps its place); the result is recv */
void mrbbc_hash_merge_bang(MV *dst, const MV *recv, const MV *other);
void mrbbc_hash_update(MV *dst, const MV *recv, const MV *other);
void mrbbc_hash_merge(MV *dst, const MV *recv, const MV *other);
void mrbbc_hash_merge_blk(MV *dst, const MV *recv, const MV *other, const MV *blk, int bang);
void mrbbc_bigint_lit(MV *dst, const unsigned char *rec, long len);
void mrbbc_ary_index_blk(MV *dst, const MV *recv, const MV *blk);
void mrbbc_ary_rindex_blk(MV *dst, const MV *recv, const MV *blk);
/* Dir.foreach(path) { |entry| }: Dir.entries(path) yielded one at a time, then nil. argv is the receiver and the path. */
void mrbbc_dir_foreach(MV *dst, MV *argv, const MV *blk);
/* Dir.glob(pattern) { |path| }: each match yielded; nil */
void mrbbc_dir_glob_blk(MV *dst, MV *argv, const MV *blk);
void mrbbc_dir_glob_base(MV *dst, MV *argv, const MV *key, const MV *base, const MV *blk, int has_blk);
/* find_index { |x| } of an Array, a Hash (its pairs) or a Range of Integers. */
void mrbbc_find_index_blk(MV *dst, const MV *recv, const MV *blk);
/* String#each_line([sep][, chomp: bool]) { |line| } (and IO#each_line of a File.open's IO): args are the positional
 * arguments (nargs, at most one), kw the keyword pairs (nkw pairs, key then value). The result is the receiver. */
void mrbbc_each_line(MV *dst, const MV *recv, const MV *blk, const MV *args, long nargs, const MV *kw, long nkw);
void mrbbc_hash_delete_blk(MV *dst, const MV *recv, const MV *key, const MV *blk);
/* Class.new(superclass): the kind of a new call (mrbbc_new_kind, 1 when new makes a class); and the new anonymous class
 * (named by its first constant assignment) with that superclass (Object for Class.new without one) */
int mrbbc_new_make(MV *at, long argc);
int mrbbc_new_kind(const MV *recv, long argc);
void mrbbc_array_new(MV *dst, long argc, const MV *size, const MV *val);
void mrbbc_hash_new_dflt(MV *dst, const MV *cls, const MV *val);
void mrbbc_class_new(MV *dst, const MV *recv, long argc, const MV *superclass);
/* recv.between?(lo, hi): lo <= recv and recv <= hi, by the comparison operators */
void mrbbc_between(MV *dst, const MV *recv, const MV *lo, const MV *hi);
void mrbbc_ary_each_with_index(MV *dst, const MV *recv);
/* Struct.new of literal members: the class (mrbbc_struct_new), then each member's reader and writer (mrbbc_struct_member). */
void mrbbc_struct_new(MV *dst, const MV *recv);
/* Struct.new("Name", ...): cls is the constant Struct::Name */
void mrbbc_struct_named(const MV *cls, const MV *name);
/* PACKED_STRUCT (Struct.packed(a: :u32, b: :f64); docs/notes/mrbbc-packed-struct.md): after a member's mrbbc_struct_member, its
 * type. The instances of the class then keep that member as bytes of the type, laid out as C lays out a struct of the
 * members in order (each at a multiple of its size, the whole a multiple of the largest), instead of as a value. */
enum { MRBBC_PK_U8, MRBBC_PK_I8, MRBBC_PK_U16, MRBBC_PK_I16, MRBBC_PK_U32, MRBBC_PK_I32, MRBBC_PK_U64, MRBBC_PK_I64,
       MRBBC_PK_F32, MRBBC_PK_F64 };
void mrbbc_struct_pack(const MV *cls, int kind);
void mrbbc_struct_pack_cell(const MV *cls, void *cell);
/* dst = recv.to_bytes: a binary String of the bytes of a packed instance's members (the layout's size, padding 0).
 * dst = argv[0].from_bytes(argv[1][, argv[2]]): a new instance of the packed class whose members are the bytes of the
 * String at the offset (0 without one); ArgumentError when the String is shorter. initialize does not run. */
void mrbbc_packed_bytes(MV *dst, const MV *recv);
void mrbbc_packed_from(MV *dst, MV *argv, long argc);
/* dst = argv[0].view(argv[1][, argv[2]]): a frozen instance of the packed class whose members are the bytes of the frozen
 * String at the offset, not copied; it keeps the String.
 * dst = cls.array(n): a packed array of n zeroed records of the class in one buffer, whose elements are views of it.
 * dst = argv[0].array_from(argv[1][, argv[2][, argv[3]]]): the same of argv[3] records (all that fit without one) copied from
 * the String at the offset. */
void mrbbc_packed_view(MV *dst, MV *argv, long argc);
void mrbbc_packed_array(MV *dst, const MV *cls, const MV *n);
/* dst = cls.shared(n): as array, with the records in memory that this process and the ones it forks have in common
 * (NotImplementedError on a host without it). The next four work on an Integer member (key names it as recv[key] does) in one
 * step, for those processes too: its value; the value set; the value before n was added; whether it was old and is val now. */
void mrbbc_packed_shared(MV *dst, const MV *cls, const MV *n);
void mrbbc_packed_atomic_get(MV *dst, const MV *recv, const MV *key);
void mrbbc_packed_atomic_set(MV *dst, const MV *recv, const MV *key, const MV *val);
void mrbbc_packed_fetch_add(MV *dst, const MV *recv, const MV *key, const MV *n);
void mrbbc_packed_compare_and_set(MV *dst, const MV *recv, const MV *key, const MV *old, const MV *val);
void mrbbc_packed_array_from(MV *dst, MV *argv, long argc);
void mrbbc_struct_member(const MV *cls, const char *name, const char *setter, const char *ivar, long get_id, long set_id);
/* File.open of a path (and mode) with a block: the block gets an IO of the file's content (mrbbc_file_open). Without a block
 * (blk nil; a reading mode only) the value is that IO, open. */
void mrbbc_file_open(MV *dst, const MV *recv, const MV *args, long n, const MV *blk);
/* define_method(name) { } and define_singleton_method (flags bit 0) on self (a class, the main object, or an object for the
 * singleton form): an entry with the lowering's define_method body (id) and the block, arity min..max (min -1: a block value
 * the lowering does not see; a lambda's arity, else any count), keyword parameters (flags bit 1), visibility from mode (NULL:
 * public), and shadow the names the lowering calls as builtins (see mrbbc_attr_dyn). dst is the name's Symbol. mrbbc_dm_call
 * is that body: it runs the block of the entry the lookup found with self argv[0]; mrbbc_dm_kw gives a block of keyword
 * parameters the call's keyword flag (its prologue's). See mrbrt.c. */
void mrbbc_define_method(MV *dst, const MV *self, const MV *name, const MV *body, int id, long min, long max, int flags,
                         const MV *mode, const char *shadow);
void mrbbc_dm_call(MV *ret, MV *argv, const MV *blk, long argc, long kw);
long mrbbc_dm_kw(void);
/* super(args) in a define_method body whose frame is body (or a block in it): the number of the superclass method of the name
 * define_method defined, from the class it defined it on, or -1 for the builtin initialize (as mrbbc_find_super). A zsuper
 * there is CRuby's RuntimeError (mrbbc_dm_zsuper). */
int mrbbc_dm_super(const MV *self, const MV *body, long argc, long kw);
void mrbbc_dm_zsuper(void) __attribute__((noreturn));
/* Class.new { } and Class.new(superclass) { } (argc 0 or 1): the new class, then its block run with the class as self and its
 * argument (mrbbc_class_exec, also Struct.new(:a) { }'s); a def in such a block defines a method of self
 * (mrbbc_def_in_block, with the block's visibility slot mode). */
/* obj.singleton_class.alias_method(name, old) of run-time names: an alias among obj's singleton methods (shadow: the names
 * the lowering calls as builtins, refused); dst is the new name's Symbol */
void mrbbc_remove_singleton(MV *dst, MV *argv, long argc);
/* obj.singleton_class.prepend(modules): argv[0] obj, argv[1..argc] the modules (an object of a program class); *dst gets obj. */
void mrbbc_prepend_singleton(MV *dst, MV *argv, long argc);
void mrbbc_alias_singleton_dyn(MV *dst, const MV *target, const MV *name, const MV *old, const char *shadow);
void mrbbc_class_new_blk(MV *dst, const MV *recv, long argc, const MV *superclass, const MV *blk);
void mrbbc_class_exec(const MV *cls, const MV *blk);
void mrbbc_def_in_block(const MV *self, const char *name, int id, long min, long max, int flags, const MV *mode);
/* (Module.new { } too: an anonymous module.) recv.class_eval { }, module_eval, class_exec(args) { } and module_exec with a
 * literal block: argv is the receiver then the argc arguments, kind 0 class_eval/module_eval, 1 class_exec/module_exec; dst
 * is the block's value. */
void mrbbc_eval_blk(MV *dst, MV *argv, long argc, const MV *blk, int kind, const char *name);
void mrbbc_eval_blk_val(MV *dst, MV *argv, long argc, const MV *blk, int kind, const char *name);
/* Data.define(:a, ...): the class (mrbbc_data_define, recv the builtin Data), then each member's reader (mrbbc_data_member);
 * members of a Data or Struct class or instance, Data#with(**kw) (argv: the receiver, then argc arguments and the keyword
 * hash when kw is 1), and the value of a SUPER whose lookup found no program method (nil, or a Data's or Struct's builtin) */
int mrbbc_proc_p(const MV *recv, const char *name); /* whether recv is a Proc or a Method whose core method of the name no class
                                                      * of the program replaces, in a program with methods of the name */
int mrbbc_core_data_p(const MV *recv); /* whether recv is the builtin Data, in a program with a `define` of its own */
void mrbbc_data_define(MV *dst, const MV *recv);
void mrbbc_data_member(const MV *cls, const char *name, long get_id);
void mrbbc_data_members(MV *dst, const MV *recv);
void mrbbc_data_with(MV *dst, MV *argv, long argc, long kw);
void mrbbc_super_builtin(MV *dst, MV *argv, long argc, long kw);
/* the same of a super that is given a block (`super() { |h, k| ... }` of a Hash subclass's initialize: its default proc) */
void mrbbc_super_builtin_blk(MV *dst, MV *argv, long argc, long kw, const MV *blk);
/* CORE_SUPER: the lowered call of a core class's builtin that a super reached, between these two */
typedef struct MrbbcSuperCore {
  const char *name;
  const MV *recv;
} MrbbcSuperCore;
int mrbbc_super_core(const MV *self, const MV *blk, int arms, MrbbcSuperCore *old);
void mrbbc_super_core_end(const MrbbcSuperCore *old);
/* recv.eql?(other) of a receiver with no program eql?: the equality of Hash keys */
void mrbbc_eql(MV *dst, const MV *recv, const MV *other);
/* The argument vector of a send-family splat with keyword arguments: self, ary's elements after the first (the name, written
 * to *name), then the keyword hash kw. The count is the array's length less one. */
MV *mrbbc_splat_argv_name(MV *name, const MV *self, const MV *ary, const MV *kw);
long mrbbc_splat_name_argc(const MV *ary);
/* The mruby core builtins of the Discourse census that no other helper takes (the codes of mrb_lower.cpp's kCm*): Exception#
 * backtrace (one String, the program's name: the runtime keeps no locations) and Exception#exception (itself, or a clone with
 * a String message), reverse_each without a block (an Array of the elements from the last, as the other blockless
 * iterators), Comparable#clamp(min, max) and clamp(range) of an Integer, a Float or a String, Integer#truncate and
 * Float#truncate with digits, select!, keep_if and filter! with a block, and from MRBBC_CM_MIN the forms of a count, a block
 * or a pattern (min(n), one? { }, flatten(n) ...; core_more_method in mrb_lower.cpp). blk: the block, or nil; args are R[a+1] on. */
enum mrbbc_core_more { MRBBC_CM_BACKTRACE, MRBBC_CM_EXCEPTION, MRBBC_CM_REVERSE_EACH, MRBBC_CM_CLAMP, MRBBC_CM_TRUNCATE,
                       MRBBC_CM_SELECT_BANG, MRBBC_CM_KEEP_IF, MRBBC_CM_FILTER_BANG, MRBBC_CM_MIN, MRBBC_CM_MAX,
                       MRBBC_CM_MINMAX, MRBBC_CM_MINMAX_BY, MRBBC_CM_ONE_P, MRBBC_CM_EACH_ENTRY, MRBBC_CM_CHUNK_WHILE,
                       MRBBC_CM_CYCLE, MRBBC_CM_FLATTEN, MRBBC_CM_FLATTEN_BANG, MRBBC_CM_PERMUTATION, MRBBC_CM_FDIV,
                       MRBBC_CM_DIGITS, MRBBC_CM_POW, MRBBC_CM_GCD, MRBBC_CM_LCM, MRBBC_CM_GCDLCM, MRBBC_CM_REMAINDER,
                       MRBBC_CM_PRED, MRBBC_CM_NEXT_FLOAT, MRBBC_CM_PREV_FLOAT, MRBBC_CM_ASSOC, MRBBC_CM_RASSOC,
                       MRBBC_CM_SUM, MRBBC_CM_ANY_P, MRBBC_CM_FETCH_VALUES, MRBBC_CM_TRANSFORM_KEYS, MRBBC_CM_DEFAULT_PROC,
                       MRBBC_CM_STORE, MRBBC_CM_HEX, MRBBC_CM_OCT, MRBBC_CM_OVERLAP_P, MRBBC_CM_IDENTITY_P, MRBBC_CM_UPTO,
                       MRBBC_CM_DOWNTO, MRBBC_CM_PUSH, MRBBC_CM_MERGE, MRBBC_CM_MERGE_BANG, MRBBC_CM_REP_PERM,
                       MRBBC_CM_REP_COMB,
                       MRBBC_CM_NONE_P, MRBBC_CM_PRODUCE, MRBBC_CM_MAP_BANG, MRBBC_CM_EACH_WITH_OBJECT, MRBBC_CM_KEYWORD_INIT_P,
                       MRBBC_CM_STEP_KW, MRBBC_CM_LINES, MRBBC_CM_SHIFT_N, MRBBC_CM_DUMP, MRBBC_CM_BYTEINDEX,
                       MRBBC_CM_BYTERINDEX, MRBBC_CM_SINGLETON_METHODS, MRBBC_CM_DEFAULT, MRBBC_CM_EXC_KEY,
                       MRBBC_CM_THEN };
/* Struct.new(:a, keyword_init: true): 1 true, 2 false */
void mrbbc_struct_kwinit(const MV *cls, int kind);
/* recv.send(name) of a program that names Enumerable: mrbbc_enum_wrap with the name the call has */
long mrbbc_enum_wrap_dyn(MV *recv, const MV *name);
/* Enumerator.new(size) { |y| ... }: 1 when recv was Enumerator, and dst is the Enumerator; 0 for any other receiver */
int mrbbc_enumerator_new(MV *dst, const MV *recv, const MV *size, const MV *blk);
void mrbbc_core_more(MV *dst, const MV *recv, const MV *blk, const MV *args, long nargs, int which);
/* The CRuby core builtins of the Discourse census (mrbbc_core_extra; the codes of mrb_lower.cpp's kCx*, append only):
 * Exception#cause, set_backtrace, backtrace_locations and full_message, Thread::Backtrace::Location's lineno, label,
 * base_label and absolute_path, Kernel#caller and caller_locations, class_variable_get, _set and _defined?,
 * class_variables, const_set, remove_instance_variable, instance_methods and public_instance_methods, and lazy, and a Lazy's
 * force. */
enum mrbbc_core_extra { MRBBC_CX_CAUSE, MRBBC_CX_SET_BACKTRACE, MRBBC_CX_BACKTRACE_LOCATIONS, MRBBC_CX_FULL_MESSAGE,
                        MRBBC_CX_LINENO, MRBBC_CX_LABEL, MRBBC_CX_BASE_LABEL, MRBBC_CX_ABSOLUTE_PATH, MRBBC_CX_CALLER,
                        MRBBC_CX_CALLER_LOCATIONS, MRBBC_CX_CVAR_GET, MRBBC_CX_CVAR_SET, MRBBC_CX_CVAR_DEFINED,
                        MRBBC_CX_CVARS, MRBBC_CX_CONST_SET, MRBBC_CX_REMOVE_IVAR, MRBBC_CX_INSTANCE_METHODS,
                        MRBBC_CX_PUBLIC_INSTANCE_METHODS, MRBBC_CX_LAZY, MRBBC_CX_FORCE,
                        MRBBC_CX_PRIVATE_INSTANCE_METHODS, MRBBC_CX_DECONSTRUCT, MRBBC_CX_DECONSTRUCT_KEYS,
                        MRBBC_CX_PAT_VALUES, MRBBC_CX_EXCEPT, MRBBC_CX_LAST_MATCH,
                        MRBBC_CX_REGEXP_UNION, MRBBC_CX_REGEXP_ESCAPE,
                        MRBBC_CX_INSTANCE_VARIABLES, MRBBC_CX_REMOVE_CONST, MRBBC_CX_CONSTANTS,
                        MRBBC_CX_SINGLETON_METHODS, MRBBC_CX_METHODS, MRBBC_CX_PROTECTED_INSTANCE_METHODS, MRBBC_CX_PUBLIC_METHODS,
                        MRBBC_CX_PRIVATE_METHODS, MRBBC_CX_PROTECTED_METHODS, MRBBC_CX_ERROR_INFO,
                        MRBBC_CX_SET_ERROR_INFO, MRBBC_CX_RESULT /* StopIteration#result */ };
void mrbbc_core_extra(MV *dst, const MV *recv, const MV *blk, const MV *args, long nargs, int which);
/* MATCHERR: NoMatchingPatternError "pattern not matched" (mruby 4.1's message) unless v is truthy */
void mrbbc_matcherr(const MV *v);
/* Kernel#rand (recv not read), rand of a Random, the Random class or Kernel, Kernel#srand (the self call, recv not read) and Random.srand, Random#seed, and Array#shuffle, shuffle! and sample (key and val: the random: keyword pair, key nil without
 * one): mrbbc_random, with CRuby's MT19937 (enum mrbbc_random; mrb_lower.cpp's kRnd*, append only). */
enum mrbbc_random { MRBBC_RND_KERNEL_RAND, MRBBC_RND_RAND, MRBBC_RND_SRAND, MRBBC_RND_SEED, MRBBC_RND_SHUFFLE,
                    MRBBC_RND_SHUFFLE_BANG, MRBBC_RND_SAMPLE, MRBBC_RND_KERNEL_SRAND };
void mrbbc_random(MV *dst, const MV *recv, const MV *args, long nargs, const MV *key, const MV *val, int which);
/* raise(first[, second], cause: value): the raise with that cause (see mrbbc_raise_call) */
void mrbbc_raise_cause(const MV *first, long n, const MV *second, const MV *key, const MV *value);
/* The world dump (docs/notes/mrbbc-world-dump.md): the program's classes, methods and constants as its boot left them, as JSON.
 * mrbbc_world_dump writes it to path ("-": stdout), 0 when it cannot. mrbbc_world_dump_setup asks for it at the start of
 * the method at (Owner#name, Owner.name or name; NULL or "exit": at exit), which the host sees through mrbbc_world_enter:
 * the start of the module function of method number id (nfcast-rb's enter hook), recorded until the entry starts. */
int mrbbc_world_dump(const char *path);
void mrbbc_world_dump_setup(const char *path, const char *at);
void mrbbc_world_enter(int id);
/* The world image (docs/notes/mrbbc-world-image.md): the world itself at the entry's start, to be restored. The host reports
 * the start with the call's arguments (mrbbc_world_enter_call: the method body's argv, blk, argc and kw); with
 * mrbbc_world_image_setup(path) the image is written then. mrbbc_world_restore runs a program from an image (restored, then
 * the entry called), and mrbbc_world_start is driver.c's start: 1 when the program ran from an image (MRBBC_WORLD_RESTORE=FILE
 * or one linked into the program), 0 when the caller runs mrb_irep_0. */
void mrbbc_world_enter_call(int id, const MV *argv, const MV *blk, long argc, long kw);
void mrbbc_world_image_setup(const char *path);
void mrbbc_world_restore(const unsigned char *image, size_t len, const char *name, MV *ret);
int mrbbc_world_start(MV *ret);
/* A reflective call site of a method body (the lowering's --trace-reflection) before its call: the body's method number, the
 * path from its irep to the call's, the call's pc and name, and its name argument (splat: the Array of its arguments). The dump
 * lists the names each site was called with (reflective_sites); MRBBC_WORLD_DUMP_UNTIL=exit traces them to the program's end. */
void mrbbc_world_site(int id, const char *path, long pc, const char *sym, const MV *name, int splat);
#undef MRBBC_UNUSED_CODE
#define MRBBC_UNUSED_CODE(name, n) (-1000 - (n))

#endif /* MRBBC_MRBRT_H */
