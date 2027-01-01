/* CRuby's C API over the mrbbc runtime (ruby/ruby.h declares it; README.md describes the layer and its limits).
 *
 * A VALUE is the runtime's value word (MV.w, MRBBC_VALUE 8). The layer needs the collector to scan the C stack
 * (MRBBC_GC_CONSERVATIVE=1): an extension keeps VALUEs in C locals, as it does under CRuby, whose collector scans the
 * machine stack too.
 *
 * Methods. rb_define_method registers the C function in this file's table; its id is CX_ID_BASE plus its index, and the
 * runtime calls it through the native hook (cx_hook), which this layer installs in front of the hook that was there.
 *
 * Unwinding. The runtime raises with longjmp (to the nearest mrbbc_protect), which skips C frames as CRuby's raise does.
 * A break, next or return out of a block is not a jump in the runtime: it is a pending unwind the lowered code checks after
 * each call. Every call this layer makes into Ruby (a method, a block) checks it after, and jumps out to the innermost
 * boundary of this layer (cx_unwind): the hook, which returns to the runtime with the unwind still pending, or the body of
 * an rb_protect, rb_ensure or rb_rescue, which ends the body there (an ensure function then runs, as under CRuby). */
#include <limits.h>
#include <errno.h>
#include <poll.h>
#include <setjmp.h>
#include <stdio.h>
#include <errno.h>
#include <ctype.h>
#include <fcntl.h>
#include <math.h>
#include <sys/time.h>
#include <time.h>
#include "../mrbrt.h"
#include "ruby/ruby.h"
#include "ruby/encoding.h"
#include "ruby/util.h"
#include "ruby/re.h"
#include "ruby/io.h"

#if !MRBBC_GC_CONSERVATIVE
#error "the CRuby layer needs the conservative collector (-DMRBBC_GC_CONSERVATIVE=1): extensions keep VALUEs in C locals"
#endif

static inline MV mv(VALUE v) { MV m; m.w = (MRBBC_WORD)v; return m; }
static inline VALUE val(MV m) { return (VALUE)m.w; }
static inline int tag(VALUE v) { MV m = mv(v); return mrbbc_tag(&m); }

/* ---- the layer's frames: the native calls in progress, and the jump targets of an unwind ---- */
typedef struct cx_frame {
  VALUE self;
  VALUE blk;
  ID mid;
  int method;  /* index into cx_methods */
  void *sp;    /* the address of the hook's frame: a frame deeper than a new one is dead (left by a raise) */
} cx_frame;
static cx_frame *cx_frames;
static int cx_frame_n, cx_frame_cap;
/* the jump targets of an unwind: the hook's, and an rb_protect, rb_ensure or rb_rescue body's */
typedef struct cx_jump { jmp_buf *jb; void *sp; } cx_jump;
static cx_jump cx_jumps[256];
static int cx_jump_n;

/* A raise that a Ruby rescue catches leaves this layer's frames and jump targets that were deeper than the rescue: their C
 * frames are gone. The stack grows down, so an entry recorded at an address below the caller's own frame is dead. Each
 * use of the stacks drops those first (sp: an address in the using function's frame). */
static void cx_prune(void *sp) {
  while (cx_frame_n > 0 && (char *)cx_frames[cx_frame_n - 1].sp < (char *)sp) cx_frame_n--;
  while (cx_jump_n > 0 && (char *)cx_jumps[cx_jump_n - 1].sp < (char *)sp) cx_jump_n--;
}
static void cx_jump_push(jmp_buf *jb, void *sp) {
  if (cx_jump_n >= (int)(sizeof cx_jumps / sizeof cx_jumps[0])) mrbbc_raise("SystemStackError", "C calls nested too deeply");
  cx_jumps[cx_jump_n].jb = jb;
  cx_jumps[cx_jump_n].sp = sp;
  cx_jump_n++;
}

static void cx_unwind(void) __attribute__((noreturn));
static void cx_unwind(void) {
  char here;
  cx_prune(&here);
  if (cx_jump_n == 0) mrbbc_raise("RuntimeError", "a break out of a block left a C function outside a native call");
  longjmp(*cx_jumps[cx_jump_n - 1].jb, 1);
}
/* after a call into Ruby: a pending break, next or return leaves the C code, as CRuby's jump does */
static inline void cx_check_unwind(void) {
  if (mrbbc_unwinding()) cx_unwind();
}

static cx_frame *cx_top(void) {
  char here;
  cx_prune(&here);
  if (cx_frame_n == 0) return NULL;
  return &cx_frames[cx_frame_n - 1];
}

/* ---- the registry of methods ---- */
/* CX_FORWARD: an alias of a builtin method, a method that sends the original's name (its ivar field) with the call's
 * arguments and block */
enum { CX_FN, CX_ATTR_READER, CX_ATTR_WRITER, CX_FORWARD };
typedef struct cx_method {
  VALUE (*fn)(void);
  int arity;
  int kind;
  ID mid;
  char *ivar;  /* an attribute's "@name" */
  VALUE target;  /* the class or module that has it, or the object of a singleton method (rb_call_super) */
  int singleton;
} cx_method;
static cx_method *cx_methods;
static int cx_method_n, cx_method_cap;
#define CX_ID_BASE (MRBBC_NATIVE_ID_BASE + (1 << 20))
static MrbbcNativeHook cx_next_hook;

static int cx_method_add(VALUE (*fn)(void), int arity, int kind, ID mid, const char *ivar) {
  if (cx_method_n == cx_method_cap) {
    int cap = cx_method_cap ? cx_method_cap * 2 : 64;
    cx_method *p = realloc(cx_methods, sizeof *p * (size_t)cap);
    if (p == NULL) rb_memerror();
    cx_methods = p;
    cx_method_cap = cap;
  }
  cx_methods[cx_method_n].fn = fn;
  cx_methods[cx_method_n].arity = arity;
  cx_methods[cx_method_n].kind = kind;
  cx_methods[cx_method_n].mid = mid;
  cx_methods[cx_method_n].ivar = ivar ? ruby_strdup(ivar) : NULL;
  return CX_ID_BASE + cx_method_n++;
}

/* ---- data objects: the C data of an object is a foreign box in a hidden instance variable ---- */
typedef struct cx_data {
  void *ptr;
  const rb_data_type_t *type;  /* NULL for untyped data (Data_Wrap_Struct) */
  RUBY_DATA_FUNC dmark, dfree;
} cx_data;
static const char cx_data_domain = 0;
static const char cx_data_ivar[] = "__cx_data";

static void cx_data_release(void *p) {
  cx_data *d = p;
  RUBY_DATA_FUNC f = d->type ? d->type->function.dfree : d->dfree;
  if (d->ptr != NULL) {
    if (f == RUBY_DEFAULT_FREE) xfree(d->ptr);
    else if (f != NULL) f(d->ptr);
  }
  free(d);
}
static void cx_data_mark(void *p) {
  cx_data *d = p;
  RUBY_DATA_FUNC f = d->type ? d->type->function.dmark : d->dmark;
  if (d->ptr != NULL && f != NULL && f != RUBY_DEFAULT_FREE) f(d->ptr);
}
static cx_data *cx_data_of(VALUE obj) {
  MV o = mv(obj), box;
  if (tag(obj) != MRBBC_OBJ) return NULL;
  mrbbc_getiv(&box, &o, cx_data_ivar);
  if (mrbbc_tag(&box) != MRBBC_FOREIGN) return NULL;
  return mrbbc_foreign_data(&box, &cx_data_domain);
}
static void cx_data_attach(VALUE obj, void *ptr, const rb_data_type_t *type, RUBY_DATA_FUNC dmark, RUBY_DATA_FUNC dfree) {
  MV o = mv(obj), box;
  cx_data *d = malloc(sizeof *d);
  if (d == NULL) rb_memerror();
  /* the data is the box's only once the box is in place: making the box and the ivar may collect, and a mark then would
   * read a struct the extension has not filled yet (TypedData_Make_Struct fills it after the wrap; CRuby allocates nothing
   * in between) */
  d->ptr = NULL;
  d->type = type;
  d->dmark = dmark;
  d->dfree = dfree;
  mrbbc_foreign_new_marked(&box, &cx_data_domain, d, cx_data_release, cx_data_mark);
  mrbbc_setiv(&o, cx_data_ivar, &box);
  d->ptr = ptr;
}

/* the allocator functions (rb_define_alloc_func), by class */
typedef struct cx_alloc { VALUE klass; rb_alloc_func_t fn; } cx_alloc;
static cx_alloc *cx_allocs;
static int cx_alloc_n, cx_alloc_cap;

rb_alloc_func_t rb_get_alloc_func(VALUE klass) {
  VALUE k = klass;
  while (tag(k) == MRBBC_CLS) {
    for (int i = cx_alloc_n - 1; i >= 0; i--)
      if (cx_allocs[i].klass == k) return cx_allocs[i].fn;
    MV c = mv(k), s;
    mrbbc_superclass(&s, &c);
    k = val(s);
  }
  return NULL;
}
void rb_define_alloc_func(VALUE klass, rb_alloc_func_t func) {
  if (cx_alloc_n == cx_alloc_cap) {
    int cap = cx_alloc_cap ? cx_alloc_cap * 2 : 16;
    cx_alloc *p = realloc(cx_allocs, sizeof *p * (size_t)cap);
    if (p == NULL) rb_memerror();
    cx_allocs = p;
    cx_alloc_cap = cap;
  }
  cx_allocs[cx_alloc_n].klass = klass;
  cx_allocs[cx_alloc_n].fn = func;
  cx_alloc_n++;
}
void rb_undef_alloc_func(VALUE klass) { rb_define_alloc_func(klass, NULL); }

/* dup and clone (mrbrt.c's, mrbbc_set_dup_alloc_hook): an object whose class has an allocator gets the allocator's new
 * object, so the copy has its own C data (rb_obj_dup's alloc; the ivars and initialize_copy follow in the runtime) */
static int cx_dup_alloc(MV *made, const MV *recv) {
  VALUE obj = val(*recv), klass;
  rb_alloc_func_t fn;
  if (tag(obj) != MRBBC_OBJ) return 0;
  klass = rb_obj_class(obj);
  fn = rb_get_alloc_func(klass);
  if (fn == NULL) return 0;
  *made = mv(fn(klass));
  return 1;
}

/* An object the runtime made (Klass.new) of a class with an allocator: the allocator's object gives it its C data. The
 * runtime's new makes a plain instance and runs initialize, so the data is made at the first native call that needs it. */
static cx_data *cx_data_ensure(VALUE obj) {
  cx_data *d = cx_data_of(obj);
  if (d != NULL || cx_alloc_n == 0 || tag(obj) != MRBBC_OBJ) return d;
  rb_alloc_func_t fn = rb_get_alloc_func(rb_obj_class(obj));
  if (fn == NULL) return NULL;
  VALUE made = fn(rb_obj_class(obj));
  MV m = mv(made), box, o = mv(obj), nil;
  mrbbc_getiv(&box, &m, cx_data_ivar);
  if (mrbbc_tag(&box) != MRBBC_FOREIGN) return NULL;
  mrbbc_setiv_hidden(&o, cx_data_ivar, &box); /* (pg freezes its default type map before it first reads the data) */
  mrbbc_set_nil(&nil);
  mrbbc_setiv(&m, cx_data_ivar, &nil);
  return cx_data_of(obj);
}

/* A dup of an object with C data: the runtime's dup copies the instance variables, so the copy shares the source's data
 * box. CRuby's dup allocates the copy (the allocator makes its own data) and then calls initialize_copy. When a native
 * initialize_copy finds its receiver sharing the source's data, the receiver gets a fresh box from the allocator first. */
static void cx_dup_renew(VALUE self, VALUE src) {
  cx_data *d = cx_data_of(self);
  if (d == NULL || d != cx_data_of(src)) return;
  rb_alloc_func_t fn = rb_get_alloc_func(rb_obj_class(self));
  if (fn == NULL) return;
  VALUE made = fn(rb_obj_class(self));
  MV m = mv(made), box, o = mv(self), nil;
  mrbbc_getiv(&box, &m, cx_data_ivar);
  if (mrbbc_tag(&box) != MRBBC_FOREIGN) return;
  mrbbc_setiv(&o, cx_data_ivar, &box);
  mrbbc_set_nil(&nil);
  mrbbc_setiv(&m, cx_data_ivar, &nil);
}

/* ---- the native hook ---- */
static VALUE cx_call_fn(cx_method *m, VALUE self, long argc, VALUE *argv) {
  typedef VALUE (*f0)(VALUE);
  typedef VALUE (*f1)(VALUE, VALUE);
  typedef VALUE (*f2)(VALUE, VALUE, VALUE);
  typedef VALUE (*f3)(VALUE, VALUE, VALUE, VALUE);
  typedef VALUE (*f4)(VALUE, VALUE, VALUE, VALUE, VALUE);
  typedef VALUE (*f5)(VALUE, VALUE, VALUE, VALUE, VALUE, VALUE);
  typedef VALUE (*f6)(VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE);
  typedef VALUE (*f7)(VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE);
  typedef VALUE (*f8)(VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE, VALUE);
  typedef VALUE (*fv)(int, VALUE *, VALUE);
  typedef VALUE (*fa)(VALUE, VALUE);
  void *p = (void *)m->fn;
  switch (m->arity) {
    case -1: return ((fv)p)((int)argc, argv, self);
    case -2: return ((fa)p)(self, rb_ary_new_from_values(argc, argv));
    case 0: return ((f0)p)(self);
    case 1: return ((f1)p)(self, argv[0]);
    case 2: return ((f2)p)(self, argv[0], argv[1]);
    case 3: return ((f3)p)(self, argv[0], argv[1], argv[2]);
    case 4: return ((f4)p)(self, argv[0], argv[1], argv[2], argv[3]);
    case 5: return ((f5)p)(self, argv[0], argv[1], argv[2], argv[3], argv[4]);
    case 6: return ((f6)p)(self, argv[0], argv[1], argv[2], argv[3], argv[4], argv[5]);
    case 7: return ((f7)p)(self, argv[0], argv[1], argv[2], argv[3], argv[4], argv[5], argv[6]);
    case 8: return ((f8)p)(self, argv[0], argv[1], argv[2], argv[3], argv[4], argv[5], argv[6], argv[7]);
    default: break;
  }
  rb_raise(rb_eNotImpError, "a C method of arity %d is not supported", m->arity);
}


static int cx_hook(int id, MV *ret, MV *argv, MV *blk, long argc) {
  int k = id - CX_ID_BASE;
  if (k < 0 || k >= cx_method_n) return cx_next_hook ? cx_next_hook(id, ret, argv, blk, argc) : 0;
  cx_method *m = &cx_methods[k];
  volatile VALUE self = val(argv[0]);
  VALUE *args = alloca(sizeof(VALUE) * (size_t)(argc + 1));
  for (long i = 0; i < argc; i++) args[i] = val(argv[i + 1]);
  if (argc == 1 && m->mid == rb_intern("initialize_copy")) cx_dup_renew(self, args[0]);
  char here;
  cx_prune(&here + 1);  /* a dead entry at this very address (an earlier call's) goes too */
  if (cx_frame_n == cx_frame_cap) {
    int cap = cx_frame_cap ? cx_frame_cap * 2 : 32;
    cx_frame *p = realloc(cx_frames, sizeof *p * (size_t)cap);
    if (p == NULL) rb_memerror();
    cx_frames = p;
    cx_frame_cap = cap;
  }
  int depth = cx_frame_n, jdepth = cx_jump_n;
  cx_frames[cx_frame_n].self = self;
  cx_frames[cx_frame_n].blk = val(*blk);
  cx_frames[cx_frame_n].mid = m->mid;
  cx_frames[cx_frame_n].method = k;
  cx_frames[cx_frame_n].sp = &here;
  cx_frame_n++;
  jmp_buf jb;
  volatile VALUE r = Qnil;
  cx_jump_push(&jb, &here);
  if (setjmp(jb) == 0) {
    if (m->kind == CX_ATTR_READER) {
      r = rb_iv_get(self, m->ivar);
    } else if (m->kind == CX_ATTR_WRITER) {
      rb_check_frozen(self);
      r = rb_iv_set(self, m->ivar, args[0]);
    } else if (m->kind == CX_FORWARD) {
      r = rb_funcall_with_block(self, rb_intern(m->ivar), (int)argc, args, val(*blk));
    } else {
      if (cx_alloc_n > 0) cx_data_ensure(self);
      r = cx_call_fn(m, self, argc, args);
    }
  }
  cx_jump_n = jdepth;
  cx_frame_n = depth;
  *ret = mv(r);
  return 1;
}

/* ---- the classes CRuby names as globals ---- */
VALUE rb_cObject, rb_cBasicObject, rb_cModule, rb_cClass, rb_cString, rb_cArray, rb_cHash, rb_cInteger, rb_cFloat,
    rb_cNumeric, rb_cSymbol, rb_cNilClass, rb_cTrueClass, rb_cFalseClass, rb_cProc, rb_cRange, rb_cRegexp, rb_cMatch,
    rb_cTime, rb_cIO, rb_cFile, rb_cStruct, rb_cComplex, rb_cRational, rb_cEncoding, rb_cMethod, rb_cRandom, rb_cThread,
    rb_cData;
VALUE rb_mKernel, rb_mComparable, rb_mEnumerable, rb_mMath, rb_mProcess, rb_mErrno, rb_mGC;
VALUE rb_mWaitReadable, rb_mWaitWritable, rb_eIOTimeoutError;
VALUE rb_eException, rb_eStandardError, rb_eRuntimeError, rb_eArgError, rb_eTypeError, rb_eNameError, rb_eNoMethodError,
    rb_eIndexError, rb_eKeyError, rb_eRangeError, rb_eIOError, rb_eEOFError, rb_eNotImpError, rb_eNoMemError,
    rb_eFrozenError, rb_eZeroDivError, rb_eFloatDomainError, rb_eEncodingError, rb_eEncCompatError, rb_eStopIteration,
    rb_eScriptError, rb_eSyntaxError, rb_eLoadError, rb_eSystemCallError, rb_eLocalJumpError, rb_eSecurityError,
    rb_eInterrupt, rb_eSignal, rb_eFatal, rb_eSystemExit, rb_eRegexpError, rb_eThreadError, rb_eMathDomainError, rb_eSysStackError;
VALUE rb_stdout, rb_stderr, rb_stdin, rb_fs, rb_output_fs, rb_rs, rb_default_rs, rb_output_rs;

static VALUE cx_const_or_nil(const char *name) {
  MV v;
  if (strcmp(name, "Object") == 0) {
    mrbbc_object_class(&v);
    return val(v);
  }
  /* Thread is the runtime's system class: a lookup reaches it though the program never defines the constant (rb_thread_current
   * sends it `current`) */
  if (!mrbbc_const_defined(name) && strcmp(name, "Thread") != 0) return Qnil;
  mrbbc_getconst(&v, name);
  return val(v);
}

/* a class the runtime does not have as a value: a name error that says which, when it is used */
static VALUE cx_class_required(VALUE c, const char *name) {
  if (NIL_P(c)) rb_raise(rb_eNotImpError, "the class %s is not available in the mrbbc runtime", name);
  return c;
}

/* the registered addresses (rb_gc_register_address) and objects: marked by a root of their own */
static VALUE **cx_addrs;
static long cx_addr_n, cx_addr_cap;
static void cx_roots_mark(void *p) {
  (void)p;
  for (long i = 0; i < cx_addr_n; i++)
    if (cx_addrs[i] != NULL) rb_gc_mark(*cx_addrs[i]);
}
static VALUE cx_errinfo = Qnil;  /* $! as rb_protect and rb_rescue leave it (rb_errinfo) */
static MrbbcCallError cx_jump_error;  /* the error rb_protect caught, for rb_jump_tag */
static VALUE cx_jump_exc = Qnil;
/* a pending break, next or return that ended a protected body: mrbbc_protect gives back the unwind that was pending before
 * it, and C code calls Ruby (rb_ensure's function) before it passes the exit on, so it is held aside until then */
typedef struct cx_exit { long kind; VALUE value; MV *home; } cx_exit;
static cx_exit cx_jump_exit = {0, Qnil, NULL}; /* rb_protect's, for rb_jump_tag */
static void cx_resume_exit(const cx_exit *e) __attribute__((noreturn));
static void cx_resume_exit(const cx_exit *e) {
  MV value = mv(e->value), *home = e->home;
  mrbbc_unwind_release(e->kind, &value, &home);
  cx_unwind();
}
static int cx_ready;

void rb_cx_init(void) {
  if (cx_ready) return;
  cx_ready = 1;
  MV roots;
  mrbbc_foreign_new_marked(&roots, &cx_data_domain, NULL, NULL, cx_roots_mark);
  mrbbc_gc_register(&roots);
  rb_gc_register_address(&cx_errinfo);
  rb_gc_register_address(&cx_jump_exc);
  rb_gc_register_address(&cx_jump_exit.value);
#define CXC(var, name) var = cx_const_or_nil(name)
  CXC(rb_cObject, "Object"); CXC(rb_cBasicObject, "BasicObject"); CXC(rb_cModule, "Module"); CXC(rb_cClass, "Class");
  CXC(rb_cString, "String"); CXC(rb_cArray, "Array"); CXC(rb_cHash, "Hash"); CXC(rb_cInteger, "Integer");
  CXC(rb_cFloat, "Float"); CXC(rb_cNumeric, "Numeric"); CXC(rb_cSymbol, "Symbol"); CXC(rb_cNilClass, "NilClass");
  CXC(rb_cTrueClass, "TrueClass"); CXC(rb_cFalseClass, "FalseClass"); CXC(rb_cProc, "Proc"); CXC(rb_cRange, "Range");
  CXC(rb_cRegexp, "Regexp"); CXC(rb_cMatch, "MatchData"); CXC(rb_cTime, "Time");
  /* IO and File are the runtime's host I/O (MRBBC_LIBUV=1); looking them up without it raises, so they stay nil */
  rb_cIO = rb_cFile = Qnil;
  CXC(rb_cStruct, "Struct"); CXC(rb_cComplex, "Complex"); CXC(rb_cRational, "Rational"); CXC(rb_cEncoding, "Encoding");
  CXC(rb_cMethod, "Method"); CXC(rb_cRandom, "Random"); CXC(rb_cThread, "Thread"); CXC(rb_cData, "Data");
  CXC(rb_mKernel, "Kernel"); CXC(rb_mComparable, "Comparable"); CXC(rb_mEnumerable, "Enumerable"); CXC(rb_mMath, "Math");
  CXC(rb_mProcess, "Process"); CXC(rb_mErrno, "Errno"); CXC(rb_mGC, "GC");
  CXC(rb_eException, "Exception"); CXC(rb_eStandardError, "StandardError"); CXC(rb_eRuntimeError, "RuntimeError");
  CXC(rb_eArgError, "ArgumentError"); CXC(rb_eTypeError, "TypeError"); CXC(rb_eNameError, "NameError");
  CXC(rb_eNoMethodError, "NoMethodError"); CXC(rb_eIndexError, "IndexError"); CXC(rb_eKeyError, "KeyError");
  CXC(rb_eRangeError, "RangeError"); CXC(rb_eIOError, "IOError"); CXC(rb_eEOFError, "EOFError");
  CXC(rb_eNotImpError, "NotImplementedError"); CXC(rb_eNoMemError, "NoMemoryError"); CXC(rb_eFrozenError, "FrozenError");
  CXC(rb_eZeroDivError, "ZeroDivisionError"); CXC(rb_eFloatDomainError, "FloatDomainError");
  CXC(rb_eEncodingError, "EncodingError"); CXC(rb_eEncCompatError, "Encoding::CompatibilityError");
  CXC(rb_eStopIteration, "StopIteration"); CXC(rb_eScriptError, "ScriptError"); CXC(rb_eSyntaxError, "SyntaxError");
  CXC(rb_eLoadError, "LoadError"); CXC(rb_eSystemCallError, "SystemCallError"); CXC(rb_eLocalJumpError, "LocalJumpError");
  CXC(rb_eSecurityError, "SecurityError"); CXC(rb_eInterrupt, "Interrupt"); CXC(rb_eSignal, "SignalException");
  CXC(rb_eFatal, "fatal"); CXC(rb_eSystemExit, "SystemExit"); CXC(rb_eRegexpError, "RegexpError");
  CXC(rb_eThreadError, "ThreadError"); CXC(rb_eMathDomainError, "Math::DomainError");
  CXC(rb_eSysStackError, "SystemStackError");
#undef CXC
  if (NIL_P(rb_eNotImpError)) rb_eNotImpError = rb_eRuntimeError;
  /* (the prelude's, when the program has it) */
  rb_mWaitReadable = cx_const_or_nil("IO::WaitReadable");
  rb_mWaitWritable = cx_const_or_nil("IO::WaitWritable");
  rb_eIOTimeoutError = cx_const_or_nil("IO::TimeoutError");
  if (NIL_P(rb_eIOTimeoutError)) rb_eIOTimeoutError = rb_eIOError;
  /* the standard streams are values of the runtime's host I/O only under MRBBC_LIBUV=1; without it they stay nil */
  rb_stdout = rb_stderr = rb_stdin = Qnil;
  rb_fs = rb_output_fs = rb_output_rs = Qnil;
  rb_rs = rb_default_rs = rb_utf8_str_new_cstr("\n");
  rb_gc_register_address(&rb_rs);
  rb_gc_register_address(&rb_default_rs);
  cx_next_hook = mrbbc_native_hook_get();
  mrbbc_set_native_hook(cx_hook);
  mrbbc_set_dup_alloc_hook(cx_dup_alloc);
}

/* ---- types ---- */
static VALUE cx_attached(VALUE k);
int rb_type(VALUE v) {
  if (FIXNUM_P(v)) return T_FIXNUM;
  if (v == Qnil) return T_NIL;
  if (v == Qfalse) return T_FALSE;
  if (v == Qtrue) return T_TRUE;
  if (v == Qundef) return T_UNDEF;
  switch (tag(v)) {
    case MRBBC_SYM: return T_SYMBOL;
    case MRBBC_STR: return T_STRING;
    case MRBBC_ARY: return T_ARRAY;
    case MRBBC_HASH: return T_HASH;
    case MRBBC_INT: case MRBBC_BIG: return T_BIGNUM;
    case MRBBC_FLT: return T_FLOAT;
    case MRBBC_REGEXP: return T_REGEXP;
    case MRBBC_MATCH: return T_MATCH;
    case MRBBC_RANGE: return T_STRUCT;
    case MRBBC_CPX: return T_COMPLEX;
    case MRBBC_TIME: case MRBBC_BLK: case MRBBC_FOREIGN: return T_DATA;
    case MRBBC_CLS: { MV c = mv(v); return mrbbc_is_module(&c) ? T_MODULE : T_CLASS; }
    case MRBBC_OBJ: if (cx_attached(v) != Qundef) return T_CLASS;
      if (rb_obj_is_kind_of(v, rb_cStruct) == Qtrue) return T_STRUCT;
      return cx_data_of(v) != NULL || (cx_alloc_n > 0 && rb_get_alloc_func(rb_obj_class(v)) != NULL) ? T_DATA : T_OBJECT;
    default: return T_NONE;
  }
}
static const char *cx_type_name(int t) {
  switch (t) {
    case T_NIL: return "nil";
    case T_TRUE: return "true";
    case T_FALSE: return "false";
    case T_FIXNUM: case T_BIGNUM: return "Integer";
    case T_SYMBOL: return "Symbol";
    case T_STRING: return "String";
    case T_ARRAY: return "Array";
    case T_HASH: return "Hash";
    case T_FLOAT: return "Float";
    case T_REGEXP: return "Regexp";
    case T_STRUCT: return "Struct";
    case T_CLASS: return "Class";
    case T_MODULE: return "Module";
    case T_DATA: return "Data";
    case T_OBJECT: return "Object";
    default: return "Object";
  }
}
/* the name CRuby's messages give a value: nil, true and false by name, others by their class */
static const char *cx_value_desc(VALUE v) {
  if (v == Qnil) return "nil";
  if (v == Qtrue) return "true";
  if (v == Qfalse) return "false";
  return rb_obj_classname(v);
}
void rb_check_type(VALUE v, int t) {
  int have = rb_type(v);
  if (have == t || (t == T_DATA && have == T_DATA)) return;
  rb_raise(rb_eTypeError, "wrong argument type %s (expected %s)", cx_value_desc(v), cx_type_name(t));
}

