/* mrbrt_internal.h: what the parts of the runtime share: the types of its objects, the value accessors and the linkage
 * of the functions one part defines and another calls. mrbrt.c is the runtime; the gem parts (mrbrt_gem_*.c: the
 * builtins of one mrbgem each, docs/notes/mrbbc-pathb.md, "The runtime's gem parts") are #included by it at their place
 * by default (one translation unit, every function static), or, with -DMRBBC_SEPARATE_GEMS=1, compiled on their own and
 * linked with it, so that an edit to a gem's builtins recompiles only its object and a build without the gem leaves the
 * object out. */
#ifndef MRBRT_INTERNAL_H
#define MRBRT_INTERNAL_H

#ifndef MRBBC_SEPARATE_GEMS
#define MRBBC_SEPARATE_GEMS 0
#endif
/* RT_SHARED: a function one part defines and another calls (static in one unit; external, hidden from other shared
 * objects, when the parts are separate). RT_STATE: a variable they share, defined in mrbrt.c. */
#if MRBBC_SEPARATE_GEMS
#define RT_SHARED __attribute__((visibility("hidden")))
#define RT_STATE(decl, init) RT_SHARED decl = init
#else
#define RT_SHARED static
#define RT_STATE(decl, init) static decl = init
#endif

#if MRBBC_VALUE == 4 && defined(__x86_64__)
#define _GNU_SOURCE /* MAP_32BIT, see raw_alloc */
#include <sys/mman.h>
#elif defined(__APPLE__)
#define _DARWIN_C_SOURCE 1 /* MAP_ANON, with */
#define _XOPEN_SOURCE 700  /* the fibers' ucontext */
#elif !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L /* clock_gettime (Process.clock_gettime) */
#define _DEFAULT_SOURCE         /* MAP_ANONYMOUS (MRBBC_FIBER_GUARD_PAGE stacks, see "Fiber") */
#endif
#include "mrbrt.h"
/* the runtime's names of the state the lowered code reaches by name (mrbrt.h, RT_DIRECT) */
#define gc_top mrbbc_rt_gc_top
#define pending_alias_owner mrbbc_rt_alias_owner
#define unwind_pending mrbbc_rt_unwind_pending
#define pkarr_cls mrbbc_rt_pkarr
#define ivar_epoch mrbbc_rt_ivar_epoch
#define meth_epoch mrbbc_rt_meth_epoch
#define mrbbc_fret_req mrbbc_rt_fret_req
#define mrbbc_fret_given mrbbc_rt_fret_given
#define mrbbc_fret_d mrbbc_rt_fret_d
#if MRBBC_LIBUV
#include "mrbrt_uv.h"
#include <errno.h> /* the error codes of a child's command (libuv's are -errno on a POSIX host) */
#include <fcntl.h> /* the open flags of a child's redirection to a file (spawn(..., out: PATH)) */
#endif

#include <setjmp.h>
#include <ctype.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* Naraku (the static library of tests/mrbbc/runtime/naraku.sh, via naraku_onigmo.h): the Ruby syntax of Regexp.
 * MRBBC_NO_REGEXP=1 builds the runtime without it, for a program that makes no Regexp: a String pattern (sub, gsub,
 * scan, split) matches as the literal it is, and compiling a Regexp raises NotImplementedError. URI's parser is Naraku's,
 * so URI goes too (MRBBC_NO_URI). The region keeps the fields of Onigmo's that the runtime reads, for the one group of
 * a literal. */
#ifndef MRBBC_NO_REGEXP
#define MRBBC_NO_REGEXP 0
#endif
#ifndef MRBBC_NO_URI
#define MRBBC_NO_URI MRBBC_NO_REGEXP
#endif
#if MRBBC_NO_REGEXP && !MRBBC_NO_URI
#error "MRBBC_NO_REGEXP needs MRBBC_NO_URI (URI's parser is Naraku's)"
#endif
#if MRBBC_NO_REGEXP
typedef void *OnigRegex;
typedef struct OnigRegion { int num_regs; long *beg, *end, beg0, end0; } OnigRegion;
#else
#include <naraku/encoding.h>
#include <naraku_onigmo.h>
#endif

/* sin, cos, atan2, hypot and pow, whose last bits a program prints (Complex.polar, Complex#abs and #arg, Float#**,
 * Math.sin and Math.cos): the C library's on a hosted target; elsewhere (MRBBC_CRMATH=1 by default: the Wio Terminal's
 * newlib, whose functions differ from glibc's in the last bit on 3% to 18% of the inputs) mrbrt_crmath.c's, CORE-MATH's
 * correctly rounded sin, cos, atan2 and hypot and glibc's own pow, so that a program prints what it prints on x86-64
 * glibc (docs/notes/mrbbc-pathb.md, "The C backend and the Wio Terminal"). */
#ifndef MRBBC_CRMATH
#if defined(__unix__) || defined(__APPLE__) || defined(_WIN32)
#define MRBBC_CRMATH 0
#else
#define MRBBC_CRMATH 1
#endif
#endif
#if MRBBC_CRMATH
#if MRBBC_SEPARATE_GEMS && !defined(MRBBC_RT_CORE)
/* a gem part: mrbrt.c defines them (external) */
double mrbbc_crm_sin(double x);
double mrbbc_crm_cos(double x);
double mrbbc_crm_atan2(double y, double x);
double mrbbc_crm_hypot(double x, double y);
double mrbbc_crm_pow(double x, double y);
#else
#include "mrbrt_crmath.c"
#endif
#define rt_sin mrbbc_crm_sin
#define rt_cos mrbbc_crm_cos
#define rt_atan2 mrbbc_crm_atan2
#define rt_hypot mrbbc_crm_hypot
#define rt_pow mrbbc_crm_pow
#else
#define rt_sin sin
#define rt_cos cos
#define rt_atan2 atan2
#define rt_hypot hypot
#define rt_pow pow
#endif

/* Every heap object is allocated by gc_alloc, which puts a GCHdr in front of it: the object's address (the int64 of its MV)
 * is the word after the header, so the MV keeps the address the object was allocated at. The kind says how the collector
 * traverses the object and which buffers it owns (freed with it). size is what the object counts for the threshold: its
 * payload and the buffers it owns, which grow with them (gc_grow). See "the collector" below. */
/* The walking pool (MRBBC_GC_WALK, mrbrt.c's pool section): objects are found by walking the chunks, so the header has no
 * link (the free list's link is the first payload word then). Every other allocator keeps the list (next). Both headers
 * put kind 4 bytes before the object and the flag byte 3 before it (mrb_lower.cpp's kKindBeforeObject, kFlagsBeforeObject). */
/* MRBBC_GC_SETS: the pool keeps a live bit per cell and a set of the other objects (POOL_BITS): for the conservative scan,
 * and for the 4-byte header (MRBBC_NARROW_HDR), whose sweep finds the objects by them under either kind of roots. */
#if (MRBBC_GC_CONSERVATIVE && !MRBBC_GC_MMTK) || (defined(MRBBC_NARROW_HDR) && MRBBC_NARROW_HDR)
#define MRBBC_GC_SETS 1
#else
#define MRBBC_GC_SETS 0
#endif
#if MRBBC_GC_MMTK || MRBBC_GC_SETS || (MRBBC_VALUE == 4 && UINTPTR_MAX > 0xffffffffu) || defined(__SANITIZE_ADDRESS__) || defined(MRBBC_MALLOC_OBJECTS)
#define MRBBC_GC_WALK 0
#else
#define MRBBC_GC_WALK 1
#endif
/* Reference counting (the word layouts). MRBBC_RC=1: an object is freed once its count is zero and no root holds it (see
 * "Freeing by count" in mrbrt.c), with no tracing collection; MRBBC_RC_TRACE_BACKUP=1 adds the trace as a backup that frees
 * what the counts miss (cycles) and checks that they freed nothing live. MRBBC_RC_VERIFY=1 is the count verifier. */
#if (defined(MRBBC_RC) && MRBBC_RC) || (defined(MRBBC_RC_VERIFY) && MRBBC_RC_VERIFY)
#if MRBBC_VALUE == 16
#error "reference counting needs a word layout (MRBBC_VALUE 8 or 4)"
#endif
#define MRBBC_RC_COUNTING 1
#else
#define MRBBC_RC_COUNTING 0
#endif
#if defined(MRBBC_RC) && MRBBC_RC
#if defined(MRBBC_RC_VERIFY) && MRBBC_RC_VERIFY
#error "MRBBC_RC and MRBBC_RC_VERIFY are separate modes"
#endif
#if MRBBC_GC_CONSERVATIVE || MRBBC_GC_MMTK
#error "MRBBC_RC needs the precise roots and the runtime's own heap"
#endif
#define MRBBC_RC_FREEING 1
#else
#define MRBBC_RC_FREEING 0
#endif
/* GC_TENURE: a frozen object whose references are all tenured can never refer to a new object, so a collection need not trace
 * it: it is left marked (see "Tenured objects" in mrbrt.c). For the walking pool's tracing collector. */
