/* Shared C/C++ layouts at the native mrbgem boundary. */
#ifndef NFCX_MRUBY_TYPES_H
#define NFCX_MRUBY_TYPES_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../mrbrt.h"

/* MRBBC_COMPAT_INT32=1: mrb_int is 32 bits, mruby's MRB_INT32 (what a 32-bit target's natives were written for): an Integer
 * past it is a RangeError where a native takes it (mrb_fixnum, mrb_as_int), and the natives' arithmetic is the CPU's word
 * instead of a 64-bit one (a libgcc call for each division on a 32-bit CPU). */
#if defined(MRBBC_COMPAT_INT32) && MRBBC_COMPAT_INT32
typedef int32_t mrb_int;
typedef uint32_t mrb_uint;
#define NFCX_MRB_INT_MAX INT32_MAX
#define NFCX_MRB_INT_MIN INT32_MIN
#else
typedef int64_t mrb_int;
typedef uint64_t mrb_uint;  /* mruby's unsigned mrb_int */
#define NFCX_MRB_INT_MAX INT64_MAX
#define NFCX_MRB_INT_MIN INT64_MIN
#endif
typedef long mrb_sym;
typedef double mrb_float;  /* the type of a Float (mrb_float(v) is its value) */

typedef MV mrb_value;
/* A class, module or object: the value (an MV, nil until it is looked up) and, for a class, its name. The builtin classes
 * (String, Array, ...) have no program value: their RClass has a nil value and only a name. */
struct RClass {
  MV v;
  const char *name;
  int builtin;
  int singleton;  /* the singleton class of a value (mrb_singleton_class_ptr): its methods are singleton methods */
  struct RClass *next;
  /* iclass fields (mruby's ancestry walk): a class is not an iclass, and has no super here */
  int tt;
  struct RClass *c;
  struct RClass *super;
};
typedef struct RClass RClass;
/* an object's common header: its value. RObject is the object mrb_obj_alloc makes. */
/* c is the object's class: a placeholder here (the object's class is its program class; setting it is not supported yet) */
typedef struct RBasic { MV v; RClass *c; int tt; } RBasic;  /* tt: the object's type tag (mrb_type) */
struct mrb_data_type;
typedef struct RData { MV v; void *data; const struct mrb_data_type *type; RBasic *mesg; } RObject;  /* the object header; RData is the same type under its own tag. data mirrors the C pointer of C data (DATA_PTR) at allocation */
typedef RObject RException;
typedef struct mrb_state {
  RClass *object_class, *string_class, *array_class, *hash_class, *integer_class, *symbol_class,
         *nil_class, *true_class, *false_class;
  struct mrb_context *c;  /* the VM's context: this layer has no frames (mruby_native.h) */
  /* the allocator's accounting, which a profiler reads: this layer keeps no heap counts */
  struct {
    int state;
    size_t live;
    int disabled;
    int iterating;
    int step_ratio;
    int interval_ratio;
  } gc;
  RObject *exc;
  RClass *nomem_err, *eStandardError_class;
  /* the symbol table of the fork: this layer keeps its symbols in the runtime, so the table is empty */
  mrb_sym symidx;
  const char *const *symtbl;
  /* mrb_open's (mruby_host.h): Kernel's functions are Object's methods here, and the host's pointer */
  RClass *kernel_module;
  void *ud;
} mrb_state;
enum mrb_vtype {
  MRB_TT_FALSE = 0, MRB_TT_TRUE, MRB_TT_SYMBOL, MRB_TT_INTEGER, MRB_TT_STRING, MRB_TT_ARRAY,
  MRB_TT_HASH, MRB_TT_OBJECT, MRB_TT_CLASS, MRB_TT_MODULE, MRB_TT_PROC, MRB_TT_DATA, MRB_TT_FLOAT
};

typedef mrb_value (*mrb_func_t)(mrb_state *M, mrb_value self);
typedef uint32_t mrb_aspec;
#define MRB_ARGS_REQ(n) ((mrb_aspec)((n) & 0x1f) << 18)
#define MRB_ARGS_OPT(n) ((mrb_aspec)((n) & 0x1f) << 13)
#define MRB_ARGS_ARG(n1, n2) (MRB_ARGS_REQ(n1) | MRB_ARGS_OPT(n2))
#define MRB_ARGS_REST() ((mrb_aspec)(1 << 12))
#define MRB_ARGS_POST(n) ((mrb_aspec)((n) & 0x1f) << 7)
#define MRB_ARGS_BLOCK() ((mrb_aspec)1)
#define MRB_ARGS_NOBLOCK() ((mrb_aspec)(1 << 23))
#define MRB_ARGS_ANY() MRB_ARGS_REST()
#define MRB_ARGS_NONE() ((mrb_aspec)0)
typedef bool mrb_bool;
typedef void (*mrb_dfree_fn)(mrb_state *mrb, void *);
enum mrb_data_ivar_kind {
  MRB_DATA_IVAR_VALUE = 0,
  MRB_DATA_IVAR_INT,
  MRB_DATA_IVAR_SYMBOL,
  MRB_DATA_IVAR_BOOL,
  MRB_DATA_IVAR_INT_OR_NIL
};
struct mrb_data_int_or_nil {
  mrb_bool present;
  mrb_int value;
};
struct mrb_data_ivar {
  mrb_sym sym;         /* the "@name" symbol (MRB_IVSYM) */
  uint16_t offset;
  uint8_t kind;        /* enum mrb_data_ivar_kind */
};
#define MRB_DATA_IVAR_ENTRY(name, offset, kind) { MRB_IVSYM(name), (offset), (uint8_t)(kind) }
typedef struct mrb_data_type {
  const char *struct_name;
  mrb_dfree_fn dfree;
  const struct mrb_data_ivar *ivars;
  size_t ivar_count;
  size_t ivar_data_size;   /* the size of the struct a caller allocates for this type */
  const uint16_t *ivar_hash;      /* not used here: the layer scans ivars */
  size_t ivar_hash_mask;
  const char *const *ivar_names;  /* not used here: each ivar carries its name */
} mrb_data_type;

typedef struct mrb_mt_entry {
  mrb_func_t fn;
  mrb_sym key;       /* the method's name, as a symbol (MRB_SYM) */
  uint32_t flags;    /* the aspec, with MRB_MT_PRIVATE (visibility is not kept yet: a private row is public here) */
} mrb_mt_entry;

#endif