/* ---- memory ---- */
void ruby_malloc_size_overflow(size_t count, size_t elsize) {
  rb_raise(rb_eArgError, "malloc: possible integer overflow (%zu*%zu)", count, elsize);
}
void *ruby_xmalloc(size_t n) {
  void *p = malloc(n ? n : 1);
  if (p == NULL) rb_memerror();
  return p;
}
void *ruby_xmalloc2(size_t n, size_t size) {
  if (size != 0 && n > SIZE_MAX / size) ruby_malloc_size_overflow(n, size);
  return ruby_xmalloc(n * size);
}
void *ruby_xcalloc(size_t n, size_t size) {
  void *p = calloc(n ? n : 1, size ? size : 1);
  if (p == NULL) rb_memerror();
  return p;
}
void *ruby_xrealloc(void *p, size_t n) {
  void *q = realloc(p, n ? n : 1);
  if (q == NULL) rb_memerror();
  return q;
}
void *ruby_xrealloc2(void *p, size_t n, size_t size) {
  if (size != 0 && n > SIZE_MAX / size) ruby_malloc_size_overflow(n, size);
  return ruby_xrealloc(p, n * size);
}
void ruby_xfree(void *p) { free(p); }
char *ruby_strdup(const char *s) {
  size_t n = strlen(s) + 1;
  char *p = ruby_xmalloc(n);
  memcpy(p, s, n);
  return p;
}
void rb_memerror(void) { mrbbc_raise("NoMemoryError", "failed to allocate memory"); }
/* ALLOCV: the buffer is a String's bytes, so it lives while the VALUE holding it does (and the collector frees it) */
void *rb_alloc_tmp_buffer(volatile VALUE *store, long len) {
  if (len < 0) rb_raise(rb_eArgError, "negative buffer size (or size too big)");
  VALUE s = rb_utf8_str_new(NULL, len);
  *store = s;
  return RSTRING_PTR(s);
}
void *rb_alloc_tmp_buffer_with_count(volatile VALUE *store, size_t len, size_t count) {
  (void)count;
  return rb_alloc_tmp_buffer(store, (long)len);
}
void rb_free_tmp_buffer(volatile VALUE *store) { *store = 0; }

/* ---- the collector ---- */
void rb_gc_register_address(VALUE *addr) {
  if (cx_addr_n == cx_addr_cap) {
    long cap = cx_addr_cap ? cx_addr_cap * 2 : 32;
    VALUE **p = realloc(cx_addrs, sizeof *p * (size_t)cap);
    if (p == NULL) rb_memerror();
    cx_addrs = p;
    cx_addr_cap = cap;
  }
  cx_addrs[cx_addr_n++] = addr;
}
void rb_gc_unregister_address(VALUE *addr) {
  for (long i = 0; i < cx_addr_n; i++)
    if (cx_addrs[i] == addr) cx_addrs[i] = NULL;
}
void rb_global_variable(VALUE *addr) { rb_gc_register_address(addr); }
void rb_gc_register_mark_object(VALUE v) {
  MV m = mv(v);
  if (!SPECIAL_CONST_P(v)) mrbbc_gc_register(&m);
}
void rb_gc_mark(VALUE v) {
  if (SPECIAL_CONST_P(v) || v == Qundef) return;
  MV m = mv(v);
  mrbbc_gc_mark(&m);
}
void rb_gc_mark_movable(VALUE v) { rb_gc_mark(v); }
/* a word that may be a VALUE: the conservative collector's own scan decides, so only a value this layer can tell is one
 * (an immediate or the address of a live object) would be marked; the words are on a stack or in C data it scans anyway */
void rb_gc_mark_maybe(VALUE v) {
  if (!SPECIAL_CONST_P(v)) mrbbc_gc_mark_maybe((uintptr_t)v);
}
void rb_gc_mark_locations(const VALUE *start, const VALUE *end) {
  for (const VALUE *p = start; p < end; p++) rb_gc_mark_maybe(*p);
}
VALUE rb_gc_location(VALUE v) { return v; }
/* a deprecated constant warns only under -W:deprecated in CRuby, which the layer does not model: the constant stays */
void rb_deprecate_constant(VALUE mod, const char *name) { (void)mod; (void)name; }
void rb_gc(void) { mrbbc_gc_collect(); }
VALUE rb_gc_start(void) { mrbbc_gc_collect(); return Qnil; }
VALUE rb_gc_enable(void) { return Qfalse; }
VALUE rb_gc_disable(void) { return Qfalse; }
void rb_gc_writebarrier(VALUE a, VALUE b) { (void)a; (void)b; }
void rb_gc_writebarrier_unprotect(VALUE v) { (void)v; }

/* ---- symbols and IDs ----
 * As in CRuby, a one-character punctuation name's ID is its char code ('-' is 45, so C code passes '-' as an ID), and
 * every other name's ID is its runtime symbol's index plus CX_SYM_BASE + 1, so no such ID is below 129 and the two never
 * collide. Names that are letters, digits or '_' are not punctuation; '_' is an identifier character. */
#define CX_SYM_BASE 128
static int cx_is_punct(int c) { return c > ' ' && c < 127 && !isalnum(c) && c != '_'; }
/* the char code of a one-character punctuation name, else 0 */
static int cx_punct_code(const char *name) {
  return name[0] != '\0' && name[1] == '\0' && cx_is_punct((unsigned char)name[0]) ? (unsigned char)name[0] : 0;
}
static int cx_punct_id_p(ID id) { return id < CX_SYM_BASE && cx_is_punct((int)id); }
/* a punctuation name's string, which the runtime keeps by pointer: a static buffer per character */
static const char *cx_punct_name(int c) {
  static char names[128][2];
  names[c][0] = (char)c;
  names[c][1] = '\0';
  return names[c];
}
static ID cx_index_id(long index) { return (ID)index + CX_SYM_BASE + 1; }
/* The runtime keeps a symbol's or a method's name by its pointer (the lowered code's names are static data), so a name from
 * C code, which may be in a buffer of its caller, is copied once into storage of this layer's (cx_persist) first. */
static char **cx_names;
static size_t cx_names_cap, cx_names_n;
static size_t cx_name_hash(const char *s) {
  size_t h = 1469598103934665603u;
  for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211u;
  return h;
}
static const char *cx_persist(const char *name) {
  if (cx_names_n * 2 >= cx_names_cap) {
    size_t cap = cx_names_cap ? cx_names_cap * 2 : 256;
    char **t = calloc(cap, sizeof *t);
    if (t == NULL) rb_memerror();
    for (size_t i = 0; i < cx_names_cap; i++) {
      if (cx_names[i] == NULL) continue;
      size_t j = cx_name_hash(cx_names[i]) & (cap - 1);
      while (t[j] != NULL) j = (j + 1) & (cap - 1);
      t[j] = cx_names[i];
    }
    free(cx_names);
    cx_names = t;
    cx_names_cap = cap;
  }
  size_t j = cx_name_hash(name) & (cx_names_cap - 1);
  while (cx_names[j] != NULL) {
    if (strcmp(cx_names[j], name) == 0) return cx_names[j];
    j = (j + 1) & (cx_names_cap - 1);
  }
  cx_names[j] = ruby_strdup(name);
  cx_names_n++;
  return cx_names[j];
}
ID rb_intern(const char *name) {
  int c = cx_punct_code(name);
  if (c) return (ID)c;
  MV s;
  mrbbc_sym(&s, cx_persist(name));
  return cx_index_id(mrbbc_sym_index(&s));
}
ID rb_intern2(const char *name, long len) {
  char small[128];
  char *buf = len < (long)sizeof small ? small : ruby_xmalloc((size_t)len + 1);
  memcpy(buf, name, (size_t)len);
  buf[len] = '\0';
  ID id = rb_intern(buf);
  if (buf != small) free(buf);
  return id;
}
ID rb_intern3(const char *name, long len, void *enc) { (void)enc; return rb_intern2(name, len); }
ID rb_intern_str(VALUE str) {
  StringValue(str);
  return rb_intern2(RSTRING_PTR(str), RSTRING_LEN(str));
}
const char *rb_id2name(ID id) {
  if (id <= CX_SYM_BASE) return cx_punct_id_p(id) ? cx_punct_name((int)id) : NULL;
  return mrbbc_sym_name((long)(id - CX_SYM_BASE - 1));
}
VALUE rb_id2sym(ID id) {
  MV s;
  if (id <= CX_SYM_BASE) {
    if (!cx_punct_id_p(id)) return Qfalse;
    mrbbc_sym(&s, cx_punct_name((int)id));
  } else {
    mrbbc_sym_from_index(&s, (long)(id - CX_SYM_BASE - 1));
  }
  return val(s);
}
ID rb_sym2id(VALUE sym) {
  if (!SYMBOL_P(sym)) rb_raise(rb_eTypeError, "wrong argument type %s (expected Symbol)", cx_value_desc(sym));
  MV s = mv(sym);
  long index = mrbbc_sym_index(&s);
  int c = cx_punct_code(mrbbc_sym_name(index));
  return c ? (ID)c : cx_index_id(index);
}
VALUE rb_id2str(ID id) {
  const char *n = rb_id2name(id);
  return n ? rb_utf8_str_new_cstr(n) : Qnil;
}
VALUE rb_sym2str(VALUE sym) { return rb_id2str(rb_sym2id(sym)); }
VALUE rb_sym_to_s(VALUE sym) { return rb_sym2str(sym); }
VALUE rb_str_intern(VALUE str) { return rb_id2sym(rb_intern_str(str)); }
VALUE rb_to_symbol(VALUE name) {
  if (SYMBOL_P(name)) return name;
  if (RB_TYPE_P(name, T_STRING)) return rb_str_intern(name);
  rb_raise(rb_eTypeError, "%" PRIsVALUE " is not a symbol nor a string", rb_inspect(name));
}
ID rb_to_id(VALUE name) { return rb_sym2id(rb_to_symbol(name)); }
ID rb_check_id(volatile VALUE *namep) {
  VALUE n = *namep;
  if (SYMBOL_P(n)) return rb_sym2id(n);
  if (RB_TYPE_P(n, T_STRING)) return rb_intern_str(n);
  rb_raise(rb_eTypeError, "%" PRIsVALUE " is not a symbol nor a string", rb_inspect(n));
}
VALUE rb_check_symbol(volatile VALUE *namep) { return rb_id2sym(rb_check_id(namep)); }
int rb_is_const_id(ID id) {
  const char *n = rb_id2name(id);
  return n != NULL && ISUPPER(n[0]);
}
int rb_is_instance_id(ID id) {
  const char *n = rb_id2name(id);
  return n != NULL && n[0] == '@' && n[1] != '@';
}

/* ---- numbers ---- */
VALUE rb_int2inum(intptr_t n) {
  if (FIXABLE(n)) return INT2FIX(n);
  MV v;
  mrbbc_int_new(&v, (long long)n);
  return val(v);
}
VALUE rb_ll2inum(long long n) { return rb_int2inum((intptr_t)n); }
VALUE rb_uint2inum(uintptr_t n) {
  if (n <= (uintptr_t)FIXNUM_MAX) return INT2FIX((long)n);
  if (n <= (uintptr_t)INT64_MAX) return rb_int2inum((intptr_t)n);
  /* past int64: 2**63 and above, as an Integer the runtime computes */
  VALUE hi = rb_int2inum((intptr_t)(n >> 1)), two = INT2FIX(2);
  return rb_funcall(rb_funcall(hi, rb_intern("*"), 1, two), rb_intern("+"), 1, INT2FIX((long)(n & 1)));
}
VALUE rb_ull2inum(unsigned long long n) { return rb_uint2inum((uintptr_t)n); }
static void cx_int_conv_fail(VALUE v) __attribute__((noreturn));
static void cx_int_conv_fail(VALUE v) {
  if (NIL_P(v)) rb_raise(rb_eTypeError, "no implicit conversion from nil to integer");
  rb_raise(rb_eTypeError, "no implicit conversion of %s into Integer", cx_value_desc(v));
}
long rb_num2long(VALUE v) {
  if (FIXNUM_P(v)) return FIX2LONG(v);
  switch (tag(v)) {
    case MRBBC_INT: {
      int64_t i;
      MV m = mv(v);
      mrbbc_int_read(&m, &i);
      return (long)i;
    }
    case MRBBC_BIG: rb_raise(rb_eRangeError, "bignum too big to convert into 'long'");
    case MRBBC_FLT: {
      double d = rb_float_value(v);
      if (d < 9223372036854775808.0 && d >= -9223372036854775808.0) return (long)d;
      rb_raise(rb_eRangeError, "float %g out of range of integer", d);
    }
    case MRBBC_NIL: case MRBBC_TRUE: case MRBBC_FALSE: cx_int_conv_fail(v);
    default: break;
  }
  return rb_num2long(rb_to_int(v));
}
unsigned long rb_num2ulong(VALUE v) {
  if (tag(v) == MRBBC_BIG) {
    /* 2**63..2**64-1: the low and high halves */
    VALUE lo = rb_funcall(v, rb_intern("&"), 1, rb_int2inum(0xffffffffL));
    VALUE hi = rb_funcall(v, rb_intern(">>"), 1, INT2FIX(32));
    unsigned long h = (unsigned long)rb_num2long(hi);
    if (h > 0xffffffffUL) rb_raise(rb_eRangeError, "bignum out of range of unsigned long");
    return (h << 32) | (unsigned long)rb_num2long(lo);
  }
  return (unsigned long)rb_num2long(v);
}
long long rb_num2ll(VALUE v) { return rb_num2long(v); }
unsigned long long rb_num2ull(VALUE v) { return rb_num2ulong(v); }
long rb_num2int(VALUE v) {
  long n = rb_num2long(v);
  if (n < INT_MIN || n > INT_MAX)
    rb_raise(rb_eRangeError, "integer %ld too %s to convert to 'int'", n, n < 0 ? "small" : "big");
  return n;
}
long rb_fix2int(VALUE v) { return rb_num2int(v); }
unsigned long rb_num2uint(VALUE v) {
  long n = rb_num2long(v);
  if (n > (long)UINT_MAX || n < INT_MIN)
    rb_raise(rb_eRangeError, "integer %ld too %s to convert to 'unsigned int'", n, n < 0 ? "small" : "big");
  return (unsigned long)n;
}
short rb_num2short(VALUE v) {
  long n = rb_num2long(v);
  if (n < SHRT_MIN || n > SHRT_MAX)
    rb_raise(rb_eRangeError, "integer %ld too %s to convert to 'short'", n, n < 0 ? "small" : "big");
  return (short)n;
}
unsigned short rb_num2ushort(VALUE v) { return (unsigned short)rb_num2long(v); }
char rb_num2chr(VALUE v) {
  if (RB_TYPE_P(v, T_STRING) && RSTRING_LEN(v) >= 1) return RSTRING_PTR(v)[0];
  return (char)(rb_num2int(v) & 0xff);
}
double rb_float_value(VALUE v) {
  MV m = mv(v);
  long long bits = mrbbc_flt_bits(&m);
  double d;
  memcpy(&d, &bits, sizeof d);
  return d;
}
VALUE rb_float_new(double d) {
  MV v;
  mrbbc_flt_box(&v, d);
  return val(v);
}
VALUE rb_float_new_in_heap(double d) { return rb_float_new(d); }
double rb_num2dbl(VALUE v) {
  if (FIXNUM_P(v)) return (double)FIX2LONG(v);
  switch (tag(v)) {
    case MRBBC_FLT: return rb_float_value(v);
    case MRBBC_INT: return (double)rb_num2long(v);
    case MRBBC_BIG: return rb_float_value(rb_funcall(v, rb_intern("to_f"), 0));
    case MRBBC_STR: rb_raise(rb_eTypeError, "no implicit conversion to float from string");
    case MRBBC_NIL: rb_raise(rb_eTypeError, "no implicit conversion to float from nil");
    case MRBBC_TRUE: rb_raise(rb_eTypeError, "no implicit conversion to float from true");
    case MRBBC_FALSE: rb_raise(rb_eTypeError, "no implicit conversion to float from false");
    default: break;
  }
  return rb_float_value(rb_to_float(v));
}
VALUE rb_to_int(VALUE v) {
  if (RB_INTEGER_TYPE_P(v)) return v;
  if (NIL_P(v) || v == Qtrue || v == Qfalse) cx_int_conv_fail(v);
  if (RB_FLOAT_TYPE_P(v)) return rb_funcall(v, rb_intern("to_int"), 0);
  if (!rb_respond_to(v, rb_intern("to_int"))) cx_int_conv_fail(v);
  VALUE r = rb_funcall(v, rb_intern("to_int"), 0);
  if (!RB_INTEGER_TYPE_P(r))
    rb_raise(rb_eTypeError, "can't convert %s to Integer (%s#to_int gives %s)", rb_obj_classname(v), rb_obj_classname(v),
             rb_obj_classname(r));
  return r;
}
VALUE rb_check_to_int(VALUE v) {
  if (RB_INTEGER_TYPE_P(v)) return v;
  if (!rb_respond_to(v, rb_intern("to_int"))) return Qnil;
  VALUE r = rb_funcall(v, rb_intern("to_int"), 0);
  return RB_INTEGER_TYPE_P(r) ? r : Qnil;
}
VALUE rb_to_float(VALUE v) {
  if (RB_FLOAT_TYPE_P(v)) return v;
  if (RB_INTEGER_TYPE_P(v)) return rb_float_new(rb_num2dbl(v));
  if (NIL_P(v)) rb_raise(rb_eTypeError, "can't convert nil into Float");
  if (v == Qtrue || v == Qfalse) rb_raise(rb_eTypeError, "can't convert %s into Float", v == Qtrue ? "true" : "false");
  if (RB_TYPE_P(v, T_STRING)) rb_raise(rb_eTypeError, "no implicit conversion to float from string");
  return rb_funcall(v, rb_intern("to_f"), 0);
}
VALUE rb_Integer(VALUE v) {
  MV d, argv[2];
  mrbbc_main_object(&argv[0]);
  argv[1] = mv(v);
  mrbbc_kernel_integer(&d, argv, 1);
  return val(d);
}
VALUE rb_Float(VALUE v) {
  MV d, argv[2];
  mrbbc_main_object(&argv[0]);
  argv[1] = mv(v);
  mrbbc_kernel_float(&d, argv, 1);
  return val(d);
}
VALUE rb_cstr2inum(const char *s, int base) { return rb_str2inum(rb_utf8_str_new_cstr(s), base); }
VALUE rb_str2inum(VALUE s, int base) { return rb_funcall(s, rb_intern("to_i"), 1, INT2FIX(base)); }
VALUE rb_str_to_inum(VALUE s, int base, int badcheck) {
  if (badcheck) {
    MV d, argv[3];
    mrbbc_main_object(&argv[0]);
    argv[1] = mv(s);
    argv[2] = mv(INT2FIX(base));
    mrbbc_kernel_integer(&d, argv, 2);
    return val(d);
  }
  return rb_str2inum(s, base);
}
VALUE rb_cstr_to_inum(const char *s, int base, int badcheck) { return rb_str_to_inum(rb_utf8_str_new_cstr(s), base, badcheck); }
double rb_cstr_to_dbl(const char *s, int badcheck) { return rb_str_to_dbl(rb_utf8_str_new_cstr(s), badcheck); }
double rb_str_to_dbl(VALUE s, int badcheck) {
  if (badcheck) return rb_float_value(rb_Float(s));
  return rb_float_value(rb_funcall(s, rb_intern("to_f"), 0));
}
VALUE rb_dbl2big(double d) { return rb_funcall(rb_float_new(d), rb_intern("to_i"), 0); }
VALUE rb_big2str(VALUE x, int base) { return rb_funcall(x, rb_intern("to_s"), 1, INT2FIX(base)); }
long rb_big2long(VALUE x) { return rb_num2long(x); }
unsigned long rb_big2ulong(VALUE x) { return rb_num2ulong(x); }
double rb_big2dbl(VALUE x) { return rb_num2dbl(x); }
VALUE rb_int_positive_pow(long x, unsigned long y) { return rb_funcall(LONG2NUM(x), rb_intern("**"), 1, ULONG2NUM(y)); }
VALUE rb_num_coerce_bin(VALUE x, VALUE y, ID op) {
  VALUE pair = rb_funcall(y, rb_intern("coerce"), 1, x);
  return rb_funcall(rb_ary_entry(pair, 0), op, 1, rb_ary_entry(pair, 1));
}
/* CRuby's: y.coerce(x) and the comparison of its pair; a failure is an ArgumentError (relop) or nil (cmp) */
VALUE rb_num_coerce_relop(VALUE x, VALUE y, ID op) {
  if (!rb_respond_to(y, rb_intern("coerce"))) rb_raise(rb_eArgError, "comparison of %s with %s failed", rb_obj_classname(x), rb_obj_classname(y));
  return rb_num_coerce_bin(x, y, op);
}
VALUE rb_num_coerce_cmp(VALUE x, VALUE y, ID op) {
  if (!rb_respond_to(y, rb_intern("coerce"))) return Qnil;
  return rb_num_coerce_bin(x, y, op);
}
VALUE rb_big_norm(VALUE x) { return x; }
/* rb_integer_pack: the magnitude of val, as big-endian bytes over numwords * wordsize bytes, in the words' and bytes' order the
 * flags name (native order is little-endian); a negative value is two's complement under INTEGER_PACK_2COMP. The return is the
 * sign (-1, 0, 1), or -2 / 2 when the value does not fit. nails are not supported (0). */
static void cx_pack_order(unsigned char *out, const unsigned char *be, size_t numwords, size_t wordsize, int flags) {
  size_t cap = numwords * wordsize;
  int ls_word = (flags & INTEGER_PACK_LSWORD_FIRST) != 0;
  int ls_byte = (flags & (INTEGER_PACK_LSBYTE_FIRST | INTEGER_PACK_NATIVE_BYTE_ORDER)) != 0;
  for (size_t p = 0; p < numwords; p++) {
    size_t start = ls_word ? cap - (p + 1) * wordsize : p * wordsize;  /* big-endian source of word p */
    for (size_t k = 0; k < wordsize; k++) {
      unsigned char b = be[start + k];
      out[p * wordsize + (ls_byte ? wordsize - 1 - k : k)] = b;
    }
  }
}
int rb_integer_pack(VALUE val, void *words, size_t numwords, size_t wordsize, size_t nails, int flags) {
  size_t cap = numwords * wordsize;
  unsigned char *be = calloc(cap ? cap : 1, 1), *out = words;
  int sign = RTEST(rb_funcall(val, rb_intern("<"), 1, INT2FIX(0))) ? -1 : RTEST(rb_funcall(val, rb_intern(">"), 1, INT2FIX(0))) ? 1 : 0;
  (void)nails;
  if (!be) rb_memerror();
  VALUE mag = rb_funcall(val, rb_intern("abs"), 0);
  VALUE hex = rb_funcall(mag, rb_intern("to_s"), 1, INT2FIX(16));
  const char *h = RSTRING_PTR(hex);
  long n = RSTRING_LEN(hex);
  size_t nbytes = (size_t)(n + 1) / 2;
  int overflow = 0;
  if (nbytes > cap) overflow = 1;
  /* byte i from the least significant end: the hex digits at n-1-2i (low) and n-2-2i (high), when there are such digits */
  for (size_t i = 0; i < nbytes && !overflow; i++) {
    unsigned v = 0;
    for (long j = (long)n - 2 * (long)i - 2; j <= (long)n - 1 - 2 * (long)i; j++) {
      if (j < 0) continue;
      unsigned digit = isdigit((unsigned char)h[j]) ? (unsigned)(h[j] - '0') : (unsigned)(h[j] - 'a' + 10);
      v = v * 16 + digit;
    }
    be[cap - 1 - i] = (unsigned char)v;
  }
  if (sign < 0 && (flags & INTEGER_PACK_2COMP)) {
    /* two's complement over cap bytes: invert and add one */
    unsigned carry = 1;
    for (size_t i = cap; i-- > 0;) { unsigned v = (unsigned)(unsigned char)~be[i] + carry; be[i] = (unsigned char)v; carry = v >> 8; }
  }
  cx_pack_order(out, be, numwords, wordsize, flags);
  free(be);
  return overflow ? 2 * sign : sign;
}
VALUE rb_integer_unpack(const void *words, size_t numwords, size_t wordsize, size_t nails, int flags) {
  size_t cap = numwords * wordsize;
  unsigned char *be = calloc(cap ? cap : 1, 1);
  char *hex = malloc(2 * cap + 1);
  VALUE r;
  (void)nails;
  if (!be || !hex) rb_memerror();
  /* words -> big-endian: the inverse of cx_pack_order */
  int ls_word = (flags & INTEGER_PACK_LSWORD_FIRST) != 0;
  int ls_byte = (flags & (INTEGER_PACK_LSBYTE_FIRST | INTEGER_PACK_NATIVE_BYTE_ORDER)) != 0;
  const unsigned char *in = words;
  for (size_t p = 0; p < numwords; p++) {
    size_t start = ls_word ? cap - (p + 1) * wordsize : p * wordsize;
    for (size_t k = 0; k < wordsize; k++) be[start + k] = in[p * wordsize + (ls_byte ? wordsize - 1 - k : k)];
  }
  for (size_t i = 0; i < cap; i++) snprintf(hex + 2 * i, 3, "%02x", be[i]);
  free(be);
  if (cap == 0) hex[0] = '0', hex[1] = '\0';
  r = rb_funcall(rb_utf8_str_new_cstr(hex), rb_intern("to_i"), 1, INT2FIX(16));
  free(hex);
  if ((flags & INTEGER_PACK_2COMP) && cap > 0) {
    /* a set top bit is the negative value: r - 2**(8*cap) */
    VALUE top = rb_funcall(INT2FIX(1), rb_intern("<<"), 1, LONG2NUM((long)(cap * 8)));
    VALUE half = rb_funcall(INT2FIX(1), rb_intern("<<"), 1, LONG2NUM((long)(cap * 8 - 1)));
    if (RTEST(rb_funcall(r, rb_intern(">="), 1, half))) r = rb_funcall(r, rb_intern("-"), 1, top);
  }
  if (flags & INTEGER_PACK_NEGATIVE) r = rb_funcall(r, rb_intern("-@"), 0);
  return r;
}
/* a Rational's and a Complex's parts by their methods (the runtime has no Rational or Complex class of its own to read) */
VALUE rb_rational_num(VALUE rat) { return rb_funcall(rat, rb_intern("numerator"), 0); }
VALUE rb_rational_den(VALUE rat) { return rb_funcall(rat, rb_intern("denominator"), 0); }
VALUE rb_complex_real(VALUE cmp) { return rb_funcall(cmp, rb_intern("real"), 0); }
VALUE rb_complex_imag(VALUE cmp) { return rb_funcall(cmp, rb_intern("imaginary"), 0); }
void rb_category_warn(int category, const char *fmt, ...) {
  (void)category;  /* the deprecation warnings of CRuby are off unless enabled: here a category's warning is a warning */
  va_list ap;
  va_start(ap, fmt);
  VALUE msg = rb_vsprintf(fmt, ap);
  va_end(ap);
  rb_warn("%s", RSTRING_PTR(msg));
}
/* rb_big_pack: the low num_longs words of val as two's complement, least significant word first (CRuby's) */
int rb_big_pack(VALUE val, unsigned long *buf, long num_longs) {
  rb_integer_pack(val, buf, (size_t)num_longs, sizeof(unsigned long), 0,
                  INTEGER_PACK_LSWORD_FIRST | INTEGER_PACK_NATIVE_BYTE_ORDER | INTEGER_PACK_2COMP);
  return 0;
}
/* rb_opts_exception_p: the :exception keyword of a Hash of options (true or false); the default when there is none */
int rb_opts_exception_p(VALUE opts, int default_value) {
  if (NIL_P(opts) || !RB_TYPE_P(opts, T_HASH)) return default_value;
  VALUE v = rb_hash_lookup2(opts, ID2SYM(rb_intern("exception")), Qundef);
  if (v == Qundef) return default_value;
  if (v == Qtrue) return 1;
  if (v == Qfalse) return 0;
  rb_raise(rb_eArgError, "expected true or false as exception: %s", RSTRING_PTR(rb_inspect(v)));
}
VALUE rb_thread_local_aref(VALUE thread, ID id) { return rb_funcall(thread, rb_intern("[]"), 1, rb_id2sym(id)); }
VALUE rb_thread_local_aset(VALUE thread, ID id, VALUE val) { return rb_funcall(thread, rb_intern("[]="), 2, rb_id2sym(id), val); }
/* rb_cmpint: the sign of a <=> result; nil is the failed comparison (ArgumentError as CRuby's rb_cmperr) */
int rb_cmpint(VALUE val, VALUE a, VALUE b) {
  if (NIL_P(val)) {
    VALUE other = SPECIAL_CONST_P(b) ? rb_inspect(b) : rb_obj_class(b);
    rb_raise(rb_eArgError, "comparison of %"PRIsVALUE" with %"PRIsVALUE" failed", rb_obj_class(a), other);
  }
  if (FIXNUM_P(val)) {
    long l = FIX2LONG(val);
    return l > 0 ? 1 : l < 0 ? -1 : 0;
  }
  if (RTEST(rb_funcall(val, rb_intern(">"), 1, INT2FIX(0)))) return 1;
  if (RTEST(rb_funcall(val, rb_intern("<"), 1, INT2FIX(0)))) return -1;
  return 0;
}
/* rb_memhash: a 64-bit FNV-1a of the bytes (a hash value; CRuby's is seeded, and no output shows it) */
st_index_t rb_memhash(const void *ptr, long len) {
  const unsigned char *p = ptr;
  uint64_t h = 1469598103934665603ULL;
  for (long i = 0; i < len; i++) {
    h ^= p[i];
    h *= 1099511628211ULL;
  }
  return (st_index_t)h;
}
/* rb_copy_generic_ivar: the instance variables a dup or clone copies. The runtime's objects keep their ivars with the
 * object, so a copy of an object made by a C extension has none of them here: nothing to copy. */