#ifndef MRBBC_GC_TENURE
#define MRBBC_GC_TENURE 1
#endif
#if MRBBC_GC_TENURE && MRBBC_GC_WALK && !MRBBC_RC_COUNTING && !MRBBC_GC_CONSERVATIVE && !MRBBC_GC_MMTK
#define GC_TENURE 1
#else
#define GC_TENURE 0
#endif
#ifndef MRBBC_STABLE_LOOKUP
#define MRBBC_STABLE_LOOKUP 0
#endif
/* MRBBC_RC_COLLECT=1 (with MRBBC_RC_DEFERRED): the drains free by count, and a trace runs only when the bytes they
 * leave have grown (and on GC.start or out of memory); it frees every unreachable object, cycles and saturated counts
 * included. */
#ifndef MRBBC_RC_COLLECT
#define MRBBC_RC_COLLECT 0
#endif
#if MRBBC_RC_COLLECT
#undef MRBBC_RC_TRACE_BACKUP
#define MRBBC_RC_TRACE_BACKUP 1
#endif
#ifndef MRBBC_RC_TRACE_BACKUP
#define MRBBC_RC_TRACE_BACKUP 0
#endif
/* MRBBC_RC_DEFERRED=1 (with MRBBC_RC): the frames' slots and the C locals hold no counts (the lowering takes
 * --rc-heap-counts, not --rc-counts); a drain pins what they hold instead. Only the heap's edges are counted. */
#ifndef MRBBC_RC_DEFERRED
#define MRBBC_RC_DEFERRED 0
#endif
#if MRBBC_RC_DEFERRED
#define MRBBC_RC_DEFERRED_PINS 1  /* (set_has is built for the drains' pins) */
#endif
#if MRBBC_RC_COLLECT && !MRBBC_RC_DEFERRED
/* a counted frame releases a register's old value after the call that replaced it: the trace may not free that first */
#error "MRBBC_RC_COLLECT needs MRBBC_RC_DEFERRED"
#endif
#if MRBBC_RC_DEFERRED && !MRBBC_RC_FREEING
#error "MRBBC_RC_DEFERRED needs MRBBC_RC"
#endif
/* GC_BITS: the pool keeps a live bit per object (MRBBC_GC_SETS) and its set has the big ones, so the sweep finds every
 * object there and the header needs no list link either. */
#if MRBBC_GC_SETS && !MRBBC_GC_MMTK && !(MRBBC_VALUE == 4 && UINTPTR_MAX > 0xffffffffu) && \
    !defined(__SANITIZE_ADDRESS__) && !defined(MRBBC_MALLOC_OBJECTS)
#define MRBBC_GC_BITS 1
#else
#define MRBBC_GC_BITS 0
#endif
/* MRBBC_NARROW_HDR: the header is 4 bytes, kind, flags and block, for a microcontroller's conservative pool (POOL_BITS): an
 * object's size is what its cell holds, and a malloc'd object keeps it in the word before the header. The pool's chunks and
 * the malloc'd objects start 4 bytes past an 8-byte boundary, so objects stay 8-aligned, and kind and flags are where they
 * are in the wide header (the last 8 bytes of a static object of the lowering, whose size word is then unused). */
#ifndef MRBBC_NARROW_HDR
#define MRBBC_NARROW_HDR 0
#endif
#if MRBBC_NARROW_HDR && !MRBBC_GC_BITS
#error "MRBBC_NARROW_HDR needs the pool's live bits (not the value 4 arena, ASan or MRBBC_MALLOC_OBJECTS)"
#endif
typedef struct GCHdr {
#if !MRBBC_GC_WALK && !MRBBC_GC_BITS
  struct GCHdr *next;  /* every object, newest first */
#if MRBBC_RC_FREEING
  struct GCHdr *prev;  /* (a free by count unlinks the object) */
#endif
#endif
#if !MRBBC_NARROW_HDR
  uint32_t size;
#endif
  uint8_t kind;
  uint8_t marked : 1;
  uint8_t frozen : 1; /* independent of the mark bit, so collection preserves freeze */
  /* An Array that stands for an Enumerator whose each yields several values per element (a blockless each_with_index's
   * [element, index] pairs (MULTI_PAIRS), to_enum's values when each yield gave two or more (MULTI_VALUES)): see
   * enum_multi_block. A GC_VEC with bit 1 is a heap frame of MRBBC_RC_DEFERRED (rc_frame_note) */
  uint8_t multi : 2;
  /* An Array made by a literal of the lowered code (mrbbc_ary_lit) that no runtime code has read since (ary_of clears it):
   * the lowered code may keep Float items unboxed in it (MAry.fd, ary_flt_seen; "Float items of Arrays" in
   * docs/notes/mrbbc-pathb.md). Bit 4 of the byte after the kind. */
  uint8_t fitems : 1;
  /* An object kept in a slot of a C frame (mrbbc_new_stack): on no list, never freed; the collector traverses it at every
   * reach and leaves its mark bit clear */
  uint8_t stack : 1;
  /* under MMTk (bit 6): on the list of objects the sweep visits (gc_alloc, gc_grow); under MRBBC_RC: on the zero-count table;
   * with GC_TENURE: tenured (its mark bit stays set between collections) */
  uint8_t listed : 1;
  /* bit 7: weakly referred to by a WeakRef (mrbbc_weakref_new): the free of the object clears those references (weak_clear) */
  uint8_t weakd : 1;
  /* Bits 0-8: the arena's size class of the block (raw_free): 1-32 for a small block (16-byte units), 256 + log2 size for a
   * big one. Bits 9-15: the reference count (HDR_RC_*). A count that reaches HDR_RC_MAX sticks there: it is never decremented
   * again, so it never falls to zero, and the object is never freed by its count (the tracing collector still frees it). */
  uint16_t block;
} GCHdr;
#define HDR_BLOCK_MASK 0x1FFu
#define HDR_RC_SHIFT 9
#define HDR_RC_MAX 127u
static inline unsigned hdr_block(const GCHdr *h) { return h->block & HDR_BLOCK_MASK; }
static inline unsigned hdr_rc(const GCHdr *h) { return h->block >> HDR_RC_SHIFT; }
/* A saturating count: at HDR_RC_MAX it stays there, so an undercount (which would free live objects) cannot happen. */
static inline void hdr_rc_inc(GCHdr *h) {
  if (hdr_rc(h) < HDR_RC_MAX) h->block = (uint16_t)(h->block + (1u << HDR_RC_SHIFT));
}
static inline void hdr_rc_dec(GCHdr *h) {
  unsigned rc = hdr_rc(h);
  if (rc != 0 && rc < HDR_RC_MAX) h->block = (uint16_t)(h->block - (1u << HDR_RC_SHIFT));
}
#define HDR(p) (((GCHdr *)(p)) - 1)
/* MULTI_SUBCLASS: not an Enumerator's Array but an instance of a program's subclass of Array (ary_sub_new) */
enum { MULTI_PAIRS = 1, MULTI_VALUES = 2, MULTI_SUBCLASS = 3 };
#define ARY_MULTI(p) (HDR(p)->multi == MULTI_PAIRS || HDR(p)->multi == MULTI_VALUES)

enum { GC_STR = 1, GC_ARY, GC_HASH, GC_VEC, GC_OBJ, GC_IVAR, GC_DEF, GC_CLS, GC_INT, GC_CLO, GC_FOREIGN, GC_FLT,
       GC_REGEX, GC_MATCH, GC_RANGE, GC_BIG, GC_CPX, GC_TIME, GC_RUN, GC_NRUN, GC_IVL };
/* mark (optional): the collector calls it with data while it marks, so the payload can mark the values it holds */
typedef struct MForeign { const void *domain; void *data; void (*release)(void *); void (*mark)(void *); } MForeign;

/* A Regexp: the compiled pattern (NULL until its initialize runs), its source bytes (owned) and its flags (the Ruby
 * IGNORECASE 1, EXTENDED 2 and MULTILINE 4, which are the Onigmo option bits). A MatchData: a copy of the subject (an
 * MV, traversed), and the byte range of each group, pos[2k] and pos[2k+1] (-1 for a group that did not match), n groups
 * (group 0 is the whole match). */