void rb_copy_generic_ivar(VALUE clone, VALUE obj) { (void)clone; (void)obj; }
/* Rational: the runtime has no Rational (the Rational of Time and Complex is not lowered either) */
VALUE rb_rational_raw(VALUE num, VALUE den) { return rb_rational_new(num, den); }

/* ---- classes and modules ---- */
static VALUE cx_cbase(VALUE outer) { return outer; }
VALUE rb_define_class_under(VALUE outer, const char *name, VALUE super) {
  MV dst, cbase = mv(cx_cbase(outer)), sup = mv(super), target;
  mrbbc_set_nil(&target);
  if (NIL_P(super) || super == 0) sup = mv(rb_cObject);
  mrbbc_native_class(&dst, &cbase, &sup, cx_persist(name), &target);
  return val(dst);
}
VALUE rb_define_class(const char *name, VALUE super) { return rb_define_class_under(Qnil, name, super); }
VALUE rb_define_class_id_under(VALUE outer, ID id, VALUE super) { return rb_define_class_under(outer, rb_id2name(id), super); }
VALUE rb_define_module_under(VALUE outer, const char *name) {
  MV dst, cbase = mv(outer), target;
  mrbbc_set_nil(&target);
  mrbbc_module(&dst, &cbase, cx_persist(name), &target);
  return val(dst);
}
VALUE rb_define_module(const char *name) { return rb_define_module_under(Qnil, name); }
VALUE rb_define_module_id_under(VALUE outer, ID id) { return rb_define_module_under(outer, rb_id2name(id)); }
VALUE rb_class_new(VALUE super) {
  MV dst, recv = mv(cx_class_required(rb_cClass, "Class")), sup = mv(super);
  mrbbc_class_new(&dst, &recv, 1, &sup);
  return val(dst);
}
static void cx_include(VALUE klass, VALUE module, int which) {
  MV dst, recv = mv(klass), argv[2];
  argv[0] = recv;  /* the runtime's argv: the receiver, then the modules */
  argv[1] = mv(module);
  mrbbc_include(&dst, &recv, argv, 1, which);
}
void rb_include_module(VALUE klass, VALUE module) {
  /* a module the runtime has no value for is not included (Comparable is the runtime's: its operators, between? and clamp
   * read the class's <=>, native or the program's) */
  if (NIL_P(module)) return;
  VALUE att = cx_attached(klass);
  if (att != Qundef) cx_include(att, module, 1);  /* include into a singleton class: extend */
  else cx_include(klass, module, 0);
}
void rb_extend_object(VALUE obj, VALUE module) {
  if (tag(obj) != MRBBC_CLS && tag(obj) != MRBBC_OBJ)
    rb_raise(rb_eNotImpError, "extend of a value other than a class, a module or an object is not supported");
  cx_include(obj, module, 1);
}
void rb_prepend_module(VALUE klass, VALUE module) {
  MV d, argv[2];
  argv[0] = mv(klass);
  argv[1] = mv(module);
  mrbbc_prepend(&d, &argv[0], argv, 1);
}

/* A singleton class (rb_singleton_class, and CLASS_OF of a class or a module): the runtime has none as a value, so the layer
 * makes a proxy, an object of a hidden class that keeps the object it belongs to (__cx_attached, and the object keeps its
 * proxy in __cx_singleton). The definitions that take a class (methods, aliases, attributes, includes, class variables)
 * act on that object's singleton methods for a proxy. */
static VALUE cx_cSingleton = Qnil;
static VALUE cx_attached(VALUE k) {
  if (NIL_P(cx_cSingleton) || tag(k) != MRBBC_OBJ) return Qundef;
  MV o = mv(k), c, a;
  mrbbc_obj_class(&c, &o);
  if (val(c) != cx_cSingleton) return Qundef;
  mrbbc_getiv(&a, &o, "__cx_attached");
  return val(a);
}
VALUE rb_singleton_class(VALUE obj) {
  if (cx_attached(obj) != Qundef) rb_raise(rb_eNotImpError, "the singleton class of a singleton class is not supported");
  if (tag(obj) != MRBBC_OBJ && tag(obj) != MRBBC_CLS) rb_raise(rb_eTypeError, "can't define singleton");
  MV o = mv(obj), p;
  mrbbc_getiv(&p, &o, "__cx_singleton");
  if (tag(val(p)) == MRBBC_OBJ) return val(p);
  if (NIL_P(cx_cSingleton)) {
    cx_cSingleton = rb_class_new(rb_cObject);
    rb_gc_register_address(&cx_cSingleton);
  }
  VALUE proxy = rb_obj_alloc(cx_cSingleton);
  MV pr = mv(proxy);
  mrbbc_setiv(&pr, "__cx_attached", &o);
  mrbbc_setiv(&o, "__cx_singleton", &pr);
  return proxy;
}
static void cx_def(VALUE target, int singleton, const char *name, VALUE (*fn)(void), int arity, int kind, const char *ivar) {
  long min = arity < 0 ? 0 : arity, max = arity < 0 ? -1 : arity;
  VALUE att;
  /* the host classes (rb_cIO, rb_cFile ...) are nil here: a method defined on one (etc's IO#pathconf) has no class to take it */
  if (NIL_P(target)) return;
  att = cx_attached(target);
  if (att != Qundef) {
    if (singleton) rb_raise(rb_eNotImpError, "a singleton method of a singleton class is not supported");
    target = att;
    singleton = 1;
  }
  if (arity < -2 || arity > 8) rb_raise(rb_eArgError, "arity out of range: %d for -2..8", arity);
  int id = cx_method_add(fn, arity, kind, rb_intern(name), ivar);
  cx_methods[id - CX_ID_BASE].target = target;
  cx_methods[id - CX_ID_BASE].singleton = singleton;
  MV t = mv(target);
  name = cx_persist(name);  /* the runtime keeps the pointer (rb_define_attr's "x=" is in a buffer of its own) */
  if (singleton) mrbbc_def_singleton(&t, name, id, min, max, 0);
  else mrbbc_def_in(&t, name, id, min, max, 0);
}
static void cx_set_visibility(VALUE klass, const char *name, int visibility) {
  MV dst, self = mv(klass), mode, argv[2];
  /* the runtime has no private singleton methods by this route: a method of a singleton class stays public */
  if (cx_attached(klass) != Qundef) return;
  mrbbc_set_nil(&mode);
  argv[0] = self;
  mrbbc_sym(&argv[1], cx_persist(name));
  mrbbc_visibility(&dst, &self, &mode, argv, 1, visibility);
}
#undef rb_define_method
#undef rb_define_private_method
#undef rb_define_protected_method
#undef rb_define_singleton_method
#undef rb_define_module_function
#undef rb_define_global_function
#undef rb_define_method_id
void rb_define_method(VALUE klass, const char *name, VALUE (*func)(void), int argc) {
  cx_def(klass, 0, name, func, argc, CX_FN, NULL);
  if (strcmp(name, "initialize") == 0 || strcmp(name, "initialize_copy") == 0 || strcmp(name, "respond_to_missing?") == 0)
    cx_set_visibility(klass, name, 1);
}
void rb_define_private_method(VALUE klass, const char *name, VALUE (*func)(void), int argc) {
  cx_def(klass, 0, name, func, argc, CX_FN, NULL);
  cx_set_visibility(klass, name, 1);
}
void rb_define_protected_method(VALUE klass, const char *name, VALUE (*func)(void), int argc) {
  cx_def(klass, 0, name, func, argc, CX_FN, NULL);
  cx_set_visibility(klass, name, 2);
}
void rb_define_singleton_method(VALUE obj, const char *name, VALUE (*func)(void), int argc) {
  cx_def(obj, 1, name, func, argc, CX_FN, NULL);
}
void rb_define_module_function(VALUE module, const char *name, VALUE (*func)(void), int argc) {
  cx_def(module, 1, name, func, argc, CX_FN, NULL);
  cx_def(module, 0, name, func, argc, CX_FN, NULL);
  cx_set_visibility(module, name, 1);
}
void rb_define_global_function(const char *name, VALUE (*func)(void), int argc) {
  rb_define_module_function(cx_class_required(rb_mKernel, "Kernel"), name, func, argc);
}
void rb_define_method_id(VALUE klass, ID mid, VALUE (*func)(void), int argc) {
  rb_define_method(klass, rb_id2name(mid), func, argc);
}
typedef struct { MV target; int singleton; const char *name, *orig; } cx_alias;
static void cx_alias_body(void *p) {
  cx_alias *a = p;
  if (a->singleton) mrbbc_alias_singleton(&a->target, cx_persist(a->name), cx_persist(a->orig));
  else mrbbc_alias(&a->target, cx_persist(a->name), cx_persist(a->orig));
}
void rb_define_alias(VALUE klass, const char *name, const char *orig) {
  VALUE att = cx_attached(klass);
  cx_alias a = {mv(att != Qundef ? att : klass), att != Qundef, name, orig};
  MrbbcCallError err;
  if (mrbbc_protect(cx_alias_body, &a, &err)) return;
  /* the runtime does not alias a builtin method (its lowering has no body for it): the alias sends the original's name */
  if (strcmp(err.kind, "NotImplementedError") != 0) mrbbc_reraise(&err);
  cx_def(klass, 0, name, NULL, -1, CX_FORWARD, orig);  /* cx_def makes it a singleton method of a singleton class's object */
}
void rb_alias(VALUE klass, ID name, ID orig) { rb_define_alias(klass, rb_id2name(name), rb_id2name(orig)); }
void rb_undef_method(VALUE klass, const char *name) {
  /* allocate and new of a class without an allocator are the common case; the runtime has no undef of a builtin here */
  (void)klass;
  (void)name;
}
void rb_undef(VALUE klass, ID id) { rb_undef_method(klass, rb_id2name(id)); }
void rb_define_attr(VALUE klass, const char *name, int read, int write) {
  char ivar[256], setter[256];
  snprintf(ivar, sizeof ivar, "@%s", name);
  snprintf(setter, sizeof setter, "%s=", name);
  if (read) cx_def(klass, 0, name, NULL, 0, CX_ATTR_READER, ivar);
  if (write) cx_def(klass, 0, setter, NULL, 1, CX_ATTR_WRITER, ivar);
}
void rb_attr(VALUE klass, ID id, int read, int write, int ex) {
  (void)ex;
  rb_define_attr(klass, rb_id2name(id), read, write);
}

/* ---- constants and globals ---- */
void rb_define_const(VALUE klass, const char *name, VALUE val_) {
  MV t = mv(klass), v = mv(val_);
  if (!ISUPPER(name[0])) rb_warn("rb_define_const: invalid name '%s' for constant", name);
  mrbbc_setconst(&t, cx_persist(name), &v);
}
void rb_define_global_const(const char *name, VALUE val_) { rb_define_const(rb_cObject, name, val_); }
void rb_const_set(VALUE klass, ID id, VALUE val_) { rb_define_const(klass, rb_id2name(id), val_); }
VALUE rb_const_get(VALUE klass, ID id) {
  MV dst, mod = mv(klass), name = mv(rb_id2sym(id));
  mrbbc_const_get(&dst, &mod, &name);
  return val(dst);
}
VALUE rb_const_get_at(VALUE klass, ID id) { return rb_const_get(klass, id); }
VALUE rb_const_get_from(VALUE klass, ID id) { return rb_const_get(klass, id); }
int rb_const_defined(VALUE klass, ID id) {
  MV dst, recv = mv(klass), name = mv(rb_id2sym(id)), nil;
  mrbbc_set_nil(&nil);
  mrbbc_mod_query(&dst, &recv, &name, 1, &nil, MRBBC_S_CONST_DEFINED);
  return RTEST(val(dst));
}
int rb_const_defined_at(VALUE klass, ID id) { return rb_const_defined(klass, id); }
VALUE rb_path2class(const char *path) {
  VALUE at = rb_cObject;
  const char *p = path;
  for (;;) {
    const char *end = strstr(p, "::");
    const size_t n = end != NULL ? (size_t)(end - p) : strlen(p);
    ID id = n > 0 && !(*p >= 'a' && *p <= 'z') ? rb_intern2(p, (long)n) : 0;
    /* (CRuby's message has the path as far as it read) */
    if (id == 0 || !rb_const_defined(at, id)) rb_raise(rb_eArgError, "undefined class/module %.*s", (int)(p - path + (long)n + (end != NULL ? 2 : 0)), path);
    at = rb_const_get(at, id);
    if (tag(at) != MRBBC_CLS) rb_raise(rb_eTypeError, "%.*s does not refer to class/module", (int)(p - path + (long)n), path);
    if (end == NULL) return at;
    p = end + 2;
  }
}
/* the runtime has one thread, which holds the GVL: a mutex is an Object that is never contended (the runtime has no Thread::Mutex
 * value to ask: a closed program may define one of its own, or none) */
VALUE rb_mutex_new(void) { return rb_class_new_instance(0, NULL, rb_cObject); }
VALUE rb_mutex_lock(VALUE mutex) { return mutex; }
VALUE rb_mutex_unlock(VALUE mutex) { return mutex; }
/* the body runs with the lock held, and the unlock is the ensure: an unwind out of func unlocks too, as under CRuby */
VALUE rb_mutex_synchronize(VALUE mutex, VALUE (*func)(VALUE), VALUE arg) {
  rb_mutex_lock(mutex);
  return rb_ensure(func, arg, rb_mutex_unlock, mutex);
}
VALUE rb_path_to_class(VALUE path) { return rb_path2class(StringValueCStr(path)); }
VALUE rb_gv_get(const char *name) {
  MV dst;
  char buf[256];
  if (name[0] != '$') {
    snprintf(buf, sizeof buf, "$%s", name);
    name = buf;
  }
  mrbbc_getglobal(&dst, cx_persist(name));
  return val(dst);
}
VALUE rb_gv_set(const char *name, VALUE v) {
  MV m = mv(v);
  char buf[256];
  if (name[0] != '$') {
    snprintf(buf, sizeof buf, "$%s", name);
    name = buf;
  }
  mrbbc_setglobal(cx_persist(name), &m);
  return v;
}
/* a class variable of a singleton class is its class's (CRuby looks them up on the object a metaclass is attached to) */
static VALUE cx_cvar_base(VALUE klass) {
  VALUE att = cx_attached(klass);
  return att != Qundef && tag(att) == MRBBC_CLS ? att : klass;
}
VALUE rb_cvar_get(VALUE klass, ID id) {
  klass = cx_cvar_base(klass);
  MV dst, k = mv(klass);
  mrbbc_getcv(&dst, &k, rb_id2name(id));
  return val(dst);
}
void rb_cvar_set(VALUE klass, ID id, VALUE v) {
  klass = cx_cvar_base(klass);
  MV k = mv(klass), m = mv(v);
  mrbbc_setcv(&k, rb_id2name(id), &m);
}
int rb_cvar_defined(VALUE klass, ID id) {
  klass = cx_cvar_base(klass);
  MV dst, k = mv(klass), name = mv(rb_id2sym(id));
  mrbbc_cvar_defined(&dst, &k, &name);
  return RTEST(val(dst));
}
VALUE rb_cv_get(VALUE klass, const char *name) { return rb_cvar_get(klass, rb_intern(name)); }
void rb_cv_set(VALUE klass, const char *name, VALUE v) { rb_cvar_set(klass, rb_intern(name), v); }

/* ---- objects and classes ---- */
static VALUE cx_send0(VALUE recv, int m);
VALUE rb_obj_class(VALUE obj) {
  MV dst, o = mv(obj);
  if (tag(obj) == MRBBC_OBJ) {
    mrbbc_obj_class(&dst, &o);
    return val(dst);
  }
  return cx_send0(obj, MRBBC_M_CLASS);
}
/* CLASS_OF: a class's or a module's is its singleton class (CRuby's metaclass), any other value's its class */
VALUE rb_class_of(VALUE obj) { return tag(obj) == MRBBC_CLS ? rb_singleton_class(obj) : rb_obj_class(obj); }
VALUE rb_class_real(VALUE klass) {
  VALUE att = cx_attached(klass);
  return att == Qundef ? klass : rb_obj_class(att);
}
VALUE rb_class_superclass(VALUE klass) {
  MV dst, c = mv(klass);
  mrbbc_superclass(&dst, &c);
  return val(dst);
}
VALUE rb_class_name(VALUE klass) { return rb_utf8_str_new_cstr(rb_class2name(klass)); }
VALUE rb_class_path(VALUE klass) { return rb_class_name(klass); }
VALUE rb_mod_name(VALUE mod) { return rb_class_name(mod); }
const char *rb_class2name(VALUE klass) {
  if (cx_attached(klass) != Qundef) {
    VALUE att = cx_attached(klass);
    VALUE s = rb_sprintf("#<Class:%" PRIsVALUE ">", tag(att) == MRBBC_CLS ? rb_class_name(att) : rb_inspect(att));
    rb_gc_register_mark_object(s);
    return RSTRING_PTR(s);
  }
  MV c = mv(klass);
  if (tag(klass) != MRBBC_CLS) rb_raise(rb_eTypeError, "%s is not a class/module", mrbbc_type_name(&c));
  const char *n = mrbbc_class_name(&c);
  return n ? n : "";
}
const char *rb_obj_classname(VALUE obj) {
  VALUE c = rb_obj_class(obj);
  if (tag(c) == MRBBC_CLS) return rb_class2name(c);
  MV o = mv(obj);
  return mrbbc_type_name(&o);
}
VALUE rb_obj_is_kind_of(VALUE obj, VALUE klass) {
  MV dst, o = mv(obj), k = mv(klass);
  if (NIL_P(klass)) return Qfalse;  /* a host class the layer has no value for (rb_cIO, rb_cFile): nothing is an instance of it */
  mrbbc_reflect(&dst, &o, &k, MRBBC_R_IS_A);
  return val(dst);
}
VALUE rb_obj_is_instance_of(VALUE obj, VALUE klass) {
  MV dst, o = mv(obj), k = mv(klass);
  mrbbc_reflect(&dst, &o, &k, MRBBC_R_INSTANCE_OF);
  return val(dst);
}
VALUE rb_class_inherited_p(VALUE mod, VALUE arg) {
  for (VALUE k = mod; tag(k) == MRBBC_CLS; k = rb_class_superclass(k))
    if (k == arg) return Qtrue;
  return Qnil;
}
int rb_respond_to(VALUE obj, ID id) {
  MV dst, o = mv(obj), name;
  if (mrbbc_responds(&o, rb_id2name(id))) return 1;
  /* a class or module (its singleton methods and the modules it extends), and the core's methods */
  name = mv(rb_id2sym(id));
  mrbbc_reflect(&dst, &o, &name, MRBBC_R_RESPOND_TO);
  return RTEST(val(dst));
}
int rb_obj_respond_to(VALUE obj, ID id, int priv) {
  (void)priv;
  return rb_respond_to(obj, id);
}
/* the test is the layer's rb_respond_to: a method the receiver does not respond to gives Qundef, as under CRuby. The
 * respond_to_missing? hook is not asked. */
VALUE rb_check_funcall(VALUE recv, ID mid, int argc, const VALUE *argv) {
  if (!rb_respond_to(recv, mid)) return Qundef;
  return rb_funcallv(recv, mid, argc, argv);
}
/* ex is not read: a method of any visibility is bound (method_defined?'s answer, or private_method_defined?'s) */
int rb_method_boundp(VALUE klass, ID id, int ex) {
  (void)ex;
  MV dst, recv = mv(klass), name = mv(rb_id2sym(id)), nil;
  mrbbc_set_nil(&nil);
  mrbbc_mod_query(&dst, &recv, &name, 1, &nil, MRBBC_S_METHOD_DEFINED);
  if (!RTEST(val(dst))) mrbbc_mod_query(&dst, &recv, &name, 1, &nil, MRBBC_S_PRIVATE_METHOD_DEFINED);
  return RTEST(val(dst));
}

VALUE rb_obj_alloc(VALUE klass) {
  rb_alloc_func_t fn = rb_get_alloc_func(klass);
  if (fn != NULL) return fn(klass);
  MV dst, k = mv(klass);
  mrbbc_alloc(&dst, &k);
  return val(dst);
}
void rb_obj_call_init(VALUE obj, int argc, const VALUE *argv) {
  MV o = mv(obj);
  if (argc == 1 && mrbbc_find_any(&o, "initialize", argc, 0) < 0 && RTEST(rb_obj_is_kind_of(obj, rb_eException))) {
    MV m = mv(argv[0]); /* Exception#initialize, the runtime's own (as rb_exc_new_str) */
    mrbbc_setiv(&o, "mesg", &m);
    return;
  }
  if (mrbbc_find_any(&o, "initialize", argc, 0) >= 0 || argc > 0) rb_funcallv(obj, rb_intern("initialize"), argc, argv);
}
VALUE rb_class_new_instance(int argc, const VALUE *argv, VALUE klass) {
  VALUE obj = rb_obj_alloc(klass);
  rb_obj_call_init(obj, argc, argv);
  return obj;
}
VALUE rb_module_new(void) { return rb_class_new_instance(0, NULL, rb_cModule); }
/* (an anonymous class or module: the id only says what CRuby's caller will name it) */
VALUE rb_define_class_id(ID id, VALUE super) { (void)id; return rb_class_new(super); }
VALUE rb_define_module_id(ID id) { (void)id; return rb_module_new(); }
VALUE rb_class_new_instance_kw(int argc, const VALUE *argv, VALUE klass, int kw_splat) {
  (void)kw_splat;
  return rb_class_new_instance(argc, argv, klass);
}
static VALUE cx_send0(VALUE recv, int m) {
  MV dst, r = mv(recv);
  mrbbc_send0(&dst, &r, m);
  cx_check_unwind();
  return val(dst);
}
VALUE rb_obj_dup(VALUE obj) { return cx_send0(obj, MRBBC_M_DUP); }
VALUE rb_obj_clone(VALUE obj) { return cx_send0(obj, MRBBC_M_CLONE); }
VALUE rb_obj_freeze(VALUE obj) {
  if (SPECIAL_CONST_P(obj)) return obj;
  return cx_send0(obj, MRBBC_M_FREEZE);
}
VALUE rb_obj_freeze_inline(VALUE obj) { return rb_obj_freeze(obj); }
VALUE rb_obj_frozen_p(VALUE obj) {
  if (SPECIAL_CONST_P(obj)) return Qtrue;
  return cx_send0(obj, MRBBC_M_FROZEN);
}
void rb_error_frozen_object(VALUE obj) {
  rb_raise(rb_eFrozenError, "can't modify frozen %s: %" PRIsVALUE, rb_obj_classname(obj), rb_inspect(obj));
}
void rb_check_frozen(VALUE obj) {
  if (RTEST(rb_obj_frozen_p(obj))) rb_error_frozen_object(obj);
}
VALUE rb_obj_hide(VALUE obj) { return obj; }
VALUE rb_obj_reveal(VALUE obj, VALUE klass) { (void)klass; return obj; }
VALUE rb_obj_id(VALUE obj) { return cx_send0(obj, MRBBC_M_OBJECT_ID); }
VALUE rb_obj_as_string(VALUE obj) {
  if (RB_TYPE_P(obj, T_STRING)) return obj;
  VALUE s = rb_funcall(obj, rb_intern("to_s"), 0);
  return RB_TYPE_P(s, T_STRING) ? s : rb_any_to_s(obj);
}
VALUE rb_any_to_s(VALUE obj) {
  MV o = mv(obj);
  return rb_sprintf("#<%s:0x%016" PRIxPTR ">", rb_obj_classname(obj), mrbbc_obj_identity(&o));
}
VALUE rb_inspect(VALUE obj) { return cx_send0(obj, MRBBC_M_INSPECT); }
VALUE rb_obj_instance_variables(VALUE obj) { return rb_funcall(obj, rb_intern("instance_variables"), 0); }
int rb_equal(VALUE a, VALUE b) {
  if (a == b) return 1;
  MV dst, x = mv(a), y = mv(b);
  mrbbc_binop(MRBBC_OP_EQ, &dst, &x, &y);
  cx_check_unwind();
  return RTEST(val(dst));
}
VALUE rb_obj_equal(VALUE a, VALUE b) { return a == b ? Qtrue : Qfalse; }
int rb_eql(VALUE a, VALUE b) {
  if (a == b) return 1;
  MV dst, x = mv(a), y = mv(b);
  mrbbc_eql(&dst, &x, &y);
  return RTEST(val(dst));
}
VALUE rb_hash(VALUE obj) { return cx_send0(obj, MRBBC_M_HASH); }

/* convert_type: v itself when it has the type, else v.method (TypeError when v has no such method, or the result is of
 * another type); check_convert_type gives nil where convert_type raises for a missing method */
static VALUE cx_convert(VALUE v, int type, const char *tname, const char *method, int raise) {
  if (rb_type(v) == type) return v;
  ID mid = rb_intern(method);
  if (!rb_respond_to(v, mid)) {
    if (!raise) return Qnil;
    if (NIL_P(v) || v == Qtrue || v == Qfalse)
      rb_raise(rb_eTypeError, "no implicit conversion of %s into %s", cx_value_desc(v), tname);
    rb_raise(rb_eTypeError, "no implicit conversion of %s into %s", rb_obj_classname(v), tname);
  }
  VALUE r = rb_funcall(v, mid, 0);
  if (rb_type(r) != type && !(raise == 0 && NIL_P(r)))
    rb_raise(rb_eTypeError, "can't convert %s to %s (%s#%s gives %s)", rb_obj_classname(v), tname, rb_obj_classname(v),
             method, rb_obj_classname(r));
  return r;
}
VALUE rb_convert_type(VALUE v, int type, const char *tname, const char *method) {
  /* CRuby's to_s conversions (erb's html_escape) take any object: to_s is Kernel's */
  if (strcmp(method, "to_s") == 0 && type == T_STRING && rb_type(v) != T_STRING) {
    VALUE r = rb_funcall(v, rb_intern("to_s"), 0);
    if (!RB_TYPE_P(r, T_STRING))
      rb_raise(rb_eTypeError, "can't convert %s to String (%s#to_s gives %s)", rb_obj_classname(v), rb_obj_classname(v),
               rb_obj_classname(r));
    return r;
  }
  return cx_convert(v, type, tname, method, 1);
}
VALUE rb_check_convert_type(VALUE v, int type, const char *tname, const char *method) {
  return cx_convert(v, type, tname, method, 0);
}

VALUE rb_iv_get(VALUE obj, const char *name) {
  MV dst, o = mv(obj);
  mrbbc_getiv(&dst, &o, cx_persist(name));
  return val(dst);
}
VALUE rb_iv_set(VALUE obj, const char *name, VALUE v) {
  MV o = mv(obj), m = mv(v);
  mrbbc_setiv(&o, cx_persist(name), &m);
  return v;
}
VALUE rb_ivar_get(VALUE obj, ID id) { return rb_iv_get(obj, rb_id2name(id)); }
VALUE rb_ivar_set(VALUE obj, ID id, VALUE v) { return rb_iv_set(obj, rb_id2name(id), v); }
VALUE rb_attr_get(VALUE obj, ID id) { return rb_ivar_get(obj, id); }
/* the instance variables of obj, in order (its instance_variables) */
static VALUE cx_ivar_names(VALUE obj) { return rb_funcall(obj, rb_intern("instance_variables"), 0); }
long rb_ivar_count(VALUE obj) { return RARRAY_LEN(cx_ivar_names(obj)); }
void rb_ivar_foreach(VALUE obj, rb_ivar_foreach_func *func, st_data_t arg) {
  VALUE names = cx_ivar_names(obj);
  for (long i = 0; i < RARRAY_LEN(names); i++) {
    ID id = SYM2ID(RARRAY_AREF(names, i));
    if (func(id, rb_ivar_get(obj, id), arg) == ST_STOP) break;
  }
}
VALUE rb_obj_method_arity(VALUE obj, ID id) {
  return rb_funcall(rb_funcall(obj, rb_intern("method"), 1, rb_id2sym(id)), rb_intern("arity"), 0);
}
/* a method of Time by name: the runtime's own, also where the program calls none of that name */
static VALUE cx_time_call(const char *name, long argc, VALUE recv, VALUE a, VALUE b) {
  MV args[3], d;
  args[0] = mv(recv); args[1] = mv(a); args[2] = mv(b);
  mrbbc_set_nil(&d);
  mrbbc_time_send(&d, args, argc, 0, name);
  return val(d);
}
struct timespec rb_time_timespec(VALUE time) {
  struct timespec ts;
  if (tag(time) == MRBBC_TIME) {
    ts.tv_sec = (time_t)NUM2LONG(cx_time_call("to_i", 0, time, Qnil, Qnil));
    ts.tv_nsec = (long)NUM2LONG(cx_time_call("nsec", 0, time, Qnil, Qnil));
    return ts;
  }
  ts.tv_sec = (time_t)NUM2LONG(rb_funcall(time, rb_intern("to_i"), 0));
  ts.tv_nsec = (long)NUM2LONG(rb_funcall(time, rb_intern("nsec"), 0));
  return ts;
}
struct timeval rb_time_timeval(VALUE time) {
  struct timespec ts = rb_time_timespec(time);
  struct timeval tv;
  tv.tv_sec = ts.tv_sec;
  tv.tv_usec = (suseconds_t)(ts.tv_nsec / 1000);
  return tv;
}
VALUE rb_time_new(time_t sec, long usec) {
  return cx_time_call("at", 2, rb_cTime, LONG2NUM((long)sec), LONG2NUM(usec));
}
VALUE rb_time_nano_new(time_t sec, long nsec) {
  MV args[4], d;
  args[0] = mv(rb_cTime);
  args[1] = mv(LONG2NUM((long)sec));
  args[2] = mv(LONG2NUM(nsec));
  args[3] = mv(ID2SYM(rb_intern("nanosecond")));
  mrbbc_set_nil(&d);
  mrbbc_time_send(&d, args, 3, 0, "at");
  return val(d);
}
/* offset: seconds east of UTC, INT_MAX for the local time, INT_MAX - 1 for UTC */
VALUE rb_time_timespec_new(const struct timespec *ts, int offset) {
  VALUE time;
  if (offset < -86399 || (offset > 86399 && offset < INT_MAX - 1)) rb_raise(rb_eArgError, "utc_offset out of range");
  if (ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000) rb_raise(rb_eArgError, "nsec out of range");
  time = rb_time_nano_new(ts->tv_sec, ts->tv_nsec);
  if (offset == INT_MAX) return time;
  if (offset == INT_MAX - 1) return cx_time_call("getutc", 0, time, Qnil, Qnil);
  return cx_time_call("getlocal", 1, time, INT2FIX(offset), Qnil);
}
/* Rational: the runtime has no Rational class of its own, so it is the program's: Kernel#Rational (the test's app.rb defines
 * a stand-in before it requires the extension, as CRuby's Rational is what CRuby's side uses) */
VALUE rb_Rational(VALUE num, VALUE den) {
  MV dst, args[3];
  MrbbcGCFrame frame;
  MV kernel = mv(rb_mKernel);
  if (mrbbc_responds(&kernel, "Rational")) {  /* (the program's own: the runtime's is not called by name) */
    return rb_funcall(rb_mKernel, rb_intern("Rational"), 2, num, den);
  }
  mrbbc_gc_enter(&frame, args, 3);
  args[0] = mv(rb_mKernel);
  args[1] = mv(num);
  args[2] = mv(den);
  mrbbc_kernel_rational(&dst, args, 2);
  mrbbc_gc_leave(&frame);
  return val(dst);
}
VALUE rb_rational_new(VALUE num, VALUE den) { return rb_Rational(num, den); }
VALUE rb_complex_new(VALUE real, VALUE imag) {
  (void)real; (void)imag;
  rb_raise(rb_eNotImpError, "rb_complex_new is not in the mrbbc runtime");
}
VALUE rb_ivar_defined(VALUE obj, ID id) {
  MV self = mv(obj);
  /* by the stored name: an extension's hidden variable has no @ (digest's "metadata"), which instance_variable_defined? refuses */
  return mrbbc_ivar_defined(&self, cx_persist(rb_id2name(id))) ? Qtrue : Qfalse;
}

/* ---- calls ---- */
/* the builtins a call by name reaches when the receiver has no program or native method of the name: the runtime's codes */
static const struct { const char *name; int code; } cx_send0_names[] = {
  {"to_s", MRBBC_M_TO_S}, {"current", MRBBC_M_CURRENT}, {"size", MRBBC_M_SIZE}, {"length", MRBBC_M_LENGTH}, {"!", MRBBC_M_NOT},
  {"inspect", MRBBC_M_INSPECT}, {"first", MRBBC_M_FIRST}, {"join", MRBBC_M_JOIN}, {"name", MRBBC_M_NAME},
  {"superclass", MRBBC_M_SUPERCLASS}, {"class", MRBBC_M_CLASS}, {"frozen?", MRBBC_M_FROZEN}, {"to_i", MRBBC_M_TO_I},
  {"ord", MRBBC_M_ORD}, {"object_id", MRBBC_M_OBJECT_ID}, {"abs", MRBBC_M_ABS}, {"freeze", MRBBC_M_FREEZE},
  {"dup", MRBBC_M_DUP}, {"clone", MRBBC_M_CLONE}, {"nil?", MRBBC_M_NIL_P}, {"empty?", MRBBC_M_EMPTY_P},
  {"to_sym", MRBBC_M_TO_SYM}, {"intern", MRBBC_M_INTERN}, {"pop", MRBBC_M_POP}, {"bytesize", MRBBC_M_BYTESIZE},
  {"max", MRBBC_M_MAX}, {"b", MRBBC_M_BINARY}, {"begin", MRBBC_M_RANGE_BEGIN}, {"end", MRBBC_M_RANGE_END},
  {"exclude_end?", MRBBC_M_RANGE_EXCLUDE}, {"last", MRBBC_M_LAST}, {"reverse", MRBBC_M_REVERSE},
  {"message", MRBBC_M_MESSAGE}, {"positive?", MRBBC_M_POSITIVE_P}, {"negative?", MRBBC_M_NEGATIVE_P},
  {"to_r", MRBBC_M_TO_R}, {"numerator", MRBBC_M_NUMERATOR}, {"denominator", MRBBC_M_DENOMINATOR},
  {"nonzero?", MRBBC_M_NONZERO_P}, {"to_a", MRBBC_M_TO_A}, {"valid_encoding?", MRBBC_M_VALID_ENCODING_P},
  {"encoding", MRBBC_M_ENCODING}, {"zero?", MRBBC_M_ZERO_P}, {"to_f", MRBBC_M_TO_F}, {"infinite?", MRBBC_M_INFINITE_P},
  {"-@", MRBBC_M_UMINUS}, {"nan?", MRBBC_M_NAN_P}, {"truncate", MRBBC_M_TRUNCATE}, {"clear", MRBBC_M_CLEAR},
  {"shift", MRBBC_M_SHIFT}, {"keys", MRBBC_M_KEYS}, {"values", MRBBC_M_VALUES}, {"sort", MRBBC_M_SORT},
  {"uniq", MRBBC_M_UNIQ}, {"even?", MRBBC_M_EVEN_P}, {"odd?", MRBBC_M_ODD_P}, {"chr", MRBBC_M_CHR}, {"min", MRBBC_M_MIN},
  {"flatten", MRBBC_M_FLATTEN}, {"compact", MRBBC_M_COMPACT}, {"chars", MRBBC_M_CHARS}, {"bytes", MRBBC_M_BYTES},
  {"+@", MRBBC_M_UPLUS}, {"count", MRBBC_M_COUNT}, {"hash", MRBBC_M_HASH}, {"to_int", MRBBC_M_TO_INT},
  {"ascii_only?", MRBBC_M_ASCII_ONLY_P}, {"succ", MRBBC_M_SUCC}, {"next", MRBBC_M_SUCC}, {"id2name", MRBBC_M_ID2NAME},
  {"ancestors", MRBBC_M_ANCESTORS}, {"sum", MRBBC_M_SUM}, {"tally", MRBBC_M_TALLY}, {"bit_length", MRBBC_M_BIT_LENGTH},
};
static const struct { const char *name; int op; } cx_binop_names[] = {
  {"+", MRBBC_OP_ADD}, {"-", MRBBC_OP_SUB}, {"*", MRBBC_OP_MUL}, {"/", MRBBC_OP_DIV}, {"<", MRBBC_OP_LT},
  {"<=", MRBBC_OP_LE}, {">", MRBBC_OP_GT}, {">=", MRBBC_OP_GE}, {"==", MRBBC_OP_EQ}, {"!=", MRBBC_OP_NEQ},
  {"**", MRBBC_OP_POW}, {"%", MRBBC_OP_MOD}, {"&", MRBBC_OP_AND}, {"|", MRBBC_OP_OR}, {"^", MRBBC_OP_XOR},
  {"<=>", MRBBC_OP_CMP}, {">>", MRBBC_OP_SHR},
};

/* a call of a runtime builtin by name: 1 with the result in *out, 0 when the name and count are none of these */
static VALUE cx_yield_to(VALUE blk, int argc, const VALUE *argv);
/* String#[]= with an Integer start (and an Integer length; 1 without): date's parse and strptime remove a matched part of the
 * String by it (f_aset2). The String must be ASCII (a character index is then a byte index); a Range index is not supported. */
static void cx_str_aset(VALUE str, int argc, const VALUE *argv) {
  rb_check_frozen(str);
  if (!FIXNUM_P(argv[0]) || (argc == 3 && !FIXNUM_P(argv[1])))
    rb_raise(rb_eNotImpError, "String#[]= with an index that is not an Integer is not in the mrbbc runtime");
  long n = RSTRING_LEN(str), beg = FIX2LONG(argv[0]), len = argc == 3 ? FIX2LONG(argv[1]) : 1;
  for (long i = 0; i < n; i++)
    if ((unsigned char)RSTRING_PTR(str)[i] >= 0x80)
      rb_raise(rb_eNotImpError, "String#[]= of a non-ASCII String is not in the mrbbc runtime");
  if (beg < 0) beg += n;
  if (beg < 0 || beg > n || len < 0) rb_raise(rb_eIndexError, "index %ld out of string", FIX2LONG(argv[0]));
  if (len > n - beg) len = n - beg;
  VALUE rep = argv[argc - 1];
  StringValue(rep);
  long rl = RSTRING_LEN(rep), nn = n - len + rl;
  char *tmp = ruby_xmalloc((size_t)nn + 1);
  memcpy(tmp, RSTRING_PTR(str), (size_t)beg);
  memcpy(tmp + beg, RSTRING_PTR(rep), (size_t)rl);
  memcpy(tmp + beg + rl, RSTRING_PTR(str) + beg + len, (size_t)(n - beg - len));
  MV s = mv(str);
  mrbbc_str_resize(&s, nn);
  memcpy(RSTRING_PTR(str), tmp, (size_t)nn);
  free(tmp);
}
static int cx_builtin(VALUE recv, const char *name, int argc, const VALUE *argv, VALUE *out) {
  MV dst, r = mv(recv);
  size_t i;
  if (tag(recv) == MRBBC_BLK && (strcmp(name, "call") == 0 || strcmp(name, "()") == 0 || strcmp(name, "yield") == 0 ||
                                 strcmp(name, "[]") == 0 || strcmp(name, "===") == 0)) {
    *out = cx_yield_to(recv, argc, argv);
    return 1;
  }
  /* the Hash#delete and String#[]= that date's C code calls by name (Hash#delete is the runtime's accessor; see cx_str_aset) */
  if (argc == 1 && tag(recv) == MRBBC_HASH && strcmp(name, "delete") == 0) {
    MV a = mv(argv[0]);
    mrbbc_acc_fn(&dst, &r, &a, 1, MRBBC_A_DELETE);
    *out = val(dst);
    return 1;
  }
  if ((argc == 2 || argc == 3) && tag(recv) == MRBBC_STR && strcmp(name, "[]=") == 0) {
    cx_str_aset(recv, argc, argv);
    *out = argv[argc - 1];
    return 1;
  }
  if (argc == 0) {
    if (strcmp(name, "floor") == 0) {
      VALUE rat_cls = rb_const_get(rb_cObject, rb_intern("Rational"));
      if (FIXNUM_P(recv) || tag(recv) == MRBBC_BIG || tag(recv) == MRBBC_FLT || tag(recv) == MRBBC_TIME ||
          rb_obj_is_kind_of(recv, rat_cls)) {
        mrbbc_floor(&dst, &r);
        *out = val(dst);
        return 1;
      }
    }
    for (i = 0; i < sizeof cx_send0_names / sizeof cx_send0_names[0]; i++)
      if (strcmp(name, cx_send0_names[i].name) == 0) {
        mrbbc_send0(&dst, &r, cx_send0_names[i].code);
        *out = val(dst);
        return 1;
      }
    return 0;
  }
  if (argc == 1) {
    MV a = mv(argv[0]);
    if (strcmp(name, "quo") == 0) {
      VALUE rat_cls = rb_const_get(rb_cObject, rb_intern("Rational"));
      if (rb_obj_is_kind_of(recv, rat_cls)) {
        mrbbc_binop(MRBBC_OP_DIV, &dst, &r, &a);
        *out = val(dst);
        return 1;
      }
      if (FIXNUM_P(recv) || tag(recv) == MRBBC_BIG || tag(recv) == MRBBC_FLT) {
        *out = rb_Rational(recv, argv[0]);
        return 1;
      }
    }
    if (strcmp(name, "coerce") == 0) {
      VALUE rat_cls = rb_const_get(rb_cObject, rb_intern("Rational"));
      if (rb_obj_is_kind_of(recv, rat_cls)) {
        VALUE pair[2] = {rb_Rational(argv[0], INT2FIX(1)), recv};
        *out = rb_ary_new_from_values(2, pair);
        return 1;
      }
    }
    if (strcmp(name, "div") == 0) {
      VALUE rat_cls = rb_const_get(rb_cObject, rb_intern("Rational"));
      if (rb_obj_is_kind_of(recv, rat_cls)) {
        MV q;
        mrbbc_binop(MRBBC_OP_DIV, &q, &r, &a);
        mrbbc_floor(&dst, &q);
        *out = val(dst);
        return 1;
      }
    }
    for (i = 0; i < sizeof cx_binop_names / sizeof cx_binop_names[0]; i++)
      if (strcmp(name, cx_binop_names[i].name) == 0) {
        if ((tag(recv) == MRBBC_INT || tag(recv) == MRBBC_FLT) && tag(argv[0]) == MRBBC_OBJ) {
          /* a number with an object operand (date's Rational): the coerce protocol, the pair a.coerce(b) gives, x.op(y) */
          VALUE pair = rb_funcall(argv[0], rb_intern("coerce"), 1, recv);
          *out = rb_funcall(RARRAY_AREF(pair, 0), rb_intern(name), 1, RARRAY_AREF(pair, 1));
          return 1;
        }
        mrbbc_binop(cx_binop_names[i].op, &dst, &r, &a);
        *out = val(dst);
        return 1;
      }
    if (strcmp(name, "[]") == 0) {
      mrbbc_getidx(&dst, &r, &a);
      *out = val(dst);
      return 1;
    }
    if (strcmp(name, "eql?") == 0) {
      mrbbc_eql(&dst, &r, &a);
      *out = val(dst);
      return 1;
    }
    if (strcmp(name, "equal?") == 0) {
      *out = recv == argv[0] ? Qtrue : Qfalse;
      return 1;
    }
    if (strcmp(name, "is_a?") == 0 || strcmp(name, "kind_of?") == 0) {
      *out = rb_obj_is_kind_of(recv, argv[0]);
      return 1;
    }
    if (strcmp(name, "instance_of?") == 0) {
      *out = rb_obj_is_instance_of(recv, argv[0]);
      return 1;
    }
    if (strcmp(name, "respond_to?") == 0) {
      *out = rb_respond_to(recv, rb_to_id(argv[0])) ? Qtrue : Qfalse;
      return 1;
    }
    if (strcmp(name, "<<") == 0 && tag(recv) == MRBBC_ARY) {
      mrbbc_ary_push(&r, &a);
      *out = recv;
      return 1;
    }
    if ((strcmp(name, "<<") == 0 || strcmp(name, "concat") == 0) && tag(recv) == MRBBC_STR && tag(argv[0]) == MRBBC_STR) {
      *out = rb_str_append(recv, argv[0]);
      return 1;
    }
    if (strcmp(name, "include?") == 0 && (tag(recv) == MRBBC_STR || tag(recv) == MRBBC_ARY)) {
      mrbbc_str_one(&dst, &r, &a, MRBBC_S_INCLUDE);
      *out = val(dst);
      return 1;
    }
    if (strcmp(name, "push") == 0 && tag(recv) == MRBBC_ARY) {
      mrbbc_ary_push(&r, &a);
      *out = recv;
      return 1;
    }
    if (strcmp(name, "key?") == 0 || strcmp(name, "has_key?") == 0 || strcmp(name, "include?") == 0 ||
        strcmp(name, "member?") == 0) {
      if (tag(recv) == MRBBC_HASH) {
        mrbbc_hash_has_key(&dst, &r, &a);
        *out = val(dst);
        return 1;
      }
    }
    return 0;
  }
  if (argc == 2 && strcmp(name, "[]=") == 0) {
    MV k = mv(argv[0]), v = mv(argv[1]);
    mrbbc_setidx(&r, &k, &v);
    *out = argv[1];
    return 1;
  }
  return 0;
}

/* the call: a program or native method of the receiver, else a builtin this layer reaches by name (cx_builtin), else the
 * program's dispatcher __nfcx_cruby_send (gen_send.rb writes it for the names an extension calls), else NoMethodError */
/* rb_iterate's block, for the first call its function makes; cx_pass_sp is rb_iterate's frame: a block left there by a
 * function that raised before its call is dropped by the next call outside that frame */
static VALUE cx_pass_blk = Qnil;
static void *cx_pass_sp;
static VALUE cx_require_value(VALUE feature) { return rb_require(StringValueCStr(feature)); }
static VALUE cx_call(VALUE recv, ID mid, int argc, const VALUE *argv, VALUE blk) {
  const char *name = rb_id2name(mid);
  if (!NIL_P(cx_pass_blk)) {
    char here;
    if (NIL_P(blk) && &here < (char *)cx_pass_sp) blk = cx_pass_blk;
    cx_pass_blk = Qnil;
  }
  int depth = cx_frame_n;
  MV r = mv(recv), ret, b = mv(blk);
  int id = mrbbc_find_any(&r, name, argc, 0);
  if (id >= 0) {
    MV *vec = alloca(sizeof(MV) * (size_t)(argc + 2));
    vec[0] = r;
    for (int i = 0; i < argc; i++) vec[i + 1] = mv(argv[i]);
    mrbbc_user_call(id, &ret, vec, &b, argc);
    cx_frame_n = depth < cx_frame_n ? depth : cx_frame_n;
    cx_check_unwind();
    return val(ret);
  }
  /* Kernel#require, private, so C calls it on any receiver (openssl's: on nil) */
  if (argc == 1 && strcmp(name, "require") == 0) return cx_require_value(argv[0]);
  VALUE out;
  if (NIL_P(blk) && cx_builtin(recv, name, argc, argv, &out)) {
    cx_check_unwind();
    return out;
  }
  MV main;
  mrbbc_main_object(&main);
  id = mrbbc_find_any(&main, "__nfcx_cruby_send", 3, 0);
  if (id >= 0) {
    MV vec[4];
    vec[0] = main;
    vec[1] = r;
    vec[2] = mv(rb_id2sym(mid));
    vec[3] = mv(rb_ary_new_from_values(argc, argv));
    mrbbc_user_call(id, &ret, vec, &b, 3);
    cx_frame_n = depth < cx_frame_n ? depth : cx_frame_n;
    cx_check_unwind();
    if (val(ret) != rb_id2sym(rb_intern("__nfcx_cruby_nosend__"))) return val(ret);
  }
  /* a core method that the closed world's prelude has (def __super__NAME) */
  if (strlen(name) < 100 && strncmp(name, "__super__", 9) != 0) {
    char own[112];
    snprintf(own, sizeof own, "__super__%s", name);
    if (mrbbc_find_any(&r, own, argc, 0) >= 0) return cx_call(recv, rb_intern(own), argc, argv, blk);
  }
  mrbbc_no_method(&r, name);
}
VALUE rb_funcallv(VALUE recv, ID mid, int argc, const VALUE *argv) { return cx_call(recv, mid, argc, argv, Qnil); }
VALUE rb_funcall2(VALUE recv, ID mid, int argc, const VALUE *argv) { return rb_funcallv(recv, mid, argc, argv); }
VALUE rb_funcall3(VALUE recv, ID mid, int argc, const VALUE *argv) { return rb_funcallv(recv, mid, argc, argv); }
VALUE rb_funcallv_public(VALUE recv, ID mid, int argc, const VALUE *argv) { return rb_funcallv(recv, mid, argc, argv); }
VALUE rb_funcallv_kw(VALUE recv, ID mid, int argc, const VALUE *argv, int kw_splat) {
  (void)kw_splat;
  return rb_funcallv(recv, mid, argc, argv);
}
VALUE rb_funcall(VALUE recv, ID mid, int n, ...) {
  VALUE *args = alloca(sizeof(VALUE) * (size_t)(n > 0 ? n : 1));
  va_list ap;
  va_start(ap, n);
  for (int i = 0; i < n; i++) args[i] = va_arg(ap, VALUE);
  va_end(ap);
  return rb_funcallv(recv, mid, n, args);
}
/* rb_apply: the arguments are an Array (the layer's Array is the runtime's, so its elements are read by index) */
VALUE rb_apply(VALUE recv, ID mid, VALUE args) {
  long n = RARRAY_LEN(args);
  VALUE *argv = alloca(sizeof(VALUE) * (size_t)(n > 0 ? n : 1));
  for (long i = 0; i < n; i++) argv[i] = rb_ary_entry(args, i);
  return rb_funcallv(recv, mid, (int)n, argv);
}
VALUE rb_funcall_with_block(VALUE recv, ID mid, int argc, const VALUE *argv, VALUE procval) {
  return cx_call(recv, mid, argc, argv, procval);
}
VALUE rb_funcall_passing_block(VALUE recv, ID mid, int argc, const VALUE *argv) {
  cx_frame *f = cx_top();
  /* rb_iterate's block first: rb_iterate(rb_each, obj, ...) passes it on this way */
  char here;
  return cx_call(recv, mid, argc, argv, !NIL_P(cx_pass_blk) && &here < (char *)cx_pass_sp ? Qnil : f ? f->blk : Qnil);
}
/* super of the C method that is running, with its block: the next method of the name after the class that has it */
VALUE rb_call_super(int argc, const VALUE *argv) {
  cx_frame *f = cx_top();
  if (f == NULL) rb_raise(rb_eRuntimeError, "super called outside of method");
  int depth = cx_frame_n;
  cx_method *m = &cx_methods[f->method];
  MV self = mv(f->self), target = mv(m->target), b = mv(f->blk), ret;
  MV *vec = alloca(sizeof(MV) * (size_t)(argc + 2));
  vec[0] = self;
  for (int i = 0; i < argc; i++) vec[i + 1] = mv(argv[i]);
  int id = mrbbc_find_super_of(&self, &target, m->singleton, rb_id2name(m->mid), argc, 0);
  if (id >= 0) mrbbc_user_call(id, &ret, vec, &b, argc);
  else mrbbc_super_builtin_blk(&ret, vec, argc, 0, &b);
  cx_frame_n = depth < cx_frame_n ? depth : cx_frame_n;
  cx_check_unwind();
  return val(ret);
}
VALUE rb_call_super_kw(int argc, const VALUE *argv, int kw_splat) {
  (void)kw_splat;
  return rb_call_super(argc, argv);
}
/* (every name is taken as a Symbol that exists: the callers only choose between a Symbol and a String of the same name) */
VALUE rb_check_symbol_cstr(const char *ptr, long len, rb_encoding *enc) {
  (void)enc;
  return rb_id2sym(rb_intern2(ptr, len));
}
VALUE rb_mod_ancestors(VALUE mod) { return rb_funcall(mod, rb_intern("ancestors"), 0); }
VALUE rb_obj_method(VALUE obj, VALUE mid) { return rb_funcall(obj, rb_intern("method"), 1, mid); }
void rb_gc_adjust_memory_usage(ssize_t diff) { (void)diff; }
int rb_locale_encindex(void) { return rb_utf8_encindex(); }
/* IO#wait on the descriptor: the events that are ready, or false when the timeout (nil: none) passes first (an error or a hangup makes
 * those asked for ready: the read or the write reports it) */
VALUE rb_io_wait(VALUE io, VALUE events, VALUE timeout) {
  int wanted = NUM2INT(events), ms = -1, n;
  struct pollfd p = {rb_io_descriptor(io), 0, 0};
  if (wanted & RUBY_IO_READABLE) p.events |= POLLIN;
  if (wanted & RUBY_IO_PRIORITY) p.events |= POLLPRI;
  if (wanted & RUBY_IO_WRITABLE) p.events |= POLLOUT;
  if (!NIL_P(timeout)) ms = (int)(NUM2DBL(timeout) * 1000);
  do n = poll(&p, 1, ms);
  while (n < 0 && errno == EINTR);
  if (n < 0) rb_raise(rb_eIOError, "poll: %s", strerror(errno));
  if (n == 0) return Qfalse;
  n = 0;
  if (p.revents & POLLIN) n |= RUBY_IO_READABLE;
  if (p.revents & POLLPRI) n |= RUBY_IO_PRIORITY;
  if (p.revents & POLLOUT) n |= RUBY_IO_WRITABLE;
  if (p.revents & ~(POLLIN | POLLPRI | POLLOUT)) n |= wanted;
  return INT2NUM(n & wanted);
}
VALUE rb_current_receiver(void) {
  cx_frame *f = cx_top();
  if (f == NULL) rb_raise(rb_eRuntimeError, "no self, no life");
  return f->self;
}
ID rb_frame_this_func(void) {
  cx_frame *f = cx_top();
  return f ? f->mid : 0;
}
ID rb_frame_callee(void) { return rb_frame_this_func(); }
int rb_block_given_p(void) {
  cx_frame *f = cx_top();
  return f != NULL && !NIL_P(f->blk);
}
void rb_need_block(void) {
  if (!rb_block_given_p()) rb_raise(rb_eLocalJumpError, "no block given (yield)");
}
VALUE rb_block_proc(void) {
  cx_frame *f = cx_top();
  if (f == NULL || NIL_P(f->blk)) rb_raise(rb_eArgError, "tried to create Proc object without a block");
  return f->blk;
}
VALUE rb_block_lambda(void) { return rb_block_proc(); }
/* the runtime has no instance_eval */
VALUE rb_obj_instance_eval(int argc, const VALUE *argv, VALUE self) {
  (void)argc; (void)argv; (void)self;
  rb_raise(rb_eNotImpError, "instance_eval is not in the mrbbc runtime");
}
int rb_proc_arity(VALUE proc) { return NUM2INT(rb_funcall(proc, rb_intern("arity"), 0)); }
static VALUE cx_yield_to(VALUE blk, int argc, const VALUE *argv) {
  if (NIL_P(blk)) rb_raise(rb_eLocalJumpError, "no block given (yield)");
  int depth = cx_frame_n;
  MV ret, b = mv(blk);
  MV *vec = alloca(sizeof(MV) * (size_t)(argc + 1));
  mrbbc_set_nil(&vec[0]);
  for (int i = 0; i < argc; i++) vec[i + 1] = mv(argv[i]);
  mrbbc_yield(&ret, &b, vec, argc);
  cx_frame_n = depth < cx_frame_n ? depth : cx_frame_n;
  cx_check_unwind();
  return val(ret);
}
static VALUE cx_block(void) {
  cx_frame *f = cx_top();
  return f ? f->blk : Qnil;
}
VALUE rb_yield(VALUE v) {
  if (v == Qundef) return cx_yield_to(cx_block(), 0, NULL);
  return cx_yield_to(cx_block(), 1, &v);
}
VALUE rb_yield_values2(int argc, const VALUE *argv) { return cx_yield_to(cx_block(), argc, argv); }
VALUE rb_yield_values(int n, ...) {
  VALUE *args = alloca(sizeof(VALUE) * (size_t)(n > 0 ? n : 1));
  va_list ap;
  va_start(ap, n);
  for (int i = 0; i < n; i++) args[i] = va_arg(ap, VALUE);
  va_end(ap);
  return cx_yield_to(cx_block(), n, args);
}
VALUE rb_yield_splat(VALUE args) {
  args = rb_ary_to_ary(args);
  return cx_yield_to(cx_block(), (int)RARRAY_LEN(args), RARRAY_CONST_PTR(args));
}
VALUE rb_proc_call(VALUE proc, VALUE args) {
  args = rb_ary_to_ary(args);
  return cx_yield_to(proc, (int)RARRAY_LEN(args), RARRAY_CONST_PTR(args));
}
VALUE rb_proc_call_with_block(VALUE proc, int argc, const VALUE *argv, VALUE passed) {
  if (!NIL_P(passed)) return cx_call(proc, rb_intern("call"), argc, argv, passed);
  return cx_yield_to(proc, argc, argv);
}
VALUE rb_obj_is_proc(VALUE v) { return tag(v) == MRBBC_BLK ? Qtrue : Qfalse; }
VALUE rb_obj_is_method(VALUE v) { return RTEST(rb_obj_is_kind_of(v, rb_cMethod)) ? Qtrue : Qfalse; }
/* Blocks made of C functions (rb_proc_new, rb_block_call, rb_iterate): a runtime block (mrbbc_cblock) whose value is a
 * foreign box of the function and its data. The data is often not a VALUE (a C pointer cast to one), so the box marks it
 * only when it is the address of an object (rb_gc_mark_maybe). */