/* shared: re is the pattern cache's (regex_compile), not this object's to free */
/* kept: the entry of the compiled pattern's cache that re belongs to (regex_compile), NULL when it is this Regexp's own */
typedef struct MRegex { OnigRegex re; char *src; long srclen; struct RxKept *kept; int flags; } MRegex;
/* re: the Regexp of the match (nil for a String pattern's). names: the pattern's named groups as they matched, "name\0" then the
 * group's number in decimal and "\0" for each, an empty name last; NULL when the pattern names none (match_names). MatchData#[] of a
 * Symbol or a String reads it. */
typedef struct MMatch { MV str; MV re; long n; long *pos; char *names; } MMatch;
typedef struct MRange { MV first, last; int exclude; } MRange;
/* A Complex (the tag MRBBC_CPX): its real and imaginary parts, each an Integer or a Float; frozen, as CRuby's. */
typedef struct MCpx { MV re, im; } MCpx;

/* Strings and arrays own growable buffers; their object addresses stay stable when an alias appends to them. */
/* A String of fewer bytes than this keeps them in the object (inline_buf, as many bytes as its block has room for: cap); a
 * longer one, or one that grows past cap, in a buffer of its own */
#define MRBBC_STR_INLINE 40
typedef struct MStr {
  long len;
  size_t cap;
  char *p;
  unsigned char enc;  /* MRBBC_ENC_*: the encoding tag (0, UTF-8, for every string a constructor makes) */
  /* 1: an instance of a program's subclass of String (str_sub_new): it keeps its bytes in a buffer of its own, and the
   * class and the holder of its instance variables (StrSub) are in the inline buffer's place. 0 for every other String
   * (the byte is in the padding after enc, which a static String of the lowering leaves zero). */
  unsigned char sub;
  /* str_ascii_only's cache: the length at which every byte was seen to be ASCII, 0 when unknown. check_mutable clears it
   * (every mutation of a String passes there first), and a length that differs makes it stale, so String#[i, n] on a long
   * ASCII text (a tokenizer's loop) scans the text once rather than once per call. */
  long ascii_len;
  char inline_buf[]; /* cap bytes when p points here (new_str_storage sizes the object by the String's length) */
} MStr;
/* A borrowed String (mrbbc_str_new_static): p is bytes the String does not own (ROM, a mapped file), cap is 0 and there is
 * no NUL after them. Its first mutation copies them (str_unshare); an owned String always has cap > len. */
static inline int str_borrowed(const MStr *s) { return s->cap == 0 && s->p != s->inline_buf; }

/* The encodings a String can carry: UTF-8 (the default and the encoding of literals), ASCII-8BIT (BINARY) and US-ASCII. */
enum { MRBBC_ENC_UTF8 = 0, MRBBC_ENC_BINARY = 1, MRBBC_ENC_USASCII = 2 };

/* A growable byte buffer for inspect and to_s. */
typedef struct Buf {
  char *p;
  size_t n, cap;
  struct Buf *guard_next;
  struct RuntimeGuard *guard;
} Buf;
#define BUF_INIT {NULL, 0, 0, NULL, NULL}

/* MRBBC_BUILTIN_SETJMP=1 (GCC): a raise returns to its protected region through __builtin_setjmp, whose buffer is five words
 * where a hard-float Cortex-M4's jmp_buf is 160 bytes, and a nested region's frame sits on the deepest stacks. */
#ifndef MRBBC_BUILTIN_SETJMP
#define MRBBC_BUILTIN_SETJMP 0
#endif
#if MRBBC_BUILTIN_SETJMP
typedef void *MrbbcJump[5];
#define MRBBC_SETJMP(b) __builtin_setjmp(b)
#define MRBBC_LONGJMP(b) __builtin_longjmp((b), 1)
#else
typedef jmp_buf MrbbcJump;
#define MRBBC_SETJMP(b) setjmp(b)
#define MRBBC_LONGJMP(b) longjmp((b), 1)
#endif

#if MRBBC_GC_SPLIT
#define GCF_TAIL(f) ((MrbbcGCFrameFull *)(f))
static inline void gcf_tail_init(MrbbcGCFrame *f) {
  f->n |= MRBBC_GCF_TAIL;
  GCF_TAIL(f)->own = NULL;
  GCF_TAIL(f)->clo = NULL;
  GCF_TAIL(f)->error = GCF_TAIL(f)->saved_error = NULL;
}
/* a record that is entered has no tail (its n is set whole) */
#define gcf_tail_reset(f) ((void)0)
#define MRBBC_GCF_ERRSLOT (1L << 29)
static inline long gcf_n(const MrbbcGCFrame *f) { return f->n & ~(MRBBC_GCF_TAIL | MRBBC_GCF_ERRSLOT); }
static inline int gcf_has_tail(const MrbbcGCFrame *f) { return (f->n & MRBBC_GCF_TAIL) != 0; }
/* a frame the lowering left without a tail cannot list a closure or hold an error: that is a lowering fault, not a program's */
static inline void gcf_need_tail(const MrbbcGCFrame *f) {
  if (!gcf_has_tail(f)) mrbbc_raise("RuntimeError", "internal: a frame record without its tail was asked for one");
}
#else
#define GCF_TAIL(f) (f)
static inline void gcf_tail_init(MrbbcGCFrame *f) { (void)f; }
#define gcf_tail_reset(f) ((f)->own = (f)->clo = NULL, (f)->error = (f)->saved_error = NULL)
#define MRBBC_GCF_ERRSLOT (1L << 29)
static inline long gcf_n(const MrbbcGCFrame *f) { return f->n & ~MRBBC_GCF_ERRSLOT; }
static inline int gcf_has_tail(const MrbbcGCFrame *f) { (void)f; return 1; }
static inline void gcf_need_tail(const MrbbcGCFrame *f) { (void)f; }
#endif

typedef struct RuntimeGuard {
  MrbbcJump jump;
  MrbbcCallError *error;
  MrbbcCallError **slot; /* the error's slot, when error is NULL (mrbbc_protect_p) */
  Buf *buffers;
  MrbbcGCFrame *gc; /* gc_top under the guarded body (a raise closes the opened frames above it: frames_close_to) */
} RuntimeGuard;

/* A Set receiver of an Enumerable method (recv): CALL runs with set_ary_ (the elements' Array) in its place, and the value is
 * the Set itself when self_value is set (each and its kind); the caller returns after it. */
#define SET_AS_ARRAY(recv, self_value, CALL)                         \
  do {                                                              \
    MV set_r_[2];                                                   \
    MrbbcGCFrame set_f_;                                            \
    const MV *set_ary_ = &set_r_[1];                                \
    mrbbc_gc_enter(&set_f_, set_r_, 2);                             \
    mv_store_counted(&set_r_[0], *(recv));                          \
    set_elements(&set_r_[1], &set_r_[0]);                           \
    CALL;                                                           \
    if (self_value) mv_store_counted(dst, set_r_[0]);               \
    mrbbc_gc_leave(&set_f_);                                        \
  } while (0)

/* The same for an Enumerable method of a Hash (its [key, value] pairs) or a Range: CALL runs with enum_ary_, enum_elements' Array */
#define ENUM_AS_ARRAY(recv, name, self_value, CALL)                  \
  do {                                                              \
    MV enum_r_[2];                                                  \
    MrbbcGCFrame enum_f_;                                           \
    const MV *enum_ary_ = &enum_r_[1];                              \
    mrbbc_gc_enter(&enum_f_, enum_r_, 2);                           \
    mv_store_counted(&enum_r_[0], *(recv));                         \
    mv_store_counted(&enum_r_[1], enum_elements(&enum_r_[0], name)); \
    CALL;                                                           \
    if (self_value) mv_store_counted(dst, enum_r_[0]);              \
    mrbbc_gc_leave(&enum_f_);                                       \
  } while (0)
#define HASH_OR_RANGE(v) (tag_of(v) == MRBBC_HASH || tag_of(v) == MRBBC_RANGE)

enum { LZ_MAP, LZ_SELECT, LZ_REJECT, LZ_FILTER_MAP, LZ_TAKE_WHILE, LZ_TAKE, LZ_EACH_SLICE, LZ_DROP_WHILE, LZ_WITH_INDEX, LZ_STAGE };
/* A walk over the values a to_enum Enumerator's producer yields (enumobj_walk): fn gets each value and answers 0 (go on), 1
 * (stop: the producer is left by a break, so its ensure clauses run) or 2 (stop with an unwind of the callback's own pending). */
typedef struct EnumWalk EnumWalk;
struct EnumWalk {
  int (*fn)(EnumWalk *w, const MV *item);
  const MV *ret; /* the block's value for the producer (`map.with_index { }`: map collects it), NULL for nil; a rooted value */
  void *ctx;
  MV home; /* the identity of the break (a GC frame of no roots has it as its base) */
  int stopped;
  const MV *value; /* what the producer's block gives the producer for the item (a map's value); NULL: nil */
};
RT_SHARED int enumobj_value(const MV *v);
RT_SHARED void enumobj_walk(MV *dst, const MV *e, EnumWalk *w);

typedef struct MAry {
  long len, cap;
  MV *items;
  /* the doubles of the items the lowered code keeps unboxed (an item is then the word MRBBC_W_FLTIV), while the header's
   * fitems bit is set; NULL until the first such item (mrbbc_ary_fd), freed when the runtime first reads the Array */
  double *fd;
} MAry;

/* A hash of the program: pairs of keys and values in order (a key set again keeps its place). */
typedef struct MHash {
  long len, cap;
  MV *keys, *vals;
  MV dflt; /* the default value of Hash.new(x) when fl.has_dflt, else the default proc of Hash.new { } (a BLK value) or nil */
  struct MClass *cls; /* the program's subclass of Hash the hash is an instance of (`class Enum < Hash`), NULL for Hash */
  /* the index of a hash with many keys (hash_index): open addressing of k + 1 by the keys' codes, over keys[0, idx_n);
   * built when looked up, extended by appends, dropped (hash_dirty) when a key is removed or moved. idx_off: a key has no
   * code (an object, a bignum, ...), so the hash is searched in order until it changes. */
  void *idx; /* slots of 16 bits, or 32 with fl.idx32 */
  long idx_cap, idx_n;
  struct {
    unsigned has_dflt : 1;
    unsigned ident : 1; /* compare_by_identity: the keys are compared by identity, not by eql? */
    unsigned idx_off : 1;
    unsigned idx32 : 1;
    unsigned r2k : 1; /* the keywords of a call of a ruby2_keywords method: a splat call passes it as keywords */
    unsigned hint : 27; /* where the last lookup by the index found its key: a guess, which the next one checks (hash_index) */
  } fl;
} MHash;

#ifndef MRBBC_SMALL_SYMBOLS
#if defined(__unix__) || defined(__APPLE__) || defined(_WIN32)
#define MRBBC_SMALL_SYMBOLS 0
#else
#define MRBBC_SMALL_SYMBOLS 1
#endif
#endif

/* Classes and objects. A method of the program is an MDef in the list of its class (newest first, so a redefinition wins),
 * and a top-level one is in object_class's list. A class has its name (the full one, A::B for a nested class), its class-level instance variables, and the next class of the registry.
 * An object is its class and its instance variables. Each of these is a collected object (see "the collector" below). */
typedef struct MDef {
  struct MDef *next; /* first, where MRun has it: a list holds both */
  const char *name;
  int id;
#if MRBBC_SMALL_SYMBOLS
  /* Like a def-table row, match the name directly. ENTER has at most three 5-bit positional counts. */
  int8_t min, max;
  uint8_t visibility : 2;
  uint8_t kd : 1;
  uint8_t fast : 1;
  uint8_t has_proc : 1;
  uint8_t dm_kind : 2;
#if !MRBBC_NO_SYMTAB
  uint16_t sym_id; /* static symbol index when name == sym_placeholder */
#endif
#else
  long sym;
  long min;  /* the required and post parameters: the fewest arguments */
  long max;  /* the most arguments: the required, optional and post parameters, or -1 with a rest parameter */
  int visibility; /* 0 public, 1 private, 2 protected */
  uint8_t kd;    /* the method has keyword parameters (its keyword hash is not a positional argument) */
  uint8_t fast;  /* only required parameters (vm.c's ENTER fast path): an empty `**h` splat is a positional argument */
  uint8_t has_proc;
  uint8_t dm_kind;
#endif
  struct MClass *alias_owner; /* ALIAS lookup starts super at the class installing this entry */
  const char *ivar; /* an accessor attr_* defined with a name known at run time (mrbbc_attr_dyn): its "@name", else NULL */
  /* a method define_method or define_singleton_method made (mrbbc_define_method): has_proc is set and proc is its block,
   * which the lowering's define_method body (mrbbc_dm_call) runs with the receiver as self */
  MV proc;
  /* the class define_method defined it on, the name it defined and the owner's kind (OWNER_*: dm_owner is NULL for an object's
   * singleton method): the super of the body (mrbbc_dm_super) starts there, whatever name an alias calls it by */
  struct MClass *dm_owner;
  long dm_sym;
} MDef;

/* A run of a def table (mrbbc_def_table) on a method list, in place of an MDef per row: the rows stay in the program's
 * static data (names[i], and info's 4 bytes per row; names NULL: 6 bytes, the last two the name's index into the
 * program's symbol table, mrbbc_symtab_init), the last one the newest, so a method costs no RAM until something
 * changes it (add_def then gives the row an MDef of its own in its place, run_cut). The rows below split have the
 * visibility vis, the others vis2 (split 0: all vis2), so a class body's public rows and the private ones after them are one
 * run (initialize and the other private_name ones: private). Told apart from an MDef by its GCHdr kind (GC_RUN). */
typedef struct MRun {
  struct MDef *next;
  const char *const *names;
  const unsigned char *info;
  int n;
  uint16_t split;
  uint8_t vis, vis2;
} MRun;

/* A run of a native gem's static method table (mrbbc_def_rows), as MRun is of a def table: row i at rows + i * fmt->stride is
 * the method id_base + i. Told apart by its GCHdr kind (GC_NRUN). */
typedef struct MNRun {
  struct MDef *next;
  const MrbbcRowFormat *fmt;
  const char *rows;
  int n, id_base;
} MNRun;

/* MRBBC_IVAR_FLT: an instance variable can hold a Float the lowered code keeps unboxed (mrb_lower.cpp's "Floats across
 * calls"): val is then the word MRBBC_W_FLTIV (an immediate the collector skips) and the double is d, 8 bytes past val
 * (emit_getiv reads it there); ivar_val boxes it on the first read that needs a value. Without it a variable costs one
 * value, and mrbbc_setiv_flt boxes. On by default on a hosted target; a microcontroller keeps the RAM. */
#ifndef MRBBC_IVAR_FLT
#if MRBBC_VALUE != 16 && (defined(__unix__) || defined(__APPLE__) || defined(_WIN32))
#define MRBBC_IVAR_FLT 1
#else
#define MRBBC_IVAR_FLT 0
#endif
#endif
#if MRBBC_IVAR_FLT && MRBBC_VALUE == 16
#error "MRBBC_IVAR_FLT needs a word layout"
#endif
#if MRBBC_IVAR_FLT && MRBBC_VALUE == 4
#define IVAR_FIELDS MV val; uint32_t d_pad; double d;
#elif MRBBC_IVAR_FLT
#define IVAR_FIELDS MV val; double d;
#else
#define IVAR_FIELDS MV val;
#endif
#if MRBBC_VALUE != 16
#define MRBBC_W_FLTIV 8u
#endif

/* An instance variable's value: an object's inline slot (MObj), and the head of a node of a list (MIvar, IvEnt), so an
 * inline cache keeps a pointer to val whatever holds it. */
typedef struct IvSlot { IVAR_FIELDS } IvSlot;
/* a class's instance variable or class variable, or a global: its name and value, on the owner's list */
typedef struct MIvar {
  IVAR_FIELDS
  const char *name;
  struct MIvar *next;
  long sym;
} MIvar;
/* The rarer parts of an object (MObj's iv): its instance variables that have no slot of it, in the order they were set, the
 * order bytes of an ordered object (nord of them after e[cap]), its singleton methods and its extends. A collected block of
 * kind GC_IVL that only its object refers to (marked through it). */
typedef struct IvEnt {
  IVAR_FIELDS
  long sym;
} IvEnt;
typedef struct IvList {
  long n, cap;
  uint16_t nord, ocap;
  struct MDef *sdefs;  /* the singleton methods of the object (def obj.name, SDEF): called on this object only */
  struct MClass *ext;  /* the modules the object extends (obj.extend(M)): a hidden class whose exts lists them, or NULL */
  IvEnt e[];
} IvList;
/* an order byte: a slot, or the next entry of the list */
#define IVO_LIST 0xffu
static inline unsigned char *iv_ord(IvList *l) { return (unsigned char *)(void *)(l->e + l->cap); }

/* a constant of a class or module (Foo::X = 3, or a top-level X): its name and value, on the owner's list */
typedef struct MConst {
  /* Symbol indices are nonnegative longs, leaving the top bits for visibility and rom. */
  unsigned long sym : sizeof(long) * 8 - 2;
  /* a node of the program's static data (the lowering's CONST_ROM, mrbbc_crom_init): sym is the name's static index, and
   * nothing writes the node (const_own copies it first) */
  unsigned long rom : 1;
  unsigned long priv : 1;  /* private_constant forbids an explicit A::B read */
  MV val;
  struct MConst *next;
} MConst;