typedef struct cx_cfn {
  rb_block_call_func_t fn;
  VALUE data;
} cx_cfn;
static const char cx_cfn_domain = 0;
static void cx_cfn_mark(void *p) { rb_gc_mark_maybe(((cx_cfn *)p)->data); }
static void cx_cblock_fn(MV *ret, const MV *blk, MV *argv, long argc, const MV *passed) {
  MV box;
  mrbbc_cblock_data(&box, blk);
  cx_cfn *c = mrbbc_foreign_data(&box, &cx_cfn_domain);
  VALUE *args = alloca(sizeof(VALUE) * (size_t)(argc + 1));
  for (long i = 0; i < argc; i++) args[i] = val(argv[i + 1]);
  /* the function's own boundary: a pending break out of a Ruby block it yields to ends the function here, and the runtime's
   * caller (the iterator that yielded) sees the unwind still pending */
  char here;
  cx_prune(&here + 1);
  int depth = cx_frame_n, jdepth = cx_jump_n;
  jmp_buf jb;
  volatile VALUE r = Qnil;
  cx_jump_push(&jb, &here);
  if (setjmp(jb) == 0) r = c->fn(argc > 0 ? args[0] : Qnil, c->data, (int)argc, args, val(*passed));
  cx_jump_n = jdepth;
  cx_frame_n = depth;
  *ret = mv(r);
}
static VALUE cx_cblock_new(rb_block_call_func_t fn, VALUE data, int lambda) {
  cx_cfn *c = malloc(sizeof *c);
  if (c == NULL) rb_memerror();
  c->fn = fn;
  c->data = data;
  MV box, blk;
  mrbbc_foreign_new_marked(&box, &cx_cfn_domain, c, free, cx_cfn_mark);
  mrbbc_cblock(&blk, cx_cblock_fn, &box, lambda);
  return val(blk);
}
VALUE rb_proc_new(rb_block_call_func_t func, VALUE v) { return cx_cblock_new(func, v, 0); }

/* rb_iter_break: a throw to the catch of the innermost rb_block_call (a new Object as the tag, as the runtime's catch takes
 * any value); the tags are dropped as the frames of the stack that pushed them are left (by address, as cx_prune) */
typedef struct cx_iter { VALUE tag; void *sp; } cx_iter;
static cx_iter cx_iters[256];
static int cx_iter_n;
typedef struct cx_bcall {
  VALUE obj, blk;
  ID mid;
  int argc;
  const VALUE *argv;
} cx_bcall;
static VALUE cx_bcall_body(RB_BLOCK_CALL_FUNC_ARGLIST(tag, data)) {
  (void)tag; (void)argc; (void)argv; (void)blockarg;
  cx_bcall *b = (cx_bcall *)data;
  return cx_call(b->obj, b->mid, b->argc, b->argv, b->blk);
}
VALUE rb_block_call(VALUE obj, ID mid, int argc, const VALUE *argv, rb_block_call_func_t bl_proc, VALUE data2) {
  if (bl_proc == NULL) return rb_funcall_passing_block(obj, mid, argc, argv);
  volatile VALUE blk = cx_cblock_new(bl_proc, data2, 0);
  cx_bcall b = {obj, blk, mid, argc, argv};
  volatile VALUE body = cx_cblock_new(cx_bcall_body, (VALUE)&b, 0);
  volatile VALUE tag = rb_obj_alloc(rb_cObject);
  char here;
  while (cx_iter_n > 0 && (char *)cx_iters[cx_iter_n - 1].sp < &here) cx_iter_n--;
  if (cx_iter_n >= (int)(sizeof cx_iters / sizeof cx_iters[0])) rb_raise(rb_eSysStackError, "C iterations nested too deeply");
  int depth = cx_iter_n;
  cx_iters[cx_iter_n].tag = tag;
  cx_iters[cx_iter_n].sp = &here;
  cx_iter_n++;
  MV dst, t = mv(tag), bd = mv(body);
  mrbbc_catch(&dst, &t, 1, &bd);
  cx_iter_n = depth;
  cx_check_unwind();
  RB_GC_GUARD(blk);
  return val(dst);
}
VALUE rb_block_call_kw(VALUE obj, ID mid, int argc, const VALUE *argv, rb_block_call_func_t bl_proc, VALUE data2, int kw_splat) {
  (void)kw_splat;
  return rb_block_call(obj, mid, argc, argv, bl_proc, data2);
}
VALUE rb_iterate(VALUE (*it_proc)(VALUE), VALUE data1, rb_block_call_func_t bl_proc, VALUE data2) {
  volatile VALUE blk = cx_cblock_new(bl_proc, data2, 0);
  char here;
  cx_pass_blk = blk;
  cx_pass_sp = &here;
  VALUE r = it_proc(data1);
  cx_pass_blk = Qnil;
  RB_GC_GUARD(blk);
  return r;
}
void rb_iter_break_value(VALUE v) {
  char here;
  while (cx_iter_n > 0 && (char *)cx_iters[cx_iter_n - 1].sp < &here) cx_iter_n--;
  if (cx_iter_n == 0) rb_raise(rb_eLocalJumpError, "break from proc-closure");
  MV t = mv(cx_iters[cx_iter_n - 1].tag), v2 = mv(v);
  mrbbc_throw(&t, 2, &v2);
  abort();
}
void rb_iter_break(void) { rb_iter_break_value(Qnil); }

/* catch and throw: the runtime's (a block made of the C function is the catch's block) */
VALUE rb_catch_obj(VALUE tag, rb_block_call_func_t func, VALUE data) {
  volatile VALUE body = cx_cblock_new(func, data, 0);
  MV dst, t = mv(tag), bd = mv(body);
  mrbbc_catch(&dst, &t, 1, &bd);
  cx_check_unwind();
  return val(dst);
}
VALUE rb_catch(const char *tag, rb_block_call_func_t func, VALUE data) { return rb_catch_obj(rb_id2sym(rb_intern(tag)), func, data); }
void rb_throw_obj(VALUE tag, VALUE v) {
  MV t = mv(tag), v2 = mv(v);
  mrbbc_throw(&t, 2, &v2);
  abort();
}
void rb_throw(const char *tag, VALUE v) { rb_throw_obj(rb_id2sym(rb_intern(tag)), v); }
VALUE rb_each(VALUE obj) { return rb_funcall_passing_block(obj, rb_intern("each"), 0, NULL); }
/* The literals the extensions evaluate are compiled with the program (gen_send.rb's __nfcx_cruby_eval); any other source
 * would need a compiler at run time */
VALUE rb_eval_string(const char *src) {
  MV main, ret, none;
  mrbbc_main_object(&main);
  int id = mrbbc_find_any(&main, "__nfcx_cruby_eval", 1, 0);
  if (id >= 0) {
    MV vec[2];
    vec[0] = main;
    vec[1] = mv(rb_utf8_str_new_cstr(src));
    none = mv(Qnil);
    mrbbc_user_call(id, &ret, vec, &none, 1);
    cx_check_unwind();
    if (val(ret) != rb_id2sym(rb_intern("__nfcx_cruby_nosend__"))) return val(ret);
  }
  rb_raise(rb_eNotImpError, "rb_eval_string of a source that is not a literal of the extension: a closed mrbbc program has no compiler");
}

/* ---- arguments ---- */
void rb_error_arity(int argc, int min, int max) {
  if (min == max) rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected %d)", argc, min);
  if (max == -1) rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected %d+)", argc, min);
  rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected %d..%d)", argc, min, max);
}
int rb_keyword_given_p(void) { return 0; }
/* rb_scan_args's format: leading mandatory and optional counts, '*' rest, trailing mandatory count, ':' keywords (a last
 * Hash argument), '&' block */
static int cx_scan_args(int argc, const VALUE *argv, const char *fmt, va_list ap) {
  const char *p = fmt;
  int n_lead = 0, n_opt = 0, rest = 0, n_trail = 0, kw = 0, blk = 0;
  if (ISDIGIT(*p)) n_lead = *p++ - '0';
  if (ISDIGIT(*p)) n_opt = *p++ - '0';
  if (*p == '*') { rest = 1; p++; }
  if (ISDIGIT(*p)) n_trail = *p++ - '0';
  if (*p == ':') { kw = 1; p++; }
  if (*p == '&') { blk = 1; p++; }
  if (*p != '\0') rb_raise(rb_eArgError, "bad scan arg format: %s", fmt);
  VALUE hash = Qnil;
  if (kw && argc > n_lead + n_trail && RB_TYPE_P(argv[argc - 1], T_HASH)) {
    hash = argv[argc - 1];
    argc--;
  }
  if (argc < n_lead + n_trail || (!rest && argc > n_lead + n_opt + n_trail))
    rb_error_arity(argc, n_lead + n_trail, rest ? -1 : n_lead + n_opt + n_trail);
  int i = 0;
  for (int k = 0; k < n_lead; k++, i++) {
    VALUE *v = va_arg(ap, VALUE *);
    if (v) *v = argv[i];
  }
  int avail_opt = argc - n_lead - n_trail;
  for (int k = 0; k < n_opt; k++) {
    VALUE *v = va_arg(ap, VALUE *);
    if (k < avail_opt) {
      if (v) *v = argv[i];
      i++;
    } else if (v) {
      *v = Qnil;
    }
  }
  if (rest) {
    VALUE *v = va_arg(ap, VALUE *);
    int n = argc - i - n_trail;
    if (n < 0) n = 0;
    if (v) *v = rb_ary_new_from_values(n, argv + i);
    i += n;
  }
  for (int k = 0; k < n_trail; k++, i++) {
    VALUE *v = va_arg(ap, VALUE *);
    if (v) *v = argv[i];
  }
  if (kw) {
    VALUE *v = va_arg(ap, VALUE *);
    if (v) *v = hash;
  }
  if (blk) {
    VALUE *v = va_arg(ap, VALUE *);
    if (v) *v = cx_block();
  }
  return argc;
}
int rb_scan_args(int argc, const VALUE *argv, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = cx_scan_args(argc, argv, fmt, ap);
  va_end(ap);
  return r;
}
int rb_scan_args_kw(int kw_splat, int argc, const VALUE *argv, const char *fmt, ...) {
  (void)kw_splat;
  va_list ap;
  va_start(ap, fmt);
  int r = cx_scan_args(argc, argv, fmt, ap);
  va_end(ap);
  return r;
}
int rb_get_kwargs(VALUE hash, const ID *table, int required, int optional, VALUE *values) {
  int rest = optional < 0, nopt = optional < 0 ? -1 - optional : optional, found = 0;
  for (int i = 0; i < required + nopt; i++) {
    VALUE key = rb_id2sym(table[i]);
    if (!NIL_P(hash) && RTEST(rb_hash_has_key(hash, key))) {
      if (values) values[i] = rb_hash_lookup(hash, key);
      found++;
    } else if (i < required) {
      rb_raise(rb_eArgError, "missing keyword: :%s", rb_id2name(table[i]));
    } else if (values) {
      values[i] = Qundef;
    }
  }
  if (!rest && !NIL_P(hash) && (long)RHASH_SIZE(hash) > found) {
    VALUE keys = rb_hash_keys(hash);
    for (long k = 0; k < RARRAY_LEN(keys); k++) {
      VALUE key = RARRAY_AREF(keys, k);
      int known = 0;
      for (int i = 0; i < required + nopt; i++)
        if (SYMBOL_P(key) && rb_sym2id(key) == table[i]) known = 1;
      if (!known) rb_raise(rb_eArgError, "unknown keyword: %" PRIsVALUE, rb_inspect(key));
    }
  }
  return found;
}

/* ---- errors ---- */
/* the formatter of rb_raise, rb_sprintf and rb_warn: printf's conversions, and PRIsVALUE ("%li\v"): the value's to_s, or
 * with the '+' flag its inspect */
VALUE rb_vsprintf(const char *fmt, va_list ap) {
  VALUE out = rb_utf8_str_new(NULL, 0);
  const char *p = fmt;
  while (*p) {
    const char *q = strchr(p, '%');
    if (q == NULL) {
      rb_str_cat_cstr(out, p);
      break;
    }
    rb_str_cat(out, p, q - p);
    char spec[64];
    size_t k = 0;
    spec[k++] = *q++;
    int plus = 0;
    while (*q && strchr("-+ #0", *q)) {
      if (*q == '+') plus = 1;
      if (k < sizeof spec - 8) spec[k++] = *q;
      q++;
    }
    while (*q && (ISDIGIT(*q) || *q == '.' || *q == '*')) {
      if (*q == '*') {
        k += (size_t)snprintf(spec + k, sizeof spec - k, "%d", va_arg(ap, int));
      } else if (k < sizeof spec - 8) {
        spec[k++] = *q;
      }
      q++;
    }
    char len[3] = {0};
    int ln = 0;
    while (*q && strchr("hlLqjzt", *q) && ln < 2) len[ln++] = *q++;
    char conv = *q ? *q++ : '\0';
    if (conv == 'i' && strcmp(len, "l") == 0 && *q == '\v') {
      q++;
      VALUE v = va_arg(ap, VALUE);
      VALUE s = plus ? rb_inspect(v) : rb_obj_as_string(v);
      rb_str_append(out, s);
      p = q;
      continue;
    }
    for (int i = 0; i < ln; i++) spec[k++] = len[i];
    spec[k++] = conv;
    spec[k] = '\0';
    char buf[512];
    int n = 0;
    switch (conv) {
      case '%': n = snprintf(buf, sizeof buf, "%%"); break;
      case 'c': n = snprintf(buf, sizeof buf, spec, va_arg(ap, int)); break;
      case 's': {
        const char *s = va_arg(ap, const char *);
        if (s == NULL) s = "(null)";
        if (strcmp(spec, "%s") == 0) {
          rb_str_cat_cstr(out, s);
          p = q;
          continue;
        }
        n = snprintf(buf, sizeof buf, spec, s);
        break;
      }
      case 'p': n = snprintf(buf, sizeof buf, spec, va_arg(ap, void *)); break;
      case 'd': case 'i': case 'o': case 'u': case 'x': case 'X':
        if (strcmp(len, "ll") == 0 || strcmp(len, "q") == 0) n = snprintf(buf, sizeof buf, spec, va_arg(ap, long long));
        else if (len[0] == 'l' || len[0] == 'z' || len[0] == 'j' || len[0] == 't') n = snprintf(buf, sizeof buf, spec, va_arg(ap, long));
        else n = snprintf(buf, sizeof buf, spec, va_arg(ap, int));
        break;
      case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A':
        n = snprintf(buf, sizeof buf, spec, va_arg(ap, double));
        break;
      default: rb_raise(rb_eArgError, "malformed format string - %%%c", conv);
    }
    if (n > 0) rb_str_cat(out, buf, n < (int)sizeof buf ? n : (int)sizeof buf - 1);
    p = q;
  }
  return out;
}
VALUE rb_sprintf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  VALUE s = rb_vsprintf(fmt, ap);
  va_end(ap);
  return s;
}
VALUE rb_str_vcatf(VALUE str, const char *fmt, va_list ap) { return rb_str_append(str, rb_vsprintf(fmt, ap)); }
VALUE rb_str_catf(VALUE str, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  rb_str_vcatf(str, fmt, ap);
  va_end(ap);
  return str;
}
/* an exception object: the class's own initialize when the program or an extension defines one, else the runtime's form
 * (an instance whose message is its "mesg" ivar, as raise makes it) */
VALUE rb_exc_new_str(VALUE klass, VALUE str) {
  StringValue(str);
  MV obj, k = mv(klass);
  mrbbc_alloc(&obj, &k);
  if (mrbbc_find_any(&obj, "initialize", 1, 0) >= 0) {
    rb_funcallv(val(obj), rb_intern("initialize"), 1, &str);
    return val(obj);
  }
  MV m = mv(str);
  mrbbc_setiv(&obj, "mesg", &m);
  return val(obj);
}
VALUE rb_exc_new(VALUE klass, const char *ptr, long len) { return rb_exc_new_str(klass, rb_utf8_str_new(ptr, len)); }
VALUE rb_exc_new_cstr(VALUE klass, const char *s) { return rb_exc_new_str(klass, rb_utf8_str_new_cstr(s)); }
void rb_exc_raise(VALUE exc) {
  MV e = mv(exc), nil;
  mrbbc_set_nil(&nil);
  mrbbc_raise_call(&e, 1, &nil);
  abort();
}
void rb_raise(VALUE klass, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  VALUE msg = rb_vsprintf(fmt, ap);
  va_end(ap);
  if (tag(klass) != MRBBC_CLS) mrbbc_raise("TypeError", "exception class/object expected");
  MV k = mv(klass), m = mv(msg);
  mrbbc_raise_call(&k, 2, &m);
  abort();
}
void rb_fatal(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  VALUE msg = rb_vsprintf(fmt, ap);
  va_end(ap);
  fprintf(stderr, "[FATAL] %s\n", RSTRING_PTR(msg));
  abort();
}
void rb_bug(const char *fmt, ...) {
  va_list ap;
  char buf[512];
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  fprintf(stderr, "[BUG] %s\n", buf);
  abort();
}
void rb_notimplement(void) {
  cx_frame *f = cx_top();
  rb_raise(rb_eNotImpError, "%s() function is unimplemented on this machine", f ? rb_id2name(f->mid) : "?");
}
static const char *cx_errno_name(int e) {
  switch (e) {
    case ENOENT: return "ENOENT";
    case EACCES: return "EACCES";
    case EEXIST: return "EEXIST";
    case EINVAL: return "EINVAL";
    case EBADF: return "EBADF";
    case EAGAIN: return "EAGAIN";
    case EPIPE: return "EPIPE";
    case ENOTDIR: return "ENOTDIR";
    case EISDIR: return "EISDIR";
    case ENOMEM: return "ENOMEM";
    case EINTR: return "EINTR";
    case EIO: return "EIO";
    case EPERM: return "EPERM";
    case ERANGE: return "ERANGE";
    case EDOM: return "EDOM";
    default: return NULL;
  }
}
/* Errno::X for the number (SystemCallError when the program has no such class), with strerror's message */
VALUE rb_syserr_new(int err, const char *msg) {
  const char *n = cx_errno_name(err);
  char cls[64];
  VALUE k = Qnil;
  if (n != NULL) {
    snprintf(cls, sizeof cls, "Errno::%s", n);
    if (mrbbc_const_defined(cls)) k = cx_const_or_nil(cls);
  }
  if (NIL_P(k)) k = NIL_P(rb_eSystemCallError) ? rb_eRuntimeError : rb_eSystemCallError;
  VALUE text = rb_utf8_str_new_cstr(strerror(err));
  if (msg) { rb_str_cat2(text, " - "); rb_str_cat2(text, msg); }
  return rb_exc_new_str(k, text);
}
void rb_syserr_fail(int err, const char *msg) { rb_exc_raise(rb_syserr_new(err, msg)); }
int rb_during_gc(void) { return 0; }
/* (the descriptor's open mode is the runtime's to check; a closed IO raises here) */
void rb_io_check_readable(VALUE io) { (void)rb_io_descriptor(io); }
void rb_io_check_writable(VALUE io) { (void)rb_io_descriptor(io); }
void rb_sys_fail(const char *msg) { rb_syserr_fail(errno, msg); }
void rb_sys_fail_str(VALUE msg) { rb_syserr_fail(errno, NIL_P(msg) ? NULL : StringValueCStr(msg)); }
void rb_syserr_fail_str(int err, VALUE msg) { rb_syserr_fail(err, NIL_P(msg) ? NULL : StringValueCStr(msg)); }
void rb_mod_sys_fail(VALUE mod, const char *msg) {
  (void)mod;
  rb_sys_fail(msg);
}
void rb_invalid_str(const char *str, const char *type) { rb_raise(rb_eArgError, "invalid value for %s: %s", type, str); }
void rb_frozen_error_raise(VALUE recv, const char *fmt, ...) {
  (void)recv;
  va_list ap;
  va_start(ap, fmt);
  VALUE msg = rb_vsprintf(fmt, ap);
  va_end(ap);
  rb_exc_raise(rb_exc_new_str(rb_eFrozenError, msg));
}
void rb_name_error(ID id, const char *fmt, ...) {
  (void)id;
  va_list ap;
  va_start(ap, fmt);
  VALUE msg = rb_vsprintf(fmt, ap);
  va_end(ap);
  rb_exc_raise(rb_exc_new_str(rb_eNameError, msg));
}
static VALUE cx_verbose = Qfalse, cx_debug = Qfalse;
VALUE *rb_cx_verbose(void) { return &cx_verbose; }
VALUE *rb_cx_debug(void) { return &cx_debug; }
void rb_warn(const char *fmt, ...) {
  if (NIL_P(cx_verbose)) return;
  va_list ap;
  va_start(ap, fmt);
  VALUE msg = rb_vsprintf(fmt, ap);
  va_end(ap);
  fflush(stdout);
  fprintf(stderr, "warning: %s\n", RSTRING_PTR(msg));
}
void rb_warning(const char *fmt, ...) {
  if (!RTEST(cx_verbose)) return;
  va_list ap;
  va_start(ap, fmt);
  VALUE msg = rb_vsprintf(fmt, ap);
  va_end(ap);
  fflush(stdout);
  fprintf(stderr, "warning: %s\n", RSTRING_PTR(msg));
}
void rb_category_warning(int category, const char *fmt, ...) {
  (void)category;
  va_list ap;
  va_start(ap, fmt);
  VALUE msg = rb_vsprintf(fmt, ap);
  va_end(ap);
  rb_warning("%s", RSTRING_PTR(msg));
}

/* rb_protect and friends: the body runs under mrbbc_protect, inside a jump target of this layer (a pending break ends the
 * body here and is passed on after, see cx_unwind) */
typedef struct cx_job {
  VALUE (*fn)(VALUE);
  VALUE arg, ret;
  int unwound;
  cx_exit exit;
} cx_job;
static void cx_job_body(void *p) {
  cx_job *j = p;
  jmp_buf jb;
  int jdepth = cx_jump_n;
  cx_jump_push(&jb, &jb);
  if (setjmp(jb) == 0) {
    j->ret = j->fn(j->arg);
  } else {
    MV value;
    mrbbc_set_nil(&value);
    j->unwound = 1;
    mrbbc_unwind_hold(&j->exit.kind, &value, &j->exit.home);
    j->exit.value = val(value);
    j->ret = Qnil;
  }
  cx_jump_n = jdepth;
}
/* 1 when the body completed (or was ended by a pending unwind, j->unwound), 0 when it raised (the error in *err) */
static int cx_run_protected(cx_job *j, MrbbcCallError *err) {
  int depth = cx_frame_n, jdepth = cx_jump_n;
  int ok = mrbbc_protect(cx_job_body, j, err);
  cx_frame_n = depth;
  cx_jump_n = jdepth;
  return ok;
}
/* the exception object of a caught error: a raise of the runtime itself has only a class name and a message until it is asked for */
static VALUE cx_error_object(MrbbcCallError *err) {
  MV e;
  mrbbc_set_nil(&e);
  mrbbc_rescue_class(&e, err);
  return val(e);
}
VALUE rb_protect(VALUE (*func)(VALUE), VALUE arg, int *state) {
  cx_job j = {func, arg, Qnil, 0, {0, Qnil, NULL}};
  MrbbcCallError err;
  int ok = cx_run_protected(&j, &err);
  if (ok) {
    if (state) *state = j.unwound ? TAG_THROW : 0;
    if (j.unwound && state == NULL) cx_resume_exit(&j.exit);
    if (j.unwound) cx_jump_exit = j.exit;
    return j.ret;
  }
  cx_errinfo = cx_jump_exc = cx_error_object(&err);
  cx_jump_error = err;
  if (state) *state = TAG_RAISE;
  return Qnil;
}
void rb_jump_tag(int state) {
  if (state == TAG_THROW) cx_resume_exit(&cx_jump_exit);
  MrbbcCallError err = cx_jump_error;
  err.exception = mv(cx_jump_exc);
  mrbbc_reraise(&err);
}
VALUE rb_errinfo(void) { return cx_errinfo; }
void rb_set_errinfo(VALUE err) { cx_errinfo = err; }
VALUE rb_ensure(VALUE (*b_proc)(VALUE), VALUE data1, VALUE (*e_proc)(VALUE), VALUE data2) {
  cx_job j = {b_proc, data1, Qnil, 0, {0, Qnil, NULL}};
  MrbbcCallError err;
  int ok = cx_run_protected(&j, &err);
  volatile VALUE keep = val(err.exception);
  e_proc(data2);
  if (!ok) {
    err.exception = mv(keep);
    mrbbc_reraise(&err);
  }
  if (j.unwound) cx_resume_exit(&j.exit);
  return j.ret;
}
static VALUE cx_rescue(VALUE (*b_proc)(VALUE), VALUE data1, VALUE (*r_proc)(VALUE, VALUE), VALUE data2,
                       const VALUE *classes, int nclasses) {
  cx_job j = {b_proc, data1, Qnil, 0, {0, Qnil, NULL}};
  MrbbcCallError err;
  int ok = cx_run_protected(&j, &err);
  if (ok) {
    if (j.unwound) cx_resume_exit(&j.exit);
    return j.ret;
  }
  volatile VALUE exc = cx_error_object(&err);
  MV ecls = mv(exc);
  for (int i = 0; i < nclasses; i++) {
    MV dst, k = mv(classes[i]);
    mrbbc_rescue_match(&dst, &ecls, &k);
    if (RTEST(val(dst))) {
      VALUE saved = cx_errinfo;
      cx_errinfo = exc;
      VALUE r = r_proc ? r_proc(data2, exc) : Qnil;
      cx_errinfo = saved;
      return r;
    }
  }
  err.exception = mv(exc);
  mrbbc_reraise(&err);
}
VALUE rb_rescue(VALUE (*b_proc)(VALUE), VALUE data1, VALUE (*r_proc)(VALUE, VALUE), VALUE data2) {
  VALUE k = rb_eStandardError;
  return cx_rescue(b_proc, data1, r_proc, data2, &k, 1);
}
VALUE rb_rescue2(VALUE (*b_proc)(VALUE), VALUE data1, VALUE (*r_proc)(VALUE, VALUE), VALUE data2, ...) {
  VALUE classes[32];
  int n = 0;
  va_list ap;
  va_start(ap, data2);
  for (VALUE k; (k = va_arg(ap, VALUE)) != 0 && n < 32;) classes[n++] = k;
  va_end(ap);
  return cx_rescue(b_proc, data1, r_proc, data2, classes, n);
}