/* PACKED_STRUCT (mrbrt.c): the byte layout of the members of a Struct.packed class: member i (the ivar key smembers[i], its
 * symbol) is the bytes of its type (MRBBC_PK_*) at off; size is the bytes of an instance's members, a multiple of align. */
typedef struct PkField { const char *ivar; long sym; uint32_t off; uint8_t kind; } PkField;
typedef struct PkLayout { struct MClass **cell; /* the lowered code's word of the class, or NULL */ long n; uint32_t end, size, align; PkField f[]; } PkLayout;
/* The parts of a class few classes have: written through cls_x, which makes the record, and read through cls_xr, which gives
 * an empty one while there is none. */
typedef struct MClassX {
  struct MConst *sconsts; /* the constants of its singleton class: those a `class << self` body sets (mrbbc_setconst_singleton) */
  const char **smembers;  /* the ivar keys of the members, in order (static strings of the lowered code) */
  long nsmembers;
  /* the program modules `include` put in this class or module, in the order of the includes (the last is the first after
   * the class in the method lookup, as Ruby's ancestors have it), and those `extend` put in its singleton (class methods) */
  struct MClass **incs, **exts;
  long ninc, next_;
  /* the program modules `prepend` put in front of this class or module (mrbbc_prepend), in the order they were added (the last
   * is the first in the method lookup, before the class's own methods, as Ruby's ancestors have it) */
  struct MClass **pres;
  long npre;
  /* the order an anonymous class or module was made in (1, 2, ...): its key in MRBBC_EVAL_UNITS. Here, not in MClass: that is
   * held to a 64-byte pool class on a 32-bit target (mrbbc_small_class in mrbrt.c) and only anonymous classes have one. */
  long anon_id;
  /* a copy of Kernel (`::Kernel.dup`, delegate.rb's idiom): a module of the builtin Kernel's methods, which a class that includes it
   * answers (kcopy_included), whichever of them the program's class_eval undefs */
  uint8_t kcopy;
  uint8_t ext_only;         /* the singleton class an extended Array has as its class (extend_ary): Object#class gives its superclass */
  /* the modules `singleton_class.prepend` put in front of this class's own singleton methods (mrbbc_prepend_singleton), in
   * the order they were added: the last is the first in the lookup of the class's class methods */
  struct MClass **spres;
  long nspre;
  MIvar *ivars;         /* its own instance variables (@x in a class method or body) and class variables */
  /* the names autoload(name, path) gave it (mrbbc_autoload_note): priv is private_constant's, for the constant when it is set */
  struct MConst *autoloads;
  struct MClass *modcls; /* a module made by a program's subclass of Module (`class Mod < Module`): that class, else NULL */
  struct PkLayout *pk;   /* PACKED_STRUCT: the byte layout of the members of a Struct.packed class (mrbrt.c), else NULL */
} MClassX;

typedef struct MClass {
  const char *name;     /* the full name (A::B); the plain one is its last component (cls_plain_name) */
  MDef *defs;
  MDef *sdefs;          /* the singleton methods (def self.name, SDEF): called on the class itself, inherited by subclasses */
  /* the layout of its instances' inline slots: slot j holds the ivar of symbol ivl_sym(c, j), ivl_n of them. A program
   * class's is given before it has instances (mrbbc_ivl_static: the names the lowering found its methods set); ivl_rom: the
   * two-byte indexes of those names in the ROM symbol table, the lowered code's const data. A class learns the names its
   * layout lacks as its instances set them (a malloc'd array of symbols, ivl_slot). */
  const void *ivl;
  struct MClass *super; /* the superclass: Object for a class made without one, NULL for Object itself */
  struct MClass *next;
  MConst *consts;       /* the constants the class body (or the top level, for Object) sets */
  MClassX *x;           /* NULL until the class has one of its rarer parts (cls_x) */
  uint8_t is_module : 1;        /* a module (MODULE) rather than a class: it has no superclass */
  uint8_t is_native : 1;        /* a class an extension defines (mrbbc_native_class): NoMethodError names its instances as CRuby does */
  uint8_t is_struct : 1;        /* a class made by Struct.new: its instances keep the members in ivars smembers[0..nsmembers) */
  uint8_t anon : 1;             /* a Struct class not yet named by a constant */
  uint8_t is_data : 1;          /* a class made by Data.define: its members are smembers (their plain names), its instances frozen */
  uint8_t ivl_rom : 1;          /* ivl is const two-byte symbol indexes (see ivl) */
  uint8_t registered : 1;       /* linked into the class registry (register_class) */
  uint8_t gone : 1;             /* remove_const took its constant: no lookup by name finds it (class_remove) */
  uint8_t kwinit : 2;           /* Struct.new's keyword_init: 0 not given (or nil), 1 true, 2 false */
  uint8_t is_packed : 1;        /* a class made by Struct.packed, or a subclass: its instances keep the members as bytes (MClassX's pk) */
  /* mrbbc_alloc found that an instance is a plain object (obj_new): no core class or subclass of one, no module, Set or
   * host handle, and `new` of it is no builtin's (mrbbc_new_kind). All of that is the class's ancestry, which never changes. */
  uint8_t alloc_plain : 1;
  uint8_t ivl_n;
  uint8_t own_name;         /* name is the class's own buffer (a full name, A::B), freed with it */
  /* IVAR_DIRECT: the number the lowering gave the class's static layout (mrbbc_ivl_family), 0 for a class without one: the
   * lowered code reads it (mrb_lower.cpp's ivar_direct_guard) to tell that an object's slots are that layout's */
#if UINTPTR_MAX > 0xffffffffu
  int32_t ivl_fam;
#endif
#ifndef MRBBC_NO_ESC_POOL
  /* Instances that died in the lowered code that owned them (mrbbc_obj_dead), for the next new of the class to reuse
   * (mrbbc_new_simple): valid while esc_gen is the count of collections (a collection empties the pool).
   * MRBBC_NO_ESC_POOL leaves them out: a program lowered without escape analysis never uses them, and every class pays 8
   * bytes for them. */
  uint8_t esc_n;
#if defined(__unix__) || defined(__APPLE__) || defined(_WIN32)
  struct MObj *esc_pool[4];
#else
  struct MObj *esc_pool[1];
#endif
  long esc_gen;
#endif
} MClass;

/* the rarer parts of c (an empty record while it has none): read only */
static inline const MClassX *cls_xr(const MClass *c) {
  static const MClassX none;
  return c->x != NULL ? c->x : &none;
}
/* the name GETCONST and CLASS find a class by: "B" of "A::B" (a plain name has no "::") */
static inline const char *cls_plain_name(const MClass *c) {
  const char *p = c->name, *at = p;
  for (; *p != '\0'; p++) {
    if (p[0] == ':' && p[1] == ':') at = p + 2;
  }
  return at;
}

/* An object. Its instance variables are its inline slots, slot[j] the one ivl_sym(cls, j) names (nslot of them, the layout of
 * the class when it was made; an unset one holds the word IV_UNDEF), then the list at iv: one whose layout slot it does not
 * have, or that its class's layout has no room for. hi is 1 + the highest slot set. While the slots were set in the order of
 * the slots, all before the list, that is the order of the variables; a set that would break it makes the object ordered
 * (obj_order): the order bytes of its list say it from then on, the values staying where they are. */
#define IVL_MAX 255
typedef struct MObj {
  MClass *cls;
  IvList *iv;  /* NULL while the object has none of its rarer parts */
  unsigned char nslot, hi, ordered;
  unsigned char pk_ref : 1; /* a PACKED_STRUCT view or array: a PkRef stands in the slots (see there) */
  unsigned char kept : 1;   /* a call site's cell may hold this very object (SendIC, OpIC): its first extend ends them (extend_native) */
  IvSlot slot[];
} MObj;
/* A call site keeps o. kept shares its byte with pk_ref, so a store to it is a store to that byte: an object that several
 * threads send to (a ThreadRactor block's self, a shareable object) has the bit set before the threads run (ractor_new,
 * ractor_share), and a site that keeps it again only reads it. ThreadSanitizer saw eight Ractors store it for the main object. */
#define OBJ_KEEP(o) do { if (!(o)->kept) (o)->kept = 1; } while (0)
/* PACKED_STRUCT: what a view (an instance of a packed class whose members' bytes are in another object) and a packed array
 * (Klass.array) have in place of inline slots. The object's nslot is 1 and its pk_ref set: slot[0] is the owner of the bytes,
 * a String no one writes through its own methods (a frozen one, or an array's own buffer, which the program never sees), whose
 * bytes stay where they are while it lives. It is no instance variable: hi stays 0, and the class has no layout (ivl_slot),
 * so nothing that walks or finds variables sees it; the collector and the reference counts name it (pk_owner). */