/* ---- strings ---- */
static void cx_need_str(VALUE s) {
  if (tag(s) != MRBBC_STR) rb_raise(rb_eTypeError, "wrong argument type %s (expected String)", cx_value_desc(s));
}
char *rb_cx_str_ptr(VALUE str) {
  MV s = mv(str);
  const char *p = NULL;
  long n = 0;
  if (!mrbbc_str_view(&s, &p, &n)) cx_need_str(str);
  return (char *)p;
}
long rb_cx_str_len(VALUE str) {
  MV s = mv(str);
  const char *p = NULL;
  long n = 0;
  if (!mrbbc_str_view(&s, &p, &n)) cx_need_str(str);
  return n;
}
/* a String as mrbbc makes one: UTF-8 */
static VALUE cx_str_new(const char *ptr, long len) {
  MV d;
  if (len < 0) rb_raise(rb_eArgError, "negative string size (or size too big)");
  if (ptr != NULL) {
    mrbbc_str_new(&d, ptr, len);
  } else {
    mrbbc_str_new(&d, "", 0);
    mrbbc_str_resize(&d, len);
    memset(rb_cx_str_ptr(val(d)), 0, (size_t)len);
  }
  return val(d);
}
static VALUE cx_str_new_cstr(const char *ptr) {
  if (ptr == NULL) rb_raise(rb_eArgError, "NULL pointer given");
  return cx_str_new(ptr, (long)strlen(ptr));
}
static VALUE cx_with_enc(VALUE s, int enc) {
  MV m = mv(s);
  mrbbc_str_set_enc(&m, enc);
  return s;
}
/* the encoding of CRuby's rb_str_new and its kin is ASCII-8BIT (an extension names another, or calls a rb_utf8_str_new) */
VALUE rb_str_new(const char *ptr, long len) { return cx_with_enc(cx_str_new(ptr, len), 1); }
VALUE rb_str_new_cstr(const char *ptr) { return cx_with_enc(cx_str_new_cstr(ptr), 1); }
VALUE rb_str_new_static(const char *ptr, long len) { return rb_str_new(ptr, len); }
VALUE rb_str_new_shared(VALUE str) { return rb_str_dup(str); }
VALUE rb_str_new_frozen(VALUE str) { return rb_str_freeze(rb_str_dup(str)); }
VALUE rb_str_new_with_class(VALUE obj, const char *ptr, long len) {
  (void)obj;
  return rb_str_new(ptr, len);
}
VALUE rb_usascii_str_new(const char *ptr, long len) { return cx_with_enc(cx_str_new(ptr, len), 2); }
VALUE rb_usascii_str_new_cstr(const char *ptr) { return cx_with_enc(cx_str_new_cstr(ptr), 2); }
VALUE rb_usascii_str_new_static(const char *ptr, long len) { return rb_usascii_str_new(ptr, len); }
VALUE rb_utf8_str_new(const char *ptr, long len) { return cx_str_new(ptr, len); }
VALUE rb_utf8_str_new_cstr(const char *ptr) { return cx_str_new_cstr(ptr); }
VALUE rb_utf8_str_new_static(const char *ptr, long len) { return cx_str_new(ptr, len); }
VALUE rb_external_str_new(const char *ptr, long len) { return cx_str_new(ptr, len); }
VALUE rb_external_str_new_cstr(const char *ptr) { return cx_str_new_cstr(ptr); }
VALUE rb_locale_str_new(const char *ptr, long len) { return cx_str_new(ptr, len); }
VALUE rb_locale_str_new_cstr(const char *ptr) { return cx_str_new_cstr(ptr); }
VALUE rb_filesystem_str_new(const char *ptr, long len) { return cx_str_new(ptr, len); }
VALUE rb_filesystem_str_new_cstr(const char *ptr) { return cx_str_new_cstr(ptr); }
VALUE rb_str_buf_new(long capa) {
  VALUE s = rb_str_new("", 0);
  MV m = mv(s);
  mrbbc_str_reserve(&m, capa);
  return s;
}
VALUE rb_str_buf_new_cstr(const char *ptr) { return rb_str_new_cstr(ptr); }
VALUE rb_str_tmp_new(long len) { return rb_str_new(NULL, len); }
VALUE rb_str_cat(VALUE str, const char *ptr, long len) {
  cx_need_str(str);
  rb_check_frozen(str);
  MV s = mv(str);
  if (len > 0) mrbbc_str_append(&s, ptr, len);
  return str;
}
VALUE rb_str_cat_cstr(VALUE str, const char *ptr) { return rb_str_cat(str, ptr, (long)strlen(ptr)); }
VALUE rb_str_buf_cat(VALUE str, const char *ptr, long len) { return rb_str_cat(str, ptr, len); }
VALUE rb_str_buf_cat2(VALUE str, const char *ptr) { return rb_str_cat_cstr(str, ptr); }
VALUE rb_str_buf_append(VALUE str, VALUE str2) { return rb_str_append(str, str2); }
VALUE rb_str_append(VALUE str, VALUE str2) {
  StringValue(str2);
  cx_need_str(str);
  rb_check_frozen(str);
  MV s = mv(str);
  long n = RSTRING_LEN(str2);
  if (n > 0) {
    /* the encoding of the two (a new buffer is ASCII-8BIT until the first UTF-8 characters); an incompatible pair keeps the first's */
    MV m = mv(str2);
    if (mrbbc_str_enc(&s) != mrbbc_str_enc(&m)) {
      rb_encoding *e = RSTRING_LEN(str) == 0 ? rb_enc_get(str2) : rb_enc_compatible(str, str2);
      if (e != NULL) rb_enc_associate(str, e);
    }
    /* the bytes of str2 copied first: str2 may be str itself, whose buffer the append can move */
    char small[256];
    char *tmp = n <= (long)sizeof small ? small : ruby_xmalloc((size_t)n);
    memcpy(tmp, RSTRING_PTR(str2), (size_t)n);
    mrbbc_str_append(&s, tmp, n);
    if (tmp != small) free(tmp);
  }
  return str;
}
VALUE rb_str_concat(VALUE str, VALUE obj) {
  if (RB_INTEGER_TYPE_P(obj)) {
    long c = NUM2LONG(obj);
    char buf[4];
    int n = 0;
    if (c < 0) rb_raise(rb_eRangeError, "%ld out of char range", c);
    if (c < 0x80) buf[n++] = (char)c;
    else if (c < 0x800) { buf[n++] = (char)(0xc0 | (c >> 6)); buf[n++] = (char)(0x80 | (c & 0x3f)); }
    else if (c < 0x10000) { buf[n++] = (char)(0xe0 | (c >> 12)); buf[n++] = (char)(0x80 | ((c >> 6) & 0x3f)); buf[n++] = (char)(0x80 | (c & 0x3f)); }
    else { buf[n++] = (char)(0xf0 | (c >> 18)); buf[n++] = (char)(0x80 | ((c >> 12) & 0x3f)); buf[n++] = (char)(0x80 | ((c >> 6) & 0x3f)); buf[n++] = (char)(0x80 | (c & 0x3f)); }
    return rb_str_cat(str, buf, n);
  }
  return rb_str_append(str, obj);
}
VALUE rb_str_plus(VALUE a, VALUE b) { return rb_str_append(rb_str_dup(a), b); }
VALUE rb_str_times(VALUE str, VALUE times) { return rb_funcall(str, rb_intern("*"), 1, times); }
VALUE rb_str_dup(VALUE str) {
  cx_need_str(str);
  VALUE d = rb_utf8_str_new(RSTRING_PTR(str), RSTRING_LEN(str));
  MV s = mv(str), m = mv(d);
  mrbbc_str_set_enc(&m, mrbbc_str_enc(&s));
  return d;
}
VALUE rb_str_resurrect(VALUE str) { return rb_str_dup(str); }
VALUE rb_str_resize(VALUE str, long len) {
  cx_need_str(str);
  long old = RSTRING_LEN(str);
  MV s = mv(str);
  mrbbc_str_resize(&s, len);
  if (len > old) memset(RSTRING_PTR(str) + old, 0, (size_t)(len - old));
  return str;
}
void rb_str_set_len(VALUE str, long len) {
  cx_need_str(str);
  MV s = mv(str);
  mrbbc_str_set_len(&s, len);
}
void rb_str_modify(VALUE str) {
  cx_need_str(str);
  rb_check_frozen(str);
}
void rb_str_modify_expand(VALUE str, long expand) {
  rb_str_modify(str);
  if (expand < 0) rb_raise(rb_eArgError, "negative expanding string size");
  long len = RSTRING_LEN(str);
  MV s = mv(str);
  mrbbc_str_reserve(&s, len + expand);
}
size_t rb_str_capacity(VALUE str) { return (size_t)RSTRING_LEN(str); }
VALUE rb_str_freeze(VALUE str) { return rb_obj_freeze(str); }
VALUE rb_str_dup_frozen(VALUE str) { return rb_str_new_frozen(str); }
VALUE rb_str_to_str(VALUE v) { return rb_convert_type(v, T_STRING, "String", "to_str"); }
VALUE rb_string_value(volatile VALUE *ptr) {
  if (!RB_TYPE_P(*ptr, T_STRING)) *ptr = rb_str_to_str(*ptr);
  return *ptr;
}
char *rb_string_value_ptr(volatile VALUE *ptr) { return RSTRING_PTR(rb_string_value(ptr)); }
char *rb_string_value_cstr(volatile VALUE *ptr) {
  VALUE s = rb_string_value(ptr);
  const char *p = RSTRING_PTR(s);
  long n = RSTRING_LEN(s);
  if (memchr(p, '\0', (size_t)n) != NULL) rb_raise(rb_eArgError, "string contains null byte");
  return (char *)p;
}
VALUE rb_check_string_type(VALUE v) { return rb_check_convert_type(v, T_STRING, "String", "to_str"); }
VALUE rb_String(VALUE v) {
  VALUE s = rb_check_string_type(v);
  return NIL_P(s) ? rb_convert_type(v, T_STRING, "String", "to_s") : s;
}
VALUE rb_str_equal(VALUE a, VALUE b) {
  if (a == b) return Qtrue;
  if (!RB_TYPE_P(b, T_STRING)) return rb_equal(b, a) ? Qtrue : Qfalse;
  return RSTRING_LEN(a) == RSTRING_LEN(b) && memcmp(RSTRING_PTR(a), RSTRING_PTR(b), (size_t)RSTRING_LEN(a)) == 0 ? Qtrue : Qfalse;
}
int rb_str_cmp(VALUE a, VALUE b) {
  long la = RSTRING_LEN(a), lb = RSTRING_LEN(b);
  int c = memcmp(RSTRING_PTR(a), RSTRING_PTR(b), (size_t)(la < lb ? la : lb));
  if (c != 0) return c < 0 ? -1 : 1;
  return la == lb ? 0 : la < lb ? -1 : 1;
}
VALUE rb_str_hash(VALUE str) { return rb_hash(str); }
VALUE rb_str_inspect(VALUE str) { return rb_inspect(str); }
/* String#dump: the quoted string with CRuby's escapes (the runtime has no String#dump): \" \\ \n \r \t \f \v \b \a \e, \#
 * before { $ @, \uXXXX (\u{X...} above FFFF) for a UTF-8 character, \xHH (uppercase) for another byte outside printable
 * ASCII. The result has the encoding of str. */
VALUE rb_str_dump(VALUE str) {
  const unsigned char *s = (const unsigned char *)RSTRING_PTR(str);
  long n = RSTRING_LEN(str), i = 0;
  int utf8 = rb_enc_get_index(str) == RUBY_ENCINDEX_UTF_8;
  char *out = ruby_xmalloc((size_t)n * 12 + 3);
  long o = 0;
  out[o++] = '"';
  while (i < n) {
    unsigned char c = s[i];
    const char *esc = NULL;
    switch (c) {
      case '"': esc = "\\\""; break;
      case '\\': esc = "\\\\"; break;
      case '\n': esc = "\\n"; break;
      case '\r': esc = "\\r"; break;
      case '\t': esc = "\\t"; break;
      case '\f': esc = "\\f"; break;
      case '\v': esc = "\\v"; break;
      case '\b': esc = "\\b"; break;
      case '\a': esc = "\\a"; break;
      case 033: esc = "\\e"; break;
      case '#':
        if (i + 1 < n && (s[i + 1] == '{' || s[i + 1] == '$' || s[i + 1] == '@')) esc = "\\#";
        break;
    }
    if (esc != NULL) {
      o += sprintf(out + o, "%s", esc);
      i++;
    } else if (c >= 0x20 && c < 0x7f) {
      out[o++] = (char)c;
      i++;
    } else if (c >= 0x80 && utf8) {
      int len = rb_enc_precise_mbclen((const char *)s + i, (const char *)s + n, rb_utf8_encoding());
      if (len > 0) {
        unsigned long cp = c & (0xff >> (len + 1));
        for (int k = 1; k < len; k++) cp = (cp << 6) | (s[i + k] & 0x3f);
        o += cp <= 0xffff ? sprintf(out + o, "\\u%04lX", cp) : sprintf(out + o, "\\u{%lX}", cp);
        i += len;
      } else {
        o += sprintf(out + o, "\\x%02X", c);
        i++;
      }
    } else {
      o += sprintf(out + o, "\\x%02X", c);
      i++;
    }
  }
  out[o++] = '"';
  VALUE r = rb_utf8_str_new(out, o);
  free(out);
  rb_enc_copy(r, str);
  return r;
}
VALUE rb_str_substr(VALUE str, long beg, long len) {
  return rb_funcall(str, rb_intern("[]"), 2, LONG2NUM(beg), LONG2NUM(len));
}
VALUE rb_str_subseq(VALUE str, long beg, long len) {
  VALUE s = rb_utf8_str_new(RSTRING_PTR(str) + beg, len);
  MV a = mv(str), m = mv(s);
  mrbbc_str_set_enc(&m, mrbbc_str_enc(&a));
  return s;
}
VALUE rb_str_split(VALUE str, const char *sep) { return rb_funcall(str, rb_intern("split"), 1, rb_utf8_str_new_cstr(sep)); }
VALUE rb_str_length(VALUE str) { return cx_send0(str, MRBBC_M_LENGTH); }
long rb_str_strlen(VALUE str) { return NUM2LONG(rb_str_length(str)); }
VALUE rb_str_ellipsize(VALUE str, long len) {
  if (RSTRING_LEN(str) <= len) return str;
  if (len < 3) return rb_utf8_str_new(RSTRING_PTR(str), len);
  VALUE r = rb_utf8_str_new(RSTRING_PTR(str), len - 3);
  return rb_str_cat_cstr(r, "...");
}
int rb_str_comparable(VALUE a, VALUE b) {
  (void)a;
  (void)b;
  return 1;
}
int ruby_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap) { return vsnprintf(buf, n, fmt, ap); }
int ruby_snprintf(char *buf, size_t n, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  int r = vsnprintf(buf, n, fmt, ap);
  va_end(ap);
  return r;
}
unsigned long rb_cx_scan_hex(const char *s, size_t len, size_t *retlen) {
  unsigned long v = 0;
  size_t i = 0;
  for (; i < len && ISXDIGIT(s[i]); i++) v = v * 16 + (unsigned long)(ISDIGIT(s[i]) ? s[i] - '0' : (s[i] | 0x20) - 'a' + 10);
  *retlen = i;
  return v;
}
unsigned long ruby_strtoul(const char *str, char **endptr, int base) { return strtoul(str, endptr, base); }
double ruby_strtod(const char *str, char **endptr) { return strtod(str, endptr); }
void *rb_cx_no_rbasic(VALUE obj) {
  (void)obj;
  rb_raise(rb_eNotImpError, "RBASIC (an object's header) has no form in the mrbbc runtime");
}

/* ---- arrays ---- */
static void cx_need_ary(VALUE a) {
  if (tag(a) != MRBBC_ARY) rb_raise(rb_eTypeError, "wrong argument type %s (expected Array)", cx_value_desc(a));
}
long rb_cx_ary_len(VALUE ary) {
  cx_need_ary(ary);
  MV a = mv(ary);
  return mrbbc_ary_len(&a);
}
VALUE *rb_cx_ary_ptr(VALUE ary) {
  cx_need_ary(ary);
  MV a = mv(ary);
  const MV *items = NULL;
  long n = 0;
  mrbbc_ary_items(&a, &items, &n);
  return (VALUE *)items;
}
VALUE rb_ary_new_capa(long capa) {
  MV d;
  mrbbc_ary_new(&d, capa > 0 ? capa : 0);
  return val(d);
}
VALUE rb_ary_new(void) { return rb_ary_new_capa(0); }
VALUE rb_ary_hidden_new(long capa) { return rb_ary_new_capa(capa); }
VALUE rb_ary_new_from_values(long n, const VALUE *elts) {
  VALUE a = rb_ary_new_capa(n);
  for (long i = 0; i < n; i++) rb_ary_push(a, elts[i]);
  return a;
}
VALUE rb_ary_new_from_args(long n, ...) {
  VALUE a = rb_ary_new_capa(n);
  va_list ap;
  va_start(ap, n);
  for (long i = 0; i < n; i++) rb_ary_push(a, va_arg(ap, VALUE));
  va_end(ap);
  return a;
}
VALUE rb_ary_push(VALUE ary, VALUE item) {
  cx_need_ary(ary);
  rb_check_frozen(ary);
  MV a = mv(ary), v = mv(item);
  mrbbc_ary_push(&a, &v);
  return ary;
}
VALUE rb_ary_cat(VALUE ary, const VALUE *train, long len) {
  for (long i = 0; i < len; i++) rb_ary_push(ary, train[i]);
  return ary;
}
VALUE rb_ary_pop(VALUE ary) {
  cx_need_ary(ary);
  return cx_send0(ary, MRBBC_M_POP);
}
VALUE rb_ary_shift(VALUE ary) {
  cx_need_ary(ary);
  return cx_send0(ary, MRBBC_M_SHIFT);
}
VALUE rb_ary_unshift(VALUE ary, VALUE item) { return rb_funcall(ary, rb_intern("unshift"), 1, item); }
VALUE rb_ary_entry(VALUE ary, long offset) {
  cx_need_ary(ary);
  MV d, a = mv(ary);
  long n = mrbbc_ary_len(&a);
  if (offset < 0) offset += n;
  if (offset < 0 || offset >= n) return Qnil;
  mrbbc_ary_elt(&d, &a, offset);
  return val(d);
}
void rb_ary_store(VALUE ary, long idx, VALUE v) {
  cx_need_ary(ary);
  rb_check_frozen(ary);
  MV a = mv(ary), m = mv(v), nil;
  long n = mrbbc_ary_len(&a);
  if (idx < 0) {
    idx += n;
    if (idx < 0) rb_raise(rb_eIndexError, "index %ld too small for array; minimum: -%ld", idx - n, n);
  }
  if (idx < n) {
    mrbbc_ary_set(&a, idx, &m);
    return;
  }
  mrbbc_set_nil(&nil);
  for (; n < idx; n++) mrbbc_ary_push(&a, &nil);
  mrbbc_ary_push(&a, &m);
}
VALUE rb_ary_aref1(VALUE ary, VALUE arg) { return rb_funcall(ary, rb_intern("[]"), 1, arg); }
VALUE rb_ary_dup(VALUE ary) { return rb_ary_new_from_values(RARRAY_LEN(ary), RARRAY_CONST_PTR(ary)); }
VALUE rb_ary_clear(VALUE ary) {
  cx_need_ary(ary);
  return cx_send0(ary, MRBBC_M_CLEAR);
}
VALUE rb_ary_concat(VALUE x, VALUE y) {
  y = rb_ary_to_ary(y);
  long n = RARRAY_LEN(y);
  for (long i = 0; i < n; i++) rb_ary_push(x, RARRAY_AREF(y, i));
  return x;
}
VALUE rb_ary_plus(VALUE x, VALUE y) { return rb_ary_concat(rb_ary_dup(x), y); }
VALUE rb_ary_join(VALUE ary, VALUE sep) {
  if (NIL_P(sep)) return cx_send0(ary, MRBBC_M_JOIN);
  return rb_funcall(ary, rb_intern("join"), 1, sep);
}
VALUE rb_ary_reverse(VALUE ary) { return rb_funcall(ary, rb_intern("reverse!"), 0); }
VALUE rb_ary_includes(VALUE ary, VALUE item) {
  long n = RARRAY_LEN(ary);
  for (long i = 0; i < n; i++)
    if (rb_equal(RARRAY_AREF(ary, i), item)) return Qtrue;
  return Qfalse;
}
VALUE rb_ary_delete(VALUE ary, VALUE item) { return rb_funcall(ary, rb_intern("delete"), 1, item); }
VALUE rb_ary_delete_at(VALUE ary, long pos) {
  MV d, a = mv(ary), p = mv(LONG2NUM(pos));
  mrbbc_send1_more(&d, &a, &p, MRBBC_S1_DELETE_AT);
  return val(d);
}
VALUE rb_ary_subseq(VALUE ary, long beg, long len) {
  long n = RARRAY_LEN(ary);
  if (beg > n || beg < 0 || len < 0) return Qnil;
  if (beg + len > n) len = n - beg;
  return rb_ary_new_from_values(len, RARRAY_CONST_PTR(ary) + beg);
}
VALUE rb_ary_to_ary(VALUE obj) {
  VALUE a = rb_check_array_type(obj);
  return NIL_P(a) ? rb_ary_new_from_values(1, &obj) : a;
}
VALUE rb_ary_to_s(VALUE ary) { return rb_inspect(ary); }
VALUE rb_ary_freeze(VALUE ary) { return rb_obj_freeze(ary); }
VALUE rb_ary_sort(VALUE ary) { return cx_send0(ary, MRBBC_M_SORT); }
VALUE rb_ary_sort_bang(VALUE ary) {
  MV d, a = mv(ary);
  mrbbc_ary_sort_bang(&d, &a);
  return ary;
}
VALUE rb_ary_resize(VALUE ary, long len) {
  long n = RARRAY_LEN(ary);
  if (len < n) {
    for (long i = n; i > len; i--) rb_ary_pop(ary);
  } else if (len > n) {
    rb_ary_store(ary, len - 1, Qnil);
  }
  return ary;
}
VALUE rb_ary_assoc(VALUE ary, VALUE key) {
  long n = RARRAY_LEN(ary);
  for (long i = 0; i < n; i++) {
    VALUE e = RARRAY_AREF(ary, i);
    if (RB_TYPE_P(e, T_ARRAY) && RARRAY_LEN(e) > 0 && rb_equal(RARRAY_AREF(e, 0), key)) return e;
  }
  return Qnil;
}
VALUE rb_ary_last(int argc, const VALUE *argv, VALUE ary) {
  if (argc == 0) return cx_send0(ary, MRBBC_M_LAST);
  return rb_funcallv(ary, rb_intern("last"), argc, argv);
}
VALUE rb_check_array_type(VALUE v) { return rb_check_convert_type(v, T_ARRAY, "Array", "to_ary"); }
VALUE rb_Array(VALUE v) {
  MV d, argv[2];
  mrbbc_main_object(&argv[0]);
  argv[1] = mv(v);
  mrbbc_kernel_array(&d, argv, 1);
  return val(d);
}

/* ---- hashes ---- */
static void cx_need_hash(VALUE h) {
  if (tag(h) != MRBBC_HASH) rb_raise(rb_eTypeError, "wrong argument type %s (expected Hash)", cx_value_desc(h));
}
VALUE rb_hash_new_capa(long capa) {
  MV d;
  mrbbc_hash_new(&d, capa > 0 ? capa : 0);
  return val(d);
}
VALUE rb_hash_new(void) { return rb_hash_new_capa(0); }
VALUE rb_hash_aref(VALUE hash, VALUE key) {
  MV d, h = mv(hash), k = mv(key);
  mrbbc_getidx(&d, &h, &k);
  cx_check_unwind();
  return val(d);
}
VALUE rb_hash_aset(VALUE hash, VALUE key, VALUE v) {
  cx_need_hash(hash);
  rb_check_frozen(hash);
  MV h = mv(hash), k = mv(key), m = mv(v);
  mrbbc_setidx(&h, &k, &m);
  return v;
}
VALUE rb_hash_has_key(VALUE hash, VALUE key) {
  cx_need_hash(hash);
  MV d, h = mv(hash), k = mv(key);
  mrbbc_hash_has_key(&d, &h, &k);
  return val(d);
}
VALUE rb_hash_lookup2(VALUE hash, VALUE key, VALUE def) {
  if (!RTEST(rb_hash_has_key(hash, key))) return def;
  return rb_hash_aref(hash, key);
}
VALUE rb_hash_lookup(VALUE hash, VALUE key) { return rb_hash_lookup2(hash, key, Qnil); }
VALUE rb_hash_fetch(VALUE hash, VALUE key) {
  if (!RTEST(rb_hash_has_key(hash, key))) rb_raise(rb_eKeyError, "key not found: %" PRIsVALUE, rb_inspect(key));
  return rb_hash_aref(hash, key);
}
VALUE rb_hash_delete(VALUE hash, VALUE key) { return rb_funcall(hash, rb_intern("delete"), 1, key); }
VALUE rb_hash_clear(VALUE hash) { return cx_send0(hash, MRBBC_M_CLEAR); }
VALUE rb_hash_keys(VALUE hash) { return cx_send0(hash, MRBBC_M_KEYS); }
VALUE rb_hash_values(VALUE hash) { return cx_send0(hash, MRBBC_M_VALUES); }
size_t rb_hash_size_num(VALUE hash) {
  cx_need_hash(hash);
  MV h = mv(hash);
  return (size_t)mrbbc_hash_size(&h);
}
VALUE rb_hash_size(VALUE hash) { return SIZET2NUM(rb_hash_size_num(hash)); }
VALUE rb_hash_dup(VALUE hash) { return rb_obj_dup(hash); }
VALUE rb_hash_freeze(VALUE hash) { return rb_obj_freeze(hash); }
VALUE rb_check_hash_type(VALUE v) { return rb_check_convert_type(v, T_HASH, "Hash", "to_hash"); }
VALUE rb_Hash(VALUE v) {
  if (NIL_P(v)) return rb_hash_new();
  return rb_convert_type(v, T_HASH, "Hash", "to_hash");
}
VALUE rb_cx_hash_ifnone(VALUE h) { return rb_funcall(h, rb_intern("default"), 0); }
void *rb_cx_no_tbl(VALUE h) {
  (void)h;
  rb_raise(rb_eNotImpError, "RHASH_TBL (a Hash's st_table) has no form in the mrbbc runtime");
}
VALUE rb_hash_set_ifnone(VALUE hash, VALUE ifnone) {
  cx_need_hash(hash);
  MV h = mv(hash), d = mv(ifnone);
  mrbbc_hash_set_default(&h, &d);
  return ifnone;
}
void rb_hash_bulk_insert(long argc, const VALUE *argv, VALUE hash) {
  for (long i = 0; i + 1 < argc; i += 2) rb_hash_aset(hash, argv[i], argv[i + 1]);
}
/* foreach: over a snapshot of the pairs; ST_DELETE deletes the pair, ST_STOP ends the walk */
#undef rb_hash_foreach
void rb_hash_foreach(VALUE hash, int (*func)(VALUE key, VALUE val, VALUE arg), VALUE arg) {
  cx_need_hash(hash);
  MV h = mv(hash);
  long n = mrbbc_hash_size(&h);
  VALUE keys = rb_ary_new_capa(n), vals = rb_ary_new_capa(n);
  for (long i = 0; i < n; i++) {
    MV k, v;
    mrbbc_hash_key(&k, &h, i);
    mrbbc_hash_val(&v, &h, i);
    rb_ary_push(keys, val(k));
    rb_ary_push(vals, val(v));
  }
  for (long i = 0; i < n; i++) {
    int r = func(RARRAY_AREF(keys, i), RARRAY_AREF(vals, i), arg);
    if (r == ST_STOP) break;
    if (r == ST_DELETE) rb_hash_delete(hash, RARRAY_AREF(keys, i));
  }
}

/* ---- ranges ---- */
VALUE rb_range_new(VALUE beg, VALUE end, int exclude_end) {
  MV d, b = mv(beg), e = mv(end);
  if ((FIXNUM_P(beg) || NIL_P(beg)) && (FIXNUM_P(end) || NIL_P(end))) {
    mrbbc_range_new(&d, &b, &e, exclude_end);
    return val(d);
  }
  rb_raise(rb_eNotImpError, "a Range of other than Integer or nil endpoints is not supported by the mrbbc runtime");
}
int rb_range_values(VALUE range, VALUE *begp, VALUE *endp, int *exclp) {
  if (tag(range) != MRBBC_RANGE) return 0;
  *begp = cx_send0(range, MRBBC_M_RANGE_BEGIN);
  *endp = cx_send0(range, MRBBC_M_RANGE_END);
  *exclp = RTEST(cx_send0(range, MRBBC_M_RANGE_EXCLUDE));
  return 1;
}
/* CRuby's rb_range_component_beg_len: a range over a sequence of len elements, as the start and the length of its slice */
static VALUE cx_range_beg_len(VALUE b, VALUE e, int excl, long *begp, long *lenp, long len, int err) {
  long beg = NIL_P(b) ? 0 : NUM2LONG(b);
  long end = NIL_P(e) ? -1 : NUM2LONG(e);
  if (NIL_P(e)) excl = 0;
  if (beg < 0) {
    beg += len;
    if (beg < 0) return Qnil;
  }
  if (end < 0) end += len;
  if (!excl) end++;
  if (err == 0 || err == 2) {
    if (beg > len) return Qnil;
    if (end > len) end = len;
  }
  len = end - beg;
  if (len < 0) len = 0;
  *begp = beg;
  *lenp = len;
  return Qtrue;
}
VALUE rb_range_beg_len(VALUE range, long *begp, long *lenp, long len, int err) {
  VALUE b, e;
  int excl;
  if (!rb_range_values(range, &b, &e, &excl)) return Qfalse;
  VALUE res = cx_range_beg_len(b, e, excl, begp, lenp, len, err);
  if (NIL_P(res) && err) rb_raise(rb_eRangeError, "%+" PRIsVALUE " out of range", range);
  return res;
}

/* ---- data objects ---- */
VALUE rb_data_typed_object_wrap(VALUE klass, void *datap, const rb_data_type_t *type) {
  VALUE k = klass == 0 ? rb_cObject : klass;
  MV dst, km = mv(k);
  mrbbc_alloc(&dst, &km);
  cx_data_attach(val(dst), datap, type, NULL, NULL);
  return val(dst);
}
VALUE rb_data_typed_object_zalloc(VALUE klass, size_t size, const rb_data_type_t *type) {
  return rb_data_typed_object_wrap(klass, ruby_xcalloc(1, size), type);
}
void *rb_cx_typed_make_ptr(size_t size, const rb_data_type_t *type) {
  (void)type;
  return ruby_xcalloc(1, size);
}
VALUE rb_cx_typed_make_finish(VALUE klass, void *p, const rb_data_type_t *type) { return rb_data_typed_object_wrap(klass, p, type); }
VALUE rb_data_object_wrap(VALUE klass, void *datap, RUBY_DATA_FUNC dmark, RUBY_DATA_FUNC dfree) {
  VALUE k = klass == 0 ? rb_cObject : klass;
  MV dst, km = mv(k);
  mrbbc_alloc(&dst, &km);
  cx_data_attach(val(dst), datap, NULL, dmark, dfree);
  return val(dst);
}
VALUE rb_data_object_zalloc(VALUE klass, size_t size, RUBY_DATA_FUNC dmark, RUBY_DATA_FUNC dfree) {
  return rb_data_object_wrap(klass, ruby_xcalloc(1, size), dmark, dfree);
}
int rb_typeddata_inherited_p(const rb_data_type_t *child, const rb_data_type_t *parent) {
  for (; child != NULL; child = child->parent)
    if (child == parent) return 1;
  return 0;
}
int rb_typeddata_is_kind_of(VALUE obj, const rb_data_type_t *type) {
  cx_data *d = tag(obj) == MRBBC_OBJ ? cx_data_ensure(obj) : NULL;
  return d != NULL && d->type != NULL && rb_typeddata_inherited_p(d->type, type);
}
void *rb_check_typeddata(VALUE obj, const rb_data_type_t *type) {
  cx_data *d = tag(obj) == MRBBC_OBJ ? cx_data_ensure(obj) : NULL;
  if (d == NULL || d->type == NULL || !rb_typeddata_inherited_p(d->type, type))
    rb_raise(rb_eTypeError, "wrong argument type %s (expected %s)", cx_value_desc(obj), type->wrap_struct_name);
  return d->ptr;
}
void **rb_cx_data_slot(VALUE obj) {
  cx_data *d = tag(obj) == MRBBC_OBJ ? cx_data_ensure(obj) : NULL;
  if (d == NULL) rb_raise(rb_eTypeError, "wrong argument type %s (expected Data)", cx_value_desc(obj));
  return &d->ptr;
}
void *rb_cx_data_get(VALUE obj) { return *rb_cx_data_slot(obj); }
const rb_data_type_t *rb_cx_data_type(VALUE obj) {
  cx_data *d = cx_data_ensure(obj);
  return d ? d->type : NULL;
}
int rb_cx_typeddata_p(VALUE obj) {
  cx_data *d = cx_data_ensure(obj);
  return d != NULL && d->type != NULL;
}

/* ---- miscellany ---- */
void rb_ext_ractor_safe(bool flag) { (void)flag; }
void rb_ext_resolve_symbol(const char *feature, const char *symbol) {
  (void)feature;
  (void)symbol;
}
VALUE rb_require(const char *feature) {
  MV d, f = mv(rb_utf8_str_new_cstr(feature));
  mrbbc_require(&d, &f);
  return val(d);
}
VALUE rb_f_require(VALUE self, VALUE feature) {
  (void)self;
  return rb_require(StringValueCStr(feature));
}
void ruby_init(void) {}
int ruby_native_thread_p(void) { return 1; }
/* the runtime runs one thread: its identity is the Thread class (C code compares it, as nio4r's selector does its lock holder;
 * a call of Thread.current is not a name the runtime can send from C) */
VALUE rb_thread_current(void) { return rb_funcall(rb_cThread, rb_intern("current"), 0); }
/* the runtime runs one thread, which holds the GVL: a C thread that calls into Ruby is not one it can start */
int ruby_thread_has_gvl_p(void) { return 1; }
VALUE rb_thread_create(VALUE (*fn)(void *), void *arg) {
  (void)fn; (void)arg;
  rb_raise(rb_eNotImpError, "rb_thread_create: the mrbbc runtime runs one thread");
  return Qnil;
}
void rb_thread_check_ints(void) {}
void rb_thread_schedule(void) {}
int rb_thread_alone(void) { return 1; }
VALUE rb_io_write(VALUE io, VALUE str) { return rb_funcall(io, rb_intern("write"), 1, str); }
VALUE rb_io_puts(int argc, const VALUE *argv, VALUE out) { return rb_funcallv(out, rb_intern("puts"), argc, argv); }
VALUE rb_p(VALUE obj) {
  VALUE s = rb_inspect(obj);
  fflush(stdout);
  fwrite(RSTRING_PTR(s), 1, (size_t)RSTRING_LEN(s), stdout);
  fputc('\n', stdout);
  return obj;
}
int rb_safe_level(void) { return 0; }

/* ---- encodings ---- */
static rb_encoding cx_encs[3] = {
  {"ASCII-8BIT", RUBY_ENCINDEX_ASCII_8BIT, 1, 1},
  {"UTF-8", RUBY_ENCINDEX_UTF_8, 1, 4},
  {"US-ASCII", RUBY_ENCINDEX_US_ASCII, 1, 1},
};
/* the runtime's tags (MRBBC_ENC_UTF8 0, BINARY 1, US-ASCII 2) and CRuby's indexes (ASCII-8BIT 0, UTF-8 1, US-ASCII 2) */
static int cx_enc_from_rt(int e) { return e == 1 ? RUBY_ENCINDEX_ASCII_8BIT : e == 2 ? RUBY_ENCINDEX_US_ASCII : RUBY_ENCINDEX_UTF_8; }
static int cx_enc_to_rt(int i) { return i == RUBY_ENCINDEX_ASCII_8BIT ? 1 : i == RUBY_ENCINDEX_US_ASCII ? 2 : 0; }
rb_encoding *rb_utf8_encoding(void) { return &cx_encs[RUBY_ENCINDEX_UTF_8]; }
rb_encoding *rb_ascii8bit_encoding(void) { return &cx_encs[RUBY_ENCINDEX_ASCII_8BIT]; }
rb_encoding *rb_usascii_encoding(void) { return &cx_encs[RUBY_ENCINDEX_US_ASCII]; }
rb_encoding *rb_default_external_encoding(void) { return rb_utf8_encoding(); }
rb_encoding *rb_default_internal_encoding(void) { return NULL; }
rb_encoding *rb_locale_encoding(void) { return rb_utf8_encoding(); }
rb_encoding *rb_filesystem_encoding(void) { return rb_utf8_encoding(); }
int rb_utf8_encindex(void) { return RUBY_ENCINDEX_UTF_8; }
int rb_ascii8bit_encindex(void) { return RUBY_ENCINDEX_ASCII_8BIT; }
int rb_usascii_encindex(void) { return RUBY_ENCINDEX_US_ASCII; }
rb_encoding *rb_enc_from_index(int idx) { return idx >= 0 && idx < 3 ? &cx_encs[idx] : NULL; }
int rb_enc_to_index(rb_encoding *enc) { return enc ? enc->index : 0; }
int rb_enc_find_index(const char *name) {
  if (strcasecmp(name, "UTF-8") == 0) return RUBY_ENCINDEX_UTF_8;
  if (strcasecmp(name, "ASCII-8BIT") == 0 || strcasecmp(name, "BINARY") == 0) return RUBY_ENCINDEX_ASCII_8BIT;
  if (strcasecmp(name, "US-ASCII") == 0 || strcasecmp(name, "ASCII") == 0) return RUBY_ENCINDEX_US_ASCII;
  return -1;
}
/* encodings the runtime's Strings do not have, as the source of a new String only: its text is converted when it is made
 * (rb_enc_str_new), so an `encode("UTF-8")` after it finds nothing to do */
static rb_encoding cx_source_encs[2] = {{"ISO-8859-1", 3, 1, 1}, {"UTF-16LE", 4, 2, 4}};
rb_encoding *rb_enc_find(const char *name) {
  int k;
  for (k = 0; k < 2; k++)
    if (strcasecmp(name, cx_source_encs[k].name) == 0) return &cx_source_encs[k];
  return rb_enc_from_index(rb_enc_find_index(name));
}
int rb_to_encoding_index(VALUE enc) {
  if (RB_TYPE_P(enc, T_STRING)) return rb_enc_find_index(StringValueCStr(enc));
  VALUE name = rb_funcall(enc, rb_intern("to_s"), 0);
  return rb_enc_find_index(StringValueCStr(name));
}
rb_encoding *rb_to_encoding(VALUE enc) {
  int i = rb_to_encoding_index(enc);
  if (i < 0) rb_raise(rb_eArgError, "unknown encoding name - %" PRIsVALUE, enc);
  return rb_enc_from_index(i);
}
VALUE rb_enc_from_encoding(rb_encoding *enc) {
  VALUE s = rb_utf8_str_new_cstr("");
  rb_enc_associate(s, enc);
  return cx_send0(s, MRBBC_M_ENCODING);
}
int rb_enc_get_index(VALUE obj) {
  if (SYMBOL_P(obj)) obj = rb_sym2str(obj);
  MV m = mv(obj);
  int e = mrbbc_str_enc(&m);
  return e < 0 ? -1 : cx_enc_from_rt(e);
}
rb_encoding *rb_enc_get(VALUE obj) { return rb_enc_from_index(rb_enc_get_index(obj)); }
VALUE rb_obj_encoding(VALUE obj) { return rb_enc_from_encoding(rb_enc_get(obj)); }
VALUE rb_enc_associate_index(VALUE obj, int idx) {
  MV m = mv(obj);
  if (idx < 0 || idx > 2) rb_raise(rb_eArgError, "invalid encoding index %d", idx);
  mrbbc_str_set_enc(&m, cx_enc_to_rt(idx));
  return obj;
}
VALUE rb_enc_associate(VALUE obj, rb_encoding *enc) { return rb_enc_associate_index(obj, enc ? enc->index : 0); }
void rb_enc_set_index(VALUE obj, int idx) { rb_enc_associate_index(obj, idx); }
void rb_enc_copy(VALUE dst, VALUE src) { rb_enc_associate_index(dst, rb_enc_get_index(src)); }
rb_encoding *rb_enc_compatible(VALUE a, VALUE b) {
  int ia = rb_enc_get_index(a), ib = rb_enc_get_index(b);
  if (ia == ib) return rb_enc_from_index(ia);
  if (rb_enc_str_asciionly_p(b)) return rb_enc_from_index(ia);
  if (rb_enc_str_asciionly_p(a)) return rb_enc_from_index(ib);
  return NULL;
}
/* an encoding as CRuby's errors name it */
static const char *enc_error_name(rb_encoding *e) { return strcmp(e->name, "ASCII-8BIT") == 0 ? "BINARY (ASCII-8BIT)" : e->name; }
rb_encoding *rb_enc_check(VALUE a, VALUE b) {
  rb_encoding *e = rb_enc_compatible(a, b);
  if (e == NULL)
    rb_raise(rb_eEncCompatError, "incompatible character encodings: %s and %s", enc_error_name(rb_enc_get(a)), enc_error_name(rb_enc_get(b)));
  return e;
}
static long cx_put_utf8(char *out, unsigned long c) {
  if (c < 0x80) { out[0] = (char)c; return 1; }
  if (c < 0x800) { out[0] = (char)(0xc0 | c >> 6); out[1] = (char)(0x80 | (c & 63)); return 2; }
  if (c < 0x10000) {
    out[0] = (char)(0xe0 | c >> 12); out[1] = (char)(0x80 | (c >> 6 & 63)); out[2] = (char)(0x80 | (c & 63));
    return 3;
  }
  out[0] = (char)(0xf0 | c >> 18); out[1] = (char)(0x80 | (c >> 12 & 63)); out[2] = (char)(0x80 | (c >> 6 & 63)); out[3] = (char)(0x80 | (c & 63));
  return 4;
}
/* ISO-8859-1 or UTF-16LE text as a UTF-8 String; text that is no UTF-16 (a surrogate alone) stays its bytes, a binary String that
 * `encode` refuses as CRuby refuses the UTF-16LE one */
static VALUE cx_source_text(const unsigned char *p, long len, int utf16) {
  VALUE out = rb_utf8_str_new(NULL, 0);
  char buf[512];
  long i = 0, n = 0;
  if (utf16 && len % 2 != 0) return rb_enc_associate(rb_utf8_str_new((const char *)p, len), rb_ascii8bit_encoding());
  while (i < len) {
    unsigned long c = p[i++];
    if (utf16) {
      c |= (unsigned long)p[i++] << 8;
      if (c >= 0xd800 && c < 0xe000) {
        unsigned long low = i < len ? p[i] | (unsigned long)p[i + 1] << 8 : 0;
        if (c >= 0xdc00 || low < 0xdc00 || low >= 0xe000) return rb_enc_associate(rb_utf8_str_new((const char *)p, len), rb_ascii8bit_encoding());
        c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
        i += 2;
      }
    }
    n += cx_put_utf8(buf + n, c);
    if (n > (long)sizeof buf - 4) {
      rb_str_cat(out, buf, n);
      n = 0;
    }
  }
  rb_str_cat(out, buf, n);
  return rb_enc_associate(out, rb_utf8_encoding());
}
VALUE rb_enc_str_new(const char *ptr, long len, rb_encoding *enc) {
  if (enc != NULL && enc->index >= 3 && ptr != NULL) return cx_source_text((const unsigned char *)ptr, len, enc->index == 4);
  return rb_enc_associate(rb_utf8_str_new(ptr, len), enc);
}
VALUE rb_enc_str_new_cstr(const char *ptr, rb_encoding *enc) { return rb_enc_associate(rb_utf8_str_new_cstr(ptr), enc); }
VALUE rb_enc_str_new_static(const char *ptr, long len, rb_encoding *enc) { return rb_enc_str_new(ptr, len, enc); }
VALUE rb_enc_str_buf_cat(VALUE str, const char *ptr, long len, rb_encoding *enc) {
  /* (a buffer of ASCII characters takes the encoding of the first bytes that are not, as rb_enc_cr_str_buf_cat) */
  if (len > 0 && enc != NULL && rb_enc_get(str) != enc) {
    long i = 0;
    while (i < len && (unsigned char)ptr[i] < 0x80) i++;
    if (i < len) {
      if (!rb_enc_str_asciionly_p(str))
        rb_raise(rb_eEncCompatError, "incompatible character encodings: %s and %s", enc_error_name(rb_enc_get(str)), enc_error_name(enc));
      rb_enc_associate(str, enc);
    }
  }
  return rb_str_cat(str, ptr, len);
}
VALUE rb_external_str_new_with_enc(const char *ptr, long len, rb_encoding *enc) { return rb_enc_str_new(ptr, len, enc); }
VALUE rb_str_export_to_enc(VALUE str, rb_encoding *enc) { return rb_str_conv_enc(str, rb_enc_get(str), enc); }
VALUE rb_str_conv_enc(VALUE str, rb_encoding *from, rb_encoding *to) {
  (void)from;
  if (to == NULL || rb_enc_get_index(str) == to->index) return str;
  /* (as CRuby: the bytes of an ASCII string, and of any string taken as binary, stay as they are, in a copy that has the
   * encoding; pg and oj ask this of every US-ASCII string they pass on, and the call of encode by name cost far more) */
  if (to == rb_ascii8bit_encoding() || rb_enc_str_asciionly_p(str)) return rb_enc_associate(rb_str_dup(str), to);
  /* (bytes that are not ASCII have no conversion between the runtime's three encodings: CRuby returns the string itself when
   * the conversion fails) */
  return str;
}
int rb_enc_asciicompat(rb_encoding *enc) {
  (void)enc;
  return 1;  /* the runtime's three encodings are all ASCII-compatible */
}
int rb_enc_str_asciicompat_p(VALUE str) { return rb_enc_asciicompat(rb_enc_get(str)); }
int rb_enc_str_asciionly_p(VALUE str) {
  const unsigned char *p = (const unsigned char *)RSTRING_PTR(str);
  long n = RSTRING_LEN(str);
  for (long i = 0; i < n; i++)
    if (p[i] >= 0x80) return 0;
  return 1;
}
/* the length of the UTF-8 character at p (RFC 3629), or -1 for an invalid one and -1 - n when n more bytes are needed */
static int cx_utf8_len(const unsigned char *p, const unsigned char *e) {
  if (p >= e) return -2;
  unsigned c = p[0];
  int n;
  unsigned min;
  if (c < 0x80) return 1;
  if (c >= 0xc2 && c <= 0xdf) { n = 2; min = 0x80; }
  else if (c >= 0xe0 && c <= 0xef) { n = 3; min = 0x800; }
  else if (c >= 0xf0 && c <= 0xf4) { n = 4; min = 0x10000; }
  else return -1;
  if (e - p < n) {
    for (const unsigned char *q = p + 1; q < e; q++)
      if ((*q & 0xc0) != 0x80) return -1;
    return -1 - (int)(n - (e - p));
  }
  unsigned cp = c & (0xff >> (n + 1));
  for (int i = 1; i < n; i++) {
    if ((p[i] & 0xc0) != 0x80) return -1;
    cp = (cp << 6) | (p[i] & 0x3f);
  }
  if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return -1;
  return n;
}
int rb_enc_precise_mbclen(const char *p, const char *e, rb_encoding *enc) {
  if (enc != NULL && enc->index != RUBY_ENCINDEX_UTF_8) {
    if (p >= e) return -2;
    if (enc->index == RUBY_ENCINDEX_US_ASCII && (unsigned char)*p >= 0x80) return -1;
    return 1;
  }
  return cx_utf8_len((const unsigned char *)p, (const unsigned char *)e);
}
int rb_enc_mbclen(const char *p, const char *e, rb_encoding *enc) {
  int n = rb_enc_precise_mbclen(p, e, enc);
  if (n > 0) return n;
  return p < e ? 1 : 0;
}
int rb_enc_str_coderange(VALUE str) {
  const char *p = RSTRING_PTR(str), *e = p + RSTRING_LEN(str);
  rb_encoding *enc = rb_enc_get(str);
  int ascii = 1;
  while (p < e) {
    if ((unsigned char)*p < 0x80) {
      p++;
      continue;
    }
    ascii = 0;
    if (enc->index == RUBY_ENCINDEX_ASCII_8BIT) return ENC_CODERANGE_VALID;
    int n = rb_enc_precise_mbclen(p, e, enc);
    if (n <= 0) return ENC_CODERANGE_BROKEN;
    p += n;
  }
  return ascii ? ENC_CODERANGE_7BIT : ENC_CODERANGE_VALID;
}
/* rb_memsearch: the first position of the m bytes x in the n bytes y, or -1 */
long rb_memsearch(const void *x0, long m, const void *y0, long n, rb_encoding *enc) {
  const char *x = x0, *y = y0;
  (void)enc;
  if (m > n) return -1;
  for (long i = 0; i + m <= n; i++) {
    if (memcmp(y + i, x, (size_t)m) == 0) return i;
  }
  return -1;
}
int ruby_strcasecmp(const char *s1, const char *s2) { return strcasecmp(s1, s2); }
int st_strncasecmp(const char *s1, const char *s2, size_t n) {
  for (; n > 0; n--, s1++, s2++) {
    int a = (unsigned char)*s1, b = (unsigned char)*s2;
    if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
    if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
    if (a != b) return a < b ? -1 : 1;
    if (a == 0) return 0;
  }
  return 0;
}
int st_strcasecmp(const char *s1, const char *s2) { return st_strncasecmp(s1, s2, (size_t)-1); }
int ruby_strncasecmp(const char *s1, const char *s2, size_t n) { return strncasecmp(s1, s2, n); }
/* every encoding the layer has is ASCII-compatible, so the check passes (CRuby raises for UTF-16 and the like) */
void rb_must_asciicompat(VALUE str) { (void)str; }
void rb_enc_raise(rb_encoding *enc, VALUE exc, const char *fmt, ...) {
  (void)enc;
  va_list ap;
  va_start(ap, fmt);
  VALUE msg = rb_vsprintf(fmt, ap);
  va_end(ap);
  rb_exc_raise(rb_funcall(exc, rb_intern("new"), 1, msg));
}
long rb_enc_strlen(const char *p, const char *e, rb_encoding *enc) {
  long n = 0;
  while (p < e) {
    p += rb_enc_mbclen(p, e, enc);
    n++;
  }
  return n;
}
unsigned int rb_enc_codepoint_len(const char *p, const char *e, int *len, rb_encoding *enc) {
  int n = rb_enc_precise_mbclen(p, e, enc);
  if (n <= 0) rb_raise(rb_eArgError, "invalid byte sequence in %s", enc ? enc->name : "UTF-8");
  if (len) *len = n;
  const unsigned char *q = (const unsigned char *)p;
  if (n == 1) return q[0];
  unsigned cp = q[0] & (0xff >> (n + 1));
  for (int i = 1; i < n; i++) cp = (cp << 6) | (q[i] & 0x3f);
  return cp;
}
int rb_enc_codepoint(const char *p, const char *e, rb_encoding *enc) { return (int)rb_enc_codepoint_len(p, e, NULL, enc); }
int rb_enc_codelen(int code, rb_encoding *enc) {
  if (enc != NULL && enc->index != RUBY_ENCINDEX_UTF_8) return 1;
  return code < 0x80 ? 1 : code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
}
int rb_enc_mbcput(unsigned int c, void *buf, rb_encoding *enc) {
  unsigned char *b = buf;
  if ((enc != NULL && enc->index != RUBY_ENCINDEX_UTF_8) || c < 0x80) { b[0] = (unsigned char)c; return 1; }
  if (c < 0x800) { b[0] = (unsigned char)(0xc0 | (c >> 6)); b[1] = (unsigned char)(0x80 | (c & 0x3f)); return 2; }
  if (c < 0x10000) {
    b[0] = (unsigned char)(0xe0 | (c >> 12)); b[1] = (unsigned char)(0x80 | ((c >> 6) & 0x3f)); b[2] = (unsigned char)(0x80 | (c & 0x3f));
    return 3;
  }
  b[0] = (unsigned char)(0xf0 | (c >> 18)); b[1] = (unsigned char)(0x80 | ((c >> 12) & 0x3f));
  b[2] = (unsigned char)(0x80 | ((c >> 6) & 0x3f)); b[3] = (unsigned char)(0x80 | (c & 0x3f));
  return 4;
}
int rb_enc_ascget(const char *p, const char *e, int *len, rb_encoding *enc) {
  (void)enc;
  if (p >= e || (unsigned char)*p >= 0x80) return -1;
  if (len) *len = 1;
  return (unsigned char)*p;
}
int rb_enc_toupper(int c, rb_encoding *enc) { (void)enc; return TOUPPER(c); }
int rb_enc_tolower(int c, rb_encoding *enc) { (void)enc; return TOLOWER(c); }
int rb_enc_dummy_p(rb_encoding *enc) { (void)enc; return 0; }
char *rb_cx_enc_left_char_head(const char *s, const char *p, const char *e, rb_encoding *enc) {
  (void)e;
  if (enc != NULL && enc->index != RUBY_ENCINDEX_UTF_8) return (char *)p;
  while (p > s && ((unsigned char)*p & 0xc0) == 0x80) p--;
  return (char *)p;
}
VALUE rb_enc_uint_chr(unsigned int code, rb_encoding *enc) {
  char buf[4];
  int n = rb_enc_mbcput(code, buf, enc);
  return rb_enc_str_new(buf, n, enc);
}
VALUE rb_enc_sprintf(rb_encoding *enc, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  VALUE s = rb_vsprintf(fmt, ap);
  va_end(ap);
  return rb_enc_associate(s, enc);
}


/* ---- more numbers ---- */
long long rb_big2ll(VALUE x) { return rb_num2ll(x); }
unsigned long long rb_big2ull(VALUE x) { return rb_num2ull(x); }
static VALUE cx_binop(int op, VALUE a, VALUE b) {
  MV d, x = mv(a), y = mv(b);
  mrbbc_binop(op, &d, &x, &y);
  return val(d);
}
/* 1 for a non-negative Integer, 0 for a negative one (CRuby's sign bit of a Bignum) */
int rb_big_sign(VALUE x) { return RTEST(cx_binop(MRBBC_OP_GE, x, INT2FIX(0))) ? 1 : 0; }
size_t rb_absint_size(VALUE v, int *nlz_bits_ret) {
  /* the bits from the hex digits (the runtime has no bit_length of a Bignum) */
  VALUE hex = rb_funcall(cx_send0(v, MRBBC_M_ABS), rb_intern("to_s"), 1, INT2FIX(16));
  long n = RSTRING_LEN(hex), bits = 0;
  if (!(n == 1 && RSTRING_PTR(hex)[0] == '0')) {
    int top = ruby_digit36_to_number_table[(unsigned char)RSTRING_PTR(hex)[0]];
    bits = 4 * (n - 1);
    while (top) { bits++; top >>= 1; }
  }
  size_t bytes = (size_t)(bits + 7) / 8;
  if (nlz_bits_ret) *nlz_bits_ret = (int)(bytes * 8 - (size_t)bits);
  return bytes;
}
/* the words of numbits bits that hold the magnitude, and the unused bits of the top one */
size_t rb_absint_numwords(VALUE v, size_t word_numbits, size_t *nlz_bits_ret) {
  int nlz;
  size_t bits = rb_absint_size(v, &nlz) * 8, words;
  bits -= (size_t)nlz;
  words = (bits + word_numbits - 1) / word_numbits;
  if (nlz_bits_ret) *nlz_bits_ret = words * word_numbits - bits;
  return words;
}
int rb_absint_singlebit_p(VALUE v) {
  VALUE a = cx_send0(v, MRBBC_M_ABS);
  if (a == INT2FIX(0)) return 0;
  return RTEST(cx_binop(MRBBC_OP_EQ, cx_binop(MRBBC_OP_AND, a, cx_binop(MRBBC_OP_SUB, a, INT2FIX(1))), INT2FIX(0)));
}
VALUE rb_big_cmp(VALUE x, VALUE y) { return cx_binop(MRBBC_OP_CMP, x, y); }
VALUE rb_big_plus(VALUE x, VALUE y) { return cx_binop(MRBBC_OP_ADD, x, y); }
VALUE rb_big_minus(VALUE x, VALUE y) { return cx_binop(MRBBC_OP_SUB, x, y); }
VALUE rb_big_mul(VALUE x, VALUE y) { return cx_binop(MRBBC_OP_MUL, x, y); }
VALUE rb_big_eq(VALUE x, VALUE y) { return cx_binop(MRBBC_OP_EQ, x, y); }
VALUE rb_int_plus(VALUE x, VALUE y) { return cx_binop(MRBBC_OP_ADD, x, y); }
VALUE rb_int_minus(VALUE x, VALUE y) { return cx_binop(MRBBC_OP_SUB, x, y); }
VALUE rb_int_mul(VALUE x, VALUE y) { return cx_binop(MRBBC_OP_MUL, x, y); }
VALUE rb_int_lshift(VALUE x, VALUE y) { return rb_funcall(x, rb_intern("<<"), 1, y); }
VALUE rb_int_cmp(VALUE x, VALUE y) { return cx_binop(MRBBC_OP_CMP, x, y); }
VALUE rb_int_equal(VALUE x, VALUE y) { return cx_binop(MRBBC_OP_EQ, x, y); }
VALUE rb_int_idiv(VALUE x, VALUE y) { return cx_binop(MRBBC_OP_DIV, x, y); }
VALUE rb_int_modulo(VALUE x, VALUE y) { return cx_binop(MRBBC_OP_MOD, x, y); }
VALUE rb_int_and(VALUE x, VALUE y) { return cx_binop(MRBBC_OP_AND, x, y); }
VALUE rb_int_positive_p(VALUE x) { return cx_binop(MRBBC_OP_GT, x, INT2FIX(0)); }
const char ruby_hexdigits[] = "0123456789abcdef0123456789ABCDEF";
const signed char ruby_digit36_to_number_table[] = {
#define N (-1)
  N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N,
  N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, N, N, N, N, N, N,
  N, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, N, N, N, N, N,
  N, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, N, N, N, N, N,
  N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N,
  N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N,
  N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N,
  N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N,
#undef N
};
unsigned long ruby_scan_digits(const char *str, ssize_t len, int base, size_t *retlen, int *overflow) {
  const char *p = str;
  unsigned long r = 0;
  *overflow = 0;
  if (!len) {
    *retlen = 0;
    return 0;
  }
  do {
    int d = ruby_digit36_to_number_table[(unsigned char)*p];
    if (d == -1 || d >= base) break;
    unsigned long x = r * (unsigned long)base;
    if (r != 0 && x / (unsigned long)base != r) *overflow = 1;
    r = x + (unsigned long)d;
    if (r < x) *overflow = 1;
    p++;
  } while (len < 0 ? *p != '\0' : --len > 0);
  *retlen = (size_t)(p - str);
  return r;
}
unsigned long ruby_scan_oct(const char *s, size_t len, size_t *retlen) {
  const char *p = s;
  unsigned long r = 0;
  while (len-- && *p >= '0' && *p <= '7') r = (r << 3) | (unsigned long)(*p++ - '0');
  if (retlen) *retlen = (size_t)(p - s);
  return r;
}