typedef struct PkRef {
  IvSlot owner;
  unsigned char *p;    /* the first member byte, or the first record */
  struct MClass *elem; /* an array's class of records (a view has neither this nor n) */
  long n;              /* an array's records */
} PkRef;
static inline PkRef *pk_ref(const MObj *o) { return (PkRef *)(uintptr_t)(const void *)o->slot; }
static inline MV *pk_owner(const MObj *o) { return &pk_ref(o)->owner.val; }
static inline MDef *obj_sdefs(const MObj *o) { return o->iv != NULL ? o->iv->sdefs : NULL; }
static inline struct MClass *obj_ext(const MObj *o) { return o->iv != NULL ? o->iv->ext : NULL; }

/* The builtin classes that are not in the registry (Integer, String, Regexp, ...); see builtin_cls. */
enum { BC_INTEGER, BC_NUMERIC, BC_NIL, BC_TRUE, BC_FALSE, BC_STRING, BC_ARRAY, BC_HASH, BC_SYMBOL, BC_PROC, BC_CLASS,
       BC_MODULE, BC_REGEXP, BC_MATCH, BC_RANGE, BC_EXCEPTION, BC_STANDARD_ERROR, BC_RUNTIME_ERROR, BC_ARGUMENT_ERROR,
       BC_TYPE_ERROR, BC_SYSTEM_CALL_ERROR, BC_STRUCT, BC_ENCODING, BC_NAME_ERROR, BC_NO_METHOD_ERROR,
       BC_ZERO_DIVISION_ERROR, BC_INDEX_ERROR, BC_ENCODING_ERROR, BC_ENC_UNDEF, BC_ENC_INVALID, BC_ENC_COMPAT, BC_FLOAT,
       BC_MATH_DOMAIN_ERROR, BC_METHOD, BC_FIBER, BC_FIBER_ERROR, BC_COMPLEX, BC_LOCAL_JUMP_ERROR, BC_DATA, BC_FROZEN_ERROR,
       BC_SET, BC_MUTEX, BC_MONITOR, BC_MONITOR_MIXIN, BC_THREAD_ERROR,
       BC_UNCAUGHT_THROW_ERROR, BC_LOCATION, BC_RANDOM, BC_LAZY, BC_TIME, BC_NO_MATCHING_PATTERN_ERROR, BC_REGEXP_ERROR,
       BC_SCRIPT_ERROR, BC_NOT_IMPLEMENTED_ERROR, BC_IO_ERROR, BC_EOF_ERROR, BC_RANGE_ERROR, BC_WEAKREF,
       BC_WEAKREF_REF_ERROR, BC_FLOAT_DOMAIN_ERROR, BC_SIGNAL, BC_PATHNAME, BC_QUEUE, BC_RATIONAL, BC_ENUMERATOR,
       BC_SYSTEM_EXIT, BC_UNBOUND_METHOD, BC_SINGLETON_CLASS, BC_KEY_ERROR, BC_STOP_ITERATION, BC_SIGNAL_EXCEPTION, BC_INTERRUPT,
       BC_CLOSED_QUEUE_ERROR, BC_RACTOR,
       BC_COUNT };

/* what a method's owner is: an instance method of the class, a singleton method of the class (its owner's superclass chain
 * of singleton methods is what a SUPER looks in), or a singleton method of an object (owners[id] is NULL; a SUPER looks in
 * the class of self, which is the object it was defined on) */
enum { OWNER_INSTANCE = 0, OWNER_CLASS_SINGLETON = 1, OWNER_OBJECT_SINGLETON = 2 };
enum { DM_UM_PLAIN = 3 }; /* MDef.dm_kind of an entry with no block: define_method of an UnboundMethod of a plain def (UM_PLAIN) */

/* the collector and the Integer helper that the value accessors below use */
RT_SHARED void *gc_alloc(uint8_t kind, size_t size);
RT_SHARED MObj *obj_new(MClass *c);
RT_SHARED double big_double_mv(const MV *v);

#if MRBBC_VALUE != 16
/* The tag of the values that point to an object of a kind (only these kinds are values). */
/* the tag of an object's kind: a table, since tag_of runs on nearly every value the runtime touches (a kind that is not a
 * value's, and GC_INT, read as MRBBC_INT) */
static const unsigned char kind_tags[GC_TIME + 1] = {
    MRBBC_INT,     MRBBC_STR, MRBBC_ARY,   MRBBC_HASH,    MRBBC_INT, MRBBC_OBJ,   MRBBC_INT,   MRBBC_INT,  MRBBC_CLS,
    MRBBC_INT,     MRBBC_BLK, MRBBC_FOREIGN, MRBBC_FLT,   MRBBC_REGEXP, MRBBC_MATCH, MRBBC_RANGE, MRBBC_BIG, MRBBC_CPX,
    MRBBC_TIME};
/* (every tag_of of a heap value goes through it: a call of its own costs more than the lookup) */
static inline __attribute__((always_inline)) int kind_tag(int kind) { return (unsigned)kind <= GC_TIME ? kind_tags[kind] : MRBBC_INT; }
#endif

/* The value representation (mrbrt.h, MRBBC_VALUE). The rest of the runtime reads and makes values only through these. */
#if MRBBC_VALUE == 16
static inline int tag_of(const MV *v) { return v->tag; }
static inline int64_t int_of(const MV *v) { return v->i; }
static inline void *ptr_of(const MV *v) { return (void *)(intptr_t)v->i; }
/* nil, true and false are their tag: the compiled code leaves the other word as it was */
static inline int tag_only(int tag) { return tag == MRBBC_NIL || tag == MRBBC_TRUE || tag == MRBBC_FALSE; }
static inline int same_value(const MV *a, const MV *b) { return a->tag == b->tag && (a->i == b->i || tag_only(a->tag)); }
static inline MV make_value(int tag, int64_t i) {
  MV v;
  v.tag = (uint8_t)tag;
  v.i = i;
  return v;
}
static inline MV nil_value(void) { return make_value(MRBBC_NIL, 0); }
static inline MV bool_value(int truth) { return make_value(truth ? MRBBC_TRUE : MRBBC_FALSE, 0); }
static inline MV int_value(int64_t i) { return make_value(MRBBC_INT, i); }
/* a Float keeps its bits in the int64 (no object) */
static inline double flt_of(const MV *v) {
  double d;
  memcpy(&d, &v->i, sizeof d);
  return d;
}
static inline MV flt_value(double d) {
  int64_t i;
  memcpy(&i, &d, sizeof i);
  return make_value(MRBBC_FLT, i);
}
static inline MV ptr_value(int tag, const void *p) { return make_value(tag, (int64_t)(intptr_t)p); }
static inline MV sym_value(long index) { return make_value(MRBBC_SYM, index); }
static inline long sym_index(const MV *v) { return (long)v->i; }
#else
/* A word: an integer in the small range is (i << 1) | 1, a symbol (index << 2) | 2, nil, false and true the constants of
 * mrbrt.h (a flonum, mrbrt.h: a Float in the word, and then a Symbol (index << 3) | 2), and anything else the address of an object (8-aligned), whose header has its tag. An integer outside the small
 * range is a boxed one (an object of tag MRBBC_INT), so the integers are exact to 64 bits in every layout. */
typedef MRBBC_SWORD SWord;
#define SMALL_BITS (MRBBC_VALUE * 8 - 1)
#define SMALL_MAX (((int64_t)1 << (SMALL_BITS - 1)) - 1)
#define SMALL_MIN (-((int64_t)1 << (SMALL_BITS - 1)))
#if defined(__GNUC__)
/* inlined everywhere: in a file the size of mrbrt.c the compiler otherwise keeps an out-of-line copy and calls it */
static inline int tag_of(const MV *v) __attribute__((always_inline));
#endif
static inline int tag_of(const MV *v) {
  MRBBC_WORD w = v->w;
  if (w & 1) return MRBBC_INT;
#if MRBBC_FLONUM
  if ((w & 3) == 2) return (w & 7) == 2 ? MRBBC_SYM : MRBBC_FLT;
#else
  if ((w & 3) == 2) return MRBBC_SYM;
#endif
  if (w == MRBBC_W_NIL) return MRBBC_NIL;
  if (w == MRBBC_W_FALSE) return MRBBC_FALSE;
  if (w == MRBBC_W_TRUE) return MRBBC_TRUE;
  return kind_tag(((const GCHdr *)(uintptr_t)w - 1)->kind);
}
static inline int64_t int_of(const MV *v) {
  if (v->w & 1) return (int64_t)((SWord)v->w >> 1);
  return *(const int64_t *)(uintptr_t)v->w;
}
static inline void *ptr_of(const MV *v) { return (void *)(uintptr_t)v->w; }
static inline int same_value(const MV *a, const MV *b) { return a->w == b->w; }
static inline MV word_value(MRBBC_WORD w) {
  MV v;
  v.w = w;
  return v;
}
static inline MV nil_value(void) { return word_value(MRBBC_W_NIL); }
static inline MV bool_value(int truth) { return word_value(truth ? MRBBC_W_TRUE : MRBBC_W_FALSE); }
static inline MV ptr_value(int tag, const void *p) {
  (void)tag; /* the object's header has it */
  return word_value((MRBBC_WORD)(uintptr_t)p);
}
RT_SHARED MV int_boxed(int64_t i);
/* a small integer in the word; a boxed one (int_boxed, out of line, so that this stays small enough to inline) outside */
static inline MV int_value(int64_t i) {
  if (i >= SMALL_MIN && i <= SMALL_MAX) return word_value(((MRBBC_WORD)i << 1) | 1);
  return int_boxed(i);
}
/* FLONUM (mrbrt.h): the word of d, or 0 when d needs an object (a flonum's word is never 0) */
#if MRBBC_FLONUM
static inline MRBBC_WORD flonum_word(double d) {
  uint64_t b, t;
  memcpy(&b, &d, sizeof b);
  t = b - MRBBC_FLONUM_BIAS;
  if (t & 0x7000000000000000ull) return 0;
  return (t << 4) | (t >> 60) | 6;
}
static inline int word_is_flonum(MRBBC_WORD w) { return (w & 7) == 6; }
#else
static inline int word_is_flonum(MRBBC_WORD w) {
  (void)w;
  return 0;
}
#endif
/* a Float is a flonum word or a boxed double (the collector traces the box as a leaf) */
static inline double flt_of(const MV *v) {
  double d;
#if MRBBC_FLONUM
  if (word_is_flonum(v->w)) {
    const uint64_t b = ((v->w >> 4) | (v->w << 60)) + MRBBC_FLONUM_ADD;
    memcpy(&d, &b, sizeof d);
    return d;
  }
#endif
  memcpy(&d, (const void *)(uintptr_t)v->w, sizeof d);
  return d;
}
/* whether a word is a boxed Float, with no test of the other kinds (the short ways of the Float builtins) */
static inline int word_is_flt(MRBBC_WORD w) {
  if (word_is_flonum(w)) return 1;
  return (w & 7) == 0 && w > MRBBC_W_TRUE && ((const GCHdr *)(uintptr_t)w - 1)->kind == GC_FLT;
}
static inline MV flt_box_value(double d) {
  double *b = gc_alloc(GC_FLT, sizeof *b);
  *b = d;
  return ptr_value(MRBBC_FLT, b);
}
static inline MV flt_value(double d) {
#if MRBBC_FLONUM
  const MRBBC_WORD w = flonum_word(d);
  if (__builtin_expect(w != 0, 1)) return word_value(w);
#endif
  return flt_box_value(d);
}
static inline MV sym_value(long index) { return word_value(((MRBBC_WORD)index << MRBBC_SYM_SHIFT) | 2); }
static inline long sym_index(const MV *v) { return (long)(v->w >> MRBBC_SYM_SHIFT); }
#endif

/* whether nil is a value of zero bytes (memory gc_alloc zeroed holds nils): it is in every layout */
#if MRBBC_VALUE == 16
#define MRBBC_NIL_ZERO (MRBBC_NIL == 0)
#else
#define MRBBC_NIL_ZERO (MRBBC_W_NIL == 0)
#endif

static inline int is_num(const MV *v) { return tag_of(v) == MRBBC_INT || tag_of(v) == MRBBC_FLT; }
/* tag_of(v) == MRBBC_STR, without tag_of's tests of the immediate values one by one */
static inline int is_str(const MV *v) {
#if MRBBC_VALUE == 16
  return v->tag == MRBBC_STR;
#else
  MRBBC_WORD w = v->w;
  return (w & 3) == 0 && w > MRBBC_W_TRUE && ((const GCHdr *)(uintptr_t)w - 1)->kind == GC_STR;
#endif
}

/* tag_of(v) == MRBBC_ARY, as is_str */
static inline int is_ary(const MV *v) {
#if MRBBC_VALUE == 16
  return v->tag == MRBBC_ARY;
#else
  MRBBC_WORD w = v->w;
  return (w & 3) == 0 && w > MRBBC_W_TRUE && ((const GCHdr *)(uintptr_t)w - 1)->kind == GC_ARY;
#endif
}
/* tag_of(v) == MRBBC_HASH, as is_str */
static inline int is_hash(const MV *v) {
#if MRBBC_VALUE == 16
  return v->tag == MRBBC_HASH;
#else
  MRBBC_WORD w = v->w;
  return (w & 3) == 0 && w > MRBBC_W_TRUE && ((const GCHdr *)(uintptr_t)w - 1)->kind == GC_HASH;
#endif
}
/* whether a and b are both Integers held in the value itself (no boxed one): int_of reads them without a load */
static inline int both_small_int(const MV *a, const MV *b) {
#if MRBBC_VALUE == 16
  return a->tag == MRBBC_INT && b->tag == MRBBC_INT;
#else
  return (a->w & b->w & 1) != 0;
#endif
}

static inline double num_double(const MV *v) { return tag_of(v) == MRBBC_FLT ? flt_of(v) : tag_of(v) == MRBBC_BIG ? big_double_mv(v) : (double)int_of(v); }

static inline MStr *str_of(const MV *v) { return (MStr *)ptr_of(v); }

RT_SHARED void ary_flt_seen(MAry *a) __attribute__((noinline, cold));
/* The runtime reads every Array through here: one whose items the lowered code may keep unboxed gets them boxed first, and
 * from then on keeps them boxed (ary_flt_seen), so the runtime never sees an unboxed item. */
static inline MAry *ary_of(const MV *v) {
  MAry *a = (MAry *)ptr_of(v);
  if (__builtin_expect(HDR(a)->fitems, 0)) ary_flt_seen(a);
  return a;
}

/* A store into a frame slot (or any value holder) that counts the new value when the runtime counts (MRBBC_RC_COUNTING): the count of a heap value a slot holds is kept (rc_push_item in mrbrt.c does the same). The old value is not
 * released, so a count can run high (a leak the trace reclaims) but never low. */
#if MRBBC_RC_COUNTING
static inline void mv_store_counted(MV *dst, MV v) {
  MRBBC_WORD w = v.w;
  if ((w & 3) == 0 && w > MRBBC_W_TRUE) hdr_rc_inc(HDR((void *)(uintptr_t)w));
  *dst = v;
}
/* An item store of an Array, Hash or object (an edge the verifier checks): the new value counted, the old one released. */
RT_SHARED void rc_release_value(MV v);
static inline void mv_set_counted(MV *slot, MV v) {
  const MV old = *slot;
  mv_store_counted(slot, v);
  rc_release_value(old);
}
#else
#define mv_store_counted(dst, v) (*(dst) = (v))
#define mv_set_counted(slot, v) (*(slot) = (v))
#endif
/* A store into a frame's slot or a C local: counted as mv_store_counted when frames hold counts, a plain store under
 * MRBBC_RC_DEFERRED (the drain pins the frames). */
#if MRBBC_RC_DEFERRED
#define mv_fstore(dst, v) (*(dst) = (v))
#else
#define mv_fstore(dst, v) mv_store_counted(dst, v)
#endif
/* (dst is a register, a frame's slot, a C local or a global root: a frame store, mv_fstore) */
static inline void set_obj(MV *dst, int tag, const void *p) { mv_fstore(dst, ptr_value(tag, p)); }

/* the define_method body of src (its block and the super's start) to dst, an entry made from src (alias, visibility): the
 * body is a counted holder (GC_DEF's proc), so the copy counts it (a count of a replaced body runs high, never low) */
static inline void dm_copy(MDef *dst, const MDef *src) {
  dst->has_proc = src->has_proc;
  mv_store_counted(&dst->proc, src->proc);
  dst->dm_owner = src->dm_owner;
  dst->dm_sym = src->dm_sym;
  dst->dm_kind = src->dm_kind;
}

static inline MClass *cls_of(const MV *v) { return (MClass *)ptr_of(v); }

static inline MObj *obj_of(const MV *v) { return (MObj *)ptr_of(v); }