/* ---- more strings ---- */
VALUE rb_str_replace(VALUE str, VALUE str2) {
  StringValue(str2);
  if (str == str2) return str;
  rb_str_resize(str, 0);
  rb_str_cat(str, RSTRING_PTR(str2), RSTRING_LEN(str2));
  rb_enc_associate_index(str, rb_enc_get_index(str2));
  return str;
}
VALUE rb_str_buf_cat_byte(VALUE str, unsigned char byte) { return rb_str_cat(str, (const char *)&byte, 1); }
VALUE rb_str_drop_bytes(VALUE str, long len) {
  long n = RSTRING_LEN(str);
  if (len > n) len = n;
  memmove(RSTRING_PTR(str), RSTRING_PTR(str) + len, (size_t)(n - len));
  rb_str_set_len(str, n - len);
  return str;
}
/* interned strings: a frozen copy (the runtime has no table of them, so equal contents are not the same object) */
VALUE rb_enc_interned_str(const char *ptr, long len, rb_encoding *enc) {
  return rb_str_freeze(rb_enc_str_new(ptr, len, enc ? enc : rb_utf8_encoding()));
}
VALUE rb_enc_interned_str_cstr(const char *ptr, rb_encoding *enc) { return rb_enc_interned_str(ptr, (long)strlen(ptr), enc); }
VALUE rb_interned_str(const char *ptr, long len) { return rb_enc_interned_str(ptr, len, rb_usascii_encoding()); }
VALUE rb_interned_str_cstr(const char *ptr) { return rb_interned_str(ptr, (long)strlen(ptr)); }
VALUE rb_str_to_interned_str(VALUE str) {
  if (OBJ_FROZEN(str)) return str;
  return rb_str_new_frozen(str);
}
VALUE rb_str_uminus(VALUE str) { return rb_str_to_interned_str(str); }
VALUE rb_str_encode(VALUE str, VALUE to, int ecflags, VALUE ecopts) {
  (void)ecflags;
  MV d, s = mv(str), t = mv(to), from, opts = mv(ecopts);
  mrbbc_set_nil(&from);
  mrbbc_str_encode2(&d, &s, &t, &from, &opts, 0);
  return val(d);
}

/* ---- enumerators ---- */
VALUE rb_enumeratorize(VALUE obj, VALUE meth, int argc, const VALUE *argv) {
  MV ret, *vec = alloca(sizeof(MV) * (size_t)(argc + 2));
  vec[0] = mv(obj);
  vec[1] = mv(meth);
  for (int i = 0; i < argc; i++) vec[i + 2] = mv(argv[i]);
  mrbbc_to_enum(&ret, vec, argc + 1);
  return val(ret);
}
VALUE rb_enumeratorize_with_size(VALUE obj, VALUE meth, int argc, const VALUE *argv, void *size_fn) {
  (void)size_fn;
  return rb_enumeratorize(obj, meth, argc, argv);
}

/* ---- regular expressions and match data (ruby/re.h): their Ruby methods ---- */
VALUE rb_reg_new_str(VALUE src, int opts) { return rb_funcall(rb_cRegexp, rb_intern("new"), 2, src, INT2FIX(opts)); }
VALUE rb_reg_new(const char *src, long len, int opts) { return rb_reg_new_str(rb_utf8_str_new(src, len), opts); }
VALUE rb_reg_regcomp(VALUE str) { return rb_reg_new_str(str, 0); }
VALUE rb_reg_match(VALUE re, VALUE str) { return rb_funcall(re, rb_intern("=~"), 1, str); }
VALUE rb_backref_get(void) { return rb_gv_get("$~"); }
void rb_backref_set(VALUE match) { rb_gv_set("$~", match); }
VALUE rb_reg_match2(VALUE re) { return rb_reg_match(re, rb_gv_get("$_")); }
VALUE rb_reg_nth_match(int nth, VALUE match) {
  if (NIL_P(match)) return Qnil;
  return rb_funcall(match, rb_intern("[]"), 1, INT2FIX(nth));
}
VALUE rb_reg_last_match(VALUE match) { return rb_reg_nth_match(0, match); }
VALUE rb_reg_match_pre(VALUE match) { return NIL_P(match) ? Qnil : rb_funcall(match, rb_intern("pre_match"), 0); }
VALUE rb_reg_match_post(VALUE match) { return NIL_P(match) ? Qnil : rb_funcall(match, rb_intern("post_match"), 0); }
VALUE rb_reg_quote(VALUE str) { return rb_funcall(rb_cRegexp, rb_intern("escape"), 1, str); }
int rb_reg_options(VALUE re) { return (int)NUM2LONG(rb_funcall(re, rb_intern("options"), 0)); }

/* The Onigmo pattern of a Regexp, for the registers of a match (strscan's onig_match and onig_search, the Ruby syntax as
 * the runtime compiles a Regexp). The layer compiles it once per source and options and keeps it: a pattern is not freed
 * while the program runs. */
struct rx_entry { char *key; long klen; regex_t *re; };
static struct rx_entry *rx_entries;
static long rx_count, rx_cap;
regex_t *RREGEXP_PTR(VALUE re) {
  VALUE src = rb_funcall(re, rb_intern("source"), 0);
  /* the options are the flags after the last / of the inspect (the runtime has no Regexp#options): i, x, m as 1, 2, 4 */
  VALUE insp = rb_funcall(re, rb_intern("inspect"), 0);
  long opts = 0, islash = RSTRING_LEN(insp);
  while (islash > 0 && RSTRING_PTR(insp)[islash - 1] != '/') islash--;
  for (long i = islash; i < RSTRING_LEN(insp); i++) {
    char f = RSTRING_PTR(insp)[i];
    if (f == 'i') opts |= 1;
    else if (f == 'x') opts |= 2;
    else if (f == 'm') opts |= 4;
  }
  long slen = RSTRING_LEN(src), klen = slen + 1;
  char *key = ruby_xmalloc((size_t)klen);
  key[0] = (char)opts;
  memcpy(key + 1, RSTRING_PTR(src), (size_t)slen);
  for (long i = 0; i < rx_count; i++) {
    if (rx_entries[i].klen == klen && memcmp(rx_entries[i].key, key, (size_t)klen) == 0) { free(key); return rx_entries[i].re; }
  }
  OnigErrorInfo einfo;
  regex_t *re_out = NULL;
  int status = onig_new(&re_out, (const OnigUChar *)key + 1, (const OnigUChar *)key + klen, (OnigOptionType)opts,
                        ONIG_ENCODING_UTF8, ONIG_SYNTAX_RUBY, &einfo);
  if (status != ONIG_NORMAL) {
    OnigUChar err[ONIG_MAX_ERROR_MESSAGE_LEN];
    onig_error_code_to_str(err, status, &einfo);
    free(key);
    rb_raise(rb_eRegexpError, "%s", (const char *)err);
  }
  if (rx_count == rx_cap) {
    rx_cap = rx_cap ? rx_cap * 2 : 8;
    rx_entries = realloc(rx_entries, (size_t)rx_cap * sizeof *rx_entries);
  }
  rx_entries[rx_count].key = key;
  rx_entries[rx_count].klen = klen;
  rx_entries[rx_count].re = re_out;
  rx_count++;
  return re_out;
}
/* rb_reg_onig_match (CRuby 3.3+, used by strscan when the header has it): the match of str by re's pattern into regs. */
OnigPosition rb_reg_onig_match(VALUE re, VALUE str,
                               OnigPosition (*match)(regex_t *reg, VALUE str, struct re_registers *regs, void *args),
                               void *args, struct re_registers *regs) {
  return match(RREGEXP_PTR(re), str, regs, args);
}
/* sprintf of fmt with the arguments: fmt % [args] */
VALUE rb_str_format(int argc, const VALUE *argv, VALUE fmt) {
  return rb_funcall(fmt, rb_intern("%"), 1, rb_ary_new_from_values(argc, argv));
}
VALUE rb_f_sprintf(int argc, const VALUE *argv) {
  if (argc < 1) rb_raise(rb_eArgError, "too few arguments");
  return rb_str_format(argc - 1, argv + 1, argv[0]);
}
VALUE rb_str_succ(VALUE str) { return rb_funcall(str, rb_intern("succ"), 0); }
/* Marshal is not in the runtime */
VALUE rb_marshal_load(VALUE port) { (void)port; rb_raise(rb_eNotImpError, "Marshal is not in the mrbbc runtime"); return Qnil; }
void rb_match_busy(VALUE match) { (void)match; }
int rb_reg_region_copy(struct re_registers *to, const struct re_registers *from) {
  onig_region_copy(to, from);
  return 0;
}
/* onig_region_memsize is provided by Naraku (src/onigmo/api.c) */

/* ---- IO (ruby/io.h): its Ruby methods ---- */
int rb_io_descriptor(VALUE io) { return NUM2INT(rb_funcall(io, rb_intern("fileno"), 0)); }
void rb_io_set_nonblock(rb_io_t *fptr) {
  int flags = fcntl(fptr->fd, F_GETFL);
  if (flags < 0 || fcntl(fptr->fd, F_SETFL, flags | O_NONBLOCK) < 0) rb_sys_fail("fcntl");
}
void rb_eof_error(void) { rb_raise(rb_eEOFError, "end of file reached"); }
VALUE rb_io_getbyte(VALUE io) { return rb_funcall(io, rb_intern("getbyte"), 0); }
VALUE rb_io_gets(VALUE io) { return rb_funcall(io, rb_intern("gets"), 0); }
VALUE rb_io_close(VALUE io) { return rb_funcall(io, rb_intern("close"), 0); }
VALUE rb_io_flush(VALUE io) { return rb_funcall(io, rb_intern("flush"), 0); }
VALUE rb_io_print(int argc, const VALUE *argv, VALUE out) { return rb_funcallv(out, rb_intern("print"), argc, argv); }

/* ---- structs (rb_struct_define): a class of this layer's, not the runtime's Struct (whose members are lowered accessors).
 * The members are the class's hidden ivar __cx_members (an Array of Symbols, looked up the superclass chain), the values
 * an instance's hidden ivar __cx_values (an Array in member order). Its methods are C functions of this file. ---- */
static VALUE cx_struct_members_of(VALUE klass) {
  for (VALUE k = klass; tag(k) == MRBBC_CLS;) {
    MV c = mv(k), m, s;
    mrbbc_getiv(&m, &c, "__cx_members");
    if (tag(val(m)) == MRBBC_ARY) return val(m);
    mrbbc_superclass(&s, &c);
    k = val(s);
  }
  rb_raise(rb_eTypeError, "uninitialized struct");
}
static VALUE cx_struct_values(VALUE self) {
  MV o = mv(self), v;
  mrbbc_getiv(&v, &o, "__cx_values");
  if (tag(val(v)) == MRBBC_ARY) return val(v);
  long n = RARRAY_LEN(cx_struct_members_of(rb_obj_class(self)));
  VALUE a = rb_ary_new_capa(n);
  for (long i = 0; i < n; i++) rb_ary_push(a, Qnil);
  v = mv(a);
  mrbbc_setiv(&o, "__cx_values", &v);
  return a;
}
static long cx_struct_index(VALUE self, VALUE idx) {
  VALUE members = cx_struct_members_of(rb_obj_class(self));
  long n = RARRAY_LEN(members);
  if (FIXNUM_P(idx)) {
    long i = FIX2LONG(idx);
    if (i < 0) i += n;
    if (i < 0 || i >= n)
      rb_raise(rb_eIndexError, "offset %ld too %s for struct(size:%ld)", FIX2LONG(idx), FIX2LONG(idx) < 0 ? "small" : "large", n);
    return i;
  }
  VALUE sym = tag(idx) == MRBBC_STR ? rb_str_intern(idx) : idx;
  for (long i = 0; i < n; i++)
    if (RARRAY_AREF(members, i) == sym) return i;
  if (SYMBOL_P(sym)) rb_raise(rb_eNameError, "no member '%" PRIsVALUE "' in struct", rb_sym2str(sym));
  rb_raise(rb_eTypeError, "no implicit conversion of %s into Integer", rb_obj_classname(idx));
}
static VALUE cx_struct_init(int argc, VALUE *argv, VALUE self) {
  long n = RARRAY_LEN(cx_struct_members_of(rb_obj_class(self)));
  if (argc > n) rb_raise(rb_eArgError, "struct size differs");
  VALUE v = cx_struct_values(self);
  for (long i = 0; i < n; i++) rb_ary_store(v, i, i < argc ? argv[i] : Qnil);
  return Qnil;
}
/* a struct of this layer (rb_struct_define's class, or a subclass of it), or one the program made with Struct.new (the runtime's
 * Struct, whose members are its own: its accessors are called by name) */
static int cx_layer_struct(VALUE self) {
  for (VALUE k = rb_obj_class(self); tag(k) == MRBBC_CLS;) {
    MV c = mv(k), m, sup;
    mrbbc_getiv(&m, &c, "__cx_members");
    if (tag(val(m)) == MRBBC_ARY) return 1;
    mrbbc_superclass(&sup, &c);
    k = val(sup);
  }
  return 0;
}
VALUE rb_struct_aref(VALUE s, VALUE idx) {
  if (!cx_layer_struct(s)) {
    VALUE a = rb_funcall(rb_funcall(s, rb_intern("to_h"), 0), rb_intern("values"), 0);
    long i = NUM2LONG(idx);
    if (i < 0) i += RARRAY_LEN(a);
    return i < 0 || i >= RARRAY_LEN(a) ? Qnil : rb_ary_entry(a, i);
  }
  return rb_ary_entry(cx_struct_values(s), cx_struct_index(s, idx));
}
VALUE rb_struct_aset(VALUE s, VALUE idx, VALUE v) {
  rb_check_frozen(s);
  if (!cx_layer_struct(s)) return rb_funcall(s, rb_intern("[]="), 2, idx, v);
  rb_ary_store(cx_struct_values(s), cx_struct_index(s, idx), v);
  return v;
}
VALUE rb_struct_getmember(VALUE s, ID id) { return rb_struct_aref(s, rb_id2sym(id)); }
VALUE rb_struct_s_members(VALUE klass) { return rb_ary_dup(cx_struct_members_of(klass)); }
VALUE rb_struct_members(VALUE s) { return rb_struct_s_members(rb_obj_class(s)); }
VALUE rb_struct_size(VALUE s) {
  if (!cx_layer_struct(s)) return LONG2NUM(RARRAY_LEN(rb_funcall(rb_funcall(s, rb_intern("to_h"), 0), rb_intern("values"), 0)));
  return LONG2NUM(RARRAY_LEN(cx_struct_members_of(rb_obj_class(s))));
}
static VALUE cx_struct_to_a(VALUE self) { return rb_ary_dup(cx_struct_values(self)); }
static VALUE cx_struct_to_h(VALUE self) {
  VALUE members = cx_struct_members_of(rb_obj_class(self)), v = cx_struct_values(self), h = rb_hash_new();
  for (long i = 0; i < RARRAY_LEN(members); i++) rb_hash_aset(h, RARRAY_AREF(members, i), RARRAY_AREF(v, i));
  return h;
}
static VALUE cx_struct_eq(VALUE self, VALUE other) {
  if (self == other) return Qtrue;
  if (rb_obj_class(self) != rb_obj_class(other)) return Qfalse;
  return rb_equal(cx_struct_values(self), cx_struct_values(other)) ? Qtrue : Qfalse;
}
static VALUE cx_struct_inspect(VALUE self) {
  VALUE members = cx_struct_members_of(rb_obj_class(self)), v = cx_struct_values(self);
  VALUE name = rb_class_name(rb_obj_class(self));
  VALUE out = rb_utf8_str_new_cstr("#<struct ");
  if (!NIL_P(name)) {
    rb_str_append(out, name);
    rb_str_cat_cstr(out, " ");
  }
  for (long i = 0; i < RARRAY_LEN(members); i++) {
    if (i > 0) rb_str_cat_cstr(out, ", ");
    rb_str_append(out, rb_sym2str(RARRAY_AREF(members, i)));
    rb_str_cat_cstr(out, "=");
    rb_str_append(out, rb_inspect(RARRAY_AREF(v, i)));
  }
  rb_str_cat_cstr(out, ">");
  return out;
}
static VALUE cx_struct_get(VALUE self) {
  cx_frame *f = cx_top();
  return rb_struct_getmember(self, f->mid);
}
static VALUE cx_struct_set(VALUE self, VALUE v) {
  cx_frame *f = cx_top();
  const char *name = rb_id2name(f->mid);
  return rb_struct_aset(self, rb_id2sym(rb_intern2(name, (long)strlen(name) - 1)), v);
}
static VALUE cx_struct_s_members(VALUE klass) { return rb_struct_s_members(klass); }
/* a C function as a method's (the cast through void * keeps -Wcast-function-type quiet, as CRuby's own cast does) */
#define CX_M(f) ((VALUE (*)(void))(void *)(f))
static VALUE cx_struct_class(VALUE outer, const char *name, va_list ap) {
  VALUE members = rb_ary_new();
  for (const char *m; (m = va_arg(ap, const char *)) != NULL;) rb_ary_push(members, rb_id2sym(rb_intern(m)));
  VALUE klass = name == NULL ? rb_class_new(rb_cObject)
                : NIL_P(outer) ? rb_define_class(name, rb_cObject)
                               : rb_define_class_under(outer, name, rb_cObject);
  MV k = mv(klass), mm = mv(rb_ary_freeze(members));
  mrbbc_setiv(&k, "__cx_members", &mm);
  rb_define_method(klass, "initialize", CX_M(cx_struct_init), -1);
  rb_define_method(klass, "to_a", CX_M(cx_struct_to_a), 0);
  rb_define_method(klass, "deconstruct", CX_M(cx_struct_to_a), 0);
  rb_define_method(klass, "values", CX_M(cx_struct_to_a), 0);
  rb_define_method(klass, "to_h", CX_M(cx_struct_to_h), 0);
  rb_define_method(klass, "members", CX_M(rb_struct_members), 0);
  rb_define_method(klass, "size", CX_M(rb_struct_size), 0);
  rb_define_method(klass, "length", CX_M(rb_struct_size), 0);
  rb_define_method(klass, "==", CX_M(cx_struct_eq), 1);
  rb_define_method(klass, "[]", CX_M(rb_struct_aref), 1);
  rb_define_method(klass, "[]=", CX_M(rb_struct_aset), 2);
  rb_define_method(klass, "inspect", CX_M(cx_struct_inspect), 0);
  rb_define_method(klass, "to_s", CX_M(cx_struct_inspect), 0);
  rb_define_singleton_method(klass, "members", CX_M(cx_struct_s_members), 0);
  for (long i = 0; i < RARRAY_LEN(members); i++) {
    const char *m = rb_id2name(rb_sym2id(RARRAY_AREF(members, i)));
    char setter[256];
    snprintf(setter, sizeof setter, "%s=", m);
    rb_define_method(klass, m, CX_M(cx_struct_get), 0);
    rb_define_method(klass, setter, CX_M(cx_struct_set), 1);
  }
  return klass;
}
VALUE rb_struct_define(const char *name, ...) {
  va_list ap;
  va_start(ap, name);
  VALUE k = cx_struct_class(Qnil, name, ap);
  va_end(ap);
  return k;
}
VALUE rb_struct_define_under(VALUE outer, const char *name, ...) {
  va_list ap;
  va_start(ap, name);
  VALUE k = cx_struct_class(outer, name, ap);
  va_end(ap);
  return k;
}
VALUE rb_struct_alloc(VALUE klass, VALUE values) {
  values = rb_ary_to_ary(values);
  return rb_class_new_instance((int)RARRAY_LEN(values), RARRAY_CONST_PTR(values), klass);
}
VALUE rb_struct_new(VALUE klass, ...) {
  long n = RARRAY_LEN(cx_struct_members_of(klass));
  VALUE *args = alloca(sizeof(VALUE) * (size_t)(n > 0 ? n : 1));
  va_list ap;
  va_start(ap, klass);
  for (long i = 0; i < n; i++) args[i] = va_arg(ap, VALUE);
  va_end(ap);
  return rb_class_new_instance((int)n, args, klass);
}

/* ---- st_table (ruby/st.h): a chained hash table whose entries keep their insertion order, as CRuby's do ---- */
typedef struct st_entry {
  st_data_t key, record;
  st_index_t hash;
  struct st_entry *bnext;        /* the bucket's chain */
  struct st_entry *prev, *next;  /* the table's insertion order */
} st_entry;
struct st_table {
  const struct st_hash_type *type;
  st_index_t num_entries, nbins;  /* nbins is a power of two */
  st_entry **bins;
  st_entry *head, *tail;
};
static int st_num_compare(st_data_t a, st_data_t b) { return a != b; }
static st_index_t st_num_hash(st_data_t n) { return (st_index_t)n * 0x9E3779B97F4A7C15ull; }
static int st_str_compare(st_data_t a, st_data_t b) { return strcmp((const char *)a, (const char *)b); }
static st_index_t st_str_hash(st_data_t p) {
  const unsigned char *s = (const unsigned char *)p;
  st_index_t h = 1469598103934665603ull;  /* FNV-1a */
  for (; *s; s++) h = (h ^ *s) * 1099511628211ull;
  return h;
}
static const struct st_hash_type st_numhash_type = {st_num_compare, st_num_hash};
static const struct st_hash_type st_strhash_type = {st_str_compare, st_str_hash};

static void st_rehash(st_table *t, st_index_t nbins) {
  st_entry **bins = calloc(nbins, sizeof *bins), *e;
  if (bins == NULL) rb_memerror();
  for (e = t->head; e != NULL; e = e->next) {
    st_index_t i = e->hash & (nbins - 1);
    e->bnext = bins[i];
    bins[i] = e;
  }
  free(t->bins);
  t->bins = bins;
  t->nbins = nbins;
}
st_table *st_init_table_with_size(const struct st_hash_type *type, st_index_t size) {
  st_table *t = calloc(1, sizeof *t);
  st_index_t n = 8;
  if (t == NULL) rb_memerror();
  while (n < size) n <<= 1;
  t->type = type;
  st_rehash(t, n);
  return t;
}
st_table *st_init_table(const struct st_hash_type *type) { return st_init_table_with_size(type, 0); }
st_table *st_init_numtable(void) { return st_init_table(&st_numhash_type); }
st_table *st_init_numtable_with_size(st_index_t size) { return st_init_table_with_size(&st_numhash_type, size); }
st_table *st_init_strtable(void) { return st_init_table(&st_strhash_type); }
st_table *st_init_strtable_with_size(st_index_t size) { return st_init_table_with_size(&st_strhash_type, size); }

static st_entry *st_find(st_table *t, st_data_t key, st_index_t hash) {
  st_entry *e;
  for (e = t->bins[hash & (t->nbins - 1)]; e != NULL; e = e->bnext)
    if (e->hash == hash && t->type->compare(key, e->key) == 0) return e;
  return NULL;
}
static void st_unlink(st_table *t, st_entry *e) {
  st_entry **p = &t->bins[e->hash & (t->nbins - 1)];
  while (*p != e) p = &(*p)->bnext;
  *p = e->bnext;
  if (e->prev != NULL) e->prev->next = e->next;
  else t->head = e->next;
  if (e->next != NULL) e->next->prev = e->prev;
  else t->tail = e->prev;
  t->num_entries--;
  free(e);
}
int st_lookup(st_table *t, st_data_t key, st_data_t *value) {
  st_entry *e = st_find(t, key, t->type->hash(key));
  if (e == NULL) return 0;
  if (value != NULL) *value = e->record;
  return 1;
}
/* an existing key keeps its entry and gets the new value: returns 1 (as CRuby's), else makes an entry and returns 0 */
int st_insert(st_table *t, st_data_t key, st_data_t value) {
  st_index_t hash = t->type->hash(key), i;
  st_entry *e = st_find(t, key, hash);
  if (e != NULL) {
    e->record = value;
    return 1;
  }
  e = calloc(1, sizeof *e);
  if (e == NULL) rb_memerror();
  e->key = key;
  e->record = value;
  e->hash = hash;
  e->prev = t->tail;
  if (t->tail != NULL) t->tail->next = e;
  else t->head = e;
  t->tail = e;
  i = hash & (t->nbins - 1);
  e->bnext = t->bins[i];
  t->bins[i] = e;
  t->num_entries++;
  if (t->num_entries > t->nbins) st_rehash(t, t->nbins * 2);
  return 0;
}
void st_add_direct(st_table *t, st_data_t key, st_data_t value) { (void)st_insert(t, key, value); }
int st_delete(st_table *t, st_data_t *key, st_data_t *value) {
  st_entry *e = st_find(t, *key, t->type->hash(*key));
  if (e == NULL) {
    if (value != NULL) *value = 0;
    return 0;
  }
  *key = e->key;
  if (value != NULL) *value = e->record;
  st_unlink(t, e);
  return 1;
}
/* the callback's ST_DELETE removes the entry it was called for; ST_STOP ends the walk */
int st_foreach(st_table *t, st_foreach_callback_func *func, st_data_t arg) {
  st_entry *e = t->head;
  while (e != NULL) {
    st_entry *next = e->next;
    int r = func(e->key, e->record, arg);
    if (r == ST_STOP) break;
    if (r == ST_DELETE) st_unlink(t, e);
    e = next;
  }
  return 0;
}
void st_clear(st_table *t) {
  st_entry *e = t->head;
  while (e != NULL) {
    st_entry *next = e->next;
    free(e);
    e = next;
  }
  t->head = t->tail = NULL;
  t->num_entries = 0;
  memset(t->bins, 0, sizeof *t->bins * t->nbins);
}
void st_free_table(st_table *t) {
  if (t == NULL) return;
  st_clear(t);
  free(t->bins);
  free(t);
}

/* ---- what zlib's GzipFile names of the IO and transcoding API (the layer has no real IO objects or converters) ---- */
VALUE rb_str_locktmp(VALUE str) { return str; }    /* a single thread: nothing else can touch the String while it is locked */
VALUE rb_str_unlocktmp(VALUE str) { return str; }
VALUE rb_lastline_set(VALUE val) { return val; }   /* $_ is not kept */
VALUE rb_io_addstr(VALUE io, VALUE str) {
  rb_funcall(io, rb_intern("<<"), 1, str);
  return io;
}
VALUE rb_io_printf(int argc, const VALUE *argv, VALUE out) { return rb_funcallv(out, rb_intern("printf"), argc, argv); }
VALUE rb_file_open_str(VALUE fname, const char *modestr) {
  (void)fname; (void)modestr;
  rb_raise(rb_eNotImpError, "rb_file_open_str: files are not opened by the layer (the runtime's host I/O is not a value here)");
}
rb_econv_t *rb_econv_open_opts(const char *s, const char *d, int ecflags, VALUE ecopts) {
  (void)s; (void)d; (void)ecflags; (void)ecopts;
  rb_raise(rb_eNotImpError, "transcoding (rb_econv_open_opts) is not supported");
}
int rb_econv_prepare_opts(VALUE opthash, VALUE *ecopts) {
  (void)opthash;
  if (ecopts != NULL) *ecopts = Qnil;
  return 0;
}
VALUE rb_econv_str_convert(rb_econv_t *ec, VALUE src, int flags) {
  (void)ec; (void)src; (void)flags;
  rb_raise(rb_eNotImpError, "transcoding (rb_econv_str_convert) is not supported");
}
rb_econv_result_t rb_econv_convert(rb_econv_t *ec, const unsigned char **sp, const unsigned char *se, unsigned char **dp,
                                   unsigned char *de, int flags) {
  (void)ec; (void)sp; (void)se; (void)dp; (void)de; (void)flags;
  rb_raise(rb_eNotImpError, "transcoding (rb_econv_convert) is not supported");
}
void rb_econv_close(rb_econv_t *ec) { (void)ec; }
void rb_econv_check_error(rb_econv_t *ec) { (void)ec; }
VALUE rb_str_conv_enc_opts(VALUE str, rb_encoding *from, rb_encoding *to, int ecflags, VALUE ecopts) {
  (void)ecflags; (void)ecopts;
  return rb_str_conv_enc(str, from, to);
}
int rb_io_extract_encoding_option(VALUE opt, rb_encoding **enc_p, rb_encoding **enc2_p, int *fmode_p) {
  (void)opt; (void)enc_p; (void)enc2_p; (void)fmode_p;
  return 0;
}