/* A target without the POSIX clocks (newlib on a microcontroller) has no Process.clock_gettime: NotImplementedError. */
#if defined(CLOCK_REALTIME) && defined(CLOCK_MONOTONIC) && defined(CLOCK_PROCESS_CPUTIME_ID)
#define MRBBC_HAS_CLOCK_GETTIME 1
#else
#define MRBBC_HAS_CLOCK_GETTIME 0
#endif

/* The functions and variables of one part that another uses (see RT_SHARED). */
struct MTime;
int mrbbc_truthy_ptr(const void *v); /* mrbrt.h has it for C++ only */
#if MRBBC_SEPARATE_GEMS
extern RT_SHARED RT_TLS int unwind_break;
extern RT_SHARED RT_TLS MV *unwind_home;
#endif
RT_SHARED void *alloc(size_t n);
RT_SHARED void ary_fill(MV *dst, const MV *recv, const MV *args, long nargs, const MV *blk);
RT_SHARED void ary_reserve(MAry *a, long need);
RT_SHARED int big_cmp_mv(const MV *a, const MV *b);
RT_SHARED double big_double_mv(const MV *v);
RT_SHARED char *big_text_of(const MV *v);
RT_SHARED void buf_char(Buf *b, char c);
RT_SHARED void buf_put(Buf *b, const char *s, size_t n);
RT_SHARED void buf_release(Buf *b);
RT_SHARED void buf_str(Buf *b, const char *s);
RT_SHARED MClass *builtin_cls(int k);
RT_SHARED void bytes_dump(char *dst, size_t cap, const char *s, long len);
RT_SHARED void check_mutable(const MV *v);
RT_SHARED const char *class_name(const MV *v);
RT_SHARED void cmp_fail(const MV *a, const MV *b);
RT_SHARED int compare_result(int op, int c);
RT_SHARED const MV *conv_arg(const MV *v, int tag);
RT_SHARED int conv_obj(MV *out, const MV *v, const char *m, int tag, const char *cls);
/* the character sets of String#count, delete and squeeze (mrbrt.c, str_sets) */
typedef struct StrSets {
  unsigned char table[256]; /* whether each one-byte character is in all of them */
  const MV *sets[8];
  long n;
} StrSets;
RT_SHARED void str_sets(StrSets *x, const MV *sets, long n);
RT_SHARED int str_sets_have(const StrSets *x, const MStr *s, long at, long span);
RT_SHARED void cpx_binop(int op, MV *dst, const MV *a, const MV *b);
RT_SHARED void cpx_class_new(MV *dst, const MV *recv, const MV *args, long nargs, int polar);
RT_SHARED int cpx_eq(const MV *a, const MV *b);
RT_SHARED void cpx_format(Buf *b, const MV *v);
RT_SHARED int cpx_send0(MV *dst, const MV *recv, int m);
RT_SHARED const char *enc_conv_name(unsigned char enc);
RT_SHARED unsigned char encoding_arg(const MV *arg);
RT_SHARED void flo_format(char *out, double f);
RT_SHARED void *gc_alloc(uint8_t kind, size_t size);
RT_SHARED long hash_index(const MHash *h, const MV *key);
RT_SHARED void hash_invert(MV *dst, const MV *recv);
RT_SHARED void hash_transform_keys(MV *dst, const MV *recv, const MV *blk);
RT_SHARED void hash_transform_values(MV *dst, const MV *recv, const MV *blk);
RT_SHARED void int_of_u64(MV *dst, uint64_t w);
RT_SHARED uint64_t big_low_bits(const MV *v);
RT_SHARED long intern_lookup(const char *name);
RT_SHARED void kernel_float(MV *dst, const MV *v, int exc);
RT_SHARED void kernel_integer_str(MV *dst, const MV *str, long base, int exc);
RT_SHARED MObj *obj_new(MClass *c);
RT_SHARED int gc_protect(const MV *v);
RT_SHARED void gc_unprotect(int mark);
RT_SHARED MHash *hash_of(const MV *v);
RT_SHARED void inspect_value(Buf *b, const MV *v);
RT_SHARED int64_t int_arg(const MV *v);
RT_SHARED MClass *kernel_module(void);
RT_SHARED void lazy_add(MV *dst, const MV *lz, int op, const MV *val);
RT_SHARED void lazy_force(MV *dst, const MV *lz, long limit, const MV *each_blk, int one);
RT_SHARED void lazy_of(MV *dst, const MV *recv);
RT_SHARED void lazy_add_named(MV *dst, const MV *lz, int op, const MV *val, const MV *name, const MV *args);
RT_SHARED int enum_each_source(const MV *v);
RT_SHARED void enum_each_of(MV *dst, const MV *recv);
RT_SHARED int lazy_stage(MV *dst, const MV *lz, const MV *stage);
RT_SHARED void lazy_size(MV *dst, const MV *lz);
RT_SHARED int lazy_value(const MV *v);
RT_SHARED MV new_ary_value(long cap);
RT_SHARED MV new_str_enc(unsigned char enc, const char *p, long n);
RT_SHARED MV new_str_value(const char *p, long n);
RT_SHARED MV new_str_static_value(const char *p, long n);
RT_SHARED void no_method(const char *name, const MV *recv) __attribute__((noreturn));
RT_SHARED int prelude_core(MV *dst, const MV *recv, const char *name, const MV *args, long nargs, const MV *blk);
RT_SHARED void num_complex_send0(MV *dst, const MV *recv, int m);
RT_SHARED const char *op_method(int op);
RT_SHARED void random_init(const MV *obj, long argc, long kw);
#ifndef MRBBC_NO_WORLD_IMAGE
#define MRBBC_NO_WORLD_IMAGE MRBBC_SMALL_SYMBOLS
#endif
#if !MRBBC_NO_WORLD_IMAGE
RT_SHARED int random_default_used(void);
#endif
RT_SHARED long str_char_span(const MStr *s, long i);
RT_SHARED int str_by_char(const MStr *s);
#if !defined(MRBBC_USED_MOD) || MRBBC_USED_MOD || MRBBC_SEPARATE_GEMS
RT_SHARED void str_format(MV *dst, const MV *fmt, const MV *arg);
#endif
RT_SHARED void str_store(MV *dst, MV *recv, const Buf *b, unsigned char enc);
RT_SHARED void str_tr(MV *dst, const MV *recv, const MV *from, const MV *to, int squeeze, int bang);
RT_SHARED const char *sym_of(const MV *v);
RT_SHARED int sys_is(const MV *recv, const char *name);
RT_SHARED void time_alloc(MV *dst);
#if MRBBC_LIBUV
RT_SHARED double time_arg_seconds(const MV *v);
RT_SHARED MV time_from_ns(int64_t sec, int32_t nsec);
#endif
RT_SHARED void time_binop(int op, MV *dst, const MV *a, const MV *b);
RT_SHARED int time_class_p(const MV *v);
RT_SHARED int time_eq_values(const MV *a, const MV *b);
#if !defined(MRBBC_USED_TIME) || MRBBC_USED_TIME
RT_SHARED void time_ratio(MV *dst, int64_t sec, int32_t nsec, double fd);
RT_SHARED int time_of_ratio(const MV *v, int64_t scale, int64_t *sec, int32_t *nsec, double *rest);
#endif
RT_SHARED void time_floor_ceil(MV *dst, const MV *recv, int mode);
RT_SHARED uint64_t time_hash_code(const MV *v);
RT_SHARED void time_init(const MV *obj, long argc, long kw);
RT_SHARED void time_inspect_buf(Buf *b, const struct MTime *t);
RT_SHARED int time_key_cmp(const MV *a, const MV *b);
RT_SHARED int time_responds(const char *name);
RT_SHARED int time_send0(MV *dst, const MV *recv, int m);
RT_SHARED int time_send_gem(MV *dst, const MV *argv, long argc, long kw, const char *name);
RT_SHARED MV to_s_string(const MV *v);
RT_SHARED int int_sqrt(MV *dst, const MV *recv, const char *name, const MV *n);
RT_SHARED const char *type_text(const MV *v);
RT_SHARED unsigned long utf8_codepoint(const char *p, long len);
RT_SHARED int64_t utf8_decode(const unsigned char *p, long n, long *pos);
RT_SHARED int utf8_encode(unsigned char *out, int64_t cp);
RT_SHARED long utf8_span(const char *p, long len);
RT_SHARED int value_eq(const MV *a, const MV *b);
/* Ranges of other than Integer bounds (mrbrt.c's "Ranges of other bounds") */
RT_SHARED int range_int_bounds(const MV *rv);
RT_SHARED void range_need_int_bounds(const MV *rv);
RT_SHARED int range_covers(const MV *rv, const MV *v);
RT_SHARED int range_include(const MV *rv, const MV *v);
RT_SHARED void range_other_values(MV *dst, const MV *rv);

#endif /* MRBRT_INTERNAL_H */
