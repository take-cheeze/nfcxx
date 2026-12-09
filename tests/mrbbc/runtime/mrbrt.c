/* mrbrt: the runtime of the mruby bytecode producer (mrbrt.h). C99, -Wall -Wextra clean. The messages are the ones of the
 * pinned mruby 4.0.0 (probed with build/mruby-tool/bin/mruby; docs/notes/mrbbc-pathb.md, "Runtime errors"). */
#define MRBBC_RT_CORE 1
#include "mrbrt_internal.h"

const char *mrbbc_progname = "mrbbc";

/* The checked 64-bit multiply of the IR (scripts/pathb-qbe-emit.rb calls it for cmul): the same function as in
 * be/nfcxx_ldrt.c, defined here so the test links without that runtime. Nonzero when the product overflows. */
int __nfcxx_smul64_ovf(long a, long b) {
  long r;
  return __builtin_mul_overflow(a, b, &r);
}


/* The innermost frame the lowered code registered (mrbbc_gc_enter), and the values a helper protects while it allocates:
 * precise roots (MRBBC_GC_CONSERVATIVE 0, the default), see "the collector". */
static MrbbcGCFrame *gc_top = NULL;
#define PROTECT_MAX 64
static const MV *protected_root[PROTECT_MAX];
/* the protected values of the context that runs: the root context's array, or a fiber's own (see "Fiber") */
static const MV **protected = protected_root;
static int protect_n = 0;
/* Callers protect their own locals and gc_unprotect them before they return, so no stored address outlives its frame;
 * GCC 12+ cannot see that through the context pointer and reports -Wdangling-pointer at every inlined call. */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
RT_SHARED int gc_protect(const MV *v) {
  if (protect_n == PROTECT_MAX) mrbbc_raise("RuntimeError", "too many values protected from the collector");
  protected[protect_n++] = v;
  return protect_n - 1;
}
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
RT_SHARED void gc_unprotect(int mark) { protect_n = mark; }
static void gc_grow(const void *p, size_t n);
static void gc_collect(void);
RT_SHARED void check_mutable(const MV *v);
static int value_frozen(const MV *v);

static void str_reserve(MStr *s, size_t need);
/* The names CRuby 4.0 puts in encoding error messages: a conversion names BINARY as ASCII-8BIT, an incompatibility as
 * "BINARY (ASCII-8BIT)". */
static const char *enc_conv_name(unsigned char enc) {
  return enc == MRBBC_ENC_BINARY ? "ASCII-8BIT" : enc == MRBBC_ENC_USASCII ? "US-ASCII" : "UTF-8";
}
static const char *enc_compat_name(unsigned char enc) {
  return enc == MRBBC_ENC_BINARY ? "BINARY (ASCII-8BIT)" : enc == MRBBC_ENC_USASCII ? "US-ASCII" : "UTF-8";
}
static void raise_incompatible(unsigned char a, unsigned char b) {
  char msg[128];
  snprintf(msg, sizeof msg, "incompatible character encodings: %s and %s", enc_compat_name(a), enc_compat_name(b));
  mrbbc_raise("Encoding::CompatibilityError", msg);
}

static RuntimeGuard *runtime_guard;

RT_SHARED void buf_release(Buf *b) {
  if (b->guard) {
    Buf **at = &b->guard->buffers;
    while (*at && *at != b) at = &(*at)->guard_next;
    if (*at) *at = b->guard_next;
    b->guard = NULL;
  }
  free(b->p);
  b->p = NULL;
}

RT_SHARED void inspect_value(Buf *b, const MV *v);
static int is_encoding_object(const MV *v);
RT_SHARED MV to_s_string(const MV *v);
static void str_format(MV *dst, const MV *fmt, const MV *arg);
static void not_a_name(const MV *v);
static const char *name_cstr(const MV *v, char *buf, size_t size);
static void join_value(MV *dst, const MV *recv);
/* An Integer argument (mrb_as_int), defined with the String builtins below. */
RT_SHARED int64_t int_arg(const MV *v);
/* Complex (the section at the end) */
RT_SHARED void cpx_binop(int op, MV *dst, const MV *a, const MV *b);
RT_SHARED int cpx_send0(MV *dst, const MV *recv, int m);
RT_SHARED void cpx_format(Buf *b, const MV *v);
RT_SHARED int cpx_eq(const MV *a, const MV *b);
RT_SHARED void num_complex_send0(MV *dst, const MV *recv, int m);
RT_SHARED void cpx_class_new(MV *dst, const MV *recv, const MV *args, long nargs, int polar);
/* Time (the section at the end) */
RT_SHARED int time_send0(MV *dst, const MV *recv, int m);
RT_SHARED int time_send_gem(MV *dst, const MV *argv, long argc, long kw, const char *name);
RT_SHARED void time_binop(int op, MV *dst, const MV *a, const MV *b);
struct MTime;
RT_SHARED void time_inspect_buf(Buf *b, const struct MTime *t);
RT_SHARED int time_eq_values(const MV *a, const MV *b);
RT_SHARED int time_key_cmp(const MV *a, const MV *b);
RT_SHARED void time_init(const MV *obj, long argc, long kw);
RT_SHARED void time_alloc(MV *dst);
RT_SHARED int time_class_p(const MV *v);
RT_SHARED int time_responds(const char *name);
RT_SHARED void time_floor_ceil(MV *dst, const MV *recv, int mode);
/* grep, fill, uniq with a block, uniq! and Hash#invert (the section at the end) */
static void enum_grep(MV *dst, const MV *recv, const MV *pat, const MV *blk, int invert);
static void ary_fill(MV *dst, const MV *recv, const MV *args, long nargs, const MV *blk);
static void ary_uniq_by(MV *dst, const MV *recv, const MV *blk, int bang);
static void hash_invert(MV *dst, const MV *recv);
static MV enum_elements(const MV *recv, const char *name);
/* Set, Mutex and Monitor (the section at the end) */
static int is_set(const MV *v);
static int set_eq(const MV *a, const MV *b);
static int set_binop(int op, MV *dst, const MV *a, const MV *b);
static void set_inspect(Buf *b, const MV *v);
static int set_send0(MV *dst, const MV *recv, int m);
static int set_member(const MV *set, const MV *v);
static int set_put(const MV *set, const MV *v);
static int set_drop(const MV *set, const MV *v);
static void set_check_mutable(const MV *set);
static void set_elements(MV *dst, const MV *set);
static void set_merge_enum(const MV *set, const MV *v, int allow_nil);
static void set_init(const MV *obj, long argc, long kw, const MV *blk);
static int set_class_aref(MV *dst, const MV *cls, const MV *args, long nargs);
static void set_mutate(MV *dst, const MV *set, const MV *blk, int kind, int nil_when_same);
static void hash_of_value(MV *dst, const MV *v);
static int user_key_eql(const MV *x, const MV *y);
static int enum_multi_block(MV *out, const MV *recv, const MV *blk);
static void multi_pairs_firsts(MV *dst, const MV *pairs);
static void enum_inject(MV *dst, const MV *recv, const MV *blk, const MV *init, const MV *op, const char *name);
static int ary_spaceship(const MV *a, const MV *b);
static void regex_inspect(Buf *b, const MV *v);
static void match_inspect(Buf *b, const MV *v);
static void regex_init(const MV *obj, long argc, long kw);
RT_SHARED void random_init(const MV *obj, long argc, long kw);
RT_SHARED int lazy_value(const MV *v);
RT_SHARED void lazy_force(MV *dst, const MV *lz, long limit, const MV *each_blk, int one);
RT_SHARED void lazy_add(MV *dst, const MV *lz, int op, const MV *val);
RT_SHARED void lazy_of(MV *dst, const MV *recv);
static void count_set(unsigned char table[256], const MStr *set);
static long utf8_span(const char *p, long len);
static int64_t utf8_decode(const unsigned char *p, long n, long *pos);
static long str_char_span(const MStr *s, long i);


static void hash_dirty(MHash *h);
RT_SHARED MHash *hash_of(const MV *v);


static MClass *object_cls(void);
RT_SHARED MClass *builtin_cls(int k);
static void set_new(MV *dst, MClass *cls);
static MClass *class_of_value(const MV *v);
static int is_main_object(const MV *v);
RT_SHARED void no_method(const char *name, const MV *recv) __attribute__((noreturn));
static MClass *class_registry = NULL;
static int gem_const_hidden(const char *name); /* mrbgem layers: a class of a removed gem */
static int host_argc;
static char **host_argv;
static MV host_args, host_streams[3];
static MV thread_current_v, thread_locals_v; /* Thread.current and its fiber-local variables (sys_send0) */
static MV child_status_v; /* $?: the Process::Status of the last child waited for (nil before any); see "Child processes" */
static int status_obj(const MV *v);
static void status_text(Buf *b, const MV *v, int inspect);
static int64_t status_raw(const MV *v);
static int sys_is(const MV *recv, const char *name);
static int sys_name(const char *name);
static MClass *sys_class(const char *name);
static int sys_const(MV *dst, const MClass *c, const char *name);
static int thread_obj(const MV *v);
static void thread_aref(MV *dst, const MV *key);
static void thread_aset(const MV *key, const MV *v);
static void sys_send0(MV *dst, const MV *recv, int m);
static void sys_clock_gettime(MV *dst, const MV *recv, const MV *id);
static void slice_bang1(MV *dst, const MV *recv, const MV *arg);
static void slice_bang(MV *dst, const MV *recv, const MV *args, long nargs);
static int host_args_ready;
static int host_constant(MV *dst, const char *name);
/* URI (the uri library; see "URI" at the end) */
static MClass *uri_module_cls(void);
static int is_uri_object(const MV *v);
static MV uri_to_s_value(const MV *u);
static void uri_inspect(Buf *b, const MV *u);
static int uri_eq(const MV *a, const MV *b);
static int uri_hook(MV *dst, const MV *recv, const MV *arg, const char *name);

/* The class each method body is defined on, by the method's number (the TDEF's class; Object for a top-level def). A SUPER
 * looks from the superclass of that class. */
static MClass *pending_alias_owner = NULL;
/* the instance variable of the run-time accessor (MDef.ivar) a lookup has just found, for mrbbc_dyn_attr_call */
static const char *pending_dyn_ivar = NULL;
/* the block of the define_method entry (MDef.proc) a lookup has just found, for mrbbc_dm_call; NULL for any other entry */
static const MV *pending_dm_proc = NULL;
static int pending_dm_kd = 0;
/* and its super's start (MDef.dm_owner, dm_sym, dm_kind) */
static struct MClass *pending_dm_owner = NULL;
static long pending_dm_sym = -1;
static int pending_dm_kind = 0;
/* the keyword flag mrbbc_dm_call hands to a define_method block of keyword parameters (its prologue reads it, mrbbc_dm_kw) */
static long dm_entry_kw = 0;
static MClass **owners = NULL;
static int owners_n = 0;
static unsigned char *owner_kinds = NULL;
/* the owners of the native methods (ids from MRBBC_NATIVE_ID_BASE on), by id - MRBBC_NATIVE_ID_BASE: kept apart, so the
 * first one does not grow the program's table to MRBBC_NATIVE_ID_BASE entries (80 KB, much of a microcontroller's RAM) */
static MClass **native_owners = NULL;
static int native_owners_n = 0;
static unsigned char *native_owner_kinds = NULL;

static void owner_grow(MClass ***list, unsigned char **kinds, int *n, int k) {
  int i;
  if (k < *n) return;
  {
    MClass **p = realloc(*list, (size_t)(k + 1) * sizeof *p);
    unsigned char *q;
    if (p == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    *list = p;
    q = realloc(*kinds, (size_t)(k + 1) * sizeof *q);
    if (q == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    *kinds = q;
  }
  for (i = *n; i <= k; i++) {
    (*list)[i] = NULL;
    (*kinds)[i] = OWNER_INSTANCE;
  }
  *n = k + 1;
}

static void set_owner(int id, MClass *c, int kind) {
  if (id >= MRBBC_NATIVE_ID_BASE) {
    int k = id - MRBBC_NATIVE_ID_BASE;
    owner_grow(&native_owners, &native_owner_kinds, &native_owners_n, k);
    native_owners[k] = c;
    native_owner_kinds[k] = (unsigned char)kind;
    return;
  }
  owner_grow(&owners, &owner_kinds, &owners_n, id);
  owners[id] = c;
  owner_kinds[id] = (unsigned char)kind;
}

/* the owner of method number id and its kind (NULL and OWNER_INSTANCE for a number set_owner was not given) */
static MClass *owner_of(int id, int *kind) {
  if (id >= MRBBC_NATIVE_ID_BASE && id - MRBBC_NATIVE_ID_BASE < native_owners_n) {
    *kind = native_owner_kinds[id - MRBBC_NATIVE_ID_BASE];
    return native_owners[id - MRBBC_NATIVE_ID_BASE];
  }
  if (id >= 0 && id < owners_n) {
    *kind = owner_kinds[id];
    return owners[id];
  }
  *kind = OWNER_INSTANCE;
  return NULL;
}

static void raise_record(const char *cls, const char *message, const MV *exception) __attribute__((noreturn));
static void raise_record(const char *cls, const char *message, const MV *exception) {
  if (runtime_guard) {
    snprintf(runtime_guard->error->kind, sizeof runtime_guard->error->kind, "%s", cls);
    snprintf(runtime_guard->error->message, sizeof runtime_guard->error->message, "%s", message);
    runtime_guard->error->exception = exception != NULL ? *exception : nil_value();
    /* Free live temporary buffers before longjmp invalidates the stack records that own them. */
    while (runtime_guard->buffers) buf_release(runtime_guard->buffers);
    longjmp(runtime_guard->jump, 1);
  }
  fflush(stdout);
  /* An empty message prints as the class alone, as mruby's error printer does. */
  if (message[0] == '\0') fprintf(stderr, "%s: %s\n", mrbbc_progname, cls);
  else fprintf(stderr, "%s: %s (%s)\n", mrbbc_progname, message, cls);
  exit(1);
}

/* Exception#cause: a raise of a new error (mrbbc_raise, and Kernel#raise in mrbbc_raise_call) while $! is an exception
 * (in a rescue clause, an ensure clause during an exception, or a method either calls) makes the error's exception object
 * at once and records $! as its cause (the hidden ivar "cause"), as CRuby's raise does; `raise ..., cause: x` gives the cause
 * (explicit_cause, nil for none). A raised exception object keeps a cause it has; the cause is never the exception itself. A
 * re-raise (mrbbc_reraise: a rescue that does not match, an ensure's RAISEIF, a bare raise) does not change it, nor does a
 * throw. Only with a handler to take the error: an uncaught one prints no cause. */
static void raise_new(const char *cls, const char *message, const MV *exception) __attribute__((noreturn));
void mrbbc_raise(const char *cls, const char *message) {
  raise_new(cls, message, NULL);
}

/* A raw malloc'd buffer: the items of an array, the keys and values of a hash, a class's full name, or a temporary of one
 * call. It is owned by its object (freed when the object is swept) or by the call; it is never a collected object. */
static void *alloc(size_t n) {
  void *p = malloc(n);
  if (p == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  return p;
}

/* The builtin codes of the program: a runtime compiled with the header of scripts/mrbbc-used-builtins.rb (-include) has
 * MRBBC_USED_<NAME>(code) for a dispatcher whose codes the program and the runtime pass are all known. Each such dispatcher
 * refuses any other code first, so the compiler drops the cases of the codes nothing passes. */
#if defined(MRBBC_USED_SEND0) || defined(MRBBC_USED_SEND_MORE) || defined(MRBBC_USED_SEND1_MORE) || \
    defined(MRBBC_USED_BLK_MISC) || defined(MRBBC_USED_ITER) || defined(MRBBC_USED_CORE_MORE)
static void builtin_dropped(const char *dispatcher, int code) __attribute__((noreturn, cold));
static void builtin_dropped(const char *dispatcher, int code) {
  char msg[160];
  snprintf(msg, sizeof msg, "the builtin %d of %s is not in this build of the runtime (mrbbc-used-builtins.rb)", code,
           dispatcher);
  mrbbc_raise("NotImplementedError", msg);
}
#endif
#define BUILTIN_USED(macro, dispatcher, code) \
  do {                                        \
    if (!macro(code)) builtin_dropped(dispatcher, code); \
  } while (0)

/* The C stack holds the helpers' pointers, and a derived pointer (an element's address) can outlive its base in a register.
 * Passing the base here keeps it live until this point, so a collection in between cannot free what the derived one reads. */
static void keep_alive(const void *p) { __asm__ volatile("" : : "g"(p) : "memory"); }

/* Memory for the objects. Under the 4-byte layout on a 64-bit host (MRBBC_VALUE 4 on x86-64), a value holds a 32-bit
 * address, so the objects come from an arena mapped below 2 GB (MAP_32BIT), with free lists by size class; everywhere else
 * they come from malloc. gc_alloc and free_object call these. */
#if MRBBC_VALUE == 4 && UINTPTR_MAX > 0xffffffffu
#if !defined(__x86_64__)
#error "MRBBC_VALUE 4 on a 64-bit host needs MAP_32BIT (x86-64 Linux)"
#endif
#define ARENA_SMALL 2048 /* classes of 16 bytes up to this size, then powers of two */
static char *arena_next, *arena_end;
static void *arena_free_small[ARENA_SMALL / 16 + 1];
static void *arena_free_big[33];

static size_t arena_class(size_t n, int *big) {
  size_t k = 12;
  if (n <= ARENA_SMALL) {
    *big = 0;
    return (n + 15) / 16;
  }
  *big = 1;
  while (((size_t)1 << k) < n) k++;
  return k;
}

static void *raw_alloc(size_t n, unsigned *block) {
  int big;
  size_t k = arena_class(n, &big), sz = big ? (size_t)1 << k : k * 16;
  void **list = big ? &arena_free_big[k] : &arena_free_small[k];
  void *p;
  *block = (unsigned)(big ? 256 + k : k);
  if (*list != NULL) {
    p = *list;
    *list = *(void **)p;
    return p;
  }
  if (arena_next == NULL) {
    size_t len = (size_t)1 << 30;
    void *m = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT | MAP_NORESERVE, -1, 0);
    while (m == MAP_FAILED && len > ((size_t)1 << 24)) {
      len >>= 1;
      m = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT | MAP_NORESERVE, -1, 0);
    }
    if (m == MAP_FAILED) return NULL;
    arena_next = m;
    arena_end = arena_next + len;
  }
  if ((size_t)(arena_end - arena_next) < sz) return NULL;
  p = arena_next;
  arena_next += sz;
  return p;
}

static void raw_free(void *p, unsigned block) {
  void **list = block >= 256 ? &arena_free_big[block - 256] : &arena_free_small[block];
  *(void **)p = *list;
  *list = p;
}
#else
static void *raw_alloc(size_t n, unsigned *block) {
  *block = 0;
  return malloc(n);
}
static void raw_free(void *p, unsigned block) {
  (void)block;
  free(p);
}
#endif



void mrbbc_int_new(MV *dst, long long i) { *dst = int_value((int64_t)i); }

int mrbbc_int_read(const MV *value, int64_t *out) {
  if (tag_of(value) != MRBBC_INT) return 0;
  *out = int_of(value);
  return 1;
}

long long mrbbc_int_require(const MV *value) {
  int64_t out;
  if (!mrbbc_int_read(value, &out)) mrbbc_raise("TypeError", "i64 export must return an Integer");
  return (long long)out;
}

void mrbbc_flt_new(MV *dst, long long bits) {
  int64_t i = (int64_t)bits;
  double d;
  memcpy(&d, &i, sizeof d);
  *dst = flt_value(d);
}
/* the bits (IEEE 754 binary64) of the Float v: the inverse of mrbbc_flt_new */
long long mrbbc_flt_bits(const MV *v) {
  double d = flt_of(v);
  int64_t i;
  memcpy(&i, &d, sizeof i);
  return (long long)i;
}

/* The numeric tags: an Integer or a Float. A Float is compared as a double, as mruby does (an Integer past 2**53 is rounded). */
RT_SHARED int big_cmp_mv(const MV *a, const MV *b);

RT_SHARED char *big_text_of(const MV *v);
static void str_to_i(MV *dst, const MStr *s);

int mrbbc_tag(const MV *v) { return tag_of(v); }
int mrbbc_truthy_ptr(const void *v) {
  int t = tag_of((const MV *)v);
  return t != MRBBC_NIL && t != MRBBC_FALSE;
}

/* Symbols are interned by name: a value holds the index, and the names are the module's static strings. */
static const char **sym_names;
static long sym_count, sym_cap;
static long *sym_table; /* open addressing: index + 1, or 0 for an empty entry */
static long sym_table_cap;

static unsigned long name_hash(const char *s) {
  unsigned long h = 2166136261u;
  for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
  return h;
}

static void sym_rehash(void) {
  long cap = sym_table_cap ? sym_table_cap * 2 : 64, k;
  long *t = calloc((size_t)cap, sizeof *t);
  if (t == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  for (k = 0; k < sym_count; k++) {
    unsigned long i = name_hash(sym_names[k]) & (unsigned long)(cap - 1);
    while (t[i]) i = (i + 1) & (unsigned long)(cap - 1);
    t[i] = k + 1;
  }
  free(sym_table);
  sym_table = t;
  sym_table_cap = cap;
}

static long intern(const char *name) {
  unsigned long i;
  if (2 * (sym_count + 1) > sym_table_cap) sym_rehash();
  i = name_hash(name) & (unsigned long)(sym_table_cap - 1);
  for (; sym_table[i]; i = (i + 1) & (unsigned long)(sym_table_cap - 1)) {
    const char *n = sym_names[sym_table[i] - 1];
    if (n == name || strcmp(n, name) == 0) return sym_table[i] - 1;
  }
  if (sym_count == sym_cap) {
    long cap = sym_cap ? sym_cap * 2 : 32;
    const char **p = realloc(sym_names, (size_t)cap * sizeof *p);
    if (p == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    sym_names = p;
    sym_cap = cap;
  }
  sym_names[sym_count] = name;
  sym_table[i] = sym_count + 1;
  return sym_count++;
}

static long intern_lookup(const char *name) {
  unsigned long i;
  if (sym_table_cap == 0) return -1;
  i = name_hash(name) & (unsigned long)(sym_table_cap - 1);
  for (; sym_table[i]; i = (i + 1) & (unsigned long)(sym_table_cap - 1)) {
    const char *n = sym_names[sym_table[i] - 1];
    if (n == name || strcmp(n, name) == 0) return sym_table[i] - 1;
  }
  return -1;
}

RT_SHARED const char *sym_of(const MV *v) { return sym_names[sym_index(v)]; }



static MStr *new_str_storage(long n) {
  MStr *s;
  if (n < 0 || (uint64_t)n > UINT32_MAX - sizeof(MStr) - 1) mrbbc_raise("ArgumentError", "argument too big");
  s = gc_alloc(GC_STR, sizeof(MStr));
  if ((size_t)n < MRBBC_STR_INLINE) {
    s->cap = MRBBC_STR_INLINE;
    s->p = s->inline_buf;
  } else {
    s->cap = (size_t)n + 1;
    s->p = alloc(s->cap);
    gc_grow(s, s->cap);
  }
  s->len = n;
  s->p[n] = '\0';
  return s;
}

RT_SHARED MV new_str_value(const char *p, long n) {
  MStr *s = new_str_storage(n);
  MV v;
  if (n > 0) memcpy(s->p, p, (size_t)n);
  set_obj(&v, MRBBC_STR, s);
  return v;
}

/* A new String of the bytes, tagged enc: the derived Strings (slices, case mappings, splits) take their receiver's tag */
RT_SHARED MV new_str_enc(unsigned char enc, const char *p, long n) {
  MV v = new_str_value(p, n);
  str_of(&v)->enc = enc;
  return v;
}

void mrbbc_set_bool(MV *dst, int truth) { *dst = bool_value(truth); }
void mrbbc_set_nil(MV *dst) { *dst = nil_value(); }

int mrbbc_str_view(const MV *value, const char **data, long *size) {
  if (tag_of(value) != MRBBC_STR) return 0;
  *data = str_of(value)->p; *size = str_of(value)->len; return 1;
}
void mrbbc_foreign_new(MV *dst, const void *domain, void *data, void (*release)(void *)) {
  mrbbc_foreign_new_marked(dst, domain, data, release, NULL);
}
void mrbbc_foreign_new_marked(MV *dst, const void *domain, void *data, void (*release)(void *), void (*mark)(void *)) {
  MForeign *value = gc_alloc(GC_FOREIGN, sizeof *value);
  value->domain = domain; value->data = data; value->release = release; value->mark = mark;
  *dst = ptr_value(MRBBC_FOREIGN, value);
}
void *mrbbc_foreign_data(const MV *value, const void *domain) {
  MForeign *foreign;
  if (tag_of(value) != MRBBC_FOREIGN) return NULL;
  foreign = ptr_of(value);
  return foreign->domain == domain ? foreign->data : NULL;
}

void mrbbc_range_new(MV *dst, const MV *first, const MV *last, int exclude_end) {
  MV roots[2];
  MrbbcGCFrame frame;
  MRange *range;
  if ((tag_of(first) != MRBBC_INT && tag_of(first) != MRBBC_NIL) ||
      (tag_of(last) != MRBBC_INT && tag_of(last) != MRBBC_NIL))
    mrbbc_raise("NotImplementedError", "only Integer/nil Range bounds are lowered");
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *first;
  roots[1] = *last;
  range = gc_alloc(GC_RANGE, sizeof *range);
  range->first = roots[0];
  range->last = roots[1];
  range->exclude = exclude_end != 0;
  *dst = ptr_value(MRBBC_RANGE, range);
  mrbbc_gc_leave(&frame);
}

void mrbbc_str_new(MV *dst, const char *p, long n) {
  MV v = new_str_value(p, n);
  *dst = v;
}

/* A frozen string literal: the same bytes, and a string whose header prevents mutation */
void mrbbc_str_new_frozen(MV *dst, const char *p, long n) {
  MV v = new_str_value(p, n);
  HDR(ptr_of(&v))->frozen = 1;
  *dst = v;
}


void mrbbc_sym(MV *dst, const char *name) { *dst = sym_value(intern(name)); }

/* Object, the root class: made on first use (a root of the collector), so that under the 4-byte layout its address is the
 * arena's. */
static MClass *object_cls(void) {
  static MClass *object;
  if (object == NULL) {
    object = gc_alloc(GC_CLS, sizeof *object);
    object->key = object->name = "Object";
  }
  return object;
}

RT_SHARED const char *class_name(const MV *v);

/* The methods and classes of the program (see MDef and MClass above). mrbbc_def and mrbbc_def_in add an entry to the list
 * of Object or of a class, so a redefinition wins. A self call (mrbbc_find) looks in the class of self when self is an
 * object, then in Object. An explicit receiver's call (mrbbc_find_send) looks in the receiver's class only: a top-level
 * method is private, so reaching one of those with an explicit receiver is a NoMethodError. A wrong argument count is an
 * ArgumentError and a name nothing defines a NoMethodError. */
/* A redefinition of a name in the same list takes the entry's place: find_def returns the first entry of a name, so the
 * newest definition is what a lookup gets either way, and a program that defines a method in a loop does not grow the list. */
/* ---- lookup caches ----
 * The method lookup (find_chain) and the instance variable lookup (ivar_node) walk lists of names. Two direct-mapped caches
 * keep their recent hits, keyed by the pointers involved (the class where the lookup starts, or the object's ivar list, and
 * the name the caller passes: the lowered code passes the same static string for a name at every site, so a cached entry is
 * hit without comparing a byte). An entry is only made for a match of the name pointer itself (a node found by strcmp is not
 * cached), so a name buffer that changes under the same pointer never hits an entry made for another name. Each cache has an
 * epoch that its entries must match: a collection (it may free an object, its ivar nodes, or a class) bumps both, and a
 * change of any method table, include list or superclass bumps the method cache's. */
static unsigned long ivar_epoch = 1, meth_epoch = 1;
typedef struct IvarCache { const void *owner; const char *name; struct MIvar *node; unsigned long epoch; } IvarCache;
typedef struct MethCache { const void *cls; const char *name; MDef *def; struct MClass *where; unsigned long epoch; } MethCache;
/* entries (powers of two): 4096 each on a hosted target (about 300 KiB of tables), 64 on a microcontroller, whose SRAM
 * (the Wio Terminal's 192 KiB) they would fill; -DMRBBC_LOOKUP_CACHE=entries sets both */
#ifdef MRBBC_LOOKUP_CACHE
#define IVAR_CACHE_SIZE (MRBBC_LOOKUP_CACHE)
#define METH_CACHE_SIZE (MRBBC_LOOKUP_CACHE)
#elif defined(__unix__) || defined(__APPLE__) || defined(_WIN32)
#define IVAR_CACHE_SIZE 4096
#define METH_CACHE_SIZE 4096
#else
#define IVAR_CACHE_SIZE 64
#define METH_CACHE_SIZE 64
#endif
static IvarCache ivar_cache[IVAR_CACHE_SIZE];
static MethCache meth_cache[METH_CACHE_SIZE];
static size_t lookup_slot(const void *a, const char *b, size_t size) {
  uint64_t h = (uint64_t)(uintptr_t)a * UINT64_C(0x9E3779B97F4A7C15) ^ (uint64_t)(uintptr_t)b * UINT64_C(0xC2B2AE3D27D4EB4F);
  return (size_t)(h >> 40) & (size - 1);
}

static void add_def(MDef **head, const char *name, int id, long min, long max, int flags) {
  MDef *d;
  long sym = intern(name);
  meth_epoch++;
  for (d = *head; d != NULL && d->sym != sym; d = d->next) {
  }
  if (d == NULL) {
    d = gc_alloc(GC_DEF, sizeof *d);
    d->next = *head;
    *head = d;
  }
  d->name = name;
  d->sym = sym;
  d->visibility = strcmp(name, "initialize") == 0 || strcmp(name, "initialize_copy") == 0 ||
                  strcmp(name, "respond_to_missing?") == 0 ? 1 : 0;
  d->alias_owner = NULL;
  d->ivar = NULL;
  d->has_proc = 0;
  d->dm_owner = NULL;
  d->dm_sym = -1;
  d->dm_kind = 0;
  d->id = id;
  d->min = min;
  d->max = max;
  d->kd = flags & 1;
  d->fast = (flags & 2) != 0;
}

/* find_def with the name's interned id in *sym, looked up on the first list that needs it (-2 before that), so a walk over
 * a chain of classes hashes the name once; an empty list needs none. */
static MDef *find_def_sym(MDef *d, const char *name, long *sym) {
  MDef *e;
  /* the same static string first (no byte compared), then interned sym id */
  if (d == NULL) return NULL;
  for (e = d; e != NULL; e = e->next) {
    if (e->name == name) return e;
  }
  if (*sym == -2) *sym = intern_lookup(name);
  if (*sym < 0) return NULL;
  for (; d != NULL; d = d->next) {
    if (d->sym == *sym) return d;
  }
  return NULL;
}

static MDef *find_def(MDef *d, const char *name) {
  long sym = -2;
  return find_def_sym(d, name, &sym);
}

/* A count outside min..max is mruby's ArgumentError, whose message names the required count only (vm.c's ENTER gives
 * argnum_error(m1+m2)), even when the method has optional parameters. The keyword hash of a call counts as a positional
 * argument when the method has no keyword parameters (vm.c's check_argument_count and ENTER). */
static int check_arity(const MDef *d, long argc, long kw) {
  /* kw: 0 for no keyword argument, 1 for keywords, 2 for an empty `**h` splat (see mrbbc_kw_flag). Keywords count as a
   * positional argument of a method without keyword parameters; an empty splat does so only for the fast path of ENTER. */
  long count = argc + (kw == 1 && !d->kd ? 1 : 0), given;
  if (kw == 2 && !d->kd && d->fast) count = argc + 1;
  if (count < d->min || (d->max >= 0 && count > d->max)) {
    char msg[128];
    /* the count mruby's message gives (vm.c's argnum_error reads ci->n): a body of required parameters only (the fast path of
     * ENTER, where the count is checked before the keyword hash is counted) and a body with keyword parameters give the
     * positional arguments, and a call of no positional arguments but keywords counts the hash as one; any other body
     * (optional, rest or post parameters) gives the count with the keyword hash */
    if (!d->kd && d->max != d->min) given = count;
    else given = argc + (argc == 0 && kw == 1 ? 1 : 0);
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld)", given, d->min);
    mrbbc_raise("ArgumentError", msg);
  }
  pending_alias_owner = d->alias_owner;
  pending_dyn_ivar = d->ivar;
  pending_dm_proc = d->has_proc ? &d->proc : NULL;
  pending_dm_kd = d->kd;
  pending_dm_owner = d->dm_owner;
  pending_dm_sym = d->dm_sym;
  pending_dm_kind = d->dm_kind;
  return d->id;
}


/* The method of the name in the modules c includes (mrbbc_include): the last included first, each module before the modules it
 * includes itself (Ruby's ancestors: C, M2, M2's modules, M1, ...), and after the modules it prepends (mrbbc_prepend). where
 * gets the module it is found in. */
static MDef *find_in_pres_sym(MClass *c, const char *name, MClass **where, long *sym);
static MDef *find_in_incs_sym(MClass *c, const char *name, MClass **where, long *sym) {
  long i;
  for (i = c->ninc; i-- > 0;) {
    MClass *m = c->incs[i];
    MDef *d = m->npre != 0 ? find_in_pres_sym(m, name, &m, sym) : NULL;
    if (d == NULL) d = find_def_sym(m->defs, name, sym);
    if (d == NULL && m->ninc != 0) d = find_in_incs_sym(m, name, &m, sym);
    if (d != NULL) {
      if (where != NULL) *where = m;
      return d;
    }
  }
  return NULL;
}

/* The method of the name in the modules c prepends (mrbbc_prepend): the last prepended first, each module after the modules it
 * prepends itself and before those it includes (Ruby's ancestors: P2's prepends, P2, P2's modules, P1, ..., C). */
static MDef *find_in_pres_sym(MClass *c, const char *name, MClass **where, long *sym) {
  long i;
  for (i = c->npre; i-- > 0;) {
    MClass *m = c->pres[i];
    MDef *d = m->npre != 0 ? find_in_pres_sym(m, name, &m, sym) : NULL;
    if (d == NULL) d = find_def_sym(m->defs, name, sym);
    if (d == NULL && m->ninc != 0) d = find_in_incs_sym(m, name, &m, sym);
    if (d != NULL) {
      if (where != NULL) *where = m;
      return d;
    }
  }
  return NULL;
}

static MDef *find_in_incs(MClass *c, const char *name, MClass **where) {
  long sym = -2;
  return find_in_incs_sym(c, name, where, &sym);
}

/* The first method of the name on c, the modules it includes, or its superclasses (every chain ends at Object). where gets the
 * class (or module) it is found in. */
static MDef *find_chain_walk(MClass *c, const char *name, MClass **where) {
  long sym = -2;
  for (; c != NULL; c = c->super) {
    MDef *d = c->npre != 0 ? find_in_pres_sym(c, name, where, &sym) : NULL;
    if (d != NULL) return d;
    d = find_def_sym(c->defs, name, &sym);
    if (d != NULL) {
      if (where != NULL) *where = c;
      return d;
    }
    if (c->ninc != 0 && (d = find_in_incs_sym(c, name, where, &sym)) != NULL) return d;
  }
  return NULL;
}

/* find_chain_walk through the method cache (see "lookup caches") */
static MDef *find_chain(MClass *c, const char *name, MClass **where) {
  MethCache *e = &meth_cache[lookup_slot(c, name, METH_CACHE_SIZE)];
  MClass *at = NULL;
  MDef *d;
  if (e->cls == c && e->name == name && e->epoch == meth_epoch) {
    if (where != NULL) *where = e->where;
    return e->def;
  }
  d = find_chain_walk(c, name, &at);
  if (d != NULL && d->name == name) {
    e->cls = c;
    e->name = name;
    e->def = d;
    e->where = at;
    e->epoch = meth_epoch;
  }
  if (d != NULL && where != NULL) *where = at;
  return d;
}

/* The ancestors of c that a method lookup visits, in order (Ruby's ancestors): each class, then the modules it includes (the
 * last included first, each followed by its own modules; a module already listed for the same class is not listed again),
 * then its superclass. The list is a malloc'ed vector (the caller frees it) of *n classes. */
static void mro_push(MClass ***v, long *n, long *cap, MClass *c) {
  if (*n == *cap) {
    long ncap = *cap ? 2 * *cap : 16;
    MClass **p = realloc(*v, (size_t)ncap * sizeof *p);
    if (p == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    *v = p;
    *cap = ncap;
  }
  (*v)[(*n)++] = c;
}
static void mro_prepends(MClass ***v, long *n, long *cap, long from, MClass *c);
static void mro_expand(MClass ***v, long *n, long *cap, long from, MClass *c) {
  long i, j;
  for (i = c->ninc; i-- > 0;) {
    MClass *m = c->incs[i];
    int seen = 0;
    for (j = from; j < *n && !seen; j++) seen = (*v)[j] == m;
    if (seen) continue;
    mro_prepends(v, n, cap, from, m);
    mro_push(v, n, cap, m);
    mro_expand(v, n, cap, from, m);
  }
}
/* the modules c prepends (mrbbc_prepend), the last prepended first, each with its own prepends before it and its includes after */
static void mro_prepends(MClass ***v, long *n, long *cap, long from, MClass *c) {
  long i, j;
  for (i = c->npre; i-- > 0;) {
    MClass *m = c->pres[i];
    int seen = 0;
    for (j = from; j < *n && !seen; j++) seen = (*v)[j] == m;
    if (seen) continue;
    mro_prepends(v, n, cap, from, m);
    mro_push(v, n, cap, m);
    mro_expand(v, n, cap, from, m);
  }
}
static MClass **mro_of(MClass *c, long *n) {
  MClass **v = NULL;
  long cap = 0;
  *n = 0;
  for (; c != NULL; c = c->super) {
    long from = *n;
    mro_prepends(&v, n, &cap, from, c);
    mro_push(&v, n, &cap, c);
    mro_expand(&v, n, &cap, *n - 1, c);
  }
  return v;
}

/* Whether c is m or has m among its ancestors (its superclasses and the modules it and they include or prepend). */
static int has_ancestor(MClass *c, MClass *m) {
  for (; c != NULL; c = c->super) {
    long i;
    if (c == m) return 1;
    for (i = 0; i < c->ninc; i++) {
      if (has_ancestor(c->incs[i], m)) return 1;
    }
    for (i = 0; i < c->npre; i++) {
      if (has_ancestor(c->pres[i], m)) return 1;
    }
  }
  return 0;
}

/* ALIAS copies the current method entry and arity. Its invocation uses the installing class for super lookup,
 * while the body retains the original method name (mruby resolves an alias proc to that name). */
static int builtin_name(const char *name);
void mrbbc_alias(const MV *target, const char *name, const char *old) {
  MClass *c = tag_of(target) == MRBBC_CLS ? cls_of(target) : object_cls();
  MV owner = ptr_value(MRBBC_CLS, c);
  check_mutable(&owner);
  MDef *d = find_chain(c, old, NULL);
  if (d == NULL) {
    char msg[512];
    if (builtin_name(old)) {
      snprintf(msg, sizeof msg, "alias of the builtin method '%s' is not lowered yet", old);
      mrbbc_raise("NotImplementedError", msg);
    }
    snprintf(msg, sizeof msg, "undefined method '%s' for class %s", old, c->name);
    mrbbc_raise("NameError", msg);
  }
  /* Capture before add_def: aliasing onto the same name may replace this very entry. */
  {
    int id = d->id, flags = d->kd | (d->fast ? 2 : 0), visibility = d->visibility;
    long min = d->min, max = d->max;
    const char *ivar = d->ivar;
    MDef from = *d;
    add_def(&c->defs, name, id, min, max, flags);
    find_def(c->defs, name)->alias_owner = c;
    find_def(c->defs, name)->ivar = ivar;
    dm_copy(find_def(c->defs, name), &from);
    if (find_def(c->defs, name)->visibility == 0) find_def(c->defs, name)->visibility = visibility;
  }
}

void mrbbc_def(const char *name, int id, long min, long max, int flags) {
  MV owner = ptr_value(MRBBC_CLS, object_cls());
  check_mutable(&owner);
  add_def(&object_cls()->defs, name, id, min, max, flags);
  find_def(object_cls()->defs, name)->visibility = 1;
  set_owner(id, object_cls(), OWNER_INSTANCE);
}

void mrbbc_def_in(const MV *cls, const char *name, int id, long min, long max, int flags) {
  if (tag_of(cls) != MRBBC_CLS) mrbbc_raise("TypeError", "a method is defined on a class");
  check_mutable(cls);
  add_def(&cls_of(cls)->defs, name, id, min, max, flags);
  set_owner(id, cls_of(cls), OWNER_INSTANCE);
}

/* Definition visibility belongs to this execution of a class body, not to the class object: a reopening starts public. */
static void set_def_mode(MDef *d, const MV *mode) {
  if (strcmp(d->name, "initialize") != 0 && strcmp(d->name, "initialize_copy") != 0 &&
      strcmp(d->name, "respond_to_missing?") != 0)
    /* mode 3 is module_function's (a bare module_function in a module body): the instance method is private */
    d->visibility = tag_of(mode) == MRBBC_INT ? (int_of(mode) == 3 ? 1 : (int)int_of(mode)) : 0;
}
void mrbbc_def_mode(const char *name, int id, long min, long max, int flags, const MV *mode) {
  mrbbc_def(name, id, min, max, flags);
  set_def_mode(find_def(object_cls()->defs, name), mode);
}
void mrbbc_def_in_mode(const MV *cls, const char *name, int id, long min, long max, int flags, const MV *mode) {
  mrbbc_def_in(cls, name, id, min, max, flags);
  set_def_mode(find_def(cls_of(cls)->defs, name), mode);
  /* after a bare module_function, each def is also a public singleton method of the module (CRuby's module_function mode) */
  if (tag_of(mode) == MRBBC_INT && int_of(mode) == 3 && tag_of(cls) == MRBBC_CLS) add_def(&cls_of(cls)->sdefs, name, id, min, max, flags);
}

/* A run of defs (the lowering's def_table): names[i] and info's 4 bytes per def (the method number in bits 0-13 and the
 * flags in 14-15 of a little-endian word, then min and max as signed bytes), defined in order as how says: 0 in a class
 * body (mrbbc_def_in_mode), 1 in a `class << self` body, 2 at the top level, 3 in a class block, 4 `def self.name` (cls is
 * self; mode is not read). */
void mrbbc_def_table(const MV *cls, const char *const *names, const unsigned char *info, long n, const MV *mode, int how) {
  long i;
  for (i = 0; i < n; i++, info += 4) {
    const int w = info[0] | info[1] << 8, id = w & 0x3fff, flags = w >> 14;
    const long min = (signed char)info[2], max = (signed char)info[3];
    if (how == 0) mrbbc_def_in_mode(cls, names[i], id, min, max, flags, mode);
    else if (how == 1) mrbbc_def_singleton_mode(cls, names[i], id, min, max, flags, mode);
    else if (how == 2) mrbbc_def_mode(names[i], id, min, max, flags, mode);
    else if (how == 3) mrbbc_def_in_block(cls, names[i], id, min, max, flags, mode);
    else mrbbc_def_singleton(cls, names[i], id, min, max, flags);
  }
}

/* A straight run of literal loads (the lowering's lit_run), on the frame's registers r as the VM does them; tmp is a GC-rooted
 * slot for a HASH or ARRAY being built; SETCONST sets a constant of self (r[0], a class body's) or of Object. code: an opcode byte (MRBBC_LIT_*) and its operands, registers as one byte, a names
 * index and a string length as little-endian 16-bit words, an int as 8 or 32 bits; names: the symbols and strings. */
void mrbbc_lit_run(MV *r, const unsigned char *code, const char *const *names, MV *tmp) {
  for (;;) {
    const int op = *code++;
    MV *d = &r[code[0]];
    long i, n;
    switch (op) {
      case MRBBC_LIT_END: return;
      case MRBBC_LIT_SYM: mrbbc_sym(d, names[code[1] | code[2] << 8]); code += 3; break;
      case MRBBC_LIT_I8: *d = int_value((signed char)code[1]); code += 2; break;
      case MRBBC_LIT_I32:
        *d = int_value((int32_t)((uint32_t)code[1] | (uint32_t)code[2] << 8 | (uint32_t)code[3] << 16 | (uint32_t)code[4] << 24));
        code += 5;
        break;
      case MRBBC_LIT_NIL: *d = nil_value(); code += 1; break;
      case MRBBC_LIT_TRUE: *d = bool_value(1); code += 1; break;
      case MRBBC_LIT_FALSE: *d = bool_value(0); code += 1; break;
      case MRBBC_LIT_STR:
      case MRBBC_LIT_FSTR:
        (op == MRBBC_LIT_STR ? mrbbc_str_new : mrbbc_str_new_frozen)(d, names[code[1] | code[2] << 8], code[3] | code[4] << 8);
        code += 5;
        break;
      case MRBBC_LIT_MOVE: *d = r[code[1]]; code += 2; break;
      case MRBBC_LIT_HASH:
        n = code[1];
        mrbbc_hash_new(tmp, n);
        for (i = 0; i < n; i++) mrbbc_hash_set(tmp, &d[2 * i], &d[2 * i + 1]);
        *d = *tmp;
        code += 2;
        break;
      case MRBBC_LIT_ARRAY:
        n = code[2];
        mrbbc_ary_new(tmp, n);
        for (i = 0; i < n; i++) mrbbc_ary_push(tmp, &r[code[1] + i]);
        *d = *tmp;
        code += 3;
        break;
      case MRBBC_LIT_ARYPUSH:
        for (i = 0; i < code[1]; i++) mrbbc_ary_push(d, &d[1 + i]);
        code += 2;
        break;
      case MRBBC_LIT_HASHADD:
        for (i = 0; i < code[1]; i++) mrbbc_hash_set(d, &d[1 + 2 * i], &d[2 + 2 * i]);
        code += 2;
        break;
      case MRBBC_LIT_SETCONST:
      case MRBBC_LIT_SETCONST_OBJ:
        if (op == MRBBC_LIT_SETCONST) mrbbc_setconst(&r[0], names[code[1] | code[2] << 8], d);
        else mrbbc_setconst_object(names[code[1] | code[2] << 8], d);
        code += 3;
        break;
      default: mrbbc_raise("RuntimeError", "a literal run with a bad opcode");
    }
  }
}

/* def recv.name: the singleton method of a class (MClass.sdefs) or of an ordinary object (MObj.sdefs). Another receiver is a
 * TypeError (a singleton method of a string, an array or a number is not lowered yet). */
void mrbbc_def_singleton(const MV *recv, const char *name, int id, long min, long max, int flags) {
  if (tag_of(recv) == MRBBC_CLS) {
    check_mutable(recv);
    add_def(&cls_of(recv)->sdefs, name, id, min, max, flags);
    set_owner(id, cls_of(recv), OWNER_CLASS_SINGLETON);
    return;
  }
  if (tag_of(recv) == MRBBC_OBJ) {
    check_mutable(recv);
    add_def(&obj_of(recv)->sdefs, name, id, min, max, flags);
    set_owner(id, NULL, OWNER_OBJECT_SINGLETON);
    return;
  }
  mrbbc_raise("TypeError", "a singleton method is defined on a class or an object (not lowered yet for this receiver)");
}

/* obj.singleton_class.prepend(modules) (argv[0] obj, argv[1..argc] the modules): each module goes before obj's own singleton
 * methods and the modules it extends, the first argument nearest (Ruby's order), a later prepend before the earlier ones; a
 * module already prepended is skipped. The value (CRuby's singleton class, which the lowering does not make) is not read;
 * *dst gets obj. An object of a program class only (the singleton class of a class or a builtin value is not lowered). */
static void cls_list_add(MClass ***v, long *n, long *cap, MClass *m);
void mrbbc_prepend_singleton(MV *dst, MV *argv, long argc) {
  long k, i;
  MObj *o;
  if (tag_of(&argv[0]) != MRBBC_OBJ)
    mrbbc_raise("NotImplementedError", "singleton_class.prepend of a value that is not an object is not lowered yet");
  if (argc == 0) mrbbc_raise("ArgumentError", "wrong number of arguments (given 0, expected 1+)");
  for (k = 1; k <= argc; k++) {
    if (tag_of(&argv[k]) != MRBBC_CLS || !cls_of(&argv[k])->is_module) {
      char msg[256];
      snprintf(msg, sizeof msg, "wrong argument type %s (expected Module)",
               tag_of(&argv[k]) == MRBBC_CLS ? "Class" : class_name(&argv[k]));
      mrbbc_raise("TypeError", msg);
    }
  }
  check_mutable(&argv[0]);
  o = obj_of(&argv[0]);
  for (k = argc; k >= 1; k--) {
    MClass *m = cls_of(&argv[k]);
    int seen = 0;
    if (o->ext == NULL) {
      MClass *x = gc_alloc(GC_CLS, sizeof *x);
      x->key = x->name = "";
      o->ext = x;
    }
    for (i = 0; i < o->ext->ninc; i++) seen = seen || o->ext->incs[i] == m;
    if (!seen) cls_list_add(&o->ext->incs, &o->ext->ninc, &o->ext->capinc, m);
  }
  *dst = argv[0];
}

/* obj.singleton_class.remove_method(names) (argv[0] obj, argv[1..argc] the names, Symbols or Strings): each name's singleton
 * method of obj is removed (a class's or an object's own list), NameError for a name it does not have, as CRuby's. The value
 * (CRuby's singleton class, which the lowering does not make) is not read; *dst gets obj. */
void mrbbc_remove_singleton(MV *dst, MV *argv, long argc) {
  long i;
  MDef **head;
  if (tag_of(&argv[0]) == MRBBC_CLS) head = &cls_of(&argv[0])->sdefs;
  else if (tag_of(&argv[0]) == MRBBC_OBJ) head = &obj_of(&argv[0])->sdefs;
  else head = NULL;
  if (head != NULL) check_mutable(&argv[0]);
  for (i = 1; i <= argc; i++) {
    char buf[256];
    const char *name = name_cstr(&argv[i], buf, sizeof buf);
    long sym = intern_lookup(name);
    MDef **at = head;
    while (at != NULL && *at != NULL && (*at)->sym != sym) at = &(*at)->next;
    if (at == NULL || *at == NULL || sym < 0) {
      char msg[400];
      snprintf(msg, sizeof msg, "method '%s' not defined in the singleton class of %s", name, class_name(&argv[0]));
      mrbbc_raise("NameError", msg);
    }
    *at = (*at)->next;
    meth_epoch++;
  }
  *dst = argv[0];
}

/* The method of the name in module m or the modules it includes. */
static MDef *find_in_module(MClass *m, const char *name) {
  long sym = -2;
  MDef *d = m->npre != 0 ? find_in_pres_sym(m, name, NULL, &sym) : NULL;
  if (d == NULL) d = find_def(m->defs, name);
  if (d == NULL && m->ninc != 0) d = find_in_incs(m, name, NULL);
  return d;
}

/* The singleton method of the name on an object: the modules prepended to its singleton class (the last prepended first;
 * mrbbc_prepend_singleton keeps them in the incs of its ext record), its own list, then the modules it extends (the last
 * extended first). */
static MDef *find_obj_sdef(const MV *recv, const char *name) {
  MDef *d;
  MClass *x;
  long i;
  if (tag_of(recv) != MRBBC_OBJ) return NULL;
  x = obj_of(recv)->ext;
  for (i = x != NULL ? x->ninc : 0; i-- > 0;) {
    d = find_in_module(x->incs[i], name);
    if (d != NULL) return d;
  }
  d = find_def(obj_of(recv)->sdefs, name);
  if (d != NULL || x == NULL) return d;
  for (i = x->next_; i-- > 0;) {
    MClass *m = x->exts[i];
    d = find_def(m->defs, name);
    if (d == NULL && m->ninc != 0) d = find_in_incs(m, name, NULL);
    if (d != NULL) return d;
  }
  return NULL;
}

/* Whether the singleton of v extends the module m: an object's extend, or a class's (or a superclass's) extend. */
static int extends_module(const MV *v, MClass *m) {
  MClass *c;
  long i;
  if (tag_of(v) == MRBBC_OBJ) {
    c = obj_of(v)->ext;
    for (i = 0; c != NULL && i < c->next_; i++) {
      if (has_ancestor(c->exts[i], m)) return 1;
    }
    return 0;
  }
  if (tag_of(v) != MRBBC_CLS) return 0;
  for (c = cls_of(v); c != NULL; c = c->super) {
    for (i = 0; i < c->next_; i++) {
      if (has_ancestor(c->exts[i], m)) return 1;
    }
  }
  return 0;
}

static void cls_list_add(MClass ***v, long *n, long *cap, MClass *m) {
  meth_epoch++; /* an include or extend changes the method lookup */
  if (*n == *cap) {
    long ncap = *cap ? 2 * *cap : 4;
    MClass **p = realloc(*v, (size_t)ncap * sizeof *p);
    if (p == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    *v = p;
    *cap = ncap;
  }
  (*v)[(*n)++] = m;
}

static MClass *kernel_mod;

RT_SHARED MClass *kernel_module(void) {
  if (kernel_mod == NULL) {
    MClass *object = object_cls();
    MClass *kernel = gc_alloc(GC_CLS, sizeof *kernel);
    kernel->key = kernel->name = "Kernel";
    kernel->is_module = 1;
    /* Kernel precedes all other includes in insertion order, so lookup visits it last. */
    cls_list_add(&object->incs, &object->ninc, &object->capinc, kernel);
    memmove(object->incs + 1, object->incs, (size_t)(object->ninc - 1) * sizeof *object->incs);
    object->incs[0] = kernel;
    kernel->next = class_registry;
    class_registry = kernel;
    kernel_mod = kernel;
  }
  return kernel_mod;
}

/* include M1, M2, ... (which 0) and extend M1, M2, ... (which 1) of recv, the modules in argv[1..argc] (argv[0] is recv).
 * Each argument must be a module (TypeError otherwise, as mruby's "wrong argument type C (expected Module)"); they are
 * included from the last to the first, so the first is the nearest after recv (Ruby's order). include puts a module in the
 * method lookup of recv's instances, after the class's own methods and before its superclass; a module that recv's ancestors
 * already have is skipped, and a module that has recv among its own ancestors is a cyclic include (ArgumentError). The main
 * object's include is Object's. extend puts the module's methods in recv's singleton: a class's class methods (inherited by
 * its subclasses), or an object's own methods. Later defs of the module are seen too: the lookup reads the module. The value
 * is recv. */
void mrbbc_include(MV *dst, const MV *recv, const MV *argv, long argc, int which) {
  long k;
  MV self = *recv;
  MClass *target = NULL;
  if (which == 0) {
    if (tag_of(&self) == MRBBC_CLS) target = cls_of(&self);
    else if (is_main_object(&self)) target = object_cls();
    else no_method("include", &self);
  } else if (tag_of(&self) != MRBBC_CLS && tag_of(&self) != MRBBC_OBJ) {
    mrbbc_raise("NotImplementedError", "extend of a value that is not a class or an object is not lowered yet");
  }
  if (argc == 0) {
    mrbbc_raise("ArgumentError", "wrong number of arguments (given 0, expected 1+)");
  }
  for (k = 1; k <= argc; k++) {
    if (tag_of(&argv[k]) != MRBBC_CLS || !cls_of(&argv[k])->is_module) {
      char msg[256];
      snprintf(msg, sizeof msg, "wrong argument type %s (expected Module)",
               tag_of(&argv[k]) == MRBBC_CLS ? "Class" : class_name(&argv[k]));
      mrbbc_raise("TypeError", msg);
    }
  }
  check_mutable(&self);
  for (k = argc; k >= 1; k--) {
    MClass *m = cls_of(&argv[k]);
    if (which == 0) {
      if (has_ancestor(m, target)) mrbbc_raise("ArgumentError", "cyclic include detected");
      if (has_ancestor(target, m)) continue;
      cls_list_add(&target->incs, &target->ninc, &target->capinc, m);
    } else if (tag_of(&self) == MRBBC_CLS) {
      MClass *c = cls_of(&self);
      if (extends_module(&self, m)) continue;
      cls_list_add(&c->exts, &c->next_, &c->capext, m);
    } else {
      MObj *o = obj_of(&self);
      if (extends_module(&self, m)) continue;
      if (o->ext == NULL) {
        MClass *x = gc_alloc(GC_CLS, sizeof *x);
        x->key = x->name = "";
        o->ext = x;
      }
      cls_list_add(&o->ext->exts, &o->ext->next_, &o->ext->capext, m);
    }
  }
  *dst = self;
}

/* prepend M1, M2, ... of a class or module recv, the modules in argv[1..argc] (argv[0] is recv): each module goes in front of
 * recv's own methods in the method lookup of its instances (Module#prepend), the first argument nearest to the front (Ruby's
 * order), a later prepend before the earlier ones; a module recv already prepends is skipped (CRuby's). A module that has recv
 * among its ancestors is a cyclic prepend (ArgumentError), anything but a module a TypeError. A module that recv's ancestors
 * have otherwise (an include of recv or of a superclass) would be in its ancestors twice, which the lowered super does not
 * tell apart: NotImplementedError. A value that is not a class or module has no prepend (NoMethodError: main's too, as
 * CRuby's). The value is recv. */
void mrbbc_prepend(MV *dst, const MV *recv, const MV *argv, long argc) {
  long k, i;
  MClass *target;
  if (tag_of(recv) != MRBBC_CLS) no_method("prepend", recv);
  target = cls_of(recv);
  if (argc == 0) mrbbc_raise("ArgumentError", "wrong number of arguments (given 0, expected 1+)");
  for (k = 1; k <= argc; k++) {
    if (tag_of(&argv[k]) != MRBBC_CLS || !cls_of(&argv[k])->is_module) {
      char msg[256];
      snprintf(msg, sizeof msg, "wrong argument type %s (expected Module)",
               tag_of(&argv[k]) == MRBBC_CLS ? "Class" : class_name(&argv[k]));
      mrbbc_raise("TypeError", msg);
    }
  }
  check_mutable(recv);
  for (k = argc; k >= 1; k--) {
    MClass *m = cls_of(&argv[k]);
    int seen = 0;
    if (has_ancestor(m, target)) mrbbc_raise("ArgumentError", "cyclic prepend detected");
    for (i = 0; i < target->npre && !seen; i++) seen = target->pres[i] == m;
    if (seen) continue;
    if (has_ancestor(target, m)) {
      char msg[512];
      snprintf(msg, sizeof msg, "prepend of %s, which the ancestors of %s already have, is not lowered yet", m->name,
               target->name);
      mrbbc_raise("NotImplementedError", msg);
    }
    cls_list_add(&target->pres, &target->npre, &target->cappre, m);
  }
  *dst = *recv;
}

RT_SHARED MV new_ary_value(long cap);
/* recv.prepend(args) of a call with a receiver: a class's or module's prepend (mrbbc_prepend), otherwise Array#prepend
 * (mrbbc_send_more's unshift). args[0..nargs) are the arguments; nargs -1 is a splat, args[0] its Array. */
void mrbbc_send_prepend(MV *dst, const MV *recv, const MV *args, long nargs) {
  if (tag_of(recv) == MRBBC_CLS) {
    MV *argv;
    const MV *src = args;
    long k, n = nargs;
    int mark;
    MV vec;
    if (nargs < 0) {
      if (tag_of(&args[0]) != MRBBC_ARY) mrbbc_raise("NotImplementedError", "prepend of a splat of this kind is not lowered yet");
      n = ary_of(&args[0])->len;
      src = ary_of(&args[0])->items;
    }
    /* recv, then the modules, in an Array of their own (rooted while the prepend runs) */
    vec = new_ary_value(n + 1);
    mark = gc_protect(&vec);
    argv = ary_of(&vec)->items;
    argv[0] = *recv;
    for (k = 0; k < n; k++) argv[k + 1] = src[k];
    ary_of(&vec)->len = n + 1;
    mrbbc_prepend(dst, &argv[0], argv, n);
    gc_unprotect(mark);
    return;
  }
  mrbbc_send_more(dst, recv, args, nargs < 0 ? 1 : nargs, nargs < 0 ? MRBBC_X_UNSHIFT_SPLAT : MRBBC_X_UNSHIFT);
}

/* A def or attr_* in a `class << obj` body (self is recv): a singleton method of recv whose visibility is the body's mode, as
 * set_def_mode gives an instance method of a class body. mrbbc_def_in_mode is not used for it: that adds to the instance
 * methods of the class. */
void mrbbc_def_singleton_mode(const MV *recv, const char *name, int id, long min, long max, int flags, const MV *mode) {
  MDef *d;
  mrbbc_def_singleton(recv, name, id, min, max, flags);
  d = tag_of(recv) == MRBBC_CLS ? find_def(cls_of(recv)->sdefs, name) : find_obj_sdef(recv, name);
  set_def_mode(d, mode);
}

/* The singleton method of the name on c or its superclasses: a subclass inherits the class methods of its superclass. The
 * modules a class extends (mrbbc_include) follow its own singleton methods, the last extended first. */
static MDef *find_sdef_chain(MClass *c, const char *name) {
  for (; c != NULL; c = c->super) {
    MDef *d = find_def(c->sdefs, name);
    long i;
    if (d != NULL) return d;
    for (i = c->next_; i-- > 0;) {
      MClass *m = c->exts[i];
      d = find_def(m->defs, name);
      if (d == NULL && m->ninc != 0) d = find_in_incs(m, name, NULL);
      if (d != NULL) return d;
    }
  }
  return NULL;
}

/* alias (ALIAS) and alias_method (of two literal names) in a `class << obj` body (target is obj): the singleton method old of
 * obj (a class's class methods, inherited ones and those of the modules it extends included, or an object's own) copied
 * under the new name among obj's singleton methods, as mrbbc_alias copies an instance method. A name with no singleton
 * method is mruby's NameError "undefined method 'old' for class #<Class:Foo>" (a builtin's name: NotImplementedError). */
void mrbbc_alias_singleton(const MV *target, const char *name, const char *old) {
  MDef *d = NULL, **list = NULL;
  if (tag_of(target) == MRBBC_CLS) {
    d = find_sdef_chain(cls_of(target), old);
    list = &cls_of(target)->sdefs;
  } else if (tag_of(target) == MRBBC_OBJ) {
    d = find_obj_sdef(target, old);
    list = &obj_of(target)->sdefs;
  } else {
    mrbbc_raise("NotImplementedError", "an alias in the singleton class of this value is not lowered yet");
  }
  check_mutable(target);
  if (d == NULL) {
    char msg[600];
    if (builtin_name(old)) {
      snprintf(msg, sizeof msg, "alias of the builtin method '%s' is not lowered yet", old);
      mrbbc_raise("NotImplementedError", msg);
    }
    if (tag_of(target) == MRBBC_CLS) snprintf(msg, sizeof msg, "undefined method '%s' for class #<Class:%s>", old, cls_of(target)->name);
    else snprintf(msg, sizeof msg, "undefined method '%s' for class #<Class:%s>", old, class_name(target));
    mrbbc_raise("NameError", msg);
  }
  {
    int id = d->id, flags = d->kd | (d->fast ? 2 : 0), visibility = d->visibility;
    long min = d->min, max = d->max;
    const char *ivar = d->ivar;
    MDef from = *d;
    add_def(list, name, id, min, max, flags);
    find_def(*list, name)->ivar = ivar;
    dm_copy(find_def(*list, name), &from);
    if (find_def(*list, name)->visibility == 0) find_def(*list, name)->visibility = visibility;
  }
}

/* obj.singleton_class.alias_method(name, old) of names known at run time (Symbols or Strings): mrbbc_alias_singleton of
 * target, and dst the new name's Symbol (CRuby's). shadow lists the names the lowering calls as builtins without a lookup (see
 * mrbbc_define_method): an alias of one of those is refused, as those calls would not reach it. */
static const char *persist_name(const char *s);
void mrbbc_alias_singleton_dyn(MV *dst, const MV *target, const MV *name, const MV *old, const char *shadow) {
  char buf[256], buf_old[256], key[262];
  const char *fresh, *from;
  fresh = persist_name(name_cstr(name, buf, sizeof buf));
  from = persist_name(name_cstr(old, buf_old, sizeof buf_old));
  snprintf(key, sizeof key, "\n%s\n", fresh);
  if (shadow != NULL && strstr(shadow, key) != NULL) {
    char msg[400];
    snprintf(msg, sizeof msg, "alias_method of '%s', a name the lowering calls as a builtin, is not lowered yet", fresh);
    mrbbc_raise("NotImplementedError", msg);
  }
  mrbbc_alias_singleton(target, fresh, from);
  *dst = sym_value(intern(fresh));
}

int mrbbc_find(const MV *self, const char *name, long argc, long kw) {
  if (tag_of(self) == MRBBC_CLS) {
    MDef *s = find_sdef_chain(cls_of(self), name);
    if (s != NULL) return check_arity(s, argc, kw);
  }
  if (tag_of(self) == MRBBC_OBJ) {
    MDef *s = find_obj_sdef(self, name);
    if (s != NULL) return check_arity(s, argc, kw);
  }
  MClass *start = tag_of(self) == MRBBC_OBJ ? obj_of(self)->cls : object_cls();
  MDef *d;
  /* a value of a core class the program reopens: its methods, then Object's (the core class's chain) */
  if (tag_of(self) != MRBBC_OBJ && tag_of(self) != MRBBC_CLS && class_of_value(self) != NULL) start = class_of_value(self);
  d = find_chain(start, name, NULL);
  if (d != NULL) return check_arity(d, argc, kw);
  {
    char msg[256];
    const char *cname = tag_of(self) == MRBBC_OBJ ? obj_of(self)->cls->name : "Object";
    snprintf(msg, sizeof msg, "undefined method '%s' for %s", name, cname);
    mrbbc_raise("NoMethodError", msg);
  }
}

static void visibility_error(const MV *recv, const char *name, int visibility) __attribute__((noreturn));
static void visibility_error(const MV *recv, const char *name, int visibility) {
  char msg[256];
  snprintf(msg, sizeof msg, "%s method '%s' called for %s", visibility == 2 ? "protected" : "private", name, class_name(recv));
  mrbbc_raise("NoMethodError", msg);
}
/* A protected method d is callable by an explicit receiver's call made where self is caller (mrbbc_find_ic_self) when
 * caller is a kind of the method's owner: CRuby's rule, and mruby 4.1's (the pinned 4.0 refused every explicit receiver).
 * caller is NULL for the other lookups (public_send, the runtime's own): never. */
static int has_ancestor(MClass *c, MClass *m);
static int extends_module(const MV *v, MClass *m);
static MClass *super_cls(MClass *c);
static int protected_ok(const MDef *d, const MV *caller) {
  int kind;
  MClass *owner, *c;
  if (caller == NULL) return 0;
  owner = owner_of(d->id, &kind);
  if (owner == NULL || kind != OWNER_INSTANCE) return 0;
  c = class_of_value(caller);
  if (c == NULL) return 0;
  if (owner->is_module) return has_ancestor(c, owner) || extends_module(caller, owner);
  for (; c != NULL; c = super_cls(c)) {
    if (c == owner) return 1;
  }
  return 0;
}
static int visible_arity_from(const MDef *d, const MV *caller, const MV *recv, const char *name, long argc, long kw) {
  if (d->visibility != 0 && !(d->visibility == 2 && protected_ok(d, caller))) visibility_error(recv, name, d->visibility);
  return check_arity(d, argc, kw);
}

/* The program's method of a builtin name on the core class of a primitive value (`class Array; def sort(&b)`): a def on the
 * class itself replaces the builtin, as reopening the class does in mruby. Only the class's own methods count: a builtin of
 * the class precedes the methods of its superclasses and modules (Object's, Comparable's) of the same name. */
static MDef *core_override(const MV *recv, const char *name) {
  MClass *c = class_of_value(recv);
  return c != NULL && c != object_cls() ? find_def(c->defs, name) : NULL;
}

static int find_send_from(const MV *caller, const MV *recv, const char *name, long argc, long kw) {
  MDef *d = NULL;
  if (tag_of(recv) == MRBBC_OBJ) {
    d = find_obj_sdef(recv, name);
    if (d == NULL) d = find_chain(obj_of(recv)->cls, name, NULL);
  } else if (tag_of(recv) == MRBBC_CLS) {
    d = find_sdef_chain(cls_of(recv), name);
    if (d == NULL) d = find_chain(object_cls(), name, NULL);
  } else if (!builtin_name(name) || strcmp(name, "to_enum") == 0 || strcmp(name, "enum_for") == 0) {
    /* Enumerator factories are inherited from Kernel by primitive receivers. */
    d = find_chain(class_of_value(recv) != NULL ? class_of_value(recv) : object_cls(), name, NULL);
  } else if ((d = core_override(recv, name)) != NULL) {
    return visible_arity_from(d, caller, recv, name, argc, kw);
  } else {
    d = find_chain(object_cls(), name, NULL);
    if (d != NULL && d->visibility == 0)
      mrbbc_raise("NotImplementedError", "public Object methods sharing a builtin name on a primitive are not lowered yet");
    return -1; /* core methods of a primitive precede Object's methods */
  }
  return d == NULL ? -1 : visible_arity_from(d, caller, recv, name, argc, kw);
}

int mrbbc_find_send(const MV *recv, const char *name, long argc, long kw) {
  return find_send_from(NULL, recv, name, argc, kw);
}

int mrbbc_find_send_self(const MV *self, const MV *recv, const char *name, long argc, long kw) {
  return find_send_from(self, recv, name, argc, kw);
}

static int super_lookup(const MV *self, MClass *owner, int kind, const char *name, long argc, long kw);

int mrbbc_find_super(const MV *self, int method, const char *name, long argc, long kw, const MV *home) {
  int kind;
  MClass *owner = owner_of(method, &kind);
  MrbbcGCFrame *frame;
  for (frame = gc_top; frame != NULL; frame = frame->prev) {
    if (frame->base == home) {
      if (frame->alias_owner != NULL) { owner = frame->alias_owner; kind = OWNER_INSTANCE; }
      break;
    }
  }
  return super_lookup(self, owner, kind, name, argc, kw);
}

/* The superclass method of name for a method of owner (of the kind, OWNER_*) called on self: its number (check_arity), or -1
 * for the builtin initialize (nil); NoMethodError when there is none. */
static int data_builtin_name(const char *name);
static int exception_class(MClass *c);
static const char *super_builtin_name;
static int super_lookup(const MV *self, MClass *owner, int kind, const char *name, long argc, long kw) {
  MDef *d = NULL;
  super_builtin_name = NULL;
  if (tag_of(self) == MRBBC_OBJ && obj_of(self)->ext != NULL && owner != NULL && owner->is_module) {
    /* a module prepended to the object's singleton class (mrbbc_prepend_singleton): the modules prepended before it, the
     * object's own singleton methods, the modules it extends, then its class */
    MClass *x = obj_of(self)->ext;
    long at = -1, i;
    for (i = 0; i < x->ninc && at < 0; i++) {
      if (x->incs[i] == owner) at = i;
    }
    if (at >= 0) {
      for (i = at; i-- > 0 && d == NULL;) d = find_in_module(x->incs[i], name);
      if (d == NULL) d = find_def(obj_of(self)->sdefs, name);
      for (i = x->next_; i-- > 0 && d == NULL;) d = find_in_module(x->exts[i], name);
      if (d != NULL) return check_arity(d, argc, kw);
      kind = OWNER_OBJECT_SINGLETON; /* then its class */
    }
  }
  if (kind == OWNER_OBJECT_SINGLETON) {
    /* a singleton method of an object: its superclass is the object's class, so the method of the class and its superclasses */
    if (tag_of(self) == MRBBC_OBJ) d = find_chain(obj_of(self)->cls, name, NULL);
  } else if (kind == OWNER_CLASS_SINGLETON) {
    /* a class method: the singleton methods of the owner's superclasses, then the methods of Object (Class inherits from
     * Module and Object, so a top-level def is found too) */
    if (owner != NULL) d = find_sdef_chain(owner->super, name);
    if (d == NULL) d = find_chain(object_cls(), name, NULL);
  } else if (owner != NULL && (owner->is_module || owner->ninc != 0)) {
    /* a method of a module, or of a class that includes modules: the next of self's ancestors (Ruby's method resolution
     * order) after the owner. A module that self's class does not include (one the object extends) continues at the class. */
    MClass *from = class_of_value(self);
    long n = 0, i, at = -1;
    MClass **mro = from != NULL ? mro_of(from, &n) : NULL;
    for (i = 0; i < n && at < 0; i++) {
      if (mro[i] == owner) at = i;
    }
    if (at < 0 && !owner->is_module) {
      d = find_chain(owner->super, name, NULL);
    } else {
      for (i = at + 1; i < n && d == NULL; i++) d = find_def(mro[i]->defs, name);
    }
    free(mro);
  } else if (owner != NULL) {
    d = find_chain(owner->super, name, NULL);
  }
  if (d != NULL) return check_arity(d, argc, kw);
  if (tag_of(self) == MRBBC_OBJ && (obj_of(self)->cls->is_data || obj_of(self)->cls->is_struct) && kind == OWNER_INSTANCE &&
      data_builtin_name(name)) {
    super_builtin_name = name;
    return -1;
  }
  /* an exception's builtin initialize, message and to_s (a module prepended to its singleton class, or a subclass, overriding them) */
  if (tag_of(self) == MRBBC_OBJ && exception_class(obj_of(self)->cls) &&
      (strcmp(name, "initialize") == 0 || strcmp(name, "message") == 0 || strcmp(name, "to_s") == 0)) {
    super_builtin_name = name;
    return -1;
  }
  /* BasicObject#method_missing: mrbbc_super_builtin raises the NoMethodError of the name (the first argument); Object's
   * respond_to_missing? answers false */
  if ((strcmp(name, "method_missing") == 0 && argc >= 1) || (strcmp(name, "respond_to_missing?") == 0 && argc <= 2)) {
    super_builtin_name = name;
    return -1;
  }
  if (strcmp(name, "initialize") == 0) {
    if (argc + (kw == 1) != 0) {
      char msg[128];
      snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0)", argc + (kw == 1));
      mrbbc_raise("ArgumentError", msg);
    }
    return -1;
  }
  {
    /* the methods of Object, Kernel and Comparable that mruby has builtin: not lowered, so not a NoMethodError */
    static const char *const builtins[] = {
        "to_s", "inspect", "==", "!=", "!", "equal?", "eql?", "hash", "class", "nil?", "is_a?", "kind_of?", "instance_of?",
        "respond_to?", "send", "method", "methods", "freeze", "frozen?", "dup", "clone", "object_id", "p", "puts", "print",
        "raise", "loop", "format", "sprintf", "lambda", "proc", "block_given?", "require"};
    char msg[256];
    const char *cname = tag_of(self) == MRBBC_OBJ ? obj_of(self)->cls->name : tag_of(self) == MRBBC_CLS ? "Class" : "Object";
    size_t k;
    for (k = 0; k < sizeof builtins / sizeof builtins[0]; k++) {
      if (strcmp(builtins[k], name) == 0) {
        snprintf(msg, sizeof msg, "super of the builtin method '%s' is not lowered yet", name);
        mrbbc_raise("NotImplementedError", msg);
      }
    }
    snprintf(msg, sizeof msg, "super: no superclass method '%s' for %s", name, cname);
    mrbbc_raise("NoMethodError", msg);
  }
}

/* SUPER and ARGARY outside a method (the main program, a class body, or a block of one): vm.c raises NoMethodError. */
void mrbbc_no_super(void) { mrbbc_raise("NoMethodError", "super called outside of method"); }

void mrbbc_super_nil(MV *dst) {
  super_builtin_name = NULL;
  *dst = nil_value();
}

/* new of a Struct class with no initialize of its own: the arguments are the members, in order (missing ones are nil) */
static void struct_init(const MV *obj, long argc, long kw) {
  MClass *c = obj_of(obj)->cls;
  long i;
  if (kw == 1) mrbbc_raise("NotImplementedError", "keyword arguments to a Struct are not lowered yet");
  if (argc > c->nsmembers) mrbbc_raise("ArgumentError", "struct size differs");
  for (i = 0; i < c->nsmembers; i++) {
    MV v = i < argc ? obj[1 + i] : nil_value();
    mrbbc_setiv(obj, c->smembers[i], &v);
  }
}

/* The name of a Struct's or a Data's member i: a Struct keeps "@name" keys, a Data the plain names */
static const char *member_name(const MClass *c, long i) {
  const char *key = c->smembers[i];
  return key[0] == '@' ? key + 1 : key;
}

RT_SHARED void inspect_value(Buf *b, const MV *v);
RT_SHARED void buf_str(Buf *b, const char *s);

/* new of a Data class (CRuby's Data#initialize): the positional arguments are the members in order, or the keywords name
 * them (a Symbol or a String key); a missing member is ArgumentError "missing keyword(s): :a, :b" (before an unknown key's
 * "unknown keyword(s): :c"); more positional arguments than members, or positional and keyword arguments together, are the
 * count's ArgumentError. The instance is frozen. */
static void data_init(const MV *obj, long argc, long kw) {
  MClass *c = obj_of(obj)->cls;
  long n = c->nsmembers, i, j, nmiss = 0, nunk = 0;
  char msg[1024];
  char *set;
  if (argc > 0 && kw == 1) {
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0)", argc + 1);
    mrbbc_raise("ArgumentError", msg);
  }
  if (argc > n) {
    if (n == 0) snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0)", argc);
    else snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0..%ld)", argc, n);
    mrbbc_raise("ArgumentError", msg);
  }
  set = calloc((size_t)(n + 1), 1);
  if (set == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  for (i = 0; i < argc; i++) {
    mrbbc_setiv(obj, c->smembers[i], &obj[1 + i]);
    set[i] = 1;
  }
  if (kw == 1) {
    const MV *h = &obj[1 + argc];
    Buf unk = BUF_INIT;
    if (tag_of(h) != MRBBC_HASH) {
      free(set);
      mrbbc_raise("NotImplementedError", "keyword arguments of this kind to a Data are not lowered yet");
    }
    for (j = 0; j < hash_of(h)->len; j++) {
      const MV *key = &hash_of(h)->keys[j];
      const char *kname = NULL;
      long klen = 0;
      if (tag_of(key) == MRBBC_SYM) {
        kname = sym_of(key);
        klen = (long)strlen(kname);
      } else if (tag_of(key) == MRBBC_STR) {
        kname = str_of(key)->p;
        klen = str_of(key)->len;
      }
      for (i = 0; i < n && kname != NULL; i++) {
        if ((long)strlen(c->smembers[i]) == klen && memcmp(c->smembers[i], kname, (size_t)klen) == 0) break;
      }
      if (kname != NULL && i < n) {
        mrbbc_setiv(obj, c->smembers[i], &hash_of(h)->vals[j]);
        set[i] = 1;
      } else {
        if (nunk++ > 0) buf_str(&unk, ", ");
        inspect_value(&unk, key);
      }
    }
    for (i = 0; i < n; i++) nmiss += !set[i];
    if (nmiss == 0 && nunk > 0) {
      snprintf(msg, sizeof msg, "unknown keyword%s: %.*s", nunk > 1 ? "s" : "", (int)unk.n, unk.p ? unk.p : "");
      buf_release(&unk);
      free(set);
      mrbbc_raise("ArgumentError", msg);
    }
    buf_release(&unk);
  }
  nmiss = 0;
  for (i = 0; i < n; i++) nmiss += !set[i];
  if (nmiss > 0) {
    size_t o = (size_t)snprintf(msg, sizeof msg, "missing keyword%s: ", nmiss > 1 ? "s" : "");
    long k = 0;
    for (i = 0; i < n; i++) {
      if (set[i]) continue;
      if (o < sizeof msg) o += (size_t)snprintf(msg + o, sizeof msg - o, "%s:%s", k++ > 0 ? ", " : "", c->smembers[i]);
    }
    free(set);
    mrbbc_raise("ArgumentError", msg);
  }
  free(set);
  HDR(ptr_of(obj))->frozen = 1;
}

/* A subclass of a Struct or Data class (class P < Data.define(:x)) has its superclass's members: the members are read from
 * the class of an instance, so the subclass takes a copy of them. */
static void inherit_members(MClass *c, const MClass *sup) {
  if (sup == NULL || !(sup->is_struct || sup->is_data)) return;
  c->is_struct = sup->is_struct;
  c->is_data = sup->is_data;
  if (sup->nsmembers > 0) {
    c->smembers = malloc((size_t)sup->nsmembers * sizeof *c->smembers);
    if (c->smembers == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    memcpy(c->smembers, sup->smembers, (size_t)sup->nsmembers * sizeof *c->smembers);
  }
  c->nsmembers = sup->nsmembers;
}

RT_SHARED const char *type_text(const MV *v);

static int exception_class(MClass *c);
static int exception_value(const MV *v);

static void exception_init(const MV *obj, const MV *arg, long argc, long kw) {
  MClass *c;
  long given = argc + (kw == 1);
  MV roots[2];
  MrbbcGCFrame frame;
  for (c = obj_of(obj)->cls; c != NULL; c = c->super) {
    if (c == builtin_cls(BC_NAME_ERROR) || c == builtin_cls(BC_SYSTEM_CALL_ERROR))
      mrbbc_raise("NotImplementedError", "specialized exception initializer is not lowered yet");
  }
  if (given > 1) {
    char msg[128];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0..1)", given);
    mrbbc_raise("ArgumentError", msg);
  }
  if (given == 1 && tag_of(arg) != MRBBC_STR && tag_of(arg) != MRBBC_NIL)
    mrbbc_raise("NotImplementedError", "non-String exception messages are not lowered yet");
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *obj;
  if (given == 0) {
    const char *name = obj_of(obj)->cls->name;
    mrbbc_str_new(&roots[1], name, (long)strlen(name));
  } else if (tag_of(arg) == MRBBC_NIL) {
    mrbbc_str_new(&roots[1], "", 0);
  } else {
    roots[1] = *arg;
  }
  mrbbc_setiv(&roots[0], "mesg", &roots[1]);
  mrbbc_gc_leave(&frame);
}

int mrbbc_find_init(const MV *obj, long argc, long kw) {
  MDef *d;
  if (tag_of(obj) == MRBBC_STR) {
    long given = argc + (kw == 1);
    if (given > 1) {
      char msg[128];
      snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0..1)", given);
      mrbbc_raise("ArgumentError", msg);
    }
    if (given == 1) {
      const MV *src = &obj[1];
      MStr *out = str_of(obj);
      if (tag_of(src) != MRBBC_STR) {
        char msg[160];
        snprintf(msg, sizeof msg, "%s cannot be converted to String", type_text(src));
        mrbbc_raise("TypeError", msg);
      }
      MV target = *obj;
      mrbbc_str_resize(&target, str_of(src)->len);
      memcpy(out->p, str_of(src)->p, (size_t)out->len);
      out->enc = str_of(src)->enc;
    }
    return -1;
  }
  if (tag_of(obj) == MRBBC_REGEXP) {
    /* Regexp.new: the arguments are the vector's after obj, and the builtin initialize has no program method */
    regex_init(obj, argc, kw);
    return -1;
  }
  if (tag_of(obj) == MRBBC_TIME) {
    time_init(obj, argc, kw);
    return -1;
  }
  if (obj_of(obj)->cls == builtin_cls(BC_RANDOM)) {
    random_init(obj, argc, kw);  /* Random.new([seed]) */
    return -1;
  }
  d = find_chain(obj_of(obj)->cls, "initialize", NULL);
  if (d != NULL && obj_of(obj)->cls->is_data)
    mrbbc_raise("NotImplementedError", "an initialize of a Data class (which Data#initialize's keywords reach) is not lowered yet");
  if (d != NULL) return check_arity(d, argc, kw);
  if (is_set(obj)) {
    /* Set.new and Set.new(enum) */
    set_init(obj, argc, kw, NULL);
    return -1;
  }
  if (obj_of(obj)->cls->is_data) {
    data_init(obj, argc, kw);
    return -1;
  }
  if (exception_class(obj_of(obj)->cls)) {
    exception_init(obj, &obj[1], argc, kw);
    return -1;
  }
  if (obj_of(obj)->cls->is_struct) {
    struct_init(obj, argc, kw);
    return -1;
  }
  if (argc + (kw == 1) != 0) {
    char msg[128];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0)", argc + (kw == 1));
    mrbbc_raise("ArgumentError", msg);
  }
  return -1;
}

/* (a class Class.new or Struct.new made that no constant names yet is not found by its placeholder name: GETCONST Class is
 * still the builtin, after `k = Class.new`) */
static MClass *find_class(const char *key) {
  MClass *c;
  for (c = class_registry; c != NULL; c = c->next) {
    if (!c->anon && strcmp(c->key, key) == 0) return c;
  }
  return NULL;
}

/* a class or module by its full name (A::B for a nested one) */
static MClass *find_full(const char *name) {
  MClass *c;
  char joined[512];
  /* a lexical scope writes the names of one cref (`class A::B` at the top level) joined by `|` (A|B): the class A::B */
  if (strchr(name, '|') != NULL) {
    size_t n = 0;
    const char *p;
    for (p = name; *p != '\0' && n + 2 < sizeof joined; ++p) {
      if (*p == '|') {
        joined[n++] = ':';
        joined[n++] = ':';
      } else {
        joined[n++] = *p;
      }
    }
    if (*p != '\0') return NULL;
    joined[n] = '\0';
    name = joined;
  }
  for (c = class_registry; c != NULL; c = c->next) {
    if (!c->anon && strcmp(c->name, name) == 0) return c;
  }
  return NULL;
}

static MConst *const_find_in(MConst *list, const char *name) {
  MConst *e;
  long sym;
  for (e = list; e != NULL; e = e->next) {
    if (e->name == name) return e;
  }
  sym = intern_lookup(name);
  if (sym < 0) return NULL;
  for (e = list; e != NULL; e = e->next) {
    if (e->sym == sym) return e;
  }
  return NULL;
}
static MConst *const_find(const MClass *c, const char *name) { return const_find_in(c->consts, name); }

/* The names of the classes and modules of mruby's core: the program does not reopen or read them (not lowered). */
static int core_name(const char *name) {
  static const char *const names[] = {
      "Object",    "BasicObject", "Module",    "Class",          "Kernel",    "Comparable", "Enumerable",
      "NilClass",  "TrueClass",   "FalseClass", "Integer",        "Float",     "String",     "Symbol",
      "Array",     "Hash",        "Range",     "Proc",           "Exception", "StandardError", "NameError",
      "NoMethodError", "ArgumentError", "TypeError", "ZeroDivisionError", "IndexError", "RuntimeError",
      "LocalJumpError", "NotImplementedError", "SystemCallError", "Math", "Struct", "Time", "File", "IO", "Dir", "Regexp", "MatchData",
      "EncodingError", "Fiber", "FiberError", "Complex", "UncaughtThrowError", "Random",
      "NoMatchingPatternError"};
  size_t i;
  for (i = 0; i < sizeof names / sizeof names[0]; i++) {
    if (strcmp(names[i], name) == 0) return 1;
  }
  return 0;
}

static void define_type(MV *dst, const MV *cbase, const MV *super, const char *name, const MV *target, int is_module, int native) {
  MClass *outer = object_cls(), *c, *sup = NULL;
  if (tag_of(cbase) == MRBBC_CLS) {
    outer = cls_of(cbase);
  } else if (tag_of(target) == MRBBC_CLS) {
    outer = cls_of(target);
  }
  if (!native && outer == object_cls() &&
      (strcmp(name, "File") == 0 || strcmp(name, "IO") == 0 || strcmp(name, "Dir") == 0))
    mrbbc_raise("NotImplementedError", "reopening a host class is not lowered yet");
  if (tag_of(super) != MRBBC_NIL) {
    char msg[160];
    if (tag_of(super) != MRBBC_CLS) {
      Buf b = BUF_INIT;
      if (tag_of(super) == MRBBC_OBJ) mrbbc_raise("NotImplementedError", "a superclass that is an instance is not lowered yet");
      inspect_value(&b, super);
      snprintf(msg, sizeof msg, "superclass must be a Class (%s given)", b.p);
      buf_release(&b);
      mrbbc_raise("TypeError", msg);
    }
    sup = cls_of(super);
    if (sup == builtin_cls(BC_ARRAY))
      mrbbc_raise("NotImplementedError", "subclassing core Array is not lowered yet");
    if (sup == builtin_cls(BC_RANGE))
      mrbbc_raise("NotImplementedError", "subclassing core Range is not lowered yet");
    if (sup == builtin_cls(BC_STRING))
      mrbbc_raise("NotImplementedError", "subclassing core String is not lowered yet");
  }
  if (tag_of(cbase) == MRBBC_CLS) {
    outer = cls_of(cbase);
  } else if (tag_of(target) == MRBBC_CLS) {
    outer = cls_of(target);
  }
  /* `class Integer ... end` at the top level reopens the core class of the values (Integer, Float, String, Symbol, Array,
   * Hash, Range, NilClass, TrueClass, FalseClass): its defs are found for those values after the core methods of the name
   * (mrbbc_find_send, mrbbc_find, mrbbc_find_any), so a program method extends the core class and does not replace a core
   * method the runtime has */
  if (!is_module && !native && outer == object_cls() && sup == NULL && find_full(name) == NULL) {
    static const struct { const char *name; int k; } values[] = {
        {"Integer", BC_INTEGER}, {"Float", BC_FLOAT}, {"String", BC_STRING}, {"Symbol", BC_SYMBOL}, {"Array", BC_ARRAY},
        {"Hash", BC_HASH}, {"Range", BC_RANGE}, {"NilClass", BC_NIL}, {"TrueClass", BC_TRUE}, {"FalseClass", BC_FALSE}};
    size_t i;
    for (i = 0; i < sizeof values / sizeof values[0]; i++) {
      if (strcmp(values[i].name, name) == 0) {
        set_obj(dst, MRBBC_CLS, builtin_cls(values[i].k));
        return;
      }
    }
  }
  if (!is_module && !native && outer == object_cls() && find_full(name) == NULL) {
    if (strcmp(name, "NameError") == 0 && (sup == NULL || sup == builtin_cls(BC_STANDARD_ERROR))) {
      set_obj(dst, MRBBC_CLS, builtin_cls(BC_NAME_ERROR));
      return;
    }
    if (strcmp(name, "NoMethodError") == 0 && (sup == NULL || sup == builtin_cls(BC_NAME_ERROR))) {
      set_obj(dst, MRBBC_CLS, builtin_cls(BC_NO_METHOD_ERROR));
      return;
    }
  }
  /* the class of the name in the outer scope (its full name, A::B), not another scope's class of the plain name: optcarrot's
   * CPU::OptimizedCodeBuilder and PPU::OptimizedCodeBuilder are two classes */
  if (outer == object_cls()) {
    c = strcmp(name, "Object") == 0 ? object_cls() : strcmp(name, "Kernel") == 0 ? kernel_module() : find_full(name);
  } else {
    char full[512];
    size_t a = strlen(outer->name), m = strlen(name);
    if (a + 2 + m >= sizeof full) mrbbc_raise("NotImplementedError", "a class name this long is not lowered yet");
    memcpy(full, outer->name, a);
    memcpy(full + a, "::", 2);
    memcpy(full + a + 2, name, m + 1);
    c = find_full(full);
  }
  if (c != NULL && c->is_module != is_module) {
    char msg[256];
    snprintf(msg, sizeof msg, "%s is not a %s", c->name, is_module ? "module" : "class");
    mrbbc_raise("TypeError", msg);
  }
  if (c == NULL) {
    MV outer_value = ptr_value(MRBBC_CLS, outer);
    check_mutable(&outer_value);
    /* Enumerable is loaded from Ruby; the other core types remain runtime-owned, except the class of a gem the build leaves
     * out (mrbgem layers), which the program defines as its own */
    if (outer == object_cls() && core_name(name) && !(native && strcmp(name, "IO") == 0) &&
        !(is_module && strcmp(name, "Enumerable") == 0) && !gem_const_hidden(name)) {
      char msg[256];
      snprintf(msg, sizeof msg, "reopening a core class %s is not lowered yet", name);
      mrbbc_raise("NotImplementedError", msg);
    }
    c = gc_alloc(GC_CLS, sizeof *c);
    c->key = name;
    if (outer == object_cls()) {
      c->name = name;
    } else {
      size_t n = strlen(outer->name) + 2 + strlen(name) + 1;
      char *full = alloc(n);
      snprintf(full, n, "%s::%s", outer->name, name);
      c->name = full;
      c->owned_name = full;
      gc_grow(c, n);
    }
    c->defs = NULL;
    c->ivars = NULL;
    c->super = is_module ? NULL : (sup != NULL ? sup : object_cls());
    if (!is_module) inherit_members(c, sup);
    meth_epoch++;
    c->is_module = is_module;
    c->consts = NULL;
    c->next = class_registry;
    class_registry = c;
  } else if (sup != NULL && c->super != sup) {
    char msg[256];
    snprintf(msg, sizeof msg, "superclass mismatch for %s", c->name);
    mrbbc_raise("TypeError", msg);
  }
  set_obj(dst, MRBBC_CLS, c);
}

void mrbbc_class(MV *dst, const MV *cbase, const MV *super, const char *name, const MV *target) {
  define_type(dst, cbase, super, name, target, 0, 0);
}

/* CLASS and MODULE in a `class << self` body of a class or module body (target, the body's self, is that class): a class or
 * module of the singleton class, a constant of it (MClass.sconsts, as mrbbc_setconst_singleton's) named as CRuby 4.0 names
 * it, "#<Class:0x...>::Name" (the singleton class has no name of its own; the address is the outer class's here, CRuby's is
 * the singleton class's). It is registered under that full name only, so a plain read of Name outside the body's lexical
 * scope is a NameError (CRuby's), while the body, its methods and its classes read it (getconst_lex_walk's "::<<" scopes).
 * A constant of the name that is already there is reopened (its kind and superclass checked as define_type does). With a
 * cbase (`class A::B` in the body) it is define_type's. */
void mrbbc_class_singleton(MV *dst, const MV *cbase, const MV *super, const char *name, const MV *target, long is_module) {
  MClass *outer, *c, *sup = NULL;
  MConst *e;
  if (tag_of(cbase) == MRBBC_CLS || tag_of(target) != MRBBC_CLS) {
    if (tag_of(target) != MRBBC_CLS)
      mrbbc_raise("NotImplementedError", "a class in the singleton class of an object is not lowered yet");
    define_type(dst, cbase, super, name, target, is_module != 0, 0);
    return;
  }
  outer = cls_of(target);
  if (!is_module && tag_of(super) != MRBBC_NIL) {
    if (tag_of(super) != MRBBC_CLS || cls_of(super)->is_module) {
      char msg[160];
      Buf b = BUF_INIT;
      inspect_value(&b, super);
      snprintf(msg, sizeof msg, "superclass must be a Class (%s given)", b.p);
      buf_release(&b);
      mrbbc_raise("TypeError", msg);
    }
    sup = cls_of(super);
    if (sup == builtin_cls(BC_ARRAY) || sup == builtin_cls(BC_RANGE) || sup == builtin_cls(BC_STRING))
      mrbbc_raise("NotImplementedError", "subclassing a core class of values is not lowered yet");
  }
  e = const_find_in(outer->sconsts, name);
  if (e != NULL) {
    char msg[600];
    if (tag_of(&e->val) != MRBBC_CLS || cls_of(&e->val)->is_module != (is_module != 0)) {
      snprintf(msg, sizeof msg, "%s is not a %s", name, is_module ? "module" : "class");
      mrbbc_raise("TypeError", msg);
    }
    c = cls_of(&e->val);
    if (sup != NULL && c->super != sup) {
      snprintf(msg, sizeof msg, "superclass mismatch for class %s", name);
      mrbbc_raise("TypeError", msg);
    }
    *dst = e->val;
    return;
  }
  check_mutable(target);
  c = gc_alloc(GC_CLS, sizeof *c);
  {
    size_t n = 32 + strlen(name);
    char *full = alloc(n);
    snprintf(full, n, "#<Class:0x%0*lx>::%s", (int)(2 * sizeof(void *)), (unsigned long)(uintptr_t)outer, name);
    c->key = c->name = full;
    c->owned_name = full;
    gc_grow(c, n);
  }
  c->super = is_module ? NULL : (sup != NULL ? sup : object_cls());
  c->is_module = is_module != 0;
  meth_epoch++;
  c->next = class_registry;
  class_registry = c;
  set_obj(dst, MRBBC_CLS, c);
  mrbbc_setconst_singleton(target, name, dst);
}

/* Native stream gems provide IO's constants; Ruby host I/O remains unsupported. */
void mrbbc_native_class(MV *dst, const MV *cbase, const MV *super, const char *name, const MV *target) {
  define_type(dst, cbase, super, name, target, 0, 1);
}

/* MODULE: a module of the given name under the same outer scope as a class (it has no superclass) */
void mrbbc_module(MV *dst, const MV *cbase, const char *name, const MV *target) {
  MV nil = nil_value();
  define_type(dst, cbase, &nil, name, target, 1, 0);
}

/* Exposed core type guards, Regexp/MatchData and uncaught exception bases; NULL for other names. */
static MClass *core_class(const char *name) {
  if (strcmp(name, "Kernel") == 0) return kernel_module();
  if (strcmp(name, "Struct") == 0) return builtin_cls(BC_STRUCT);
  if (strcmp(name, "Data") == 0) return builtin_cls(BC_DATA);
  if (strcmp(name, "FrozenError") == 0) return builtin_cls(BC_FROZEN_ERROR);
  if (strcmp(name, "Exception") == 0) return builtin_cls(BC_EXCEPTION);
  if (strcmp(name, "StandardError") == 0) return builtin_cls(BC_STANDARD_ERROR);
  if (strcmp(name, "RuntimeError") == 0) return builtin_cls(BC_RUNTIME_ERROR);
  if (strcmp(name, "Encoding") == 0) return builtin_cls(BC_ENCODING);
  if (strcmp(name, "ArgumentError") == 0) return builtin_cls(BC_ARGUMENT_ERROR);
  if (strcmp(name, "TypeError") == 0) return builtin_cls(BC_TYPE_ERROR);
  if (strcmp(name, "SystemCallError") == 0) return builtin_cls(BC_SYSTEM_CALL_ERROR);
  if (strcmp(name, "Array") == 0) return builtin_cls(BC_ARRAY);
  if (strcmp(name, "Hash") == 0) return builtin_cls(BC_HASH);
  if (strcmp(name, "Range") == 0) return builtin_cls(BC_RANGE);
  if (strcmp(name, "String") == 0) return builtin_cls(BC_STRING);
  if (strcmp(name, "Integer") == 0) return builtin_cls(BC_INTEGER);
  if (strcmp(name, "Float") == 0) return builtin_cls(BC_FLOAT);
  if (strcmp(name, "Numeric") == 0) return builtin_cls(BC_NUMERIC);
  if (strcmp(name, "Symbol") == 0) return builtin_cls(BC_SYMBOL);
  if (strcmp(name, "Proc") == 0) return builtin_cls(BC_PROC);
  if (strcmp(name, "Method") == 0) return builtin_cls(BC_METHOD);
  if (strcmp(name, "Regexp") == 0) return builtin_cls(BC_REGEXP);
  if (strcmp(name, "Class") == 0) return builtin_cls(BC_CLASS);
  if (strcmp(name, "Module") == 0) return builtin_cls(BC_MODULE);
  if (strcmp(name, "MatchData") == 0) return builtin_cls(BC_MATCH);
  if (strcmp(name, "NameError") == 0) return builtin_cls(BC_NAME_ERROR);
  if (strcmp(name, "NoMethodError") == 0) return builtin_cls(BC_NO_METHOD_ERROR);
  if (strcmp(name, "ZeroDivisionError") == 0) return builtin_cls(BC_ZERO_DIVISION_ERROR);
  if (strcmp(name, "IndexError") == 0) return builtin_cls(BC_INDEX_ERROR);
  if (strcmp(name, "EncodingError") == 0) return builtin_cls(BC_ENCODING_ERROR);
  if (strcmp(name, "Encoding::UndefinedConversionError") == 0) return builtin_cls(BC_ENC_UNDEF);
  if (strcmp(name, "Encoding::InvalidByteSequenceError") == 0) return builtin_cls(BC_ENC_INVALID);
  if (strcmp(name, "Encoding::CompatibilityError") == 0) return builtin_cls(BC_ENC_COMPAT);
  if (strcmp(name, "Math::DomainError") == 0) return builtin_cls(BC_MATH_DOMAIN_ERROR);
  if (strcmp(name, "Fiber") == 0) return builtin_cls(BC_FIBER);
  if (strcmp(name, "FiberError") == 0) return builtin_cls(BC_FIBER_ERROR);
  if (strcmp(name, "Complex") == 0) return builtin_cls(BC_COMPLEX);
  if (strcmp(name, "Time") == 0) return builtin_cls(BC_TIME);
  if (strcmp(name, "LocalJumpError") == 0) return builtin_cls(BC_LOCAL_JUMP_ERROR);
  if (strcmp(name, "UncaughtThrowError") == 0) return builtin_cls(BC_UNCAUGHT_THROW_ERROR);
  if (strcmp(name, "NoMatchingPatternError") == 0) return builtin_cls(BC_NO_MATCHING_PATTERN_ERROR);
  if (strcmp(name, "Random") == 0) return builtin_cls(BC_RANDOM);
  /* Ruby 4.0's core Set, and Mutex (Thread::Mutex), Monitor and MonitorMixin of a program on one thread (see "Set") */
  if (strcmp(name, "Set") == 0) return builtin_cls(BC_SET);
  if (strcmp(name, "Mutex") == 0 || strcmp(name, "Thread::Mutex") == 0) return builtin_cls(BC_MUTEX);
  if (strcmp(name, "Monitor") == 0) return builtin_cls(BC_MONITOR);
  if (strcmp(name, "MonitorMixin") == 0) return builtin_cls(BC_MONITOR_MIXIN);
  if (strcmp(name, "ThreadError") == 0) return builtin_cls(BC_THREAD_ERROR);
  return NULL;
}

/* Foo::X: a constant of the class (or module) cbase, else a class named Foo::X; NameError when neither is defined */
/* A constant of the ancestors of c after c itself (the superclasses and the included modules, Object excluded: the caller
 * looks there). 0 when none has it. */
static int anc_const_entry(MV *dst, MClass *c, const char *name, MConst **entry, MClass **owner) {
  long n = 0, i;
  MClass **mro;
  int hit = 0;
  if (c == NULL || ((c->super == NULL || c->super == object_cls()) && c->ninc == 0)) return 0;
  mro = mro_of(c, &n);
  for (i = 1; i < n && !hit; i++) {
    MConst *e;
    if (mro[i] == object_cls()) break;
    e = const_find(mro[i], name);
    if (e != NULL) {
      *dst = e->val;
      if (entry != NULL) *entry = e;
      if (owner != NULL) *owner = mro[i];
      hit = 1;
    }
  }
  free(mro);
  return hit;
}
static int anc_const(MV *dst, MClass *c, const char *name) { return anc_const_entry(dst, c, name, NULL, NULL); }

/* A private constant read with an explicit scope (A::B): CRuby's NameError, which names the class that has it. */
static void private_const_error(const MClass *owner, const char *name) __attribute__((noreturn));
static const char *persist_name(const char *s);
static void private_const_error(const MClass *owner, const char *name) {
  char msg[600];
  if (owner == object_cls()) snprintf(msg, sizeof msg, "private constant Object::%s referenced", name);
  else snprintf(msg, sizeof msg, "private constant %s::%s referenced", owner->name, name);
  mrbbc_raise("NameError", msg);
}

void mrbbc_getmcnst(MV *dst, const MV *cbase, const char *name) {
  MClass *c, *core;
  MConst *e;
  char full[512];
  if (tag_of(cbase) != MRBBC_CLS) mrbbc_raise("TypeError", "not a class/module");
  c = cls_of(cbase);
  e = const_find(c, name);
  if (e != NULL) {
    if (e->priv) private_const_error(c, name);
    *dst = e->val;
    return;
  }
  if (sys_const(dst, c, name)) return;
  /* the Float constants: INFINITY, NAN, EPSILON (the double's values, as the C library gives them) */
  if (c == builtin_cls(BC_FLOAT)) {
    if (strcmp(name, "INFINITY") == 0) { *dst = flt_value(HUGE_VAL); return; }
    if (strcmp(name, "NAN") == 0) { *dst = flt_value(NAN); return; }
    if (strcmp(name, "EPSILON") == 0) { *dst = flt_value(DBL_EPSILON); return; }
  }
  if (c == object_cls()) {
    MClass *global = find_full(name);
    if (global != NULL) { set_obj(dst, MRBBC_CLS, global); return; }
    if (host_constant(dst, name)) return;
    if (strcmp(name, "URI") == 0) { set_obj(dst, MRBBC_CLS, uri_module_cls()); return; }
  }
  /* the option bits of Regexp.new that CRuby and mruby-onig-regexp share (and the runtime's regex compile reads):
   * IGNORECASE, EXTENDED and MULTILINE. The other Onigmo option constants are not provided. */
  if (c == builtin_cls(BC_REGEXP)) {
    if (strcmp(name, "IGNORECASE") == 0) { *dst = int_value(1); return; }
    if (strcmp(name, "EXTENDED") == 0) { *dst = int_value(2); return; }
    if (strcmp(name, "MULTILINE") == 0) { *dst = int_value(4); return; }
  }
  if (c == object_cls() && (core = core_class(name)) != NULL) { set_obj(dst, MRBBC_CLS, core); return; }
  snprintf(full, sizeof full, "%s::%s", c->name, name);
  c = find_full(full);
  if (c != NULL) { set_obj(dst, MRBBC_CLS, c); return; }
  /* the core classes nested in Encoding (Encoding::UndefinedConversionError, ...) */
  if ((core = core_class(full)) != NULL) { set_obj(dst, MRBBC_CLS, core); return; }
  {
    MConst *found = NULL;
    MClass *owner = NULL;
    if (anc_const_entry(dst, cls_of(cbase), name, &found, &owner)) {
      if (found->priv) private_const_error(owner, name);
      return;
    }
  }
  {
    char msg[600];
    snprintf(msg, sizeof msg, "uninitialized constant %s", full);
    mrbbc_raise("NameError", msg);
  }
}

/* Foo::X = v (target is the class body's class) and X = v at the top level (the object's constants) */
void mrbbc_setconst(const MV *target, const char *name, const MV *val) {
  MClass *c = tag_of(target) == MRBBC_CLS ? cls_of(target) : object_cls();
  MV owner = ptr_value(MRBBC_CLS, c);
  check_mutable(&owner);
  MConst *e = const_find(c, name);
  meth_epoch++; /* the constant cache (and a class this names) */
  if (e == NULL) {
    e = alloc(sizeof *e);
    e->name = name;
    e->sym = intern(name);
    e->priv = 0;
    e->next = c->consts;
    c->consts = e;
  }
  e->val = *val;
  if (tag_of(val) == MRBBC_CLS && cls_of(val)->anon && c == object_cls()) {
    cls_of(val)->name = name;
    cls_of(val)->key = name;
    cls_of(val)->anon = 0;
  } else if (tag_of(val) == MRBBC_CLS && cls_of(val)->anon && !c->anon && cls_of(val)->owned_name == NULL) {
    /* a constant of a named class or module (A::X = Data.define(...)): the full name, as CRuby gives it */
    MClass *k = cls_of(val);
    size_t n = strlen(c->name) + 2 + strlen(name) + 1;
    char *full = alloc(n);
    snprintf(full, n, "%s::%s", c->name, name);
    k->name = full;
    k->owned_name = full;
    gc_grow(k, n);
    k->key = name;
    k->anon = 0;
  }
}

/* X = v in a `class << self` body of a class body (target is the class): a constant of the class's singleton class
 * (MClass.sconsts), which the body and the methods and blocks lexically in it read (their scope ends in "::<<",
 * getconst_lex_walk); A::X does not see it. Another target (a `class << obj` of an object) is not lowered. */
void mrbbc_setconst_singleton(const MV *target, const char *name, const MV *val) {
  MClass *c;
  MConst *e;
  if (tag_of(target) != MRBBC_CLS)
    mrbbc_raise("NotImplementedError", "a constant of the singleton class of an object is not lowered yet");
  c = cls_of(target);
  check_mutable(target);
  e = const_find_in(c->sconsts, name);
  meth_epoch++; /* the constant cache */
  if (e == NULL) {
    e = alloc(sizeof *e);
    e->name = name;
    e->sym = intern(name);
    e->priv = 0;
    e->next = c->sconsts;
    c->sconsts = e;
  }
  e->val = *val;
}

/* private_constant(*names) as a self call of a class or module body (self is recv): each name (a Symbol or a String, else
 * CRuby's TypeError) must be a constant of recv itself (else CRuby's NameError "constant A::X not defined"; a class or module
 * nested in recv counts, and gets an entry of its own here). The constant becomes private: an explicit scope's read
 * (A::X, mrbbc_getmcnst) raises NameError, while an unqualified read keeps working. The value is recv. The pinned mruby has
 * no private_constant; this is CRuby's. */
void mrbbc_private_constant(MV *dst, const MV *recv, const MV *argv, long argc) {
  MClass *c;
  long k;
  if (tag_of(recv) != MRBBC_CLS) no_method("private_constant", recv);
  c = cls_of(recv);
  check_mutable(recv);
  for (k = 1; k <= argc; k++) {
    char held[256];
    const char *name = name_cstr(&argv[k], held, sizeof held);
    MConst *e;
    e = const_find(c, name);
    if (e == NULL) {
      char full[600];
      MClass *nested;
      if (c == object_cls()) snprintf(full, sizeof full, "%s", name);
      else snprintf(full, sizeof full, "%s::%s", c->name, name);
      nested = find_full(full);
      if (nested == NULL) {
        char msg[700];
        snprintf(msg, sizeof msg, "constant %s::%s not defined", c->name, name);
        mrbbc_raise("NameError", msg);
      }
      {
        MV v;
        set_obj(&v, MRBBC_CLS, nested);
        mrbbc_setconst(recv, persist_name(name), &v);
      }
      e = const_find(c, name);
    }
    meth_epoch++;
    e->priv = 1;
  }
  *dst = *recv;
}

void mrbbc_setconst_object(const char *name, const MV *val) {
  MV top;
  set_obj(&top, MRBBC_CLS, object_cls());
  mrbbc_setconst(&top, name, val);
}

void mrbbc_object_class(MV *dst) { set_obj(dst, MRBBC_CLS, object_cls()); }

/* A constant read in a lexical scope ("Outer::Inner", innermost first): the constants of Outer::Inner, then of Outer, and then
 * the top level (mrbbc_getconst). A scope that names no class is skipped. */
static void getconst_lex_walk(MV *dst, const char *scope, const char *name);

/* A constant read in a lexical scope, through the constant cache (see "lookup caches"): keyed by the scope and name strings
 * of the site (the lowered code's static strings), valid while meth_epoch holds (a constant set, a class made or named, an
 * include, a superclass, and every collection bump it). Only a found constant is cached; a NameError is raised each time. */
typedef struct ConstCache { const char *scope, *name; MV val; unsigned long epoch; } ConstCache;
#if defined(__unix__) || defined(__APPLE__) || defined(_WIN32)
#define CONST_CACHE_SIZE 4096
#else
#define CONST_CACHE_SIZE 32
#endif
static ConstCache const_cache[CONST_CACHE_SIZE];
void mrbbc_getconst_lex(MV *dst, const char *scope, const char *name) {
  ConstCache *e = &const_cache[lookup_slot(scope, name, CONST_CACHE_SIZE)];
  MV v;
  if (e->scope == scope && e->name == name && e->epoch == meth_epoch) {
    *dst = e->val;
    return;
  }
  getconst_lex_walk(&v, scope, name);
  e->scope = scope;
  e->name = name;
  e->val = v;
  e->epoch = meth_epoch;
  *dst = v;
}

/* The class of a lexical scope: its full name, or for a scope in a `class << self` body ("Outer::<<", "Outer::<<::A::B") the
 * outer class for "Outer::<<" and the classes of the singleton class (mrbbc_class_singleton) by their own names after it. */
static MClass *scope_class(const char *path) {
  const char *mark = strstr(path, "::<<");
  char outer_name[512], seg[256];
  MClass *outer, *c;
  MConst *k;
  const char *rest, *cut;
  size_t len;
  if (mark == NULL) return find_full(path);
  len = (size_t)(mark - path);
  if (len >= sizeof outer_name) return NULL;
  memcpy(outer_name, path, len);
  outer_name[len] = '\0';
  outer = find_full(outer_name);
  rest = mark + 4;
  if (outer == NULL || *rest == '\0') return outer;
  if (strncmp(rest, "::", 2) != 0) return NULL;
  rest += 2;
  cut = strstr(rest, "::");
  len = cut != NULL ? (size_t)(cut - rest) : strlen(rest);
  if (len >= sizeof seg) return NULL;
  memcpy(seg, rest, len);
  seg[len] = '\0';
  k = const_find_in(outer->sconsts, seg);
  if (k == NULL || tag_of(&k->val) != MRBBC_CLS) return NULL;
  c = cls_of(&k->val);
  if (cut == NULL) return c;
  {
    char full[1024];
    snprintf(full, sizeof full, "%s%s", c->name, cut);
    return find_full(full);
  }
}

/* SETCONST in a block: a constant of the block's lexical scope (scope, as mrbbc_getconst_lex takes it), as CRuby's cref. */
void mrbbc_setconst_lex(const char *scope, const char *name, const MV *val) {
  MClass *c = scope_class(scope);
  MV owner;
  if (c == NULL) mrbbc_raise("NotImplementedError", "a constant of this scope is not lowered yet");
  owner = ptr_value(MRBBC_CLS, c);
  mrbbc_setconst(&owner, name, val);
}

/* The lexical scopes of path, innermost first ("A::B", then "A"): a constant of each, or a class or module defined in it.
 * 1 when one has the name (in dst). path is cut as the walk goes out. */
static int lex_scopes(MV *dst, char *path, const char *name) {
  size_t n = strlen(path);
  while (n > 0) {
    MClass *c = find_full(path);
    MConst *k = c != NULL ? const_find(c, name) : NULL;
    if (k != NULL) {
      *dst = k->val;
      return 1;
    }
    /* a class or module defined in the scope (scope::name) is a constant of it too, ahead of an outer one of the name */
    if (c != NULL && n + 2 + strlen(name) < 512) {
      char inner[512];
      MClass *nested;
      size_t m = strlen(name);
      memcpy(inner, path, n);
      memcpy(inner + n, "::", 2);
      memcpy(inner + n + 2, name, m + 1);
      nested = find_full(inner);
      if (nested != NULL) {
        set_obj(dst, MRBBC_CLS, nested);
        return 1;
      }
    }
    {
      char *cut = strrchr(path, ':');
      if (cut == NULL) break;
      /* drop "::inner": the path ends where the segment before the last :: ends */
      cut--;
      if (cut < path || *cut != ':') break;
      cut[0] = '\0';
      n = strlen(path);
    }
  }
  return 0;
}

static void getconst_lex_walk(MV *dst, const char *scope, const char *name) {
  char path[512];
  size_t n = strlen(scope);
  if (n >= sizeof path) mrbbc_raise("NotImplementedError", "a lexical scope this long is not lowered yet");
  memcpy(path, scope, n + 1);
  /* "Outer::<<" is the body of a `class << self` in the body of Outer (and the methods and blocks lexically in it): the
   * constants of Outer's singleton class (mrbbc_setconst_singleton) first, then the scope Outer as it is read there */
  if (n > 4 && strcmp(path + n - 4, "::<<") == 0) {
    MClass *c;
    MConst *k;
    path[n - 4] = '\0';
    c = scope_class(path);
    k = c != NULL ? const_find_in(c->sconsts, name) : NULL;
    if (k != NULL) {
      *dst = k->val;
      return;
    }
    getconst_lex_walk(dst, path, name);
    return;
  }
  /* a scope inside a class of a `class << self` body ("Outer::<<::A"): A's constants and the scopes out to the body's, whose
   * walk (above) goes on, then A's ancestors (CRuby's cref, then the ancestors of the innermost class) */
  if (strstr(path, "::<<::") != NULL) {
    MClass *inner = scope_class(path);
    while (strstr(path, "::<<::") != NULL) {
      MClass *c = scope_class(path);
      MConst *k = c != NULL ? const_find(c, name) : NULL;
      char *cut;
      if (k != NULL) {
        *dst = k->val;
        return;
      }
      if (c != NULL) {
        char nested_name[1024];
        MClass *nested;
        snprintf(nested_name, sizeof nested_name, "%s::%s", c->name, name);
        nested = find_full(nested_name);
        if (nested != NULL) {
          set_obj(dst, MRBBC_CLS, nested);
          return;
        }
      }
      cut = strrchr(path, ':');
      if (cut == NULL || cut == path || cut[-1] != ':') break;
      cut[-1] = '\0';
    }
    {
      /* the body's own scope ("Outer::<<": the singleton class's constants, then Outer's scopes), then the innermost class's
       * ancestors and the top level */
      size_t m = strlen(path);
      MClass *oc;
      MConst *k;
      if (m > 4 && strcmp(path + m - 4, "::<<") == 0) {
        path[m - 4] = '\0';
        oc = find_full(path);
        k = oc != NULL ? const_find_in(oc->sconsts, name) : NULL;
        if (k != NULL) {
          *dst = k->val;
          return;
        }
        if (lex_scopes(dst, path, name)) return;
      }
      if (inner != NULL && anc_const(dst, inner, name)) return;
      mrbbc_getconst(dst, name);
      return;
    }
  }
  if (lex_scopes(dst, path, name)) return;
  /* then the ancestors of the innermost class (its superclasses and the modules they include), Object's constants last */
  if (anc_const(dst, find_full(scope), name)) return;
  /* then the superclasses of the innermost class (Object's constants are the top level's, below): `MAPPER_DB[4] = self` in
   * `class MMC3 < ROM` reads ROM's constant, as CRuby's cref lookup does after the lexical scopes */
  {
    MClass *c = scope[0] != '\0' ? find_full(scope) : NULL;
    for (c = c != NULL ? c->super : NULL; c != NULL && c != object_cls(); c = c->super) {
      MConst *k = const_find(c, name);
      char inner[512];
      size_t a = strlen(c->name), m = strlen(name);
      MClass *nested;
      if (k != NULL) {
        *dst = k->val;
        return;
      }
      if (a + 2 + m >= sizeof inner) continue;
      memcpy(inner, c->name, a);
      memcpy(inner + a, "::", 2);
      memcpy(inner + a + 2, name, m + 1);
      nested = find_full(inner);
      if (nested != NULL) {
        set_obj(dst, MRBBC_CLS, nested);
        return;
      }
    }
  }
  mrbbc_getconst(dst, name);
}

/* mrbgem layers (tools/mrbbc/mrb_gems.hpp): the classes of the gems the program's build leaves out. The lowering registers
 * them at the start of the program (mrbbc_gem_hide_const); a constant of one the program does not define is a NameError. */
static const char **gem_hidden_consts;
static long gem_nhidden;
void mrbbc_gem_hide_const(const char *name) {
  const char **v = realloc(gem_hidden_consts, (size_t)(gem_nhidden + 1) * sizeof *v);
  if (v == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  gem_hidden_consts = v;
  gem_hidden_consts[gem_nhidden++] = name;
  meth_epoch++;
}
static long gem_nlayers;  /* the names of mrbbc_gem_layer ("mrbgem layers" below) */
static int gem_removed_dyn(const MV *recv, const char *name);
static int gem_const_hidden(const char *name) {
  long i;
  for (i = 0; i < gem_nhidden; i++) {
    if (strcmp(gem_hidden_consts[i], name) == 0) return 1;
  }
  return 0;
}

void mrbbc_getconst(MV *dst, const char *name) {
  ConstCache *ce = &const_cache[lookup_slot(NULL, name, CONST_CACHE_SIZE)];
  if (ce->scope == NULL && ce->name == name && ce->epoch == meth_epoch) {
    *dst = ce->val;
    return;
  }
  MConst *top = const_find(object_cls(), name);
  if (top != NULL) {
    *dst = top->val;
    ce->scope = NULL; ce->name = name; ce->val = *dst; ce->epoch = meth_epoch;
    return;
  }
  if (host_constant(dst, name)) {
    ce->scope = NULL; ce->name = name; ce->val = *dst; ce->epoch = meth_epoch;
    return;
  }
  MClass *c = find_class(name);
  if (c == NULL && strcmp(name, "Object") == 0) c = object_cls();
  if (c == NULL && gem_const_hidden(name)) {
    char msg[256];
    snprintf(msg, sizeof msg, "uninitialized constant %s", name);
    mrbbc_raise("NameError", msg);
  }
  if (c == NULL) c = core_class(name);
  if (c == NULL && sys_name(name)) c = sys_class(name);
  if (c == NULL && strcmp(name, "URI") == 0) c = uri_module_cls();
  if (c != NULL) {
    set_obj(dst, MRBBC_CLS, c);
    ce->scope = NULL; ce->name = name; ce->val = *dst; ce->epoch = meth_epoch;
    return;
  }
  if (core_name(name)) {
    char msg[256];
    snprintf(msg, sizeof msg, "the core constant %s is not lowered yet", name);
    mrbbc_raise("NotImplementedError", msg);
  }
  {
    char msg[256];
    snprintf(msg, sizeof msg, "uninitialized constant %s", name);
    mrbbc_raise("NameError", msg);
  }
}

static long intern_copy(const char *name);
RT_SHARED MV new_ary_value(long cap);
/* Array#sort! of no block: the receiver's elements sorted as sort sorts them (mrbbc_send0's sort), in place; the value is the
 * receiver. */
void mrbbc_ary_sort_bang(MV *dst, const MV *recv) {
  MV roots[1];
  MrbbcGCFrame frame;
  MAry *a, *b;
  long k;
  if (tag_of(recv) != MRBBC_ARY) no_method("sort!", recv);
  check_mutable(recv);
  mrbbc_gc_enter(&frame, roots, 1);
  mrbbc_send0(&roots[0], recv, MRBBC_M_SORT);
  a = ary_of(recv);
  b = ary_of(&roots[0]);
  for (k = 0; k < a->len && k < b->len; k++) a->items[k] = b->items[k];
  mrbbc_gc_leave(&frame);
  *dst = *recv;
}

/* Array#push(*ary): the elements of ary (copied first: ary may be the receiver) appended; the value is the receiver. */
void mrbbc_ary_push_splat(MV *dst, const MV *recv, const MV *ary) {
  MV roots[1];
  MrbbcGCFrame frame;
  long k, n;
  if (tag_of(recv) != MRBBC_ARY) no_method("push", recv);
  if (tag_of(ary) != MRBBC_ARY) mrbbc_raise("TypeError", "expected Array");
  check_mutable(recv);
  mrbbc_gc_enter(&frame, roots, 1);
  n = ary_of(ary)->len;
  roots[0] = new_ary_value(n);
  for (k = 0; k < n; k++) mrbbc_ary_push(&roots[0], &ary_of(ary)->items[k]);
  for (k = 0; k < n; k++) mrbbc_ary_push((MV *)recv, &ary_of(&roots[0])->items[k]);
  mrbbc_gc_leave(&frame);
  *dst = *recv;
}

/* Module#class_variable_get (which 0), class_variable_set (1) and class_variable_defined? (2) of a class or module argv[0],
 * the name argv[1] (a Symbol or a String that starts with @@; NameError otherwise, as CRuby's) and, for set, the value argv[2]
 * (the value of set). The variable is looked up as @@name is (mrbbc_getcv: the class and its superclasses). */
void mrbbc_cvar_call(MV *dst, const MV *argv, int which) {
  static const char *const names[] = {"class_variable_get", "class_variable_set", "class_variable_defined?"};
  const char *name;
  if (which < 0 || which > 2) mrbbc_raise("ArgumentError", "mrbbc_cvar_call: unknown call");
  if (tag_of(&argv[0]) != MRBBC_CLS) no_method(names[which], &argv[0]);
  if (tag_of(&argv[1]) == MRBBC_SYM) name = sym_of(&argv[1]);
  else if (tag_of(&argv[1]) == MRBBC_STR) {
    MV sym;
    char buf[256];
    const MStr *st = str_of(&argv[1]);
    if (st->len >= (long)sizeof buf || memchr(st->p, '\0', (size_t)st->len) != NULL)
      mrbbc_raise("NotImplementedError", "a class variable name of this String is not lowered yet");
    memcpy(buf, st->p, (size_t)st->len);
    buf[st->len] = '\0';
    sym = sym_value(intern_copy(buf));
    name = sym_of(&sym);
  } else {
    mrbbc_raise("TypeError", "the class variable name is not a symbol nor a string");
  }
  if (strncmp(name, "@@", 2) != 0 || name[2] == '\0') {
    char msg[200];
    snprintf(msg, sizeof msg, "'%s' is not allowed as a class variable name", name);
    mrbbc_raise("NameError", msg);
  }
  if (which == 0) mrbbc_getcv(dst, &argv[0], name);
  else if (which == 1) {
    mrbbc_setcv(&argv[0], name, &argv[2]);
    *dst = argv[2];
  } else {
    MV sym = sym_value(intern(name));
    mrbbc_cvar_defined(dst, &argv[0], &sym);
  }
}

void mrbbc_regexp_compile_check(const MV *cls) {
  if (tag_of(cls) != MRBBC_CLS || cls_of(cls) != builtin_cls(BC_REGEXP)) mrbbc_no_method(cls, "compile");
}

static int exception_class(MClass *c) {
  MClass *base = builtin_cls(BC_EXCEPTION);
  for (; c != NULL; c = c->super) if (c == base) return 1;
  return 0;
}

void mrbbc_alloc(MV *dst, const MV *cls) {
  MObj *o;
  if (tag_of(cls) != MRBBC_CLS) mrbbc_no_method(cls, "new");
  if (cls_of(cls) == builtin_cls(BC_ARRAY))
    mrbbc_raise("NotImplementedError", "Array.new is not lowered yet");
  /* Hash.new without a block (a default value or capacity argument) is not lowered; Hash.new { } is mrbbc_hash_new_blk */
  if (cls_of(cls) == builtin_cls(BC_HASH))
    mrbbc_raise("NotImplementedError", "Hash.new without a block is not lowered yet");
  if (cls_of(cls) == builtin_cls(BC_RANGE))
    mrbbc_raise("NotImplementedError", "constructing core Range is not lowered; use a literal");
  if (cls_of(cls) == builtin_cls(BC_STRING)) {
    mrbbc_str_new(dst, "", 0);
    return;
  }
  if (cls_of(cls) == builtin_cls(BC_REGEXP)) {
    /* a Regexp is compiled by its initialize, regex_init (mrbbc_find_init) */
    set_obj(dst, MRBBC_REGEXP, gc_alloc(GC_REGEX, sizeof(MRegex)));
    return;
  }
  if (cls_of(cls) == builtin_cls(BC_MATCH)) mrbbc_raise("NoMethodError", "undefined method 'new' for class MatchData");
  if (cls_of(cls) == builtin_cls(BC_TIME)) {
    /* a Time is set by its initialize, time_init (mrbbc_find_init) */
    time_alloc(dst);
    return;
  }
  /* Fiber.new { } is mrbbc_hash_new_blk; without a block it is mruby's ArgumentError */
  if (cls_of(cls) == builtin_cls(BC_FIBER)) mrbbc_raise("ArgumentError", "no block given");
  if (cls_of(cls) == builtin_cls(BC_STRUCT))
    mrbbc_raise("NotImplementedError", "Struct.new with member names the program computes is not lowered yet");
  if (cls_of(cls) == builtin_cls(BC_DATA)) mrbbc_raise("NoMethodError", "undefined method 'new' for class Data");
  if (strcmp(cls_of(cls)->name, "IO") == 0 || strcmp(cls_of(cls)->name, "File") == 0 || strcmp(cls_of(cls)->name, "Dir") == 0)
    mrbbc_raise("NotImplementedError", "constructing host handles is not lowered yet");
  o = gc_alloc(GC_OBJ, sizeof *o);
  o->cls = cls_of(cls);
  o->ivars = NULL;
  o->sdefs = NULL;
  set_obj(dst, MRBBC_OBJ, o);
}

static MIvar **ivars_of(const MV *self) {
  if (tag_of(self) == MRBBC_OBJ) return &obj_of(self)->ivars;
  if (tag_of(self) == MRBBC_CLS) return &cls_of(self)->ivars;
  return NULL;
}

/* the node of name on the ivar list at head, or NULL, through the ivar cache (see "lookup caches") */
static MIvar *ivar_node(MIvar **head, const char *name) {
  IvarCache *e = &ivar_cache[lookup_slot(head, name, IVAR_CACHE_SIZE)];
  MIvar *v;
  long sym;
  if (e->owner == head && e->name == name && e->epoch == ivar_epoch) return e->node;
  for (v = *head; v != NULL; v = v->next) {
    if (v->name == name) {
      e->owner = head;
      e->name = name;
      e->node = v;
      e->epoch = ivar_epoch;
      return v;
    }
  }
  sym = intern_lookup(name);
  if (sym < 0) return NULL;
  for (v = *head; v != NULL; v = v->next) {
    if (v->sym == sym) return v;
  }
  return NULL;
}

void mrbbc_getiv(MV *dst, const MV *self, const char *name) {
  MIvar **head = ivars_of(self), *v;
  MV out;
  out = nil_value();
  if (head != NULL && (v = ivar_node(head, name)) != NULL) out = v->val;
  *dst = out;
}

/* The inline cache of an ivar site (mrbbc_getiv_ic): the object (its value), the node of the name found on its list, and
 * the ivar epoch then. A node stays on its list until a collection frees it (nothing unlinks one), so a hit is the node of
 * the name whatever was set since; a collection bumps the epoch, so an entry never names a freed node, nor a freed object
 * whose memory came back as another object. */
typedef struct IvarIC { MV self; MIvar *node; long epoch; const long *eptr; } IvarIC;
typedef char ivar_ic_fits[sizeof(IvarIC) <= MRBBC_IVAR_IC_BYTES ? 1 : -1];
/* In the word layouts the lowering reads a cell itself (mrb_lower.cpp's emit_getiv): a hit is self's word at offset 0, a
 * nonzero epoch equal to *eptr, and the value at the node's val. These are the offsets it assumes (pointer size P, word
 * size W: node at W rounded up to P, epoch and eptr after it, val at P rounded up to W). */
#if MRBBC_VALUE != 16
#define IC_P sizeof(void *)
#define IC_W sizeof(MV)
#define IC_UP(x, a) (((x) + (a) - 1) / (a) * (a))
typedef char ivar_ic_layout[offsetof(IvarIC, node) == IC_UP(IC_W, IC_P) && offsetof(IvarIC, epoch) == IC_UP(IC_W, IC_P) + IC_P &&
                                    offsetof(IvarIC, eptr) == IC_UP(IC_W, IC_P) + 2 * IC_P &&
                                    offsetof(MIvar, val) == IC_UP(IC_P, IC_W) && sizeof(long) == IC_P
                                ? 1 : -1];
#undef IC_P
#undef IC_W
#undef IC_UP
#endif

/* the cell is keyed by self itself (same_value: the object's word), so a hit reads no tag and no header */
static void ivar_ic_fill(IvarIC *ic, const MV *self, MIvar *v) {
  ic->self = *self;
  ic->node = v;
  ic->epoch = (long)ivar_epoch;
  ic->eptr = (const long *)&ivar_epoch;
}

void mrbbc_getiv_ic(MV *dst, const MV *self, const char *name, void *cell) {
  IvarIC *ic = cell;
  MIvar **head, *v;
  if (ic->epoch == (long)ivar_epoch && same_value(&ic->self, self)) {
    *dst = ic->node->val;
    return;
  }
  head = ivars_of(self);
  if (head != NULL && (v = ivar_node(head, name)) != NULL) {
    ivar_ic_fill(ic, self, v);
    *dst = v->val;
    return;
  }
  *dst = nil_value();
}

void mrbbc_setiv_ic(const MV *self, const char *name, const MV *val, void *cell) {
  IvarIC *ic = cell;
  MIvar **head, *v;
  /* a cached object can still be frozen since */
  if (ic->epoch == (long)ivar_epoch && same_value(&ic->self, self) && !HDR(ptr_of(self))->frozen) {
    ic->node->val = *val;
    return;
  }
  check_mutable(self);
  mrbbc_setiv(self, name, val);
  head = ivars_of(self);
  if (head != NULL && (v = ivar_node(head, name)) != NULL) ivar_ic_fill(ic, self, v);
}

/* Class variables (@@name). A class variable is stored as a node on the class's ivars list under its name (the @@ is part of
 * it, so it never clashes with an instance variable). The scope is self, which must be a class: a method of a class reads
 * and writes its own class's variables and its superclasses' (the lowering takes self as the scope; a method of a subclass
 * therefore names the subclass where CRuby names the defining class). */
static MClass *cvar_scope(const MV *self) {
  if (tag_of(self) != MRBBC_CLS) mrbbc_raise("NotImplementedError", "a class variable of a value that is not a class is not lowered yet");
  return cls_of(self);
}

static MIvar *cvar_node(MClass *c, const char *name) {
  for (; c != NULL; c = c->super) {
    MIvar *v;
    for (v = c->ivars; v != NULL; v = v->next) {
      if (strcmp(v->name, name) == 0) return v;
    }
  }
  return NULL;
}

void mrbbc_getcv(MV *dst, const MV *self, const char *name) {
  MIvar *v = cvar_node(cvar_scope(self), name);
  if (v == NULL) {
    char msg[200];
    snprintf(msg, sizeof msg, "uninitialized class variable %s in %s", name, cls_of(self)->name);
    mrbbc_raise("NameError", msg);
  }
  *dst = v->val;
}

void mrbbc_setcv(const MV *self, const char *name, const MV *val) {
  MIvar *v = cvar_node(cvar_scope(self), name);
  if (v != NULL) {
    v->val = *val;
    return;
  }
  mrbbc_setiv(self, name, val);  /* a new class variable is defined on the class itself */
}

void mrbbc_cvar_defined(MV *dst, const MV *scope, const MV *name) {
  MClass *c;
  int found;
  if (tag_of(name) != MRBBC_SYM) {
    /* a String name (class_variable_defined?("@@x")) and the errors are mrbbc_cvar_call's */
    MV args[2];
    args[0] = *scope;
    args[1] = *name;
    mrbbc_cvar_call(dst, args, 2);
    return;
  }
  c = cvar_scope(scope);
  found = cvar_node(c, sym_of(name)) != NULL;
  mrbbc_set_bool(dst, found);
}

/* The program's globals ($name): a list of MIvar nodes keyed by the name (the lowering's C string), rooted by mark_roots. A
 * global that is not set reads as nil. */
static MIvar *gvar_head = NULL;

static MIvar *gvar_find(const char *name) {
  MIvar *g;
  for (g = gvar_head; g != NULL; g = g->next) {
    if (strcmp(g->name, name) == 0) return g;
  }
  return NULL;
}

void mrbbc_setglobal(const char *name, const MV *val) {
  MIvar *g = gvar_find(name);
  if (g == NULL) {
    g = gc_alloc(GC_IVAR, sizeof *g);
    g->name = name;
    g->sym = intern(name);
    g->next = gvar_head;
    gvar_head = g;
  }
  g->val = *val;
}

/* The main object: self of the top level, an instance of Object that prints as "main" (its to_s and inspect). The lowered entry
 * takes it as R(0); the program's top-level defs are Object's methods, so a self call finds them. */
static MV main_value;

void mrbbc_main_object(MV *dst) {
  if (tag_of(&main_value) != MRBBC_OBJ) {
    MV cls;
    mrbbc_object_class(&cls);
    mrbbc_alloc(&main_value, &cls);
  }
  *dst = main_value;
}

static int is_main_object(const MV *v) {
  return tag_of(v) == MRBBC_OBJ && tag_of(&main_value) == MRBBC_OBJ && obj_of(v) == obj_of(&main_value);
}

void mrbbc_setiv(const MV *self, const char *name, const MV *val) {
  check_mutable(self);
  MIvar **head = ivars_of(self), *v;
  if (head == NULL) mrbbc_raise("NotImplementedError", "an instance variable of this value is not lowered yet");
  if ((v = ivar_node(head, name)) != NULL) {
    v->val = *val;
    return;
  }
  v = gc_alloc(GC_IVAR, sizeof *v);
  v->name = name;
  v->sym = intern(name);
  v->val = *val;
  v->next = *head;
  *head = v;
}


/* A block value (MRBBC_BLK) points to the Clo that mrbbc_block makes, a collected object (the clo argument, the slot the
 * lowering reserves, is not used). A closure is yielded while its frame is alive: a block is passed to a method and not
 * kept (a block parameter is refused). home is the frame of the method the block was made in (the frame a return out of
 * the block leaves). */
typedef struct Clo {
  long id;
  MV self;
  MV *frame;
  MV *home;
  /* a lambda (strict arity): lam_max is -1 for a rest; a lambda has no frame of its creator (mrbbc_lambda) */
  long lambda, lam_min, lam_max;
  /* lambda { } whose body has a return (mrbbc_lambda_returns): the yield that runs it takes a return of its home as the value */
  long returns_here;
  /* The frames of the enclosing scopes past the creator: disp[L-1] is the frame at upvar level L >= 1 (level 0 is frame, the
   * frame the block was made in). A block made by a method or the main program has none. A block made by a block takes its
   * creator's own creator frame (the creator's %3) first, then the creator's disp (see mrbbc_block_nested). */
  MV *disp[MRBBC_MAX_DEPTH];
  /* The heap frames the closure refers to (their owners: the GC_VEC objects of mrbbc_frame_alloc, whose data are the frames
   * above). The collector marks them, so a frame made on the heap outlives its creator while a closure keeps it. */
  void *frame_o, *home_o, *disp_o[MRBBC_MAX_DEPTH];
  /* A Method (Kernel#method, mrbbc_method_new) is a block value with meth set: self is the receiver, mname the name. A
   * program method keeps the body and the arity the lookup found (mid >= 0; later redefinitions do not change it, as in
   * Ruby), a builtin its entry in method_builtins (mid -1, mbuiltin). It has no frame: yielding it calls the method. */
  long meth;
  const char *mname;
  int mid, mkd, mfast, mbuiltin, mowner_kind;
  long mmin, mmax;
  struct MClass *malias, *mowner;
  /* the block of a Method of a define_method entry (MDef.proc; mhas_proc set), which its call hands to mrbbc_dm_call */
  int mhas_proc;
  MV mproc;
  struct MClass *mdm_owner; /* and the entry's MDef.dm_owner, dm_sym and dm_kind */
  long mdm_sym;
  int mdm_kind;
  /* A collector (mrbbc_to_enum): self is an Array, and a yield appends its argument (an Array of them for any other count);
   * collect_single is set once a yield gave fewer than two values */
  long collect, collect_single;
  /* A spreading block (enum_multi_block): self is the block, and a yield of one Array yields its items as the arguments */
  long spread;
} Clo;

static Clo *clo_of(const MV *v) { return (Clo *)ptr_of(v); }

/* The block mrbbc_blk_enter set for the block function it is about to call (consumed by mrbbc_gc_enter_block). */
static Clo *entering_clo = NULL;

void mrbbc_block(MV *dst, void *clo, long id, const MV *self, MV *frame, MV *home) {
  Clo *c = gc_alloc(GC_CLO, sizeof(Clo));
  long k;
  (void)clo;
  c->id = id;
  c->self = *self;
  c->frame = frame;
  c->home = home;
  c->frame_o = NULL;
  c->home_o = NULL;
  c->collect = 0;
  for (k = 0; k < MRBBC_MAX_DEPTH; k++) c->disp_o[k] = NULL;
  set_obj(dst, MRBBC_BLK, c);
}

/* A heap frame of n values (n >= 1), nil-filled: a GC_VEC object whose data are the frame. The object is its owner (the value
 * a closure keeps, see mrbbc_clo_own), and it is traced as the values it holds. */
void *mrbbc_frame_alloc(long n) {
  MV *f;
  long k;
  if (n < 1) mrbbc_raise("ArgumentError", "a frame has at least one value");
  f = gc_alloc(GC_VEC, (size_t)n * sizeof(MV));
  for (k = 0; k < n; k++) f[k] = nil_value();
  return f;
}

/* The owners of a block value's frames: its frame and home (frame_o, home_o, NULL when none), and its disp frames (nd of them,
 * disp_o[0..nd-1]). The collector marks them, so a block that outlives its creator keeps these frames. */
void mrbbc_clo_own(const MV *blk, void *frame_o, void *home_o, void *const *disp_o, long nd) {
  Clo *c;
  long k;
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("LocalJumpError", "unexpected yield");
  if (nd < 0 || nd > MRBBC_MAX_DEPTH) mrbbc_raise("ArgumentError", "a block's disp is out of range");
  c = clo_of(blk);
  c->frame_o = frame_o;
  c->home_o = home_o;
  for (k = 0; k < nd; k++) c->disp_o[k] = disp_o[k];
}

/* A lambda: a closure that keeps no frame of its creator, so it may outlive the creator's frame, with the arity lambda checks
 * (the arguments after self: min..max, max -1 for any number from min). Its return is local (the lowering). */
void mrbbc_lambda(MV *dst, void *clo, long id, const MV *self, long min, long max) {
  Clo *c;
  long k;
  mrbbc_block(dst, clo, id, self, NULL, NULL);
  c = clo_of(dst);
  c->lambda = 1;
  c->lam_min = min;
  c->lam_max = max;
  for (k = 0; k < MRBBC_MAX_DEPTH; k++) c->disp[k] = NULL;
}

/* A `->` lambda that is made as a block (it reads the frame it is made in, mrbbc_block): mrbbc_yield checks the arguments
 * against min..max as for mrbbc_lambda's. */
void mrbbc_lambda_arity(const MV *blk, long min, long max) {
  Clo *c;
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("ArgumentError", "tried to create Proc object without a block");
  c = clo_of(blk);
  c->lambda = 1;
  c->lam_min = min;
  c->lam_max = max;
}

/* A block made by a block: outer is the creator's %3 (the frame the creator was made in, the level 1 frame of the new block)
 * and pdisp is the creator's disp, of nd entries (its depth minus one): the new block's disp is outer, then pdisp. */
void mrbbc_block_nested(MV *dst, void *clo, long id, const MV *self, MV *frame, MV *home, MV *outer, const MV *pdisp,
                        long nd) {
  Clo *c;
  long k;
  if (nd + 1 > MRBBC_MAX_DEPTH) mrbbc_raise("NotImplementedError", "a block nested too deep is not lowered yet");
  mrbbc_block(dst, clo, id, self, frame, home);
  c = clo_of(dst);
  c->disp[0] = outer;
  for (k = 0; k < nd; k++) c->disp[k + 1] = ((MV *const *)pdisp)[k];
}

RT_SHARED void no_method(const char *name, const MV *recv) __attribute__((noreturn));

/* b.call(args) on a block parameter (a method's &b): the block is yielded; a nil block is NoMethodError, as mruby's call on nil. */
void mrbbc_call_block(MV *ret, const MV *blk, MV *argv, long argc) {
  /* a block given as &:name is a Symbol here, called as the Proc Symbol#to_proc makes (mrbbc_yield) */
  if (tag_of(blk) != MRBBC_BLK && tag_of(blk) != MRBBC_SYM) no_method("call", blk);
  mrbbc_yield(ret, blk, argv, argc);
}

/* recv.call(args) for a name the program does not define: a lambda or block value is yielded; any other receiver has no call. */
void mrbbc_call_any(MV *ret, const MV *recv, MV *argv, long argc) {
  if (tag_of(recv) != MRBBC_BLK) mrbbc_raise("NoMethodError", "undefined method 'call' for this value");
  mrbbc_yield(ret, recv, argv, argc);
}

/* The disp array of a block value (its frames past the creator), for the block's function. */
MV *mrbbc_blk_disp(const MV *blk) {
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("LocalJumpError", "unexpected yield");
  return (MV *)clo_of(blk)->disp;
}

/* The frame at upvar level k+1 of a block whose disp is disp (see Clo). */
MV *mrbbc_upframe(const MV *disp, long k) { return ((MV *const *)disp)[k]; }

long mrbbc_blk_id(const MV *blk) {
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("LocalJumpError", "unexpected yield");
  return clo_of(blk)->id;
}

MV *mrbbc_blk_frame(const MV *blk) {
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("LocalJumpError", "unexpected yield");
  return clo_of(blk)->frame;
}

/* lambda { ... }: the literal block, marked so that a return in its body leaves the lambda (see mrbbc_yield) */
void mrbbc_lambda_returns(MV *dst, const MV *blk) {
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("ArgumentError", "tried to create Proc object without a block");
  clo_of(blk)->returns_here = 1;
  *dst = *blk;
}

MV *mrbbc_blk_home(const MV *blk) {
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("LocalJumpError", "unexpected yield");
  return clo_of(blk)->home;
}

/* A return out of a block. The value is pending for home: every call on the way returns at once (mrbbc_unwinding is
 * checked after each call of a method or a block) until the function whose frame is home takes it (mrbbc_unwind_take),
 * and that function returns the value. */
RT_STATE(int unwind_pending, 0);
RT_STATE(int unwind_break, 0); /* the pending exit is a break (its home is the frame of the call the block was passed to) */
RT_STATE(MV *unwind_home, NULL);
static MV unwind_value;

void mrbbc_return_block(const MV *value, MV *home) {
  unwind_pending = 1;
  unwind_break = 0;
  unwind_home = home;
  unwind_value = *value;
}

/* A return out of a block whose home is a class body, and that is in no lambda { }: a class body is no frame a return can
 * leave, so the return raises where it is, as CRuby's does (the pinned mruby ends the class body instead). */
void mrbbc_return_unexpected(void) { mrbbc_raise("LocalJumpError", "unexpected return"); }

/* A break out of a block: the call that the block was passed to (the frame that made the block, home) returns value. */
void mrbbc_break(const MV *value, MV *home) {
  unwind_pending = 1;
  unwind_break = 1;
  unwind_home = home;
  unwind_value = *value;
}

int mrbbc_unwinding(void) { return unwind_pending; }

void mrbbc_unwind_take(MV *ret, MV *frame) {
  if (unwind_pending && !unwind_break && unwind_home == frame) {
    *ret = unwind_value;
    unwind_pending = 0;
  }
}

/* A return out of a block of the main program: the program ends there (mruby stops the script, and prints nothing more), so the
 * value is the main function's ret and mrbbc_top_exited says the driver must not print it. */
static int top_exited = 0;

void mrbbc_unwind_top(MV *ret, MV *frame) {
  if (unwind_pending && !unwind_break && unwind_home == frame) {
    *ret = unwind_value;
    unwind_pending = 0;
    top_exited = 1;
  }
}

int mrbbc_unwind_check(MV *ret, MV *frame) {
  if (!unwind_pending) return 0;
  mrbbc_unwind_take(ret, frame);
  return 1;
}

int mrbbc_unwind_top_check(MV *ret, MV *frame) {
  if (!unwind_pending) return 0;
  mrbbc_unwind_top(ret, frame);
  return 1;
}

int mrbbc_top_exited(void) { return top_exited; }

/* Takes a pending break whose home is frame: dst gets its value, and the caller goes on after the call. */
int mrbbc_break_take(MV *dst, MV *frame) {
  if (unwind_pending && unwind_break && unwind_home == frame) {
    *dst = unwind_value;
    unwind_pending = 0;
    unwind_break = 0;
    return 1;
  }
  return 0;
}

int mrbbc_block_site(MV *dst, MV *frame) {
  if (!unwind_pending) return 0;
  return mrbbc_break_take(dst, frame) ? 1 : -2;
}

/* A block's protected region ends with a pending return or break (mrb_lower.cpp, the region's epilogue): it leaves the global
 * state for the block's frame before mrbbc_protect restores the state from before the region (which would drop it). status
 * gets 2 for a return and 3 for a break; value and home are the frame's slots. Nothing pending: no change. */
void mrbbc_unwind_hold(long *status, MV *value, MV **home) {
  if (!unwind_pending) return;
  *status = unwind_break ? 3 : 2;
  *value = unwind_value;
  *home = unwind_home;
  unwind_pending = 0;
  unwind_break = 0;
  unwind_home = NULL;
}

/* Puts back the exit that mrbbc_unwind_hold took (kind 2 for a return, 3 for a break): the ensure clause has run. */
void mrbbc_unwind_release(long kind, const MV *value, MV **home) {
  unwind_pending = 1;
  unwind_break = kind == 3;
  unwind_home = *home;
  unwind_value = *value;
}

void mrbbc_ary_elt(MV *dst, const MV *ary, long i) {
  const MAry *a = ary_of(ary);
  MV out;
  out = nil_value();
  if (i < a->len) out = a->items[i];
  *dst = out;
}

/* OP_AREF as vm.c does it: an array gives its element i (nil past its end); any other value is itself at i = 0 and nil
 * otherwise (the destructuring `a, b = x` of a value that is not an array). */
void mrbbc_aref(MV *dst, const MV *v, long i) {
  MV src = *v;
  if (tag_of(&src) == MRBBC_ARY) {
    mrbbc_ary_elt(dst, &src, i);
    return;
  }
  if (i == 0) *dst = src;
  else {
    *dst = nil_value();
  }
}

void mrbbc_blk_args(MV *argv, const MV *blk) {
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("LocalJumpError", "unexpected yield");
  argv[0] = clo_of(blk)->self;
}

void mrbbc_blk_load(MV *dst, const MV *blk) {
  if (tag_of(blk) == MRBBC_NIL) mrbbc_raise("LocalJumpError", "unexpected yield");
  *dst = *blk;
}

void mrbbc_blk_given(MV *dst, const MV *blk) {
  *dst = bool_value(tag_of(blk) != MRBBC_NIL);
}

/* The class of a value, as NoMethodError and ArgumentError name it. */
RT_SHARED const char *class_name(const MV *v) {
  switch (tag_of(v)) {
    case MRBBC_NIL: return "NilClass";
    case MRBBC_TRUE: return "TrueClass";
    case MRBBC_FALSE: return "FalseClass";
    case MRBBC_STR: return "String";
    case MRBBC_ARY: return "Array";
    case MRBBC_HASH: return "Hash";
    case MRBBC_SYM: return "Symbol";
    case MRBBC_OBJ: return obj_of(v)->cls->name;
    case MRBBC_CLS: return "Class";
    case MRBBC_BLK: return clo_of(v)->meth ? "Method" : "Proc";
    case MRBBC_FOREIGN: return "ForeignObject";
    case MRBBC_FLT: return "Float";
    case MRBBC_REGEXP: return "Regexp";
    case MRBBC_MATCH: return "MatchData";
    case MRBBC_RANGE: return "Range";
    case MRBBC_CPX: return "Complex";
    case MRBBC_TIME: return "Time";
    default: return "Integer";
  }
}

/* What a TypeError shows for an operand: nil, true and false by their names, anything else by its class. */
/* Numbers, symbols, booleans and nil are immutable even when a number is boxed in a word layout. Every other value
 * points to a collected object; use its header so aliasing and GC cannot lose frozen state. */
static int value_frozen(const MV *v) {
  switch (tag_of(v)) {
    case MRBBC_NIL: case MRBBC_TRUE: case MRBBC_FALSE: case MRBBC_INT: case MRBBC_FLT: case MRBBC_SYM: return 1;
    default: return HDR(ptr_of(v))->frozen;
  }
}

RT_SHARED void check_mutable(const MV *v) {
  if (value_frozen(v)) {
    char msg[256];
    const char *name = tag_of(v) == MRBBC_CLS && cls_of(v)->is_module ? "Module" : class_name(v);
    snprintf(msg, sizeof msg, "can't modify frozen %s", name);
    mrbbc_raise("FrozenError", msg);
  }
}

RT_SHARED const char *type_text(const MV *v) {
  switch (tag_of(v)) {
    case MRBBC_NIL: return "nil";
    case MRBBC_TRUE: return "true";
    case MRBBC_FALSE: return "false";
    default: return class_name(v);
  }
}

RT_SHARED const char *op_method(int op) {
  switch (op) {
    case MRBBC_OP_ADD: return "+";
    case MRBBC_OP_SUB: return "-";
    case MRBBC_OP_MUL: return "*";
    case MRBBC_OP_DIV: return "/";
    case MRBBC_OP_LT: return "<";
    case MRBBC_OP_LE: return "<=";
    case MRBBC_OP_GT: return ">";
    case MRBBC_OP_GE: return ">=";
    case MRBBC_OP_NEQ: return "!=";
    case MRBBC_OP_POW: return "**";
    case MRBBC_OP_MOD: return "%";
    case MRBBC_OP_AND: return "&";
    case MRBBC_OP_OR: return "|";
    case MRBBC_OP_XOR: return "^";
    case MRBBC_OP_CMP: return "<=>";
    case MRBBC_OP_SHR: return ">>";
    default: return "==";
  }
}

RT_SHARED void no_method(const char *name, const MV *recv) __attribute__((noreturn));

RT_SHARED void no_method(const char *name, const MV *recv) {
  char msg[160];
  snprintf(msg, sizeof msg, "undefined method '%s' for %s", name, class_name(recv));
  mrbbc_raise("NoMethodError", msg);
}

/* The Module visibility declarations (private/public/protected) are private methods; lowering calls this for a self call.
 * Named inherited methods are copied locally, preserving the body and its lookup context. */
void mrbbc_visibility(MV *dst, const MV *self, MV *mode, MV *argv, long argc, int visibility) {
  MClass *c;
  MV owner;
  long i;
  if (tag_of(self) == MRBBC_CLS) c = cls_of(self);
  else if (is_main_object(self)) c = object_cls();
  else {
    no_method(visibility == 1 ? "private" : visibility == 2 ? "protected" : "public", self);
  }
  owner = ptr_value(MRBBC_CLS, c);
  if (argc == 0) {
    if (mode == NULL) mrbbc_raise("NotImplementedError", "default visibility outside a class body is not lowered yet");
    *mode = int_value(visibility);
  } else {
    for (i = 1; i <= argc; i++) {
      const char *name;
      MClass *where = NULL;
      MDef *d;
      MDef saved;
      if (tag_of(&argv[i]) != MRBBC_SYM) {
        char msg[256];
        const char *type = tag_of(&argv[i]) == MRBBC_CLS && cls_of(&argv[i])->is_module ? "Module" : type_text(&argv[i]);
        snprintf(msg, sizeof msg, "wrong argument type %s (expected Symbol)", type);
        mrbbc_raise("TypeError", msg);
      }
      name = sym_of(&argv[i]);
      d = find_chain(c, name, &where);
      if (d == NULL) {
        char msg[512];
        if (builtin_name(name)) mrbbc_raise("NotImplementedError", "visibility of a builtin method is not lowered yet");
        snprintf(msg, sizeof msg, "undefined method '%s' for class %s", name, c->name);
        mrbbc_raise("NameError", msg);
      }
      saved = *d;
      add_def(&c->defs, name, saved.id, saved.min, saved.max, saved.kd | (saved.fast ? 2 : 0));
      d = find_def(c->defs, name);
      dm_copy(d, &saved);
      d->visibility = visibility;
      d->alias_owner = where == c ? saved.alias_owner : c;
    }
  }
  *dst = owner;
}

void mrbbc_no_method(const MV *recv, const char *name) { no_method(name, recv); }

/* $! (errinfo). errinfo_cur is the exception of the rescue clause that runs (nil outside one). A clause pushes the old value
 * when it starts (mrbbc_errinfo_push) and pops it when it leaves (mrbbc_errinfo_pop, emitted by the lowering on each exit
 * edge of the clause); a raise that leaves the clause is undone by mrbbc_protect, which restores the depth it recorded. The
 * stack and the current value are rooted by mark_roots. */
static MV errinfo_cur;
static int errinfo_ready;
/* catch and throw (mrbbc_catch, mrbbc_throw): the innermost catch of the running context (a CatchRec on its C stack; each
 * fiber has its own, saved in its ExecCtx), and a throw's target and value while the throw unwinds to it */
#define THROW_KIND "#<throw>"
static void *catch_top;
static void *throw_target;
static MV throw_value;
static int throw_ready;
static MV *errinfo_stack;
static long errinfo_n, errinfo_cap;
static void errinfo_setup(void) {
  if (!errinfo_ready) {
    errinfo_cur = nil_value();
    errinfo_ready = 1;
  }
}
void mrbbc_errinfo_get(MV *dst) {
  errinfo_setup();
  *dst = errinfo_cur;
}
void mrbbc_errinfo_push(const MV *exc) {
  errinfo_setup();
  if (errinfo_n == errinfo_cap) {
    long cap = errinfo_cap == 0 ? 16 : errinfo_cap * 2;
    MV *p = realloc(errinfo_stack, (size_t)cap * sizeof *p);
    if (p == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    errinfo_stack = p;
    errinfo_cap = cap;
  }
  errinfo_stack[errinfo_n++] = errinfo_cur;
  errinfo_cur = *exc;
}
void mrbbc_errinfo_pop(void) {
  errinfo_setup();
  if (errinfo_n > 0) errinfo_cur = errinfo_stack[--errinfo_n];
  else errinfo_cur = nil_value();
}

static int ivar_defined(const MV *self, const char *key);
static int stat_obj_p(const MV *v);
static int stat_read(MV *dst, const MV *recv, const char *name);
static MV explicit_cause;
static int explicit_cause_set, cause_busy;

static void raise_new(const char *cls, const char *message, const MV *exception) {
  MV cause;
  int given = explicit_cause_set;
  errinfo_setup();
  explicit_cause_set = 0;
  cause = given ? explicit_cause : errinfo_cur;
  explicit_cause = nil_value();
  if (runtime_guard != NULL && !cause_busy && tag_of(&cause) != MRBBC_NIL && strcmp(cls, THROW_KIND) != 0 &&
      strcmp(cls, "NoMemoryError") != 0) {
    MV exc = nil_value();
    int mark = gc_protect(&exc);
    gc_protect(&cause);
    cause_busy = 1;
    if (exception != NULL) {
      exc = *exception;
    } else {
      MrbbcCallError rec;
      snprintf(rec.kind, sizeof rec.kind, "%s", cls);
      snprintf(rec.message, sizeof rec.message, "%s", message);
      rec.exception = nil_value();
      mrbbc_rescue_class(&exc, &rec);
    }
    if (tag_of(&exc) == MRBBC_OBJ && !same_value(&exc, &cause) && (given || !ivar_defined(&exc, "cause")))
      mrbbc_setiv(&exc, "cause", &cause);
    cause_busy = 0;
    gc_unprotect(mark);
    if (tag_of(&exc) != MRBBC_NIL) raise_record(cls, message, &exc);
  }
  raise_record(cls, message, exception);
}

/* raise(..., cause: value) (k == 1, the pair key, value): the cause the raise records instead of $! (nil: none). Only the
 * cause keyword is lowered; a cause with no other argument is CRuby's ArgumentError, and a cause that is not an exception
 * object (nor nil) its TypeError. */
void mrbbc_raise_cause(const MV *first, long n, const MV *second, const MV *key, const MV *value) {
  if (tag_of(key) != MRBBC_SYM || strcmp(sym_of(key), "cause") != 0)
    mrbbc_raise("NotImplementedError", "raise with a keyword other than cause: is not lowered yet");
  if (n == 0) mrbbc_raise("ArgumentError", "only cause is given with no arguments");
  if (tag_of(value) != MRBBC_NIL && !(tag_of(value) == MRBBC_OBJ && exception_class(obj_of(value)->cls)))
    mrbbc_raise("TypeError", "exception object expected");
  explicit_cause = *value;
  explicit_cause_set = 1;
  mrbbc_raise_call(first, n, second);
  /* not reached: mrbbc_raise_call reads explicit_cause through raise_new */
}

/* Class raises use the default exception protocol; custom construction and formatting hooks must not be skipped. */
void mrbbc_raise_call(const MV *first, long n, const MV *second) {
  if (n == 0) {
    /* a bare raise re-raises $! (the exception of the rescue clause that is running), else it is RuntimeError */
    errinfo_setup();
    if (tag_of(&errinfo_cur) == MRBBC_OBJ && exception_class(obj_of(&errinfo_cur)->cls)) {
      MV message;
      mrbbc_getiv(&message, &errinfo_cur, "mesg");
      raise_record(obj_of(&errinfo_cur)->cls->name, tag_of(&message) == MRBBC_STR ? str_of(&message)->p : "", &errinfo_cur);
    }
    mrbbc_raise("RuntimeError", "");
  }
  if (tag_of(first) == MRBBC_STR) {
    if (n != 1) mrbbc_raise("TypeError", "exception class/object expected");
    mrbbc_raise("RuntimeError", str_of(first)->p);
  }
  /* raise of a rescued exception object (rescue => e; raise e): raised again with its class and its message */
  if (tag_of(first) == MRBBC_OBJ && n == 1 && exception_class(obj_of(first)->cls)) {
    MV message;
    mrbbc_getiv(&message, first, "mesg");
    raise_new(obj_of(first)->cls->name, tag_of(&message) == MRBBC_STR ? str_of(&message)->p : "", first);
  }
  if (tag_of(first) != MRBBC_CLS || cls_of(first)->is_module)
    mrbbc_raise("TypeError", "exception class/object expected");
  if (exception_class(cls_of(first))) {
    MClass *c = cls_of(first);
    if (find_sdef_chain(c, "exception") != NULL || find_sdef_chain(c, "new") != NULL ||
        find_chain(c, "initialize", NULL) != NULL || find_chain(c, "exception", NULL) != NULL ||
        find_chain(c, "to_s", NULL) != NULL || find_chain(c, "message", NULL) != NULL)
      mrbbc_raise("NotImplementedError", "custom exception construction/formatting is not lowered yet");
    if (n == 2 && tag_of(second) != MRBBC_STR && tag_of(second) != MRBBC_NIL)
      mrbbc_raise("NotImplementedError", "non-String exception messages are not lowered yet");
    /* without a message (raise Klass, raise Klass, nil) the message is the class's name, as Exception#to_s gives it */
    mrbbc_raise(c->name, n == 2 && tag_of(second) == MRBBC_STR ? str_of(second)->p : c->name);
  }
  MV tmp;
  mrbbc_alloc(&tmp, first);
  mrbbc_find_init(&tmp, n == 2 ? 1 : 0, 0);
  (void)second;
  mrbbc_raise("Exception", "exception object expected");
}

/* The program's method of the name for an instance, found on its class and the superclasses (-1 when there is none, and
 * for any other value: only an instance of a program class has methods of the program). A wrong count is an ArgumentError. */
static int user_method(const MV *recv, const char *name, long argc) {
  MDef *d;
  if (tag_of(recv) != MRBBC_OBJ) return -1;
  d = find_obj_sdef(recv, name);
  if (d == NULL) d = find_chain(obj_of(recv)->cls, name, NULL);
  return d == NULL ? -1 : check_arity(d, argc, 0);
}

/* Calls the program's method id on recv, with the argument arg (none when arg is NULL). The result goes to ret, which may
 * be recv's own slot: the arguments are copied first. */
static void call_user(MV *ret, int id, const MV *recv, const MV *arg) {
  MV argv[2], blk;
  argv[0] = *recv;
  argv[1] = arg != NULL ? *arg : *recv;
  blk = nil_value();
  mrbbc_user_call(id, ret, argv, &blk, arg != NULL ? 1 : 0);
}

RT_SHARED void buf_put(Buf *b, const char *s, size_t n) {
  if (!b->p && runtime_guard) {
    b->guard = runtime_guard;
    b->guard_next = runtime_guard->buffers;
    runtime_guard->buffers = b;
  }
  if (b->n + n + 1 > b->cap) {
    size_t cap = b->cap ? b->cap : 64;
    char *p;
    while (b->n + n + 1 > cap) cap *= 2;
    p = alloc(cap);
    if (b->n) memcpy(p, b->p, b->n);
    free(b->p);
    b->p = p;
    b->cap = cap;
  }
  if (n) memcpy(b->p + b->n, s, n);
  b->n += n;
  b->p[b->n] = '\0';
}

RT_SHARED void buf_str(Buf *b, const char *s) { buf_put(b, s, strlen(s)); }

RT_SHARED void buf_char(Buf *b, char c) { buf_put(b, &c, 1); }

/* String#inspect of this build (byte strings): the named escapes, \# before #{ #$ #@, \xHH for other bytes that are
 * not printable ASCII. */
/* mruby's symname_p (src/symbol.c): whether a symbol's name prints with no quotes, as :NAME. Its identifier characters are
 * the ASCII letters, digits and _, and any byte from 0x80 up (MRB_UTF8 is not on). */
static int sym_identchar(unsigned char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
}
static int sym_special_global(const char *m) {
  switch (*m) {
    case '~': case '*': case '$': case '?': case '!': case '@':
    case '/': case '\\': case ';': case ',': case '.': case '=':
    case ':': case '<': case '>': case '"':
    case '&': case '`': case '\'': case '+':
    case '0':
      ++m;
      break;
    case '-':
      ++m;
      if (sym_identchar((unsigned char)*m)) m += 1;
      break;
    default:
      if (!(*m >= '0' && *m <= '9')) return 0;
      do ++m; while (*m >= '0' && *m <= '9');
      break;
  }
  return *m == '\0';
}
static int symname_plain(const char *name) {
  /* This runtime follows the reference's byte-string build: non-ASCII names inspect as escaped, quoted strings. */
  const unsigned char *byte;
  for (byte = (const unsigned char *)name; *byte != '\0'; byte++) if (*byte >= 0x80) return 0;
  const char *m = name;
  int localid = 0;
  if (*m == '\0') return 0;
  switch (*m) {
    case '$':
      if (sym_special_global(++m)) return 1;
      goto id;
    case '@':
      if (*++m == '@') ++m;
      goto id;
    case '<':
      switch (*++m) {
        case '<': ++m; break;
        case '=': if (*++m == '>') ++m; break;
        default: break;
      }
      break;
    case '>':
      switch (*++m) {
        case '>': case '=': ++m; break;
        default: break;
      }
      break;
    case '=':
      switch (*++m) {
        case '~': ++m; break;
        case '=': if (*++m == '=') ++m; break;
        default: return 0;
      }
      break;
    case '*':
      if (*++m == '*') ++m;
      break;
    case '!':
      switch (*++m) {
        case '=': case '~': ++m;
      }
      break;
    case '+': case '-':
      if (*++m == '@') ++m;
      break;
    case '|':
      if (*++m == '|') ++m;
      break;
    case '&':
      if (*++m == '&') ++m;
      break;
    case '^': case '/': case '%': case '~': case '`':
      ++m;
      break;
    case '[':
      if (*++m != ']') return 0;
      if (*++m == '=') ++m;
      break;
    default:
      localid = !(*m >= 'A' && *m <= 'Z');
id:
      if (*m != '_' && !((*m >= 'a' && *m <= 'z') || (*m >= 'A' && *m <= 'Z') || (unsigned char)*m >= 0x80)) return 0;
      while (sym_identchar((unsigned char)*m)) m += 1;
      if (localid) {
        switch (*m) {
          case '!': case '?': case '=': ++m;
          default: break;
        }
      }
      break;
  }
  return *m == '\0';
}

/* hex: the case of a \xNN escape: CRuby's upper case for a String, mruby's lower case for a Symbol's name (sym_inspect) */
static void inspect_bytes_hex(Buf *b, const char *s, long n, int upper);
static void inspect_bytes(Buf *b, const char *s, long n) { inspect_bytes_hex(b, s, n, 1); }

static void inspect_bytes_hex(Buf *b, const char *s, long n, int upper) {
  long k;
  buf_char(b, '"');
  for (k = 0; k < n; k++) {
    unsigned char c = (unsigned char)s[k];
    switch (c) {
      case '"': buf_str(b, "\\\""); break;
      case '\\': buf_str(b, "\\\\"); break;
      case '\n': buf_str(b, "\\n"); break;
      case '\r': buf_str(b, "\\r"); break;
      case '\t': buf_str(b, "\\t"); break;
      case '\f': buf_str(b, "\\f"); break;
      case '\v': buf_str(b, "\\v"); break;
      case '\b': buf_str(b, "\\b"); break;
      case '\a': buf_str(b, "\\a"); break;
      case 0x1b: buf_str(b, "\\e"); break;
      case '#':
        if (k + 1 < n && (s[k + 1] == '{' || s[k + 1] == '$' || s[k + 1] == '@')) buf_str(b, "\\#");
        else buf_char(b, '#');
        break;
      default:
        if (c >= 0x20 && c < 0x7f) {
          buf_char(b, (char)c);
        } else {
          char h[8];
          snprintf(h, sizeof h, upper ? "\\x%02X" : "\\x%02x", (unsigned)c);
          buf_str(b, h);
        }
    }
  }
  buf_char(b, '"');
}

/* The arrays being inspected, so that an array that contains itself prints as mruby prints it ("[...]"). */
#define INSPECT_DEPTH 64
static const MAry *inspecting[INSPECT_DEPTH];
static int inspect_depth;

/* The text of a Float as CRuby's flo_to_s gives it: the shortest digits that read back as the same double (up to 17, where
 * the pinned mruby's printf stops at 15), laid out by the place of the decimal point (decpt): fixed when -4 < decpt <= 15,
 * else d.ddde+XX. out has room for 96 bytes. */
RT_SHARED void flo_format(char *out, double f) {
  char buf[64], digits[32], fmt[16];
  int p, neg, nd = 0, exp10, decpt, i, o = 0;
  const char *c;
  if (isinf(f)) {
    strcpy(out, f < 0 ? "-Infinity" : "Infinity");
    return;
  }
  if (isnan(f)) {
    strcpy(out, "NaN");
    return;
  }
  for (p = 1; p <= 17; p++) {
    snprintf(fmt, sizeof fmt, "%%.%de", p - 1);
    snprintf(buf, sizeof buf, fmt, f);
    if (strtod(buf, NULL) == f) break;
  }
  /* buf: [-]d[.ddd]e[+-]XX */
  c = buf;
  neg = (*c == '-');
  if (neg) c++;
  for (; *c && *c != 'e'; c++) {
    if (*c >= '0' && *c <= '9' && nd < (int)sizeof digits - 1) digits[nd++] = *c;
  }
  exp10 = (*c == 'e') ? atoi(c + 1) : 0;
  while (nd > 1 && digits[nd - 1] == '0') nd--; /* trailing zeros are not significant */
  digits[nd] = '\0';
  decpt = exp10 + 1;
  if (neg) out[o++] = '-';
  if (decpt > 0 && decpt <= 15) { /* DBL_DIG: 1e15 is 1.0e+15, 123456789012345.0 is fixed */
    if (nd <= decpt) {
      for (i = 0; i < nd; i++) out[o++] = digits[i];
      for (i = nd; i < decpt; i++) out[o++] = '0';
      out[o++] = '.';
      out[o++] = '0';
    } else {
      for (i = 0; i < decpt; i++) out[o++] = digits[i];
      out[o++] = '.';
      for (i = decpt; i < nd; i++) out[o++] = digits[i];
    }
  } else if (decpt <= 0 && decpt > -4) {
    out[o++] = '0';
    out[o++] = '.';
    for (i = 0; i < -decpt; i++) out[o++] = '0';
    for (i = 0; i < nd; i++) out[o++] = digits[i];
  } else {
    out[o++] = digits[0];
    out[o++] = '.';
    if (nd > 1) {
      for (i = 1; i < nd; i++) out[o++] = digits[i];
    } else {
      out[o++] = '0';
    }
    o += snprintf(out + o, 96 - (size_t)o, "e%+03d", decpt - 1);
  }
  out[o] = '\0';
}

/* Struct#inspect (and to_s): #<struct Name a=1, b="x"> (no name for a class no constant names yet) */
static void struct_inspect(Buf *b, const MV *v) {
  const MClass *c = obj_of(v)->cls;
  long i;
  buf_str(b, "#<struct ");
  if (!c->anon) {
    buf_str(b, c->name);
    buf_char(b, ' ');
  }
  for (i = 0; i < c->nsmembers; i++) {
    MV item = nil_value();
    const char *key = c->smembers[i];
    if (i > 0) buf_str(b, ", ");
    buf_str(b, key[0] == '@' ? key + 1 : key);
    buf_char(b, '=');
    mrbbc_getiv(&item, v, key);
    inspect_value(b, &item);
  }
  buf_char(b, '>');
}

/* Data#inspect (and to_s): #<data Name a=1, b="x"> (no name for a class no constant names yet) */
static void data_inspect(Buf *b, const MV *v) {
  const MClass *c = obj_of(v)->cls;
  long i;
  buf_str(b, "#<data ");
  if (!c->anon) buf_str(b, c->name);
  for (i = 0; i < c->nsmembers; i++) {
    MV item = nil_value();
    if (i > 0) buf_str(b, ", ");
    else if (!c->anon) buf_char(b, ' ');
    buf_str(b, c->smembers[i]);
    buf_char(b, '=');
    mrbbc_getiv(&item, v, c->smembers[i]);
    inspect_value(b, &item);
  }
  buf_char(b, '>');
}

RT_SHARED void inspect_value(Buf *b, const MV *v) {
  switch (tag_of(v)) {
    case MRBBC_NIL: buf_str(b, "nil"); break;
    case MRBBC_TRUE: buf_str(b, "true"); break;
    case MRBBC_FALSE: buf_str(b, "false"); break;
    case MRBBC_INT: {
      char h[32];
      snprintf(h, sizeof h, "%lld", (long long)int_of(v));
      buf_str(b, h);
      break;
    }
    case MRBBC_BIG: {
      char *t = big_text_of(v);
      buf_str(b, t);
      free(t);
      break;
    }
    case MRBBC_FLT: {
      char h[96];
      flo_format(h, flt_of(v));
      buf_str(b, h);
      break;
    }
    case MRBBC_STR: inspect_bytes(b, str_of(v)->p, str_of(v)->len); break;
    case MRBBC_SYM:
      /* mruby's sym_inspect: the name with no quotes when it is a plain one, else the String#inspect of the name */
      buf_char(b, ':');
      if (symname_plain(sym_of(v))) buf_str(b, sym_of(v));
      else inspect_bytes_hex(b, sym_of(v), (long)strlen(sym_of(v)), 0);
      break;
    case MRBBC_CLS: buf_str(b, cls_of(v)->name); break;
    case MRBBC_FOREIGN: buf_str(b, "#<ForeignObject>"); break;
    case MRBBC_REGEXP: regex_inspect(b, v); break;
    case MRBBC_MATCH: match_inspect(b, v); break;
    case MRBBC_CPX:
      buf_char(b, '(');
      cpx_format(b, v);
      buf_char(b, ')');
      break;
    case MRBBC_TIME: time_inspect_buf(b, ptr_of(v)); break;
    case MRBBC_OBJ: {
      /* the main object prints as "main"; else the program's inspect, as the p of an instance calls it (the default one
       * prints an address, which is not lowered) */
      MV r;
      if (is_main_object(v)) {
        buf_str(b, "main");
        break;
      }
      if (is_encoding_object(v)) {
        /* #<Encoding:NAME>, as Ruby 4.0 prints it: BINARY (named ASCII-8BIT) prints with its alias in front */
        MV n = nil_value();
        mrbbc_getiv(&n, v, "@name");
        buf_str(b, "#<Encoding:");
        if (strcmp(str_of(&n)->p, "ASCII-8BIT") == 0) buf_str(b, "BINARY (ASCII-8BIT)");
        else buf_str(b, str_of(&n)->p);
        buf_str(b, ">");
        break;
      }
      MV s;
      int pm;
      int id = user_method(v, "inspect", 0);
      if (id < 0 && is_set(v)) {
        set_inspect(b, v);
        break;
      }
      if (id < 0 && obj_of(v)->cls->is_struct) {
        struct_inspect(b, v);
        break;
      }
      if (id < 0 && is_uri_object(v)) {
        uri_inspect(b, v);
        break;
      }
      if (id < 0 && status_obj(v)) {
        status_text(b, v, 1);
        break;
      }
      if (id < 0 && obj_of(v)->cls->is_data) {
        data_inspect(b, v);
        break;
      }
      if (id < 0) mrbbc_raise("NotImplementedError", "inspect of an instance is not lowered yet");
      call_user(&r, id, v, NULL);
      pm = gc_protect(&r); /* to_s_string may allocate */
      s = to_s_string(&r);
      gc_unprotect(pm);
      buf_put(b, str_of(&s)->p, (size_t)str_of(&s)->len);
      break;
    }
    case MRBBC_ARY: {
      const MAry *a = ary_of(v);
      long k;
      int i, seen = 0, pushed;
      for (i = 0; i < inspect_depth; i++) {
        if (inspecting[i] == a) seen = 1;
      }
      if (seen) {
        buf_str(b, "[...]");
        break;
      }
      buf_char(b, '[');
      pushed = inspect_depth < INSPECT_DEPTH;
      if (pushed) inspecting[inspect_depth++] = a;
      for (k = 0; k < a->len; k++) {
        if (k) buf_str(b, ", ");
        inspect_value(b, &a->items[k]);
      }
      if (pushed) inspect_depth--;
      buf_char(b, ']');
      break;
    }
    case MRBBC_RANGE: {
      const MRange *range = (const MRange *)ptr_of(v);
      if (tag_of(&range->first) != MRBBC_NIL) inspect_value(b, &range->first);
      buf_str(b, range->exclude ? "..." : "..");
      if (tag_of(&range->last) != MRBBC_NIL) inspect_value(b, &range->last);
      break;
    }
    case MRBBC_HASH: {
      /* mruby 4's form: `{k: 1, "s" => 2}` (a symbol key is written as its name and a colon) */
      const MHash *h = hash_of(v);
      long k;
      if (h->len == 0) {
        buf_str(b, "{}");
        break;
      }
      buf_char(b, '{');
      for (k = 0; k < h->len; k++) {
        if (k) buf_str(b, ", ");
        if (tag_of(&h->keys[k]) == MRBBC_SYM) {
          buf_str(b, sym_of(&h->keys[k]));
          buf_str(b, ": ");
        } else {
          inspect_value(b, &h->keys[k]);
          buf_str(b, " => ");
        }
        inspect_value(b, &h->vals[k]);
      }
      buf_char(b, '}');
      break;
    }
    default: mrbbc_raise("RuntimeError", "unknown value tag");
  }
}

void mrbbc_print(const MV *v) {
  Buf b = BUF_INIT;
  inspect_value(&b, v);
  buf_char(&b, '\n');
  fwrite(b.p, 1, b.n, stdout);
  buf_release(&b);
}

/* One value of Kernel#puts into b: a String as it is (with no newline added when it has one at its end), nil as an empty
 * line, a number, a symbol or a boolean as its text, and an Array as its elements, each on its own line (an empty Array
 * writes nothing, as CRuby 4.0's puts does). Returns 0 for a value that is not lowered (an object, whose to_s may be the
 * program's), so the caller writes nothing and raises. */
static int puts_value(Buf *b, const MV *v) {
  const char *data = NULL;
  long size = 0;
  char h[96];
  if (mrbbc_str_view(v, &data, &size)) {
    buf_put(b, data, (size_t)size);
    if (size == 0 || data[size - 1] != '\n') buf_char(b, '\n');
    return 1;
  }
  switch (tag_of(v)) {
    case MRBBC_NIL: buf_char(b, '\n'); return 1;
    case MRBBC_TRUE: buf_str(b, "true\n"); return 1;
    case MRBBC_FALSE: buf_str(b, "false\n"); return 1;
    case MRBBC_INT: snprintf(h, sizeof h, "%lld\n", (long long)int_of(v)); buf_str(b, h); return 1;
    case MRBBC_BIG: {
      char *t = big_text_of(v);
      buf_str(b, t);
      buf_char(b, '\n');
      free(t);
      return 1;
    }
    case MRBBC_FLT: flo_format(h, flt_of(v)); buf_str(b, h); buf_char(b, '\n'); return 1;
    case MRBBC_CPX: cpx_format(b, v); buf_char(b, '\n'); return 1;
    case MRBBC_TIME: {
      MV r;
      time_send0(&r, v, MRBBC_M_TO_S);
      buf_put(b, str_of(&r)->p, (size_t)str_of(&r)->len);
      buf_char(b, '\n');
      return 1;
    }
    case MRBBC_SYM: buf_str(b, sym_of(v)); buf_char(b, '\n'); return 1;
    case MRBBC_OBJ:
      /* a Set's to_s (its inspect), when the program gives it no to_s */
      if (!is_set(v) || user_method(v, "to_s", 0) >= 0) return 0;
      set_inspect(b, v);
      buf_char(b, '\n');
      return 1;
    case MRBBC_ARY: {
      long k;
      for (k = 0; k < ary_of(v)->len; k++)
        if (!puts_value(b, &ary_of(v)->items[k])) return 0;
      return 1;
    }
    default: return 0;
  }
}

/* Kernel#puts and print write to $stdout, as mruby's do ($stdout.puts(*args)): while $stdout is the standard output they
 * write it here; once the program has set $stdout to another value (mrbbc_setglobal), the call is that value's method of
 * the name: a program method (`$stdout = Tee.new($stdout)`), or another standard stream's. argv[0] (self) is replaced by
 * the receiver. Returns 0 when $stdout is the standard output. */
static int host_stream_fd(const MV *v);
static void stream_send(MV *dst, int fd, MV *argv, long argc, const char *name);
static int stream_redirect(const char *gname, int default_fd, MV *argv, long argc, const char *name) {
  MIvar *g = gvar_find(gname);
  MV ret, nil = nil_value();
  int fd, id;
  if (g == NULL || host_stream_fd(&g->val) == default_fd) return 0;
  argv[0] = g->val;
  fd = host_stream_fd(&argv[0]);
  if (fd >= 0) {
    stream_send(&ret, fd, argv, argc, name);
    return 1;
  }
  id = user_method(&argv[0], name, argc);
  if (id < 0) no_method(name, &argv[0]);
  mrbbc_user_call(id, &ret, argv, &nil, argc);
  return 1;
}

static int stdout_redirect(MV *argv, long argc, const char *name) {
  return stream_redirect("$stdout", 1, argv, argc, name);
}
/* Kernel#puts of the arguments argv[1..n] (argv[0] is self, not printed). Each argument is written by puts_value; an object
 * is not lowered, so puts raises for it before anything is written. */
void mrbbc_puts(MV *argv, long n) {
  Buf b = BUF_INIT;
  long i;
  if (stdout_redirect(argv, n, "puts")) return;
  for (i = 1; i <= n; i++) {
    if (!puts_value(&b, &argv[i])) {
      buf_release(&b);
      mrbbc_raise("NotImplementedError", "puts of this value is not lowered yet");
    }
  }
  if (n == 0) buf_char(&b, '\n');
  fwrite(b.p, 1, b.n, stdout);
  buf_release(&b);
}

/* Kernel#warn of argv[1..n] to $stderr (0 args writes nothing, unlike puts). */
void mrbbc_warn(MV *argv, long n) {
  Buf b = BUF_INIT;
  long i;
  if (n == 0) return;
  if (stream_redirect("$stderr", 2, argv, n, "puts")) return;
  for (i = 1; i <= n; i++) {
    if (!puts_value(&b, &argv[i])) {
      buf_release(&b);
      mrbbc_raise("NotImplementedError", "warn of this value is not lowered yet");
    }
  }
  fwrite(b.p, 1, b.n, stderr);
  buf_release(&b);
}

/* Kernel#putc(c) to the standard output: a String's first character (nothing for an empty one), an Integer's or a Float's
 * low byte (CRuby's TypeError for any other kind); the value is the argument. With $stdout set to another stream or a
 * program object it raises NotImplementedError. */
void mrbbc_kernel_putc(MV *dst, const MV *arg) {
  MIvar *g = gvar_find("$stdout");
  char msg[160];
  if (g != NULL && host_stream_fd(&g->val) != 1)
    mrbbc_raise("NotImplementedError", "putc with $stdout set to another stream is not lowered yet");
  if (tag_of(arg) == MRBBC_STR) {
    const MStr *s = str_of(arg);
    if (s->len > 0) fwrite(s->p, 1, (size_t)str_char_span(s, 0), stdout);
  } else if (tag_of(arg) == MRBBC_INT || (tag_of(arg) == MRBBC_FLT && isfinite(flt_of(arg)) && fabs(flt_of(arg)) < 9e18)) {
    int64_t v = tag_of(arg) == MRBBC_INT ? int_of(arg) : (int64_t)flt_of(arg);
    fputc((int)(unsigned char)(v & 0xff), stdout);
  } else if (tag_of(arg) == MRBBC_NIL) {
    mrbbc_raise("TypeError", "no implicit conversion from nil to integer");
  } else if (tag_of(arg) == MRBBC_FLT || tag_of(arg) == MRBBC_BIG || tag_of(arg) == MRBBC_OBJ) {
    mrbbc_raise("NotImplementedError", "putc of this value is not lowered yet");
  } else {
    snprintf(msg, sizeof msg, "no implicit conversion of %s into Integer", type_text(arg));
    mrbbc_raise("TypeError", msg);
  }
  *dst = *arg;
}

/* Kernel#print of the arguments argv[1..argc] (argv[0] is self): each one's to_s, with no separator and no newline. Each is
 * written as it is made, so an error in a later one leaves the earlier ones written, as CRuby's does. */
void mrbbc_kernel_print(MV *argv, long argc) {
  long i;
  if (stdout_redirect(argv, argc, "print")) return;
  for (i = 1; i <= argc; i++) {
    MV s = to_s_string(&argv[i]);
    if (mrbbc_unwinding()) return;
    fwrite(str_of(&s)->p, 1, (size_t)str_of(&s)->len, stdout);
  }
}

static MRegex *rx_of(const MV *v) { return (MRegex *)ptr_of(v); }
static MMatch *match_of(const MV *v) { return (MMatch *)ptr_of(v); }

/* a == b (mruby's ==, for these values). Arrays compare element by element. An instance is equal to itself (rb_equal checks
 * identity first), and otherwise its class's == decides when the program defines one (a truthy result is equal). */
static long hash_index(const MHash *h, const MV *key);
/* Method#== and eql? (two block values): Methods of the same receiver (identity) and the same body, as Ruby's are; a Hash
 * key Method finds the one made by another method(name) call of the same receiver and name. */
static int method_eq(const MV *a, const MV *b) {
  const Clo *x = clo_of(a), *y = clo_of(b);
  if (!x->meth || !y->meth || !same_value(&x->self, &y->self)) return 0;
  return x->mid >= 0 ? x->mid == y->mid : y->mid < 0 && x->mbuiltin == y->mbuiltin;
}
/* The pairs of containers (Arrays, Hashes, Struct and Data instances) whose == (kind 0) or eql? (kind 1) is being
 * worked out further out, so that a recursive structure compares: a pair met again is taken as equal, as mruby 4.1 and
 * CRuby do (`a = [1]; a << a; a == a.dup` is true). Past EQ_DEPTH nested containers no pair is recorded. A rescue
 * restores the depth (mrbbc_protect), as it does inspect_depth. */
#define EQ_DEPTH 256
static struct { const void *x, *y; int kind; } eq_pairs[EQ_DEPTH];
static int eq_depth;
static int eq_seen(const void *x, const void *y, int kind) {
  int i;
  for (i = 0; i < eq_depth; i++)
    if (eq_pairs[i].x == x && eq_pairs[i].y == y && eq_pairs[i].kind == kind) return 1;
  return 0;
}
static int eq_push(const void *x, const void *y, int kind) {
  if (eq_depth >= EQ_DEPTH) return 0;
  eq_pairs[eq_depth].x = x;
  eq_pairs[eq_depth].y = y;
  eq_pairs[eq_depth].kind = kind;
  eq_depth++;
  return 1;
}
RT_SHARED int value_eq(const MV *a, const MV *b) {
  if ((tag_of(a) == MRBBC_CPX || tag_of(b) == MRBBC_CPX) && tag_of(a) != MRBBC_OBJ) return cpx_eq(a, b);
  if (tag_of(a) == MRBBC_TIME) return time_eq_values(a, b);
  if (tag_of(a) == MRBBC_OBJ) {
    MV r = nil_value();
    int id;
    if (same_value(a, b)) return 1;
    id = user_method(a, "==", 1);
    if (id < 0 && is_uri_object(a)) return uri_eq(a, b);
    if (id < 0 && status_obj(a)) {
      /* Process::Status#==: other == to_i */
      MV raw = int_value(status_raw(a));
      return value_eq(b, &raw);
    }
    if (id < 0 && is_set(a)) return set_eq(a, b);
    /* a Struct instance without a program == (Struct#==): the same class, and every member equal */
    if (id < 0) {
      long i;
      int pushed, eq = 1;
      if (!(obj_of(a)->cls->is_struct || obj_of(a)->cls->is_data) || tag_of(b) != MRBBC_OBJ || obj_of(b)->cls != obj_of(a)->cls)
        return 0;
      if (eq_seen(obj_of(a), obj_of(b), 0)) return 1;
      pushed = eq_push(obj_of(a), obj_of(b), 0);
      for (i = 0; eq && i < obj_of(a)->cls->nsmembers; i++) {
        MV x = nil_value(), y = nil_value();
        mrbbc_getiv(&x, a, obj_of(a)->cls->smembers[i]);
        mrbbc_getiv(&y, b, obj_of(a)->cls->smembers[i]);
        eq = value_eq(&x, &y);
      }
      if (pushed) eq_depth--;
      return eq;
    }
    call_user(&r, id, a, b);
    return tag_of(&r) != MRBBC_NIL && tag_of(&r) != MRBBC_FALSE;
  }
  if ((tag_of(a) == MRBBC_BIG || tag_of(b) == MRBBC_BIG) && (tag_of(a) == MRBBC_BIG || tag_of(a) == MRBBC_INT) &&
      (tag_of(b) == MRBBC_BIG || tag_of(b) == MRBBC_INT))
    return big_cmp_mv(a, b) == 0;
  if (is_num(a) && is_num(b)) {
    if (tag_of(a) == MRBBC_INT && tag_of(b) == MRBBC_INT) return int_of(a) == int_of(b);
    /* as mruby, a Float whose bits are those of another is equal to it (a NaN too: mruby's Floats are words of their bits) */
    if (tag_of(a) == MRBBC_FLT && tag_of(b) == MRBBC_FLT) {
      double x = flt_of(a), y = flt_of(b);
      if (memcmp(&x, &y, sizeof x) == 0) return 1;
    }
    return num_double(a) == num_double(b);
  }
  if (tag_of(a) != tag_of(b)) return 0;
  switch (tag_of(a)) {
    case MRBBC_HASH: {
      const MHash *x = hash_of(a), *y = hash_of(b);
      long k;
      int pushed, eq = 1;
      if (x == y) return 1;
      if (x->len != y->len) return 0;
      if (eq_seen(x, y, 0)) return 1;
      pushed = eq_push(x, y, 0);
      for (k = 0; eq && k < x->len; k++) {
        long j = hash_index(y, &x->keys[k]);
        eq = j >= 0 && value_eq(&x->vals[k], &y->vals[j]);
      }
      if (pushed) eq_depth--;
      return eq;
    }
    case MRBBC_INT: return int_of(a) == int_of(b);
    case MRBBC_STR: return str_of(a)->len == str_of(b)->len && memcmp(str_of(a)->p, str_of(b)->p, (size_t)str_of(a)->len) == 0;
    case MRBBC_SYM: return strcmp(sym_of(a), sym_of(b)) == 0;
    case MRBBC_CLS:
    case MRBBC_MATCH:
    case MRBBC_FOREIGN: return same_value(a, b);  /* identity */
    case MRBBC_REGEXP: {
      const MRegex *x = rx_of(a), *y = rx_of(b);
      return x->flags == y->flags && x->srclen == y->srclen && memcmp(x->src, y->src, (size_t)x->srclen) == 0;
    }
    case MRBBC_RANGE: {
      const MRange *x = (const MRange *)ptr_of(a), *y = (const MRange *)ptr_of(b);
      return x->exclude == y->exclude && value_eq(&x->first, &y->first) && value_eq(&x->last, &y->last);
    }
    case MRBBC_ARY: {
      const MAry *x = ary_of(a), *y = ary_of(b);
      long k;
      int pushed, eq = 1;
      if (x == y) return 1;
      if (x->len != y->len) return 0;
      if (eq_seen(x, y, 0)) return 1;
      pushed = eq_push(x, y, 0);
      for (k = 0; eq && k < x->len && k < y->len; k++) eq = value_eq(&x->items[k], &y->items[k]);
      if (pushed) eq_depth--;
      return eq;
    }
    case MRBBC_BLK: return same_value(a, b) || method_eq(a, b);  /* a Proc is equal to itself only */
    default: return 1;  /* nil, true, false */
  }
}

/* The order of two strings (memcmp, then the lengths), as String#<=> gives its sign. */
static int str_order(const MV *a, const MV *b) {
  long n = str_of(a)->len < str_of(b)->len ? str_of(a)->len : str_of(b)->len;
  int c = n ? memcmp(str_of(a)->p, str_of(b)->p, (size_t)n) : 0;
  if (c) return c;
  return str_of(a)->len < str_of(b)->len ? -1 : str_of(a)->len > str_of(b)->len;
}

RT_SHARED int compare_result(int op, int c) {
  switch (op) {
    case MRBBC_OP_LT: return c < 0;
    case MRBBC_OP_LE: return c <= 0;
    case MRBBC_OP_GT: return c > 0;
    default: return c >= 0;  /* GE */
  }
}

/* Array storage: room for at least need items. */
static void ary_reserve(MAry *a, long need) {
  if (need <= a->cap) return;
  long cap = a->cap ? a->cap : 4;
  MV *items;
  while (cap < need) cap *= 2;
  items = realloc(a->items, (size_t)cap * sizeof(MV));
  if (items == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  gc_grow(a, (size_t)(cap - a->cap) * sizeof(MV));
  a->items = items;
  a->cap = cap;
}

RT_SHARED MV new_ary_value(long cap) {
  MAry *a = gc_alloc(GC_ARY, sizeof(MAry));
  MV v;
  a->len = 0;
  a->cap = 0;
  a->items = NULL;
  ary_reserve(a, cap > 0 ? cap : 0);
  set_obj(&v, MRBBC_ARY, a);
  return v;
}

void mrbbc_ary_new(MV *dst, long cap) {
  MV v = new_ary_value(cap);
  *dst = v;
}

/* The post-splat of `a, *b, c = x` (vm.c's OP_APOST): the source is an array, or the one value itself (nil is [nil]). With
 * len items and pre leading and post trailing ones: when len > pre + post the rest is the middle slice and the trailing
 * elements are the last post items; otherwise the rest is empty and the trailing ones are the items from pre on, nil past
 * the end. mrbbc_apost_elt reads the source, and mrbbc_apost_rest replaces it, so the elements are taken first. */
static long apost_len(const MV *src) { return tag_of(src) == MRBBC_ARY ? (long)ary_of(src)->len : 1; }
static MV apost_item(const MV *src, long i) { return tag_of(src) == MRBBC_ARY ? ary_of(src)->items[i] : *src; }

void mrbbc_apost_elt(MV *dst, const MV *src, long pre, long post, long k) {
  long len = apost_len(src);
  MV v;
  if (len > pre + post) v = apost_item(src, len - post + k);
  else v = pre + k < len ? apost_item(src, pre + k) : nil_value();
  *dst = v;
}

void mrbbc_apost_rest(MV *dst, const MV *src, long pre, long post) {
  long len = apost_len(src), i;
  MV out;
  out = new_ary_value(len > pre + post ? len - pre - post : 0);
  for (i = pre; len > pre + post && i < len - post; i++) {
    MAry *a = ary_of(&out);
    ary_reserve(a, a->len + 1);
    a->items[a->len++] = apost_item(src, i);
  }
  *dst = out;
}

void mrbbc_ary_lit(MV *dst, MV *tmp, const MV *src, long n) {
  long i;
  mrbbc_ary_new(tmp, n);
  for (i = 0; i < n; i++) mrbbc_ary_push(tmp, &src[i]);
  *dst = *tmp;
}

void mrbbc_ary_push(MV *ary, const MV *v) {
  MAry *a;
  MV item = *v;
  if (tag_of(ary) != MRBBC_ARY) mrbbc_raise("TypeError", "expected Array");
  check_mutable(ary);
  a = ary_of(ary);
  ary_reserve(a, a->len + 1);
  a->items[a->len++] = item;
}


/* A splat (vm.c's mrb_ary_splat): an array is copied, nil is the empty array, and any other value is the array of itself,
 * except that an instance of a program class with a to_a of its own gives that. dst may be v. */
void mrbbc_splat(MV *dst, const MV *v) {
  MV src = *v, out;
  int id = tag_of(&src) == MRBBC_OBJ ? user_method(&src, "to_a", 0) : -1;
  long k;
  if (tag_of(&src) == MRBBC_ARY) {
    const MAry *a = ary_of(&src);
    out = new_ary_value(a->len);  /* reserves a->len items (the collector does not move a) */
    if (a->len > 0) memcpy(ary_of(&out)->items, a->items, (size_t)a->len * sizeof(MV));
    ary_of(&out)->len = a->len;
  } else if (tag_of(&src) == MRBBC_NIL) {
    out = new_ary_value(0);
  } else if (tag_of(&src) == MRBBC_RANGE || tag_of(&src) == MRBBC_HASH) {
    /* a Range's or a Hash's to_a (a new Array): `[*0..4096]`, as vm.c's splat calls to_a */
    mrbbc_send0(&out, &src, MRBBC_M_TO_A);
  } else if (id >= 0) {
    MV r;
    int pm;
    call_user(&r, id, &src, NULL);
    if (tag_of(&r) != MRBBC_ARY) mrbbc_raise("TypeError", "can't convert to Array");
    pm = gc_protect(&r); /* the array the new one copies */
    out = new_ary_value(ary_of(&r)->len);
    gc_unprotect(pm);
    for (k = 0; k < ary_of(&r)->len; k++) mrbbc_ary_push(&out, &ary_of(&r)->items[k]);
  } else {
    out = new_ary_value(1);
    mrbbc_ary_push(&out, &src);
  }
  *dst = out;
}

/* ARYCAT: dst is an array to which the splat of src is appended, or the splat itself when dst is nil. An Array src is
 * appended from its own items (its length taken first, so `a` appended to itself doubles it), not from a copy. */
void mrbbc_ary_cat(MV *dst, const MV *src) {
  MV s;
  long k, n;
  if (tag_of(dst) != MRBBC_NIL && tag_of(src) == MRBBC_ARY) {
    if (tag_of(dst) != MRBBC_ARY) mrbbc_raise("TypeError", "expected Array");
    check_mutable(dst);
    n = ary_of(src)->len;
    ary_reserve(ary_of(dst), ary_of(dst)->len + n);
    for (k = 0; k < n && k < ary_of(src)->len; k++) mrbbc_ary_push(dst, &ary_of(src)->items[k]);
    return;
  }
  mrbbc_splat(&s, src);
  if (tag_of(dst) == MRBBC_NIL) {
    *dst = s;
    return;
  }
  if (tag_of(dst) != MRBBC_ARY) mrbbc_raise("TypeError", "expected Array");
  check_mutable(dst);
  for (k = 0; k < ary_of(&s)->len; k++) mrbbc_ary_push(dst, &ary_of(&s)->items[k]);
}

/* ARYCAT whose result only a send of the send family reads (mrbbc_send_splat copies the elements out before the method
 * runs, and mrbbc_splat_shift only reads them): an Array splatted alone is the array itself, not a copy. */
void mrbbc_ary_cat_arg(MV *dst, const MV *src) {
  if (tag_of(dst) == MRBBC_NIL && tag_of(src) == MRBBC_ARY) {
    *dst = *src;
    return;
  }
  mrbbc_ary_cat(dst, src);
}

void mrbbc_ary_cat_array(MV *dst, const MV *src) {
  long k;
  if (tag_of(src) != MRBBC_ARY) return;
  for (k = 0; k < ary_of(src)->len; k++) mrbbc_ary_push(dst, &ary_of(src)->items[k]);
}

/* The argument vector of a splat call: self, then the elements of the array (its length is the count). A collected object of
 * its own (GC_VEC, traced as its elements): the caller's pointer is its address, and it is unreachable once the call is made. */
MV *mrbbc_splat_argv(const MV *self, const MV *ary) {
  const MAry *a;
  MV *argv;
  long k, n;
  if (tag_of(ary) != MRBBC_ARY) mrbbc_raise("TypeError", "expected Array");
  a = ary_of(ary);
  n = a->len;
  argv = gc_alloc(GC_VEC, (size_t)(n + 1) * sizeof(MV));
  argv[0] = *self;
  for (k = 0; k < n; k++) argv[k + 1] = a->items[k];
  /* the caller holds the vector only in a register: it is a root of the caller's frame until the frame's next splat call
   * (a frame makes one call at a time) or its return */
  if (gc_top != NULL) gc_top->pin = argv;
  return argv;
}

MV *mrbbc_splat_argv_kw(const MV *self, const MV *ary, const MV *kw) {
  const MAry *a;
  MV *argv;
  long k, n;
  if (tag_of(ary) != MRBBC_ARY) mrbbc_raise("TypeError", "expected Array");
  a = ary_of(ary);
  n = a->len;
  argv = gc_alloc(GC_VEC, (size_t)(n + 2) * sizeof(MV));
  argv[0] = *self;
  for (k = 0; k < n; k++) argv[k + 1] = a->items[k];
  argv[n + 1] = *kw;
  if (gc_top != NULL) gc_top->pin = argv;
  return argv;
}

long mrbbc_ary_len(const MV *ary) {
  if (tag_of(ary) != MRBBC_ARY) mrbbc_raise("TypeError", "expected Array");
  return ary_of(ary)->len;
}

/* The bind of the parameters (see mrbbc_bind in mrbrt.h). This is vm.c's ENTER: the arguments are src[0..n), with
 * n = argc (plus the keyword hash, src[argc], when it counts as positional), and a block's one array argument is splatted
 * when two or more parameters take it. A count short of the required ones leaves nil (a block) or is checked by the caller
 * (a method). The optional parameters that are given are the first ones after the required; the rest takes the middle, and
 * the post parameters the last m2 of the arguments. */
static long bind_full(MV *r1, const MV *argv, long argc, long kw, long m1, long o, long r, long m2, long kd, long strict,
                      long fast) __attribute__((noinline));
/* the common case here (a small frame): required parameters only, as many arguments (so no Array argument is spread: that
 * needs one argument and two parameters), no keywords */
long mrbbc_bind(MV *r1, const MV *argv, long argc, long kw, long shape) {
  unsigned long us = (unsigned long)shape;
  long m1 = (long)(us & 0x3fUL);
  long o = (long)((us >> 6) & 0x3fUL);
  long m2 = (long)((us >> 12) & 0x3fUL);
  long r = (long)((us >> 18) & 1UL);
  long kd = (long)((us >> 19) & 1UL);
  long strict = (long)((us >> 20) & 1UL);
  long fast = (long)((us >> 21) & 1UL);
  if (argc == m1 && (o | r | m2 | kd | kw) == 0) {
    long k;
    for (k = 0; k < m1; k++) r1[k] = argv[1 + k];
    return 0;
  }
  return bind_full(r1, argv, argc, kw, m1, o, r, m2, kd, strict, fast);
}

static long bind_full(MV *r1, const MV *argv, long argc, long kw, long m1, long o, long r, long m2, long kd, long strict,
                      long fast) {
  const long len = m1 + o + r + m2;
  const MV *src = argv + 1;
  long n = argc, k, mlen, g;
  if (!strict && len >= 2 && argc == 1 && tag_of(&argv[1]) == MRBBC_ARY) {
    src = ary_of(&argv[1])->items;
    n = ary_of(&argv[1])->len;
  } else if (!kd && (kw == 1 || (kw == 2 && fast))) {
    /* the keyword hash is the last positional argument of a method without keyword parameters (an empty `**h` one only on
     * the fast path of ENTER) */
    n = argc + 1;
  }
  for (k = 0; k < len + kd; k++) r1[k] = nil_value();
  if (n < len) {
    mlen = m2;
    if (n < m1 + m2) mlen = m1 < n ? n - m1 : 0;
    for (k = 0; k < n - mlen; k++) r1[k] = src[k];
    for (k = 0; k < mlen; k++) r1[len - m2 + k] = src[n - mlen + k];
    if (r) {
      MV rest = new_ary_value(0);
      r1[m1 + o] = rest;
    }
    g = n - m1 - m2;
  } else {
    long rnum = n - m1 - o - m2;
    for (k = 0; k < m1 + o; k++) r1[k] = src[k];
    if (r) {
      MV rest = new_ary_value(rnum);
      for (k = 0; k < rnum; k++) mrbbc_ary_push(&rest, &src[m1 + o + k]);
      r1[m1 + o] = rest;
    }
    for (k = 0; k < m2; k++) r1[len - m2 + k] = src[m1 + o + rnum + k];
    g = o;
  }
  if (g < 0) g = 0;
  if (g > o) g = o;
  if (kd) {
    /* the keyword hash: the call's, or a new empty one */
    if (kw) r1[len] = src[argc];
    else mrbbc_hash_new(&r1[len], 0);
  }
  keep_alive(argv);  /* src points into argv (or into the array argv[1]), and the rest arrays above may collect */
  return g;
}

/* KEY_P, KARG and KEYEND on the kdict, a hash of symbols by their names. */
RT_SHARED MHash *hash_of(const MV *v) { return (MHash *)ptr_of(v); }


/* eql? of two Hash keys: the same class and value, an Array's elements eql? in turn (so [1] and [1.0] are different keys) */
static int key_eql(const MV *x, const MV *y) {
  long i;
  if (tag_of(x) != tag_of(y)) return 0;
  switch (tag_of(x)) {
    case MRBBC_ARY: {
      int pushed, eq = 1;
      if (ary_of(x)->len != ary_of(y)->len) return 0;
      if (ary_of(x) == ary_of(y) || eq_seen(ary_of(x), ary_of(y), 1)) return 1;
      pushed = eq_push(ary_of(x), ary_of(y), 1);
      for (i = 0; eq && i < ary_of(x)->len && i < ary_of(y)->len; i++) eq = key_eql(&ary_of(x)->items[i], &ary_of(y)->items[i]);
      if (pushed) eq_depth--;
      return eq;
    }
    case MRBBC_SYM: return strcmp(sym_of(x), sym_of(y)) == 0;
    case MRBBC_INT: return int_of(x) == int_of(y);
    case MRBBC_FLT: return flt_of(x) == flt_of(y);
    case MRBBC_BIG: return big_cmp_mv(x, y) == 0;
    case MRBBC_STR: return str_of(x)->len == str_of(y)->len && memcmp(str_of(x)->p, str_of(y)->p, (size_t)str_of(y)->len) == 0;
    case MRBBC_NIL: case MRBBC_TRUE: case MRBBC_FALSE: return 1;
    case MRBBC_RANGE: return value_eq(x, y);
    case MRBBC_TIME: return time_key_cmp(x, y) == 0; /* Time#eql?: the same instant */
    case MRBBC_CPX: /* Complex#eql?: the parts eql? */
      return key_eql(&((const MCpx *)ptr_of(x))->re, &((const MCpx *)ptr_of(y))->re) &&
             key_eql(&((const MCpx *)ptr_of(x))->im, &((const MCpx *)ptr_of(y))->im);
    case MRBBC_OBJ:
      /* an instance whose class has a program eql? or hash: their hashes equal and eql?, as CRuby compares keys (the
       * program's methods run) */
      if (user_method(x, "eql?", 1) >= 0 || user_method(x, "hash", 0) >= 0) return user_key_eql(x, y);
      if (same_value(x, y)) return 1;
      /* Set#eql?: the same elements */
      if (is_set(x)) return set_eq(x, y);
      /* Struct#eql? and Data#eql?: the same class and every member eql? (a program eql? or hash returned above) */
      if (!(obj_of(x)->cls->is_struct || obj_of(x)->cls->is_data) || obj_of(y)->cls != obj_of(x)->cls) return 0;
      if (eq_seen(obj_of(x), obj_of(y), 1)) return 1;
      {
        int pushed = eq_push(obj_of(x), obj_of(y), 1), eq = 1;
        for (i = 0; eq && i < obj_of(x)->cls->nsmembers; i++) {
          MV a = nil_value(), b = nil_value();
          mrbbc_getiv(&a, x, obj_of(x)->cls->smembers[i]);
          mrbbc_getiv(&b, y, obj_of(x)->cls->smembers[i]);
          eq = key_eql(&a, &b);
        }
        if (pushed) eq_depth--;
        return eq;
      }
    default: return same_value(x, y);
  }
}

/* the code of a key for the index, the same for keys that key_eql (an Array's from its elements); 0 when the key has no
 * code (its kind, or nesting past 8) */
#define HASH_INDEX_MIN 16
static uint64_t mix64(uint64_t x) {
  x ^= x >> 33;
  x *= UINT64_C(0xff51afd7ed558ccd);
  x ^= x >> 33;
  return x;
}
static uint64_t bytes_code(const char *p, size_t n) {
  uint64_t c = UINT64_C(14695981039346656037);
  size_t i;
  for (i = 0; i < n; i++) c = (c ^ (unsigned char)p[i]) * UINT64_C(1099511628211);
  return c;
}
static int key_code(const MV *x, uint64_t *out, int depth) {
  int t = tag_of(x);
  uint64_t c;
  switch (t) {
    case MRBBC_NIL: case MRBBC_TRUE: case MRBBC_FALSE: c = 0; break;
    case MRBBC_INT: c = (uint64_t)int_of(x); break;
    case MRBBC_SYM: c = bytes_code(sym_of(x), strlen(sym_of(x))); break;
    case MRBBC_STR: c = bytes_code(str_of(x)->p, (size_t)str_of(x)->len); break;
    case MRBBC_FLT: {
      double d = flt_of(x);
      if (d == 0) d = 0; /* -0.0 == 0.0 */
      memcpy(&c, &d, sizeof c);
      break;
    }
    case MRBBC_ARY: {
      const MAry *a = ary_of(x);
      long i;
      if (depth >= 8) return 0;
      c = (uint64_t)a->len;
      for (i = 0; i < a->len; i++) {
        uint64_t e;
        if (!key_code(&a->items[i], &e, depth + 1)) return 0;
        c = mix64(c * 31 + e);
      }
      break;
    }
    default: return 0;
  }
  *out = mix64(c + (uint64_t)t * UINT64_C(0x9E3779B97F4A7C15));
  return 1;
}

static void hash_dirty(MHash *h) {
  free(h->idx);
  h->idx = NULL;
  h->idx_cap = h->idx_n = 0;
  h->idx_off = 0;
}

/* index keys[idx_n, len): 0 when a key has no code (the index is then off) */
static int hash_index_sync(MHash *h) {
  long k;
  if (h->idx_off) return 0;
  if (h->idx_n == h->len && h->idx) return 1;
  if (h->idx_cap < 2 * h->len) {
    /* at most half full; rebuilt from the first key at twice the size */
    long cap = 64;
    while (cap < 4 * h->len) cap *= 2;
    free(h->idx);
    h->idx = calloc((size_t)cap, sizeof(long));
    if (h->idx == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    h->idx_cap = cap;
    h->idx_n = 0;
  }
  for (k = h->idx_n; k < h->len; k++) {
    uint64_t c;
    size_t m = (size_t)h->idx_cap - 1, i;
    if (!key_code(&h->keys[k], &c, 0)) {
      hash_dirty(h);
      h->idx_off = 1;
      return 0;
    }
    for (i = (size_t)c & m; h->idx[i] != 0; i = (i + 1) & m) {}
    h->idx[i] = k + 1;
  }
  h->idx_n = h->len;
  return 1;
}

static long hash_index_linear(const MHash *h, const MV *key);
static long hash_index(const MHash *ch, const MV *key) {
  MHash *h = (MHash *)ch;
  if (!h->ident && h->len >= HASH_INDEX_MIN && hash_index_sync(h)) {
    uint64_t c;
    size_t m = (size_t)h->idx_cap - 1, i;
    /* a key with no code equals none of the keys, which all have one */
    if (!key_code(key, &c, 0)) return -1;
    for (i = (size_t)c & m; h->idx[i] != 0; i = (i + 1) & m) {
      long k = h->idx[i] - 1;
      if (key_eql(&h->keys[k], key)) return k;
    }
    return -1;
  }
  return hash_index_linear(h, key);
}

static long hash_index_linear(const MHash *h, const MV *key) {
  long k;
  if (h->ident) {
    for (k = 0; k < h->len; k++) {
      if (same_value(&h->keys[k], key)) return k;
    }
    return -1;
  }
  for (k = 0; k < h->len; k++) {
    const MV *x = &h->keys[k];
    if (tag_of(x) != tag_of(key)) continue;
    if (tag_of(key) == MRBBC_ARY) {
      if (key_eql(x, key)) return k;
      continue;
    }
    switch (tag_of(key)) {
      case MRBBC_SYM:
        if (strcmp(sym_of(x), sym_of(key)) == 0) return k;
        break;
      case MRBBC_INT:
        if (int_of(x) == int_of(key)) return k;
        break;
      case MRBBC_BIG:
        if (big_cmp_mv(x, key) == 0) return k;
        break;
      case MRBBC_FLT:
        if (flt_of(x) == flt_of(key)) return k;
        break;
      case MRBBC_STR:
        if (str_of(x)->len == str_of(key)->len && memcmp(str_of(x)->p, str_of(key)->p, (size_t)str_of(key)->len) == 0) return k;
        break;
      case MRBBC_RANGE:
        if (value_eq(x, key)) return k;
        break;
      case MRBBC_NIL:
      case MRBBC_TRUE:
      case MRBBC_FALSE: return k;
      case MRBBC_OBJ:
      case MRBBC_CPX:
      case MRBBC_TIME:
        if (key_eql(x, key)) return k;
        break;
      case MRBBC_BLK:
        if (same_value(x, key) || method_eq(x, key)) return k;
        break;
      default:
        if (same_value(x, key)) return k;
        break;
    }
  }
  return -1;
}

static void hash_check(const MV *v) {
  if (tag_of(v) != MRBBC_HASH) mrbbc_raise("TypeError", "a keyword argument hash is expected");
}

void mrbbc_key_p(MV *dst, const MV *kdict, const char *name) {
  MV key;
  hash_check(kdict);
  mrbbc_sym(&key, name);
  *dst = bool_value(hash_index(hash_of(kdict), &key) >= 0);
}

void mrbbc_karg(MV *dst, const MV *kdict, const char *name) {
  MHash *h;
  MV key;
  long k;
  hash_check(kdict);
  check_mutable(kdict);
  h = hash_of(kdict);
  mrbbc_sym(&key, name);
  k = hash_index(h, &key);
  if (k < 0) {
    char msg[160];
    snprintf(msg, sizeof msg, "missing keyword: %s", name);
    mrbbc_raise("ArgumentError", msg);
  }
  *dst = h->vals[k];
  hash_dirty(h);
  memmove(&h->keys[k], &h->keys[k + 1], (size_t)(h->len - k - 1) * sizeof(MV));
  memmove(&h->vals[k], &h->vals[k + 1], (size_t)(h->len - k - 1) * sizeof(MV));
  h->len--;
}

void mrbbc_matcherr(const MV *v) {
  if (tag_of(v) == MRBBC_NIL || tag_of(v) == MRBBC_FALSE) mrbbc_raise("NoMatchingPatternError", "pattern not matched");
}

void mrbbc_keyend(const MV *kdict) {
  const MHash *h;
  char msg[160];
  hash_check(kdict);
  h = hash_of(kdict);
  if (h->len == 0) return;
  /* vm.c's KEYEND formats the first key with %v (its to_s): a symbol's name */
  if (tag_of(&h->keys[0]) == MRBBC_SYM) snprintf(msg, sizeof msg, "unknown keyword: %s", sym_of(&h->keys[0]));
  else snprintf(msg, sizeof msg, "unknown keyword");
  mrbbc_raise("ArgumentError", msg);
}

void mrbbc_hash_new(MV *dst, long cap) {
  MHash *h = gc_alloc(GC_HASH, sizeof *h);
  MV v;
  h->len = 0;
  h->dflt = nil_value();
  h->dflt_val = nil_value();
  h->has_dflt = 0;
  h->cap = cap > 0 ? cap : 0;
  h->keys = alloc((size_t)(h->cap + 1) * sizeof(MV));
  h->vals = alloc((size_t)(h->cap + 1) * sizeof(MV));
  gc_grow(h, (size_t)(h->cap + 1) * 2 * sizeof(MV));
  set_obj(&v, MRBBC_HASH, h);
  *dst = v;
}

void mrbbc_hash_lit(MV *dst, MV *tmp, const MV *pairs, long n) {
  long i;
  mrbbc_hash_new(tmp, n);
  for (i = 0; i < n; i++) mrbbc_hash_set(tmp, &pairs[2 * i], &pairs[2 * i + 1]);
  *dst = *tmp;
}

static void hash_grow(MHash *h) {
  long oldcap;
  if (h->len < h->cap) return;
  oldcap = h->cap;
  h->cap = h->cap ? h->cap * 2 : 4;
  h->keys = realloc(h->keys, (size_t)(h->cap + 1) * sizeof(MV));
  h->vals = realloc(h->vals, (size_t)(h->cap + 1) * sizeof(MV));
  if (h->keys == NULL || h->vals == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  gc_grow(h, (size_t)(h->cap - oldcap) * 2 * sizeof(MV));
}

void mrbbc_hash_set(MV *hash, const MV *key, const MV *value) {
  MHash *h;
  long k;
  MV roots[4];
  MrbbcGCFrame frame;
  hash_check(hash);
  check_mutable(hash);
  mrbbc_gc_enter(&frame, roots, 4);
  roots[0] = *hash;
  roots[1] = *key;
  roots[2] = *value;
  h = hash_of(&roots[0]);
  k = hash_index(h, &roots[1]);
  if (k < 0) {
    /* mruby snapshots a String key. Mutating the caller's alias must not rename an entry. */
    if (tag_of(&roots[1]) == MRBBC_STR && !value_frozen(&roots[1])) {
      roots[3] = new_str_enc(str_of(&roots[1])->enc, str_of(&roots[1])->p, str_of(&roots[1])->len);
      HDR(ptr_of(&roots[3]))->frozen = 1;
    } else roots[3] = roots[1];
    hash_grow(h);
    h->keys[h->len] = roots[3];
    h->vals[h->len] = roots[2];
    h->len++;
  } else {
    h->vals[k] = roots[2];
  }
  mrbbc_gc_leave(&frame);
}

/* HASHCAT (`**h` in a call): the pairs of src are set into hash, a later key taking the value (vm.c's mrb_hash_merge). A
 * value that is not a hash is a TypeError: nil and the others alike (the program defines no to_hash, see the lowering). */
void mrbbc_hash_cat(MV *hash, const MV *src) {
  const MHash *from;
  long k;
  hash_check(hash);
  check_mutable(hash);
  if (tag_of(src) != MRBBC_HASH) {
    char msg[160];
    snprintf(msg, sizeof msg, "%s cannot be converted to Hash", type_text(src));
    mrbbc_raise("TypeError", msg);
  }
  from = hash_of(src);
  for (k = 0; k < from->len; k++) mrbbc_hash_set(hash, &from->keys[k], &from->vals[k]);
}

/* HASHCAT in a program that defines to_hash: a splat `**obj` of an object whose class (or singleton) has a program method
 * to_hash takes the pairs of what that method gives (CRuby's implicit conversion; the pinned mruby does not convert), which must
 * be a Hash; any other value is mrbbc_hash_cat's. */
void mrbbc_hash_cat_conv(MV *hash, const MV *src) {
  int id = tag_of(src) == MRBBC_HASH ? -1 : user_method(src, "to_hash", 0);
  MV roots[1];
  MrbbcGCFrame frame;
  if (id < 0) {
    mrbbc_hash_cat(hash, src);
    return;
  }
  mrbbc_gc_enter(&frame, roots, 1);
  roots[0] = nil_value();
  call_user(&roots[0], id, src, NULL);
  if (tag_of(&roots[0]) != MRBBC_HASH) {
    char msg[320];
    snprintf(msg, sizeof msg, "can't convert %s to Hash (%s#to_hash gives %s)", class_name(src), class_name(src),
             class_name(&roots[0]));
    mrbbc_raise("TypeError", msg);
  }
  mrbbc_hash_cat(hash, &roots[0]);
  mrbbc_gc_leave(&frame);
}

/* The keyword flag of a `**h` splat: 1 when the hash has a key; 2 for an empty one, which vm.c still passes (a positional hash
 * to a method of only required parameters, and nothing to the others). */
long mrbbc_kw_flag(const MV *h) {
  hash_check(h);
  return hash_of(h)->len > 0 ? 1 : 2;
}

/* The Hash and Array accessor builtins (mrbrt.h, enum mrbbc_access). The receiver is a Hash (fetch and delete) or an
 * Array (fetch, delete, drop and the two-argument []); any other receiver is NoMethodError of the method's name. No program
 * code runs in these (fetch and delete take no block; a to_s of an element never runs). Roots: the receiver and the
 * arguments are the frame's registers already; the slices built below are protected while they grow. */
void mrbbc_acc_fn(MV *dst, const MV *recv, const MV *args, long argc, int which) {
  MV out = nil_value(), result = nil_value();
  int mark;
  static const char *const names[] = {"fetch", "delete", "[]", "drop"};
  if (which == MRBBC_A_SLICE && tag_of(recv) == MRBBC_CLS && set_class_aref(dst, recv, args, argc)) return;  /* Set[a, b] */
  if (is_set(recv)) {
    /* Set#delete: the Set (delete? is mrbbc_set_send's); a Set has no fetch, [] or drop */
    if (which != MRBBC_A_DELETE) no_method(names[which], recv);
    set_check_mutable(recv);
    set_drop(recv, &args[0]);
    *dst = *recv;
    return;
  }
  if (which == MRBBC_A_DROP) {
    int64_t count;
    long k, start, len;
    if (tag_of(recv) != MRBBC_ARY) no_method("drop", recv);
    if (tag_of(&args[0]) == MRBBC_OBJ && user_method(&args[0], "to_int", 0) >= 0)
      mrbbc_raise("NotImplementedError", "drop to_int coercion is not lowered yet");
    count = int_arg(&args[0]);
    if (count == INT64_MIN) mrbbc_raise("RangeError", "integer out of range");
    if (count < 0) mrbbc_raise("ArgumentError", "attempt to drop negative size");
    len = ary_of(recv)->len;
    start = count > len ? len : (long)count;
    mark = gc_protect(&result);
    result = new_ary_value(len - start);
    for (k = start; k < len; k++) mrbbc_ary_push(&result, &ary_of(recv)->items[k]);
    gc_unprotect(mark);
    *dst = result;
    return;
  }
  if (which == MRBBC_A_SLICE && tag_of(recv) == MRBBC_STR && (argc == 1 || argc == 2) && tag_of(&args[0]) == MRBBC_INT &&
      (argc == 1 || tag_of(&args[1]) == MRBBC_INT)) {
    /* String#[index] and String#[start, length] of an ASCII-only String (the characters are the bytes); a non-ASCII String
     * is not lowered (its characters are not bytes) */
    const MStr *t = str_of(recv);
    long i, len = t->len, start, count;
    for (i = 0; i < len; i++)
      if ((unsigned char)t->p[i] >= 0x80) mrbbc_raise("NotImplementedError", "String#[] of a non-ASCII String is not lowered yet");
    start = (long)int_arg(&args[0]);
    if (argc == 1) {
      if (start < 0) start += len;
      if (start < 0 || start >= len) { *dst = nil_value(); return; }
      *dst = new_str_enc(t->enc, t->p + start, 1);
      return;
    }
    count = (long)int_arg(&args[1]);
    if (start < 0) start += len;
    if (start < 0 || start > len || count < 0) { *dst = nil_value(); return; }
    if (count > len - start) count = len - start;
    *dst = new_str_enc(t->enc, t->p + start, count);
    return;
  }
  if (which == MRBBC_A_SLICE && argc == 1) {
    mrbbc_getidx(dst, recv, &args[0]);
    return;
  }
  if (which == MRBBC_A_SLICE ? tag_of(recv) != MRBBC_ARY
                             : (tag_of(recv) != MRBBC_HASH && tag_of(recv) != MRBBC_ARY &&
                                !(which == MRBBC_A_DELETE && tag_of(recv) == MRBBC_STR))) {
    if (which == MRBBC_A_SLICE && tag_of(recv) == MRBBC_BLK && argc <= 14) {
      /* Proc#[] and Method#[] of more than one argument: the call with them */
      MV argv[15];
      long k;
      argv[0] = nil_value();
      for (k = 0; k < argc; k++) argv[k + 1] = args[k];
      mrbbc_yield(dst, recv, argv, argc);
      return;
    }
    no_method(names[which], recv);
  }
  switch (which) {
    case MRBBC_A_FETCH: {
      if (tag_of(recv) == MRBBC_HASH) {
        const MHash *h = hash_of(recv);
        long k = hash_index(h, &args[0]);
        if (k >= 0) {
          *dst = h->vals[k];
          return;
        }
        /* a missing key: the default, or KeyError "Key not found: ...", as the hash-ext fetch gives */
        if (argc == 2) {
          *dst = args[1];
          return;
        }
        {
          Buf b = BUF_INIT;
          inspect_value(&b, &args[0]);
          {
            char msg[160 + 256];
            snprintf(msg, sizeof msg, "Key not found: %s", b.p ? b.p : "");
            buf_release(&b);
            mrbbc_raise("KeyError", msg);
          }
        }
      } else {
        /* __fetch of the array-ext: the index Integer-coerced (mrb_as_int), negative from the end, the default when
         * out of bounds, else IndexError "index %i outside of array bounds: %i...%i" with the original index. */
        const MAry *a = ary_of(recv);
        long idx = (long)int_arg(&args[0]), at = idx;
        if (at < 0) at += a->len;
        if (at < 0 || at >= a->len) {
          if (argc == 2) {
            *dst = args[1];
            return;
          }
          {
            char msg[160];
            snprintf(msg, sizeof msg, "index %ld outside of array bounds: %ld...%ld", idx, -a->len, a->len);
            mrbbc_raise("IndexError", msg);
          }
        }
        *dst = a->items[at];
        return;
      }
      break;
    }
    case MRBBC_A_DELETE: {
      if (tag_of(recv) == MRBBC_STR) {
        /* String#delete(set): a new String without the characters of the set (String#count's set, ASCII) */
        unsigned char table[256];
        const MStr *t = str_of(recv);
        Buf b = BUF_INIT;
        long i;
        if (tag_of(&args[0]) != MRBBC_STR) {
          char msg[160];
          snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(&args[0]));
          mrbbc_raise("TypeError", msg);
        }
        count_set(table, str_of(&args[0]));
        for (i = 0; i < t->len;) {
          long span = t->enc == MRBBC_ENC_UTF8 ? utf8_span(t->p + i, t->len - i) : 1;
          if (span < 1) span = 1;
          /* a multi-byte character is in a negated set only (the set is ASCII) */
          if (!(span == 1 ? table[(unsigned char)t->p[i]] : table[0x80])) buf_put(&b, t->p + i, (size_t)span);
          i += span;
        }
        result = new_str_enc(t->enc, b.p ? b.p : "", (long)b.n);
        buf_release(&b);
        *dst = result;
        return;
      }
      if (tag_of(recv) == MRBBC_HASH) {
        /* __delete: the value, nil when missing; a frozen hash cannot be modified even then (hash_modify). */
        MHash *h;
        long k;
        check_mutable(recv);
        h = hash_of(recv);
        k = hash_index(h, &args[0]);
        if (k < 0) {
          *dst = nil_value();
          return;
        }
        out = h->vals[k];
        hash_dirty(h);
        memmove(&h->keys[k], &h->keys[k + 1], (size_t)(h->len - k - 1) * sizeof(MV));
        memmove(&h->vals[k], &h->vals[k + 1], (size_t)(h->len - k - 1) * sizeof(MV));
        h->len--;
        *dst = out;
        return;
      } else {
        /* mrb_ary_delete without a block: the last == element, nil when none; == comparison, no frozen check. */
        MAry *a = ary_of(recv);
        long i, j = 0;
        int found = 0;
        mark = gc_protect(&out);
        for (i = 0; i < a->len; i++) {
          if (value_eq(&a->items[i], &args[0])) {
            out = a->items[i];
            found = 1;
            continue;
          }
          if (i != j) a->items[j] = a->items[i];
          j++;
        }
        if (found) a->len = j;
        gc_unprotect(mark);
        *dst = found ? out : nil_value();
        return;
      }
      break;
    }
    default: {
      /* mrb_ary_aget with beg and len: beg Integer-coerced (mrb_as_int, negative from the end), nil below the start
       * or past the end, an empty array at the end, a negative len nil, the rest clamped. */
      const MAry *a = ary_of(recv);
      long beg = (long)int_arg(&args[0]), len = (long)int_arg(&args[1]), k;
      if (beg < 0) {
        beg += a->len;
        if (beg < 0) {
          *dst = nil_value();
          return;
        }
      }
      if (beg > a->len) {
        *dst = nil_value();
        return;
      }
      if (len < 0) {
        *dst = nil_value();
        return;
      }
      if (len > a->len - beg) len = a->len - beg;
      mark = gc_protect(&result);
      result = new_ary_value(len);
      gc_protect(&result);
      for (k = 0; k < len; k++) {
        MV item = a->items[beg + k];
        mrbbc_ary_push(&result, &item);
      }
      gc_unprotect(mark);
      *dst = result;
      return;
    }
  }
}

/* `&nil` in a parameter list (vm.c's ENTER): a block given to the method is an ArgumentError. */
void mrbbc_noblock(const MV *blk) {
  if (tag_of(blk) != MRBBC_NIL) mrbbc_raise("ArgumentError", "no block accepted");
}

static int64_t floor_div(int64_t x, int64_t y) {
  int64_t q = x / y;
  if ((x % y != 0) && ((x < 0) != (y < 0))) q -= 1;
  return q;
}

/* Float arithmetic and comparisons on two doubles (an Integer operand is converted to one, as mruby's flo_* do). A comparison
 * with NaN is false, and a division by zero is not an error (1.0 / 0 is Infinity). */
static void dbl_op(int op, MV *dst, double x, double y) {
  switch (op) {
    case MRBBC_OP_ADD: *dst = flt_value(x + y); return;
    case MRBBC_OP_SUB: *dst = flt_value(x - y); return;
    case MRBBC_OP_MUL: *dst = flt_value(x * y); return;
    case MRBBC_OP_DIV: *dst = flt_value(x / y); return;
    case MRBBC_OP_LT: *dst = bool_value(x < y); return;
    case MRBBC_OP_LE: *dst = bool_value(x <= y); return;
    case MRBBC_OP_GT: *dst = bool_value(x > y); return;
    case MRBBC_OP_GE: *dst = bool_value(x >= y); return;
    default: *dst = bool_value(op == MRBBC_OP_NEQ ? x != y : x == y); return;
  }
}

/* A Float on the left: the other operand is an Integer or a Float, else a TypeError (an ArgumentError for a comparison). */
static void flt_op(int op, MV *dst, const MV *a, const MV *b) {
  char msg[160];
  double x = flt_of(a);
  if (is_num(b)) {
    double y = num_double(b);
    dbl_op(op, dst, x, y);
    return;
  }
  if (op == MRBBC_OP_EQ || op == MRBBC_OP_NEQ) {
    *dst = bool_value(op == MRBBC_OP_NEQ);
    return;
  }
  if (op >= MRBBC_OP_LT && op <= MRBBC_OP_GE) {
    snprintf(msg, sizeof msg, "comparison of Float with %s failed", class_name(b));
    mrbbc_raise("ArgumentError", msg);
  }
  if (tag_of(b) == MRBBC_NIL) mrbbc_raise("TypeError", "can't convert nil into Float");
  snprintf(msg, sizeof msg, "%s cannot be converted to Float", type_text(b));
  mrbbc_raise("TypeError", msg);
}

/* ---- Bignum: an Integer past 64 bits (the tag MRBBC_BIG). A magnitude is little-endian base-2^32 limbs (no leading zero
 * limb), and neg is its sign. An Integer that fits an int64 is always an int_value, never a BIG, so a BIG object is out of
 * that range. The operators work on temporaries (MBig copies with malloc'd limbs, outside the collector); only a result is
 * made a value, and the operands are the caller's rooted values. Semantics are Ruby's: / and % floor, and & | ^ and >> act
 * on the two's complement. */
typedef struct MBig { int neg; size_t n; uint32_t *d; } MBig;

static void bn_trim(MBig *x) {
  while (x->n > 0 && x->d[x->n - 1] == 0) x->n--;
  if (x->n == 0) x->neg = 0;
}

static void bn_zero(MBig *x, size_t n) {
  x->neg = 0;
  x->n = n;
  x->d = calloc(n ? n : 1, sizeof(uint32_t));
  if (x->d == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
}

static void bn_free(MBig *x) {
  free(x->d);
  x->d = NULL;
  x->n = 0;
}

/* a temporary copy of an Integer value (INT or BIG) */
static void bn_of(MBig *x, const MV *v) {
  if (tag_of(v) == MRBBC_BIG) {
    const MBig *s = ptr_of(v);
    bn_zero(x, s->n);
    memcpy(x->d, s->d, sizeof(uint32_t) * s->n);
    x->neg = s->neg;
  } else {
    int64_t i = int_of(v);
    uint64_t m = i < 0 ? (uint64_t)0 - (uint64_t)i : (uint64_t)i;
    bn_zero(x, 2);
    x->d[0] = (uint32_t)m;
    x->d[1] = (uint32_t)(m >> 32);
    x->neg = i < 0;
  }
  bn_trim(x);
}

/* the value of a temporary: an int_value when it fits an int64, else a new BIG object (the limbs are copied out first) */
static void bn_to_mv(MV *dst, const MBig *x) {
  size_t n = x->n;
  while (n > 0 && x->d[n - 1] == 0) n--;
  if (n <= 2) {
    uint64_t m = (n > 0 ? x->d[0] : 0) | (n > 1 ? (uint64_t)x->d[1] << 32 : 0);
    if (!x->neg && m <= (uint64_t)INT64_MAX) { *dst = int_value((int64_t)m); return; }
    if (x->neg && m <= (uint64_t)INT64_MAX + 1) { *dst = int_value(m == (uint64_t)INT64_MAX + 1 ? INT64_MIN : -(int64_t)m); return; }
  }
  {
    uint32_t *limbs = calloc(n ? n : 1, sizeof(uint32_t));
    MBig *o;
    if (limbs == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    memcpy(limbs, x->d, sizeof(uint32_t) * n);
    o = gc_alloc(GC_BIG, sizeof *o);
    o->neg = x->neg;
    o->n = n;
    o->d = limbs;
    *dst = ptr_value(MRBBC_BIG, o);
  }
}

/* magnitudes (trimmed inputs): compare, add, subtract (a >= b), multiply, shift, divide */
static int mag_cmp(const uint32_t *a, size_t na, const uint32_t *b, size_t nb) {
  size_t i;
  if (na != nb) return na < nb ? -1 : 1;
  for (i = na; i-- > 0;) if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
  return 0;
}

/* r has max(na, nb) + 1 limbs */
static void mag_add(uint32_t *r, const uint32_t *a, size_t na, const uint32_t *b, size_t nb) {
  uint64_t c = 0;
  size_t i, n = na > nb ? na : nb;
  for (i = 0; i < n; i++) {
    uint64_t s = c + (i < na ? a[i] : 0) + (i < nb ? b[i] : 0);
    r[i] = (uint32_t)s;
    c = s >> 32;
  }
  r[n] = (uint32_t)c;
}

/* r has na limbs; a >= b */
static void mag_sub(uint32_t *r, const uint32_t *a, size_t na, const uint32_t *b, size_t nb) {
  int64_t borrow = 0;
  size_t i;
  for (i = 0; i < na; i++) {
    int64_t s = (int64_t)a[i] - (i < nb ? (int64_t)b[i] : 0) - borrow;
    borrow = s < 0;
    r[i] = (uint32_t)(s + (borrow ? ((int64_t)1 << 32) : 0));
  }
}

/* r has na + nb limbs, zeroed */
static void mag_mul(uint32_t *r, const uint32_t *a, size_t na, const uint32_t *b, size_t nb) {
  size_t i, j;
  for (i = 0; i < na; i++) {
    uint64_t c = 0;
    for (j = 0; j < nb; j++) {
      uint64_t t = (uint64_t)a[i] * b[j] + r[i + j] + c;
      r[i + j] = (uint32_t)t;
      c = t >> 32;
    }
    r[i + nb] = (uint32_t)c;
  }
}

/* r has na + s / 32 + 1 limbs, zeroed */
static void mag_shl(uint32_t *r, const uint32_t *a, size_t na, size_t s) {
  size_t w = s / 32, i;
  unsigned b = (unsigned)(s % 32);
  for (i = 0; i < na; i++) {
    uint64_t v = (uint64_t)a[i] << b;
    r[i + w] |= (uint32_t)v;
    r[i + w + 1] |= (uint32_t)(v >> 32);
  }
}

/* r has na - s / 32 limbs (none when the shift takes them all) */
static void mag_shr(uint32_t *r, const uint32_t *a, size_t na, size_t s) {
  size_t w = s / 32, i;
  unsigned b = (unsigned)(s % 32);
  if (w >= na) return;
  for (i = 0; i + w < na; i++) {
    uint64_t lo = a[i + w], hi = i + w + 1 < na ? a[i + w + 1] : 0;
    r[i] = (uint32_t)(((hi << 32) | lo) >> b);
  }
}

/* whether any of the low s bits of a is set */
static int mag_low_bits(const uint32_t *a, size_t na, size_t s) {
  size_t i, w = s / 32;
  for (i = 0; i < na && i < w; i++) if (a[i]) return 1;
  if (w < na && (s % 32) && (a[w] & ((1u << (s % 32)) - 1))) return 1;
  return 0;
}

/* q (na limbs) and r (nb + 1 limbs), both zeroed: the schoolbook division bit by bit (b is nonzero, trimmed) */
static void mag_divmod(uint32_t *q, uint32_t *r, const uint32_t *a, size_t na, const uint32_t *b, size_t nb) {
  size_t L = nb + 1, bit;
  uint32_t *bb = calloc(L, sizeof(uint32_t));
  size_t i;
  if (bb == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  memcpy(bb, b, sizeof(uint32_t) * nb);
  for (bit = na * 32; bit-- > 0;) {
    uint32_t carry = (a[bit / 32] >> (bit % 32)) & 1;
    /* r = 2 r + bit */
    for (i = 0; i < L; i++) {
      uint32_t nc = r[i] >> 31;
      r[i] = (r[i] << 1) | carry;
      carry = nc;
    }
    /* if r >= b: r -= b, and the quotient bit is set */
    if (mag_cmp(r, L, bb, L) >= 0) {
      int64_t borrow = 0;
      for (i = 0; i < L; i++) {
        int64_t s = (int64_t)r[i] - (int64_t)bb[i] - borrow;
        borrow = s < 0;
        r[i] = (uint32_t)(s + (borrow ? ((int64_t)1 << 32) : 0));
      }
      q[bit / 32] |= (uint32_t)1 << (bit % 32);
    }
  }
  free(bb);
}

/* signed operations on temporaries (the results are new temporaries; the operands are not changed) */
static void bn_add(MBig *r, const MBig *a, const MBig *b) {
  if (a->neg == b->neg) {
    bn_zero(r, (a->n > b->n ? a->n : b->n) + 1);
    mag_add(r->d, a->d, a->n, b->d, b->n);
    r->neg = a->neg;
  } else {
    int c = mag_cmp(a->d, a->n, b->d, b->n);
    if (c >= 0) {
      bn_zero(r, a->n);
      mag_sub(r->d, a->d, a->n, b->d, b->n);
      r->neg = a->neg;
    } else {
      bn_zero(r, b->n);
      mag_sub(r->d, b->d, b->n, a->d, a->n);
      r->neg = b->neg;
    }
  }
  bn_trim(r);
}

static void bn_sub(MBig *r, const MBig *a, const MBig *b) {
  MBig nb;
  bn_zero(&nb, b->n);
  memcpy(nb.d, b->d, sizeof(uint32_t) * b->n);
  nb.neg = !b->neg;
  bn_trim(&nb);
  bn_add(r, a, &nb);
  bn_free(&nb);
}

static void bn_mul(MBig *r, const MBig *a, const MBig *b) {
  bn_zero(r, a->n + b->n);
  mag_mul(r->d, a->d, a->n, b->d, b->n);
  r->neg = a->neg != b->neg;
  bn_trim(r);
}

/* Ruby's floor division and modulo: the remainder takes the sign of the divisor */
static void bn_divmod(MBig *q, MBig *r, const MBig *a, const MBig *b) {
  MBig tq, tr, one;
  bn_zero(&tq, a->n ? a->n : 1);
  bn_zero(&tr, b->n + 1);
  mag_divmod(tq.d, tr.d, a->d, a->n, b->d, b->n);
  tq.neg = a->neg != b->neg;
  tr.neg = a->neg;
  bn_trim(&tq);
  bn_trim(&tr);
  if (tr.n != 0 && tr.neg != b->neg) {
    MBig t;
    bn_zero(&one, 1);
    one.d[0] = 1;
    bn_sub(&t, &tq, &one); /* q - 1 */
    bn_free(&tq);
    tq = t;
    bn_add(&t, &tr, b);    /* r + b */
    bn_free(&tr);
    tr = t;
    bn_free(&one);
  }
  *q = tq;
  *r = tr;
}

/* two's complement over L limbs (L is more than the magnitudes need): the limbs of x */
static void bn_twos(uint32_t *out, const MBig *x, size_t L) {
  size_t i;
  if (!x->neg) {
    for (i = 0; i < L; i++) out[i] = i < x->n ? x->d[i] : 0;
    return;
  }
  /* -m = ~(m - 1) */
  {
    uint64_t borrow = 1;
    for (i = 0; i < L; i++) {
      uint64_t v = (i < x->n ? x->d[i] : 0);
      uint64_t s = v - borrow;
      borrow = v < borrow;
      out[i] = ~(uint32_t)s;
    }
  }
}

/* the two's complement limbs z (L of them) as a signed temporary */
static void bn_from_twos(MBig *r, uint32_t *z, size_t L) {
  int neg = (z[L - 1] >> 31) & 1;
  bn_zero(r, L);
  if (!neg) {
    memcpy(r->d, z, sizeof(uint32_t) * L);
  } else {
    uint64_t carry = 1;
    size_t i;
    for (i = 0; i < L; i++) {
      uint64_t s = (uint64_t)(uint32_t)~z[i] + carry;
      r->d[i] = (uint32_t)s;
      carry = s >> 32;
    }
    r->neg = 1;
  }
  bn_trim(r);
}

static void bn_bitop(MBig *r, const MBig *a, const MBig *b, int op) {
  size_t L = (a->n > b->n ? a->n : b->n) + 1, i;
  uint32_t *x = calloc(L, sizeof(uint32_t)), *y = calloc(L, sizeof(uint32_t));
  if (x == NULL || y == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  bn_twos(x, a, L);
  bn_twos(y, b, L);
  for (i = 0; i < L; i++) {
    if (op == MRBBC_OP_AND) x[i] &= y[i];
    else if (op == MRBBC_OP_OR) x[i] |= y[i];
    else x[i] ^= y[i];
  }
  bn_from_twos(r, x, L);
  free(x);
  free(y);
}

/* x << s (s >= 0), and x >> s (floor: a negative x rounds toward minus infinity) */
static void bn_shl(MBig *r, const MBig *a, size_t s) {
  bn_zero(r, a->n + s / 32 + 1);
  mag_shl(r->d, a->d, a->n, s);
  r->neg = a->neg;
  bn_trim(r);
}

static void bn_shr(MBig *r, const MBig *a, size_t s) {
  size_t n = a->n > s / 32 ? a->n - s / 32 : 0;
  bn_zero(r, n);
  mag_shr(r->d, a->d, a->n, s);
  r->neg = a->neg;
  bn_trim(r);
  if (a->neg && mag_low_bits(a->d, a->n, s)) {
    /* floor of a negative number with bits shifted out: one more away from zero */
    MBig one, t;
    bn_zero(&one, 1);
    one.d[0] = 1;
    bn_sub(&t, r, &one);
    bn_free(r);
    *r = t;
    bn_free(&one);
  }
}

/* the decimal text of x (a sign, then the digits; "0" for zero), written at the end of out (cap bytes, out[cap - 1] = NUL) */
static void bn_text(char *out, size_t cap, const MBig *x) {
  uint32_t *m = calloc(x->n ? x->n : 1, sizeof(uint32_t));
  size_t n = x->n, pos = cap;
  char *p;
  if (m == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  memcpy(m, x->d, sizeof(uint32_t) * n);
  out[--pos] = '\0';
  if (n == 0) {
    out[--pos] = '0';
  }
  while (n > 0) {
    uint64_t rem = 0;
    size_t k;
    for (k = n; k-- > 0;) {
      uint64_t cur = (rem << 32) | m[k];
      m[k] = (uint32_t)(cur / 1000000000u);
      rem = cur % 1000000000u;
    }
    while (n > 0 && m[n - 1] == 0) n--;
    for (k = 0; k < 9; k++) {
      out[--pos] = (char)('0' + rem % 10);
      rem /= 10;
      if (n == 0 && rem == 0) break;
    }
  }
  /* drop the zeros the last chunk padded, before the first digit */
  while (pos + 1 < cap && out[pos] == '0' && out[pos + 1] != '\0') pos++;
  if (x->neg) out[--pos] = '-';
  p = out;
  memmove(p, out + pos, cap - pos);
  (void)p;
  free(m);
}

static double bn_double(const MBig *x) {
  double d = 0;
  size_t i;
  for (i = x->n; i-- > 0;) d = d * 4294967296.0 + (double)x->d[i];
  return x->neg ? -d : d;
}

/* the bignum's value as a double (an INT or BIG value) */
/* the decimal text of an Integer value (malloc'd; the caller frees it) */
RT_SHARED char *big_text_of(const MV *v) {
  MBig x;
  size_t cap;
  char *s;
  bn_of(&x, v);
  cap = x.n * 10 + 16;
  s = malloc(cap);
  if (s == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  bn_text(s, cap, &x);
  bn_free(&x);
  return s;
}

RT_SHARED double big_double_mv(const MV *v) {
  MBig x;
  double d;
  bn_of(&x, v);
  d = bn_double(&x);
  bn_free(&x);
  return d;
}

/* a <=> b of two Integers (INT or BIG) */
RT_SHARED int big_cmp_mv(const MV *a, const MV *b) {
  MBig x, y;
  int c;
  bn_of(&x, a);
  bn_of(&y, b);
  if (x.neg != y.neg) c = x.neg ? -1 : 1;
  else c = mag_cmp(x.d, x.n, y.d, y.n) * (x.neg ? -1 : 1);
  bn_free(&x);
  bn_free(&y);
  return c;
}

/* The most bits of a Bignum a left shift makes: mruby's MRB_BIGINT_BIT_LIMIT (128 MiB of limbs) */
#define BIG_SHIFT_BIT_LIMIT ((uint64_t)1 << 30)

/* Integer#<< (left) and Integer#>> (!left) of an Integer a (INT or BIG) by the count b, as mruby 4.0's int_lshift and
 * int_rshift. The count is an Integer, or a Float truncated (mrb_as_int); a Bignum count is "integer out of range" and
 * another value "X cannot be converted to Integer" (TypeError). A count of 0 gives a, and so does a receiver 0; the least
 * int64 count overflows ("integer overflow in bit shift", RangeError). A negative count shifts the other way. A right
 * shift floors (a negative number rounds toward minus infinity, to -1 at the most). A result past 64 bits is a Bignum of
 * at most 2^30 bits: a larger one, counting the receiver's 32-bit limbs and the shift, is "shift width too large"
 * (RangeError), raised before anything is allocated. */
static void int_shift(MV *dst, const MV *a, const MV *b, int left) {
  int64_t w;
  uint64_t mag;
  MBig x, r;
  if (tag_of(b) == MRBBC_BIG) mrbbc_raise("RangeError", "integer out of range");
  w = int_arg(b);
  if (w == 0) {
    *dst = *a;
    return;
  }
  if (w == INT64_MIN) mrbbc_raise("RangeError", "integer overflow in bit shift");
  if (!left) w = -w;
  if (tag_of(a) == MRBBC_INT) {
    int64_t v = int_of(a);
    if (v == 0) {
      *dst = *a;
      return;
    }
    if (w < 0) {
      /* floor(v / 2^-w), without shifting a negative number (~v is not negative when v is) */
      if (w <= -63) *dst = int_value(v < 0 ? -1 : 0);
      else *dst = int_value(v < 0 ? ~(~v >> -w) : v >> -w);
      return;
    }
    if (w < 63 && (v > 0 ? v <= (INT64_MAX >> w) : v >= -(INT64_MAX >> w) - 1)) {
      *dst = int_value(v * ((int64_t)1 << w));
      return;
    }
  }
  mag = w < 0 ? (uint64_t)0 - (uint64_t)w : (uint64_t)w;
  bn_of(&x, a);
  if (w > 0) {
    if (mag > BIG_SHIFT_BIT_LIMIT || (uint64_t)x.n * 32 + mag > BIG_SHIFT_BIT_LIMIT) {
      bn_free(&x);
      mrbbc_raise("RangeError", "shift width too large");
    }
    bn_shl(&r, &x, (size_t)mag);
  } else if (mag >= (uint64_t)x.n * 32) {
    /* every bit is shifted out */
    *dst = int_value(x.neg ? -1 : 0);
    bn_free(&x);
    return;
  } else {
    bn_shr(&r, &x, (size_t)mag);
  }
  bn_to_mv(dst, &r);
  bn_free(&x);
  bn_free(&r);
}

/* the operators with a BIG operand, or an int64 result that overflows (a is an INT or BIG; b an INT, BIG or Float) */
static void big_binop(int op, MV *dst, const MV *a, const MV *b) {
  MBig x, y, r, q;
  char msg[160];
  int cmp;
  if (op == MRBBC_OP_SHR) {
    int_shift(dst, a, b, 0);
    return;
  }
  if (tag_of(b) == MRBBC_FLT) {
    dbl_op(op, dst, big_double_mv(a), flt_of(b));
    return;
  }
  if (tag_of(b) != MRBBC_INT && tag_of(b) != MRBBC_BIG) {
    if (op == MRBBC_OP_EQ) { *dst = bool_value(0); return; }
    if (op == MRBBC_OP_NEQ) { *dst = bool_value(1); return; }
    if (op == MRBBC_OP_CMP) { *dst = nil_value(); return; }
    if (op >= MRBBC_OP_LT && op <= MRBBC_OP_GE) {
      snprintf(msg, sizeof msg, "comparison of Integer with %s failed", class_name(b));
      mrbbc_raise("ArgumentError", msg);
    }
    snprintf(msg, sizeof msg, "can't convert %s into Integer", type_text(b));
    mrbbc_raise("TypeError", msg);
  }
  if (op == MRBBC_OP_EQ || op == MRBBC_OP_NEQ || op == MRBBC_OP_CMP || (op >= MRBBC_OP_LT && op <= MRBBC_OP_GE)) {
    cmp = big_cmp_mv(a, b);
    if (op == MRBBC_OP_EQ) *dst = bool_value(cmp == 0);
    else if (op == MRBBC_OP_NEQ) *dst = bool_value(cmp != 0);
    else if (op == MRBBC_OP_CMP) *dst = int_value(cmp);
    else if (op == MRBBC_OP_LT) *dst = bool_value(cmp < 0);
    else if (op == MRBBC_OP_LE) *dst = bool_value(cmp <= 0);
    else if (op == MRBBC_OP_GT) *dst = bool_value(cmp > 0);
    else *dst = bool_value(cmp >= 0);
    return;
  }
  if (op == MRBBC_OP_POW) mrbbc_raise("NotImplementedError", "Integer ** past 64 bits is not lowered yet");
  bn_of(&x, a);
  bn_of(&y, b);
  switch (op) {
    case MRBBC_OP_ADD: bn_add(&r, &x, &y); bn_to_mv(dst, &r); bn_free(&r); break;
    case MRBBC_OP_SUB: bn_sub(&r, &x, &y); bn_to_mv(dst, &r); bn_free(&r); break;
    case MRBBC_OP_MUL: bn_mul(&r, &x, &y); bn_to_mv(dst, &r); bn_free(&r); break;
    case MRBBC_OP_DIV:
    case MRBBC_OP_MOD:
      if (y.n == 0) {
        bn_free(&x);
        bn_free(&y);
        mrbbc_raise("ZeroDivisionError", "divided by 0");
      }
      bn_divmod(&q, &r, &x, &y);
      bn_to_mv(dst, op == MRBBC_OP_DIV ? &q : &r);
      bn_free(&q);
      bn_free(&r);
      break;
    case MRBBC_OP_AND:
    case MRBBC_OP_OR:
    case MRBBC_OP_XOR:
      bn_bitop(&r, &x, &y, op);
      bn_to_mv(dst, &r);
      bn_free(&r);
      break;
    default:
      bn_free(&x);
      bn_free(&y);
      mrbbc_raise("NotImplementedError", "this Integer operator is not lowered for a Bignum yet");
  }
  bn_free(&x);
  bn_free(&y);
}

/* Integer on the left. The integer operators are exact up to overflow, which traps (see the header). */
static void int_op(int op, MV *dst, const MV *a, const MV *b) {
  char msg[160];
  int64_t r = 0;
  MV out;

  if (op == MRBBC_OP_SHR) { int_shift(dst, a, b, 0); return; }
  if (tag_of(b) == MRBBC_BIG) { big_binop(op, dst, a, b); return; }

  if (op >= MRBBC_OP_MOD && op <= MRBBC_OP_XOR) {
    /* % floors (the remainder takes the sign of the divisor); & | ^ are the bitwise operators on the two's complement */
    int64_t x = int_of(a), y;
    if (tag_of(b) == MRBBC_FLT) mrbbc_raise("NotImplementedError", "Integer with a Float operand is not lowered yet");
    if (tag_of(b) != MRBBC_INT) {
      snprintf(msg, sizeof msg, "%s can't be coerced into Integer", tag_of(b) == MRBBC_NIL ? "nil" : class_name(b));
      mrbbc_raise("TypeError", msg);
    }
    y = int_of(b);
    if (op == MRBBC_OP_MOD) {
      if (y == 0) mrbbc_raise("ZeroDivisionError", "divided by 0");
      if (y == -1) r = 0; /* INT64_MIN % -1 is 0; the C remainder would trap */
      else {
        r = x % y;
        if (r != 0 && ((r < 0) != (y < 0))) r += y;
      }
    } else if (op == MRBBC_OP_AND) {
      r = x & y;
    } else if (op == MRBBC_OP_OR) {
      r = x | y;
    } else {
      r = x ^ y;
    }
    *dst = int_value(r);
    return;
  }

  if (tag_of(b) == MRBBC_FLT) { /* an Integer with a Float is a Float */
    dbl_op(op, dst, (double)int_of(a), flt_of(b));
    return;
  }
  if (tag_of(b) != MRBBC_INT) {
    if (op >= MRBBC_OP_LT) {
      snprintf(msg, sizeof msg, "comparison of Integer with %s failed", class_name(b));
      mrbbc_raise("ArgumentError", msg);
    }
    if (op == MRBBC_OP_ADD || op == MRBBC_OP_SUB) {
      if (tag_of(b) == MRBBC_NIL) mrbbc_raise("TypeError", "can't convert nil into Float");
      snprintf(msg, sizeof msg, "%s cannot be converted to Float", type_text(b));
      mrbbc_raise("TypeError", msg);
    }
    snprintf(msg, sizeof msg, "can't convert %s into Integer", type_text(b));
    mrbbc_raise("TypeError", msg);
  }

  switch (op) {
    case MRBBC_OP_ADD:
      if (__builtin_add_overflow(int_of(a), int_of(b), &r)) break;
      *dst = int_value(r);
      return;
    case MRBBC_OP_SUB:
      if (__builtin_sub_overflow(int_of(a), int_of(b), &r)) break;
      *dst = int_value(r);
      return;
    case MRBBC_OP_MUL:
      if (__builtin_mul_overflow(int_of(a), int_of(b), &r)) break;
      *dst = int_value(r);
      return;
    case MRBBC_OP_DIV:
      if (int_of(b) == 0) mrbbc_raise("ZeroDivisionError", "divided by 0");
      if (int_of(a) == INT64_MIN && int_of(b) == -1) break;
      *dst = int_value(floor_div(int_of(a), int_of(b)));
      return;
    default:
      out = bool_value(compare_result(op, int_of(a) < int_of(b) ? -1 : int_of(a) > int_of(b)));
      *dst = out;
      return;
  }
  /* Only an integer overflow gets here: the result is a Bignum */
  big_binop(op, dst, a, b);
}

/* whether every byte of the String is ASCII (the bytes of any encoding here are ASCII-compatible) */
static int str_ascii_only(const MStr *s) {
  long k;
  for (k = 0; k < s->len; k++)
    if ((unsigned char)s->p[k] >= 0x80) return 0;
  return 1;
}

/* String on the left: + (concatenation), * (repetition) and the comparisons. */
static void str_op(int op, MV *dst, const MV *a, const MV *b) {
  char msg[160];
  MV out;
  if (op == MRBBC_OP_ADD) {
    long la, lb;
    MStr *t;
    unsigned char enc;
    if (tag_of(b) != MRBBC_STR) {
      snprintf(msg, sizeof msg, "%s cannot be converted to String", type_text(b));
      mrbbc_raise("TypeError", msg);
    }
    /* the encoding of the result, as String#+ takes it: the common encoding; an ASCII-only operand gives the other's */
    if (str_of(a)->enc == str_of(b)->enc) enc = str_of(a)->enc;
    else if (str_ascii_only(str_of(b))) enc = str_of(a)->enc;
    else if (str_ascii_only(str_of(a))) enc = str_of(b)->enc;
    else raise_incompatible(str_of(a)->enc, str_of(b)->enc);
    la = str_of(a)->len;
    lb = str_of(b)->len;
    if (lb > LONG_MAX - la) mrbbc_raise("ArgumentError", "argument too big");
    t = new_str_storage(la + lb);
    memcpy(t->p, str_of(a)->p, (size_t)la);
    memcpy(t->p + la, str_of(b)->p, (size_t)lb);
    t->p[la + lb] = '\0';
    t->len = la + lb;
    t->enc = enc;
    set_obj(&out, MRBBC_STR, t);
    *dst = out;
    return;
  }
  if (op == MRBBC_OP_MUL) {
    long n, len, k;
    MStr *t;
    if (tag_of(b) != MRBBC_INT) {
      snprintf(msg, sizeof msg, "%s cannot be converted to Integer", type_text(b));
      mrbbc_raise("TypeError", msg);
    }
    if (int_of(b) < 0) mrbbc_raise("ArgumentError", "negative argument");
    n = (long)int_of(b);
    len = str_of(a)->len;
    if (n != 0 && len > (long)(((size_t)-1 >> 1) / (size_t)n)) mrbbc_raise("ArgumentError", "argument too big");
    t = new_str_storage(len * n);
    for (k = 0; k < n; k++) memcpy(t->p + k * len, str_of(a)->p, (size_t)len);
    t->p[len * n] = '\0';
    t->len = len * n;
    t->enc = str_of(a)->enc;
    set_obj(&out, MRBBC_STR, t);
    *dst = out;
    return;
  }
  if (op >= MRBBC_OP_LT) {
    if (tag_of(b) != MRBBC_STR) {
      snprintf(msg, sizeof msg, "comparison of String with %s failed", class_name(b));
      mrbbc_raise("ArgumentError", msg);
    }
    out = bool_value(compare_result(op, str_order(a, b)));
    *dst = out;
    return;
  }
  no_method(op_method(op), a);
}

/* Array on the left: + (concatenation). The other operators of Array are not in this runtime. */
static void ary_op(int op, MV *dst, const MV *a, const MV *b) {
  char msg[160];
  if (op == MRBBC_OP_ADD) {
    MV r;
    MAry *x, *y, *z;
    long k;
    if (tag_of(b) != MRBBC_ARY) {
      snprintf(msg, sizeof msg, "%s cannot be converted to Array", type_text(b));
      mrbbc_raise("TypeError", msg);
    }
    x = ary_of(a);
    y = ary_of(b);
    r = new_ary_value(x->len + y->len);
    z = ary_of(&r);
    for (k = 0; k < x->len; k++) z->items[z->len++] = x->items[k];
    for (k = 0; k < y->len; k++) z->items[z->len++] = y->items[k];
    *dst = r;
    return;
  }
  if (op == MRBBC_OP_MUL && tag_of(b) == MRBBC_INT) {
    MV r;
    MAry *z;
    long k, rep, len = ary_of(a)->len;
    int64_t times = int_of(b);
    if (times < 0) mrbbc_raise("ArgumentError", "negative argument");
    if (len > 0 && times > (1LL << 24) / len) mrbbc_raise("NotImplementedError", "Array#* of this size is not lowered yet");
    r = new_ary_value(len * (long)times);
    z = ary_of(&r);
    for (rep = 0; rep < (long)times; rep++)
      for (k = 0; k < len; k++) z->items[z->len++] = ary_of(a)->items[k];
    *dst = r;
    return;
  }
  if (op == MRBBC_OP_SUB || op == MRBBC_OP_AND || op == MRBBC_OP_OR) {
    /* Array#- (the elements of a not eql? to any of b's), Array#& (those of a also in b, once each) and Array#| (those of a
     * then those of b, once each), in order of first appearance, as CRuby's, which compares by hash and eql? (a Hash of the
     * keys here: a program's eql? and hash run, so every value is rooted) */
    MV r[5];
    MrbbcGCFrame frame;
    long i, alen, blen;
    if (tag_of(b) != MRBBC_ARY) {
      snprintf(msg, sizeof msg, "%s cannot be converted to Array", type_text(b));
      mrbbc_raise("TypeError", msg);
    }
    mrbbc_gc_enter(&frame, r, 5);
    r[0] = *a;
    r[1] = *b;
    r[2] = new_ary_value(0);
    mrbbc_hash_new(&r[3], 0); /* b's elements (- and &), or those kept (|) */
    mrbbc_hash_new(&r[4], 0); /* those kept (&) */
    alen = ary_of(&r[0])->len;
    blen = ary_of(&r[1])->len;
    if (op != MRBBC_OP_OR)
      for (i = 0; i < blen && i < ary_of(&r[1])->len; i++) {
        MV t = bool_value(1), item = ary_of(&r[1])->items[i];
        mrbbc_hash_set(&r[3], &item, &t);
      }
    for (i = 0; i < alen + (op == MRBBC_OP_OR ? blen : 0); i++) {
      MV t = bool_value(1), item;
      if (i < alen) {
        if (i >= ary_of(&r[0])->len) continue;
        item = ary_of(&r[0])->items[i];
      } else {
        if (i - alen >= ary_of(&r[1])->len) continue;
        item = ary_of(&r[1])->items[i - alen];
      }
      if (op == MRBBC_OP_SUB) {
        if (hash_index(hash_of(&r[3]), &item) < 0) mrbbc_ary_push(&r[2], &item);
      } else if (op == MRBBC_OP_AND) {
        if (hash_index(hash_of(&r[3]), &item) >= 0 && hash_index(hash_of(&r[4]), &item) < 0) {
          mrbbc_hash_set(&r[4], &item, &t);
          mrbbc_ary_push(&r[2], &item);
        }
      } else if (hash_index(hash_of(&r[3]), &item) < 0) {
        mrbbc_hash_set(&r[3], &item, &t);
        mrbbc_ary_push(&r[2], &item);
      }
    }
    *dst = r[2];
    mrbbc_gc_leave(&frame);
    return;
  }
  if (op == MRBBC_OP_MUL) {
    snprintf(msg, sizeof msg, "Array#%s is not implemented by mrbbc", op_method(op));
    mrbbc_raise("NotImplementedError", msg);
  }
  no_method(op_method(op), a);
}

/* Symbol on the left: the comparisons (by name), as Symbol includes Comparable. */
static void sym_op(int op, MV *dst, const MV *a, const MV *b) {
  char msg[160];
  if (op >= MRBBC_OP_LT) {
    int c;
    if (tag_of(b) != MRBBC_SYM) {
      snprintf(msg, sizeof msg, "comparison of Symbol with %s failed", class_name(b));
      mrbbc_raise("ArgumentError", msg);
    }
    c = strcmp(sym_of(a), sym_of(b));
    *dst = bool_value(compare_result(op, c));
    return;
  }
  no_method(op_method(op), a);
}

/* An operator on an instance: the program's method of the operator's name (its result is the operator's, as mruby's
 * dispatch gives it). Without one, == and != are identity (and != negates a == the program defines), and the rest is a
 * NoMethodError. */
static void obj_op(int op, MV *dst, const MV *a, const MV *b) {
  int id = user_method(a, op_method(op), 1);
  if (id >= 0) {
    call_user(dst, id, a, b);
    return;
  }
  if (op == MRBBC_OP_EQ || op == MRBBC_OP_NEQ) {
    int eq = value_eq(a, b);
    *dst = bool_value(op == MRBBC_OP_EQ ? eq : !eq);
    return;
  }
  if (op == MRBBC_OP_ADD && uri_hook(dst, a, b, "+")) return;  /* URI::Generic#+ (merge) */
  no_method(op_method(op), a);
}

/* The Integer of a Float, truncated (Float#to_i): a NaN or an infinity is a FloatDomainError, and a value past 64 bits would be
 * a Bignum, which is not promoted here. */
static MV flo_to_int(double f) {
  if (isnan(f)) mrbbc_raise("FloatDomainError", "NaN");
  if (isinf(f)) mrbbc_raise("FloatDomainError", f < 0 ? "-Infinity" : "Infinity");
  if (f > 0.0) f = floor(f);
  if (f < 0.0) f = ceil(f);
  if (!(f >= -9223372036854775808.0 && f < 9223372036854775808.0)) {
    mrbbc_raise("NotImplementedError", "integer overflow: mrbbc does not promote to Bignum");
  }
  return int_value((int64_t)f);
}

/* a ** e for an Integer a and e >= 0 when the power is past 64 bits: repeated squaring with mrbbc_binop (Bignum-promoting) */
static void big_pow(MV *dst, const MV *a, int64_t e) {
  MV roots[3];
  MrbbcGCFrame frame;
  MV t;
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *a;
  roots[1] = int_value(1);  /* the result */
  roots[2] = *a;            /* the square of the base */
  while (e > 0) {
    if (e & 1) {
      mrbbc_binop(MRBBC_OP_MUL, &t, &roots[1], &roots[2]);
      roots[1] = t;
    }
    e >>= 1;
    if (e > 0) {
      mrbbc_binop(MRBBC_OP_MUL, &t, &roots[2], &roots[2]);
      roots[2] = t;
    }
  }
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

/* a ** b (integral_pow in mruby's numeric.c): an Integer power is exact while it fits 64 bits, and a negative exponent gives a
 * Float. A Float receiver, or a Float exponent, is pow of the two doubles. */
static void pow_op(MV *dst, const MV *a, const MV *b) {
  char msg[160];
  if (tag_of(a) == MRBBC_OBJ) {
    obj_op(MRBBC_OP_POW, dst, a, b);
    return;
  }
  if (tag_of(a) == MRBBC_INT && tag_of(b) == MRBBC_INT && int_of(b) >= 0) {
    int64_t result = 1, base = int_of(a), e = int_of(b);
    int overflow = 0;
    while (e > 0) {
      if ((e & 1) && __builtin_mul_overflow(result, base, &result)) {
        overflow = 1;
        break;
      }
      e >>= 1;
      if (e > 0 && __builtin_mul_overflow(base, base, &base)) {
        overflow = 1;
        break;
      }
    }
    if (overflow) {
      big_pow(dst, a, int_of(b));  /* the exact power, by squaring with Bignum multiplication */
      return;
    }
    *dst = int_value(result);
    return;
  }
  if (is_num(a) && is_num(b)) {
    double x = num_double(a), y = num_double(b);
    *dst = flt_value(rt_pow(x, y));
    return;
  }
  if (tag_of(a) == MRBBC_FLT) {
    if (tag_of(b) == MRBBC_NIL) mrbbc_raise("TypeError", "can't convert nil into Float");
    snprintf(msg, sizeof msg, "%s cannot be converted to Float", type_text(b));
    mrbbc_raise("TypeError", msg);
  }
  if (is_num(a)) { /* an Integer with a non-number */
    if (tag_of(b) == MRBBC_NIL) mrbbc_raise("TypeError", "nil cannot be converted to Integer");
    mrbbc_raise("NotImplementedError", "** of an Integer with a non-number is not lowered yet");
  }
  no_method("**", a);
}

/* Whether the class of a builtin value defines the operator itself (Comparable's for a String and a Symbol, Enumerable's and
 * Array's for an Array). A top-level def of the operator is an Object method, which such a value does not reach. */
static int builtin_op(const MV *a, int op) {
  switch (tag_of(a)) {
    case MRBBC_INT:
    case MRBBC_FLT: return op <= MRBBC_OP_POW;
    case MRBBC_STR: return (op <= MRBBC_OP_POW && op != MRBBC_OP_SUB && op != MRBBC_OP_DIV && op != MRBBC_OP_POW) || op == MRBBC_OP_MOD;
    case MRBBC_ARY: return op == MRBBC_OP_ADD || op == MRBBC_OP_SUB || op == MRBBC_OP_MUL || op == MRBBC_OP_EQ || op == MRBBC_OP_NEQ ||
                           op == MRBBC_OP_AND || op == MRBBC_OP_OR;
    case MRBBC_SYM: return op == MRBBC_OP_EQ || op == MRBBC_OP_NEQ || (op >= MRBBC_OP_LT && op <= MRBBC_OP_GE);
    default: return 0;
  }
}

void mrbbc_binop_at(int op, MV *a) { mrbbc_binop(op, a, a, a + 1); }

void mrbbc_binop(int op, MV *dst, const MV *a, const MV *b) {
  if (op == MRBBC_OP_SHR && (tag_of(a) == MRBBC_INT || tag_of(a) == MRBBC_BIG)) {
    int_shift(dst, a, b, 0);
    return;
  }
  if (tag_of(a) == MRBBC_TIME) {
    time_binop(op, dst, a, b);
    return;
  }
  if (tag_of(a) == MRBBC_INT && tag_of(b) == MRBBC_INT && op != MRBBC_OP_POW && op != MRBBC_OP_CMP) {
    int64_t x = int_of(a), y = int_of(b), r;
    switch (op) {
      case MRBBC_OP_EQ: *dst = bool_value(x == y); return;
      case MRBBC_OP_NEQ: *dst = bool_value(x != y); return;
      case MRBBC_OP_LT: *dst = bool_value(x < y); return;
      case MRBBC_OP_LE: *dst = bool_value(x <= y); return;
      case MRBBC_OP_GT: *dst = bool_value(x > y); return;
      case MRBBC_OP_GE: *dst = bool_value(x >= y); return;
      case MRBBC_OP_ADD: if (!__builtin_add_overflow(x, y, &r)) { *dst = int_value(r); return; } break;
      case MRBBC_OP_SUB: if (!__builtin_sub_overflow(x, y, &r)) { *dst = int_value(r); return; } break;
      case MRBBC_OP_MUL: if (!__builtin_mul_overflow(x, y, &r)) { *dst = int_value(r); return; } break;
      default: break;
    }
  }
  if ((op == MRBBC_OP_EQ || op == MRBBC_OP_NEQ) && tag_of(a) == MRBBC_STR && tag_of(b) == MRBBC_STR) {
    const MStr *sa = str_of(a), *sb = str_of(b);
    int eq = sa->len == sb->len && (sa->len == 0 || memcmp(sa->p, sb->p, (size_t)sa->len) == 0);
    *dst = bool_value(op == MRBBC_OP_EQ ? eq : !eq);
    return;
  }
  if ((tag_of(a) == MRBBC_CPX || tag_of(b) == MRBBC_CPX) && tag_of(a) != MRBBC_OBJ &&
      (tag_of(a) == MRBBC_CPX || tag_of(a) == MRBBC_INT || tag_of(a) == MRBBC_FLT || tag_of(a) == MRBBC_BIG)) {
    cpx_binop(op, dst, a, b);
    return;
  }
  if (op == MRBBC_OP_POW) {
    pow_op(dst, a, b);
    return;
  }
  if (tag_of(a) == MRBBC_OBJ) {
    if (is_set(a) && user_method(a, op_method(op), 1) < 0 && set_binop(op, dst, a, b)) return;
    obj_op(op, dst, a, b);
    return;
  }
  if ((tag_of(a) == MRBBC_TRUE || tag_of(a) == MRBBC_FALSE || tag_of(a) == MRBBC_NIL) &&
      (op == MRBBC_OP_AND || op == MRBBC_OP_OR || op == MRBBC_OP_XOR)) {
    /* TrueClass, FalseClass and NilClass #&, #| and #^: of the receiver's truth and the operand's */
    int x = tag_of(a) == MRBBC_TRUE, y = mrbbc_truthy_ptr(b);
    *dst = bool_value(op == MRBBC_OP_AND ? x && y : op == MRBBC_OP_OR ? x || y : x != y);
    return;
  }
  if (tag_of(a) == MRBBC_BIG || (tag_of(a) == MRBBC_INT && tag_of(b) == MRBBC_BIG)) {
    big_binop(op, dst, a, b);
    return;
  }
  if (tag_of(a) == MRBBC_FLT && tag_of(b) == MRBBC_BIG) {
    dbl_op(op, dst, flt_of(a), big_double_mv(b));
    return;
  }
  if (op == MRBBC_OP_CMP) {
    /* Integer <=> Integer is -1, 0 or 1; against another operand it is nil (mruby's Integer#<=>). Other receivers are not
     * lowered for <=> yet. */
    if (tag_of(a) != MRBBC_INT) no_method(op_method(op), a);
    if (tag_of(b) == MRBBC_INT) *dst = int_value(int_of(a) < int_of(b) ? -1 : int_of(a) > int_of(b));
    else if (tag_of(b) == MRBBC_FLT) mrbbc_raise("NotImplementedError", "Integer <=> Float is not lowered yet");
    else *dst = nil_value();
    return;
  }
  if (!builtin_op(a, op)) {
    /* a top-level def of the operator is an Object method, which nil, true, false and the other builtin values reach (mruby
     * calls it for those operands, the operators of a program's class are found by obj_op) */
    MDef *d = find_def(object_cls()->defs, op_method(op));
    if (d != NULL) {
      call_user(dst, check_arity(d, 1, 0), a, b);
      return;
    }
  }
  if (op == MRBBC_OP_EQ || op == MRBBC_OP_NEQ) {
    int eq = value_eq(a, b);
    *dst = bool_value(op == MRBBC_OP_EQ ? eq : !eq);
    return;
  }
  if (op == MRBBC_OP_MOD && tag_of(a) == MRBBC_STR) {
    str_format(dst, a, b);  /* String#% (sprintf) */
    return;
  }
  if (op >= MRBBC_OP_MOD && tag_of(a) != MRBBC_INT &&
      !(tag_of(a) == MRBBC_ARY && (op == MRBBC_OP_AND || op == MRBBC_OP_OR)))  /* Array#& and Array#| (ary_op) */
    no_method(op_method(op), a);
  switch (tag_of(a)) {
    case MRBBC_INT: int_op(op, dst, a, b); return;
    case MRBBC_FLT: flt_op(op, dst, a, b); return;
    case MRBBC_STR: str_op(op, dst, a, b); return;
    case MRBBC_ARY: ary_op(op, dst, a, b); return;
    case MRBBC_SYM: sym_op(op, dst, a, b); return;
    default: no_method(op_method(op), a);  /* nil, true, false */
  }
}

/* Regexp and MatchData. The pattern is compiled by the initialize of Regexp.new (regex_init, called by mrbbc_find_init with
 * the vector of the arguments after the new object). A match copies the subject (new_match), so a MatchData keeps its
 * groups when the String changes. Positions are byte offsets, as the subject's bytes are (no character indices). */
/* Compiles the pattern of src (len bytes, the Ruby syntax, the options flags) into rx, which keeps a copy of the source.
 * A pattern that does not compile raises RegexpError. */
#if MRBBC_NO_REGEXP
static void regex_compile(MRegex *rx, const char *src, long len, long flags) {
  (void)rx, (void)src, (void)len, (void)flags;
  mrbbc_raise("NotImplementedError", "Regexp is not in this build of the runtime (MRBBC_NO_REGEXP)");
}
#else
static void regex_compile(MRegex *rx, const char *src, long len, long flags) {
  OnigErrorInfo einfo;
  OnigRegex re = NULL;
  int status;
  char *copy;
  status = onig_new(&re, (const OnigUChar *)src, (const OnigUChar *)src + len, (OnigOptionType)flags, ONIG_ENCODING_UTF8,
                    ONIG_SYNTAX_RUBY, &einfo);
  if (status != ONIG_NORMAL) {
    OnigUChar err[ONIG_MAX_ERROR_MESSAGE_LEN];
    char msg[640];
    onig_error_code_to_str(err, status, &einfo);
    snprintf(msg, sizeof msg, "'%.*s' is an invalid regular expression because %s.", (int)(len < 256 ? len : 256), src,
             (const char *)err);
    mrbbc_raise("RegexpError", msg);
  }
  copy = alloc((size_t)len + 1);
  if (len > 0) memcpy(copy, src, (size_t)len);
  copy[len] = '\0';
  rx->re = re;
  rx->src = copy;
  rx->srclen = len;
  rx->flags = (int)flags;
}
#endif

static void regex_init(const MV *obj, long argc, long kw) {
  MRegex *rx = rx_of(obj);
  const MV *pat = &obj[1];
  const char *src;
  long len, flags = 0, given = argc + (kw == 1 ? 1 : 0);
  if (given < 1 || given > 3) {
    char msg[96];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1..3)", given);
    mrbbc_raise("ArgumentError", msg);
  }
  if (kw != 0 || given == 3) mrbbc_raise("NotImplementedError", "the encoding argument of Regexp.new is not lowered yet");
  if (tag_of(pat) == MRBBC_REGEXP) {
    src = rx_of(pat)->src;
    len = rx_of(pat)->srclen;
    flags = rx_of(pat)->flags;
  } else if (tag_of(pat) == MRBBC_STR) {
    src = str_of(pat)->p;
    len = str_of(pat)->len;
  } else {
    char msg[160];
    snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(pat));
    mrbbc_raise("TypeError", msg);
  }
  if (argc == 2) {
    /* the options, as mruby-onig reads them: an Integer (IGNORECASE 1, EXTENDED 2, MULTILINE 4), true (IGNORECASE), or a
     * String with the letters i, x and m. A regex literal passes its letters as the String ("m" for /x/m). */
    const MV *f = &obj[2];
    if (tag_of(f) == MRBBC_INT) {
      flags = (long)int_of(f) & 7;
    } else if (tag_of(f) == MRBBC_TRUE) {
      flags = 1;
    } else if (tag_of(f) == MRBBC_STR) {
      long k;
      for (k = 0; k < str_of(f)->len; k++) {
        char c = str_of(f)->p[k];
        if (c == 'i') flags |= 1;
        else if (c == 'x') flags |= 2;
        else if (c == 'm') flags |= 4;
      }
    }
  }
  regex_compile(rx, src, len, flags);
}

/* The first match of rx in the bytes of the String s from byte start: its start (region has the groups), or -1. */
#if MRBBC_NO_REGEXP
static long utf8_step(const char *p, const char *e);
/* rx is a String pattern's literal (pattern_regexp), tried at each character from start, the positions Onigmo tries */
static long regex_search(const MRegex *rx, const MV *s, long start, OnigRegion *region) {
  const MStr *str = str_of(s);
  long at = start;
  if (start > str->len) return -1;
  for (;;) {
    if (str->len - at >= rx->srclen && (rx->srclen == 0 || memcmp(str->p + at, rx->src, (size_t)rx->srclen) == 0)) {
      region->num_regs = 1;
      region->beg[0] = at;
      region->end[0] = at + rx->srclen;
      return at;
    }
    if (at >= str->len) return -1;
    at += utf8_step(str->p + at, str->p + str->len);
  }
}
static OnigRegion *rx_region_new(void) {
  OnigRegion *r = alloc(sizeof *r);
  r->num_regs = 0;
  r->beg = &r->beg0;
  r->end = &r->end0;
  return r;
}
#define rx_region_free(r) free(r)
#else
#define rx_region_new onig_region_new
#define rx_region_free(r) onig_region_free((r), 1)
static long regex_search(const MRegex *rx, const MV *s, long start, OnigRegion *region) {
  const MStr *str = str_of(s);
  const OnigUChar *p = (const OnigUChar *)str->p;
  if (start > str->len) return -1;
  int r = onig_search(rx->re, p, p + str->len, p + start, p + str->len, region, ONIG_OPTION_NONE);
  if (r == ONIG_MISMATCH) return -1;
  if (r < 0) mrbbc_raise("RegexpError", "regular expression search failed");
  return r;
}
#endif

/* A MatchData of the subject s (a String) and the groups of region: it keeps a copy of the subject's bytes. */
static MV new_match(const MV *s, const OnigRegion *region) {
  MV str = new_str_enc(str_of(s)->enc, str_of(s)->p, str_of(s)->len);
  MMatch *m;
  int mark = gc_protect(&str);
  long k, n = region->num_regs;
  m = gc_alloc(GC_MATCH, sizeof *m);
  gc_unprotect(mark);
  m->str = str;
  m->n = n;
  m->pos = alloc(sizeof(long) * 2 * (size_t)n);
  for (k = 0; k < n; k++) {
    m->pos[2 * k] = region->beg[k];
    m->pos[2 * k + 1] = region->end[k];
  }
  return ptr_value(MRBBC_MATCH, m);
}

/* A MatchData of the subject s (a String the caller copied and no one mutates) without a copy of its bytes: the block forms
 * of sub, gsub and scan make one per match, and the shared subject keeps that linear in the matches. */
static MV new_match_shared(const MV *s, const OnigRegion *region) {
  MMatch *m;
  long k, n = region->num_regs;
  m = gc_alloc(GC_MATCH, sizeof *m);
  m->str = *s;
  m->n = n;
  m->pos = alloc(sizeof(long) * 2 * (size_t)n);
  for (k = 0; k < n; k++) {
    m->pos[2 * k] = region->beg[k];
    m->pos[2 * k + 1] = region->end[k];
  }
  return ptr_value(MRBBC_MATCH, m);
}

/* The last match ($~): a MatchData or nil (last_match_ready 0 is nil too). A root of the collector (mark_roots). */
static MV last_match_v;
static int last_match_ready = 0;
static void set_last_match(const MV *m) {
  last_match_v = *m;
  last_match_ready = 1;
}

static long match_char_offset(const MStr *s, long byte_off) {
  long i = 0, chars = 0;
  if (s->enc != MRBBC_ENC_UTF8) return byte_off;
  while (i < byte_off) {
    long span = utf8_span(s->p + i, byte_off - i);
    i += span > 0 ? span : 1;
    chars++;
  }
  return chars;
}

/* group k of a MatchData (m): a new String of its bytes, or nil when the group did not match */
static MV match_group(const MV *m, long k) {
  const MMatch *x = match_of(m);
  if (x->pos[2 * k] < 0) return nil_value();
  return new_str_enc(str_of(&x->str)->enc, str_of(&x->str)->p + x->pos[2 * k], x->pos[2 * k + 1] - x->pos[2 * k]);
}

static const char *regex_name(int which) {
  switch (which) {
    case MRBBC_RX_MATCH_OP: return "=~";
    case MRBBC_RX_MATCH_P: return "match?";
    case MRBBC_RX_EQQ: return "===";
    default: return "match";
  }
}

void mrbbc_regex_send(MV *dst, const MV *recv, const MV *arg, int which) {
  const MV *rxv, *subject = arg;
  MV text, out = nil_value();
  OnigRegion *region;
  long at;
  int mark;
  if (which == MRBBC_RX_EQQ && is_set(recv) && user_method(recv, "===", 1) < 0) {
    /* Set#=== is include? */
    *dst = bool_value(set_member(recv, arg));
    return;
  }
  if (tag_of(recv) == MRBBC_ARY && which == MRBBC_RX_EQQ) {
    /* the splat of a when clause (mruby sends __case_eqq to the array): true when some element === arg */
    long i;
    for (i = 0; i < ary_of(recv)->len; i++) {
      MV hit = nil_value();
      mrbbc_regex_send(&hit, &ary_of(recv)->items[i], arg, which);
      if (tag_of(&hit) == MRBBC_TRUE) {
        *dst = bool_value(1);
        return;
      }
    }
    *dst = bool_value(0);
    return;
  }
  if (tag_of(recv) == MRBBC_RANGE && which == MRBBC_RX_EQQ) {
    const MRange *range = (const MRange *)ptr_of(recv);
    int64_t value;
    if (tag_of(arg) == MRBBC_FLT) {
      /* a Float against the Integer bounds (cover?); NaN is outside */
      double f = flt_of(arg);
      *dst = bool_value((tag_of(&range->first) != MRBBC_NIL || tag_of(&range->last) != MRBBC_NIL) &&
                       (tag_of(&range->first) == MRBBC_NIL || f >= (double)int_of(&range->first)) &&
                       (tag_of(&range->last) == MRBBC_NIL ||
                        (range->exclude ? f < (double)int_of(&range->last) : f <= (double)int_of(&range->last))));
      return;
    }
    if (tag_of(arg) != MRBBC_INT) {
      /* a value <=> does not compare with an Integer (nil, a String, ...) is outside */
      if (tag_of(arg) == MRBBC_OBJ || tag_of(arg) == MRBBC_BIG || tag_of(arg) == MRBBC_CPX)
        mrbbc_raise("NotImplementedError", "Range membership requires an Integer");
      *dst = bool_value(0);
      return;
    }
    value = int_of(arg);
    *dst = bool_value((tag_of(&range->first) != MRBBC_NIL || tag_of(&range->last) != MRBBC_NIL) &&
                     (tag_of(&range->first) == MRBBC_NIL || value >= int_of(&range->first)) &&
                     (tag_of(&range->last) == MRBBC_NIL ||
                      (range->exclude ? value < int_of(&range->last) : value <= int_of(&range->last))));
    return;
  }
  if (tag_of(recv) == MRBBC_REGEXP) {
    rxv = recv;
  } else if ((tag_of(recv) == MRBBC_STR || tag_of(recv) == MRBBC_SYM) && tag_of(arg) == MRBBC_REGEXP && which != MRBBC_RX_EQQ) {
    rxv = arg;      /* "text" =~ /re/, "text".match(/re/) and match? with the String (or a Symbol's name) as the subject */
    subject = recv;
  } else if (tag_of(recv) == MRBBC_NIL && which == MRBBC_RX_MATCH_OP) {
    *dst = nil_value();
    return;
  } else if (tag_of(recv) == MRBBC_STR && which != MRBBC_RX_EQQ) {
    /* a String receiver with a String (or other) pattern: mruby compiles it as a Regexp, which is not lowered; =~ of nil is nil */
    if (which == MRBBC_RX_MATCH_OP && tag_of(arg) == MRBBC_NIL) {
      *dst = nil_value();
      return;
    }
    mrbbc_raise("NotImplementedError", "=~, match and match? with a String pattern are not lowered yet");
  } else if (which == MRBBC_RX_EQQ) {
    /* Object#=== for the other receivers: a class tests its instances, and any other value is ==. */
    if (tag_of(recv) == MRBBC_CLS) {
      mrbbc_reflect(dst, arg, recv, MRBBC_R_IS_A);
      return;
    }
    mrbbc_binop(MRBBC_OP_EQ, dst, recv, arg);
    return;
  } else {
    no_method(regex_name(which), recv);
  }
  if (tag_of(subject) != MRBBC_STR && tag_of(subject) != MRBBC_SYM) {
    /* nil gives nil (match? too, as mruby-onig does); the other values are a TypeError, except === (false for them) */
    if (which == MRBBC_RX_EQQ) out = bool_value(0);
    else if (tag_of(subject) == MRBBC_NIL) out = nil_value();
    else {
      char msg[160];
      snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(subject));
      mrbbc_raise("TypeError", msg);
    }
    *dst = out;
    return;
  }
  if (tag_of(subject) == MRBBC_STR) {
    text = *subject;
  } else {
    text = new_str_value(sym_of(subject), (long)strlen(sym_of(subject)));
  }
  mark = gc_protect(&text);
  region = rx_region_new();
  at = regex_search(rx_of(rxv), &text, 0, region);
  if (which != MRBBC_RX_MATCH_P) {
    /* =~, === and match set the last match ($~), nil when there is none; match? does not */
    MV m = at >= 0 ? new_match(&text, region) : nil_value();
    set_last_match(&m);
  }
  switch (which) {
    case MRBBC_RX_EQQ:
    case MRBBC_RX_MATCH_P: out = bool_value(at >= 0); break;
    case MRBBC_RX_MATCH_OP: out = at >= 0 ? int_value(at) : nil_value(); break;
    default: out = last_match_v; break;
  }
  rx_region_free(region);
  gc_unprotect(mark);
  *dst = out;
}

static void regex_inspect(Buf *b, const MV *v) {
  const MRegex *rx = rx_of(v);
  long k;
  buf_char(b, '/');
  for (k = 0; k < rx->srclen; k++) {
    char c = rx->src[k];
    if (c == '\\' && k + 1 < rx->srclen) {
      buf_char(b, c);
      buf_char(b, rx->src[++k]);
    } else if (c == '/') {
      buf_str(b, "\\/");
    } else {
      buf_char(b, c);
    }
  }
  buf_char(b, '/');
  if (rx->flags & 4) buf_char(b, 'm');
  if (rx->flags & 1) buf_char(b, 'i');
  if (rx->flags & 2) buf_char(b, 'x');
}

static void match_inspect(Buf *b, const MV *v) {
  const MMatch *m = match_of(v);
  const MStr *s = str_of(&m->str);
  long k;
  buf_str(b, "#<MatchData ");
  inspect_bytes(b, s->p + m->pos[0], m->pos[1] - m->pos[0]);
  for (k = 1; k < m->n; k++) {
    char h[32];
    snprintf(h, sizeof h, " %ld:", k);
    buf_str(b, h);
    if (m->pos[2 * k] < 0) buf_str(b, "nil");
    else inspect_bytes(b, s->p + m->pos[2 * k], m->pos[2 * k + 1] - m->pos[2 * k]);
  }
  buf_char(b, '>');
}

/* sub, gsub, scan and split of a String with a pattern: a Regexp, or a String matched literally (a Regexp of its escaped
 * text). The loops are mruby-onig's (string_sub, string_gsub, string_scan and string_split): byte offsets, and an empty match
 * steps over one UTF-8 character. */
static long utf8_step(const char *p, const char *e) {
  unsigned char c = (unsigned char)*p;
  long n = c < 0xC0 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : c < 0xF8 ? 4 : 1, i;
  if (p + n > e) return 1;
  for (i = 1; i < n; i++) {
    if (((unsigned char)p[i] & 0xC0) != 0x80) return 1;
  }
  return n;
}

/* Strict UTF-8: positive length for a character, negative length for a maximal invalid prefix. Restrict the second
 * byte to reject overlong forms, surrogates and codepoints above U+10FFFF; a truncated valid prefix is one error. */
static long utf8_span(const char *p, long len) {
  unsigned char lead = (unsigned char)p[0];
  long need, i;
  if (lead < 0x80) return 1;
  if (lead >= 0xc2 && lead <= 0xdf) need = 2;
  else if (lead >= 0xe0 && lead <= 0xef) need = 3;
  else if (lead >= 0xf0 && lead <= 0xf4) need = 4;
  else return -1;
  for (i = 1; i < need; i++) {
    unsigned char c;
    if (i >= len) return -i;
    c = (unsigned char)p[i];
    if (c < 0x80 || c > 0xbf) return -i;
    if (i == 1 && ((lead == 0xe0 && c < 0xa0) || (lead == 0xed && c > 0x9f) ||
                   (lead == 0xf0 && c < 0x90) || (lead == 0xf4 && c > 0x8f))) return -1;
  }
  return need;
}

/* The receiver's tag decides what is invalid: UTF-8 bytes are walked by the UTF-8 rules (U+FFFD replaces each invalid
 * subpart); a US-ASCII byte at or above 0x80 is invalid (one "?" replaces each); every BINARY byte is valid, so the copy
 * is unchanged and the replacement is never used. The result keeps the receiver's tag.
 * Replacement validation is lazy, as CRuby's scrub is: an already-valid receiver never uses the replacement. */
void mrbbc_str_scrub(MV *dst, const MV *recv, const MV *replacement, long n) {
  Buf out = BUF_INIT;
  const MStr *s;
  const char *repl = "\xef\xbf\xbd";
  long repl_len = 3, i = 0;
  int checked = 0;
  if (tag_of(recv) != MRBBC_STR) no_method("scrub", recv);
  s = str_of(recv);
  if (s->enc == MRBBC_ENC_BINARY) {
    *dst = new_str_enc(MRBBC_ENC_BINARY, s->p, s->len);
    return;
  }
  if (s->enc == MRBBC_ENC_USASCII) {
    repl = "?";
    repl_len = 1;
  }
  while (i < s->len) {
    long span = s->enc == MRBBC_ENC_USASCII ? ((unsigned char)s->p[i] < 0x80 ? 1 : -1) : utf8_span(s->p + i, s->len - i);
    if (span > 0) {
      buf_put(&out, s->p + i, (size_t)span);
      i += span;
    } else {
      if (!checked && n == 1 && tag_of(replacement) != MRBBC_NIL) {
        long j;
        if (tag_of(replacement) != MRBBC_STR) {
          char msg[160];
          if (user_method(replacement, "to_str", 0) >= 0)
            mrbbc_raise("NotImplementedError", "scrub to_str coercion is not lowered yet");
          snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(replacement));
          mrbbc_raise("TypeError", msg);
        }
        repl = str_of(replacement)->p;
        repl_len = str_of(replacement)->len;
        for (j = 0; j < repl_len;) {
          long part = utf8_span(repl + j, repl_len - j);
          if (part < 0) mrbbc_raise("ArgumentError", "scrub replacement must be valid UTF-8");
          j += part;
        }
      }
      checked = 1;
      buf_put(&out, repl, (size_t)repl_len);
      i -= span;
    }
  }
  *dst = new_str_enc(s->enc, out.p ? out.p : "", (long)out.n);
  buf_release(&out);
}

/* One character of s at byte i under the receiver's tag: a UTF-8 character is its span; a broken UTF-8 byte and every
 * BINARY or US-ASCII byte is one character (as CRuby's character walk counts them). */
static long str_char_span(const MStr *s, long i) {
  long span;
  if (s->enc != MRBBC_ENC_UTF8) return 1;
  span = utf8_span(s->p + i, s->len - i);
  return span > 0 ? span : 1;
}

static long str_char_count(const MStr *s) {
  long i = 0, n = 0;
  while (i < s->len) {
    i += str_char_span(s, i);
    n++;
  }
  return n;
}

/* String#reverse: the characters of recv in reverse order, tagged as recv. */
static MV str_reverse(const MV *recv) {
  const MStr *s = str_of(recv);
  MStr *t = new_str_storage(s->len);
  MV v;
  long i = 0, o = s->len;
  while (i < s->len) {
    long span = str_char_span(s, i);
    o -= span;
    memcpy(t->p + o, s->p + i, (size_t)span);
    i += span;
  }
  t->enc = s->enc;
  set_obj(&v, MRBBC_STR, t);
  return v;
}

#if !MRBBC_NO_REGEXP
/* The pattern a String stands for, escaped for Onigmo (the metacharacters are backslashed); the caller frees it. */
static char *escape_literal(const MStr *s, long *n) {
  char *out = alloc((size_t)s->len * 2 + 1);
  long k, m = 0;
  for (k = 0; k < s->len; k++) {
    char c = s->p[k];
    if (c != '\0' && strchr("[]{}()|-*.\\?+^$#", c) != NULL) out[m++] = '\\';
    out[m++] = c;
  }
  *n = m;
  return out;
}
#endif

/* The Regexp of a pattern argument: itself, or one that matches the String literally, built into *keep (which the caller
 * protects). Any other argument is a TypeError, as mruby-onig raises it. */
static const MV *pattern_regexp(const MV *pat, MV *keep) {
  long n;
  char *esc;
  if (tag_of(pat) == MRBBC_REGEXP) return pat;
  if (tag_of(pat) != MRBBC_STR) {
    char msg[160];
    snprintf(msg, sizeof msg, "wrong argument type %s (expected Regexp)", type_text(pat));
    mrbbc_raise("TypeError", msg);
  }
#if MRBBC_NO_REGEXP
  /* the literal itself (regex_search matches it as one) */
  set_obj(keep, MRBBC_REGEXP, gc_alloc(GC_REGEX, sizeof(MRegex)));
  n = str_of(pat)->len;
  esc = alloc((size_t)n + 1);
  if (n > 0) memcpy(esc, str_of(pat)->p, (size_t)n);
  esc[n] = '\0';
  rx_of(keep)->src = esc;
  rx_of(keep)->srclen = n;
#else
  esc = escape_literal(str_of(pat), &n);
  set_obj(keep, MRBBC_REGEXP, gc_alloc(GC_REGEX, sizeof(MRegex)));
  regex_compile(rx_of(keep), esc, n, 0);
  free(esc);
#endif
  return keep;
}

/* The replacement of sub and gsub into b: \0 to \9 are the groups (one that did not match is empty), \\ is a backslash,
 * and any other backslash is kept. A named reference (\k) is not lowered. */
static void expand_replacement(Buf *b, const MStr *rp, const char *s, const OnigRegion *r) {
  long k;
  for (k = 0; k < rp->len; k++) {
    char c = rp->p[k];
    if (c != '\\' || k + 1 >= rp->len) {
      buf_char(b, c);
      continue;
    }
    c = rp->p[++k];
    if (c == 'k') mrbbc_raise("NotImplementedError", "a named group reference (\\k) in a replacement is not lowered yet");
    if (c == '\\') {
      buf_char(b, '\\');
    } else if (c >= '0' && c <= '9') {
      int idx = c - '0';
      if (idx < r->num_regs && r->beg[idx] >= 0) buf_put(b, s + r->beg[idx], (size_t)(r->end[idx] - r->beg[idx]));
    } else {
      buf_char(b, '\\');
      buf_char(b, c);
    }
  }
}

/* sub (global 0) and gsub (global 1) of the String recv with pat and the String repl. A sub with no match is recv itself. */
void mrbbc_str_sub(MV *dst, const MV *recv, const MV *pat, const MV *repl, int global) {
  MV keep = nil_value(), out;
  const MV *rxv;
  OnigRegion *region;
  Buf b = BUF_INIT;
  long last = 0, len, at;
  int mark, matched = 0;
  if (tag_of(recv) != MRBBC_STR) no_method(global ? "gsub" : "sub", recv);
  if (tag_of(repl) != MRBBC_STR) mrbbc_raise("NotImplementedError", "a sub or gsub replacement that is not a String is not lowered yet");
  mark = gc_protect(&keep);
  rxv = pattern_regexp(pat, &keep);
  len = str_of(recv)->len;
  region = rx_region_new();
  while ((at = regex_search(rx_of(rxv), recv, last, region)) >= 0) {
    long beg = region->beg[0], end = region->end[0];
    matched = 1;
    buf_put(&b, str_of(recv)->p + last, (size_t)(beg - last));
    expand_replacement(&b, str_of(repl), str_of(recv)->p, region);
    last = end;
    if (!global) break;
    if (beg == end) {
      long n;
      if (end >= len) break;
      n = utf8_step(str_of(recv)->p + end, str_of(recv)->p + len);
      buf_put(&b, str_of(recv)->p + end, (size_t)n);
      last = end + n;
    }
  }
  rx_region_free(region);
  if (!matched && !global) {
    buf_release(&b);
    gc_unprotect(mark);
    *dst = *recv;
    return;
  }
  buf_put(&b, str_of(recv)->p + last, (size_t)(len - last));
  out = new_str_enc(str_of(recv)->enc, b.p ? b.p : "", (long)b.n);
  buf_release(&b);
  gc_unprotect(mark);
  *dst = out;
}

/* the group k of a match, as a String (nil when it did not match) */
static MV group_str(const MV *s, const OnigRegion *r, long k) {
  if (r->beg[k] < 0) return nil_value();
  return new_str_enc(str_of(s)->enc, str_of(s)->p + r->beg[k], r->end[k] - r->beg[k]);
}

/* scan: the matches of pat in recv, each the matched String, or the array of its groups when the pattern has any */
void mrbbc_str_scan(MV *dst, const MV *recv, const MV *pat) {
  MV keep = nil_value(), result, item;
  const MV *rxv;
  OnigRegion *region;
  long last = 0, len;
  int mark;
  if (tag_of(recv) != MRBBC_STR) no_method("scan", recv);
  mark = gc_protect(&keep);
  rxv = pattern_regexp(pat, &keep);
  result = new_ary_value(0);
  gc_protect(&result);
  len = str_of(recv)->len;
  region = rx_region_new();
  for (;;) {
    long from = last, beg, end, k;
    if (regex_search(rx_of(rxv), recv, from, region) < 0) break;
    beg = region->beg[0];
    end = region->end[0];
    if (region->num_regs == 1) {
      item = new_str_enc(str_of(recv)->enc, str_of(recv)->p + beg, end - beg);
    } else {
      int m2;
      item = new_ary_value(region->num_regs - 1);
      m2 = gc_protect(&item);
      for (k = 1; k < region->num_regs; k++) {
        MV g = group_str(recv, region, k);
        mrbbc_ary_push(&item, &g);
      }
      gc_unprotect(m2);
    }
    mrbbc_ary_push(&result, &item);
    /* an empty match steps over the character at the search's start (mruby-onig's scan) */
    if (beg == end) last = len > end ? end + utf8_step(str_of(recv)->p + from, str_of(recv)->p + len) : end + 1;
    else last = end;
  }
  rx_region_free(region);
  gc_unprotect(mark);
  *dst = result;
}

static void push_sub(MV *ary, unsigned char enc, const char *p, long n) {
  MV v = new_str_enc(enc, p, n);
  mrbbc_ary_push(ary, &v);
}

/* split(" "): awk-style. Fields are runs of ASCII whitespace, leading whitespace is skipped, and a positive limit leaves the
 * rest of the string (verbatim) as the last field. A trailing empty field follows trailing whitespace unless the limit is
 * zero, which drops it (as CRuby does). */
static int awk_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; }

static void str_split_awk(MV *dst, const MV *recv, int64_t limit) {
  MV array = new_ary_value(0);
  int root = gc_protect(&array);
  const char *s = str_of(recv)->p;
  long len = str_of(recv)->len, i = 0;
  int64_t fields = 1;
  while (i < len && awk_space(s[i])) i++;
  while (i < len) {
    long start = i;
    if (limit > 0 && fields == limit) {
      push_sub(&array, str_of(recv)->enc, s + start, len - start);
      i = len;
      break;
    }
    while (i < len && !awk_space(s[i])) i++;
    push_sub(&array, str_of(recv)->enc, s + start, i - start);
    fields++;
    if (i < len) {
      while (i < len && awk_space(s[i])) i++;
      if (i == len && limit != 0) push_sub(&array, str_of(recv)->enc, s + len, 0);
    }
  }
  /* all whitespace (no field): CRuby gives one empty field for a non-zero limit, none for zero */
  if (fields == 1 && len > 0 && limit != 0) push_sub(&array, str_of(recv)->enc, s + len, 0);
  gc_unprotect(root);
  *dst = array;
}

/* Pattern split: captures do not count toward a positive field limit. A negative limit keeps trailing empty fields;
 * zero (also the one-argument form) drops them. Empty matches split off one character. */
static void str_split_impl(MV *dst, const MV *recv, const MV *pat, int64_t limit) {
  MV keep = nil_value(), result;
  const MV *rxv;
  OnigRegion *region;
  const char *s;
  long len, start = 0, beg = 0, last_null = 0;
  int64_t fields = 1;
  int mark;
  if (tag_of(recv) != MRBBC_STR) no_method("split", recv);
  if (limit == 1) {
    MV array = new_ary_value(0);
    int root = gc_protect(&array);
    if (str_of(recv)->len != 0) push_sub(&array, str_of(recv)->enc, str_of(recv)->p, str_of(recv)->len);
    gc_unprotect(root);
    *dst = array;
    return;
  }
  if (tag_of(pat) == MRBBC_STR && str_of(pat)->len == 1 && str_of(pat)->p[0] == ' ') {
    str_split_awk(dst, recv, limit);
    return;
  }
  mark = gc_protect(&keep);
  rxv = pattern_regexp(pat, &keep);
  len = str_of(recv)->len;
  if (len == 0) {
    gc_unprotect(mark);
    *dst = new_ary_value(0);
    return;
  }
  s = str_of(recv)->p;
  result = new_ary_value(0);
  gc_protect(&result);
  region = rx_region_new();
  while ((limit <= 0 || fields < limit) && regex_search(rx_of(rxv), recv, start, region) >= 0) {
    long mb = region->beg[0], me = region->end[0], idx;
    if (start == mb && mb == me) {
      if (last_null == 1) {
        push_sub(&result, str_of(recv)->enc, s + beg, utf8_step(s + beg, s + len));
        fields++;
        beg = start;
      } else {
        start += start == len ? 1 : utf8_step(s + start, s + len);
        last_null = 1;
        continue;
      }
    } else {
      push_sub(&result, str_of(recv)->enc, s + beg, mb - beg);
      fields++;
      beg = start = me;
    }
    last_null = 0;
    for (idx = 1; idx < region->num_regs; idx++) {
      if (region->beg[idx] == -1) continue;
      push_sub(&result, str_of(recv)->enc, s + region->beg[idx], region->end[idx] - region->beg[idx]);
    }
  }
  rx_region_free(region);
  if (len > beg || limit != 0) push_sub(&result, str_of(recv)->enc, s + beg, len - beg);
  if (limit == 0) {
    while (ary_of(&result)->len > 0 && str_of(&ary_of(&result)->items[ary_of(&result)->len - 1])->len == 0)
      ary_of(&result)->len--;
  }
  gc_unprotect(mark);
  *dst = result;
}

void mrbbc_str_split(MV *dst, const MV *recv, const MV *pat) {
  str_split_impl(dst, recv, pat, 0);
}

/* An Integer argument (mrb_as_int): an Integer itself, or a Float truncated (mrb_float_to_integer, then flo_to_i: NaN
 * and infinite ones are "float %f out of range" (RangeError), huge finite ones "integer out of range", as mruby's
 * formatting gives), else "X cannot be converted to Integer" (TypeError, nil included). */
RT_SHARED int64_t int_arg(const MV *v) {
  if (tag_of(v) == MRBBC_INT) return int_of(v);
  if (tag_of(v) == MRBBC_FLT) {
    double f = flt_of(v);
    if (isnan(f)) mrbbc_raise("RangeError", "float NaN out of range");
    if (isinf(f)) mrbbc_raise("RangeError", f > 0 ? "float Infinity out of range" : "float -Infinity out of range");
    if (f < -9223372036854775808.0 || f >= 9223372036854775808.0) mrbbc_raise("RangeError", "integer out of range");
    return f > 0 ? (int64_t)floor(f) : (int64_t)ceil(f);
  }
  {
    char msg[160];
    snprintf(msg, sizeof msg, "%s cannot be converted to Integer", type_text(v));
    mrbbc_raise("TypeError", msg);
  }
  return 0;
}

/* The first occurrence of needle (n bytes) in hay (h bytes) at or after from, or -1. */
void mrbbc_str_split_limit(MV *dst, const MV *recv, const MV *pat, const MV *limit) {
  if (tag_of(recv) != MRBBC_STR) no_method("split", recv);
  str_split_impl(dst, recv, pat, int_arg(limit));
}

/* The index of an element: a negative index counts from the end. Returns false when it is below zero after that. */
static int ary_index(const MAry *a, long idx, long *out) {
  long i = idx;
  if (i < 0) i += a->len;
  if (i < 0) return 0;
  *out = i;
  return 1;
}

/* Integer Range slicing is byte based for String, like the pinned non-UTF8 mruby build. Clamp before adding one
 * to an inclusive upper bound, so INT64_MAX and negative/endless bounds cannot overflow. */
static void range_slice(MV *dst, const MV *recv, const MV *index) {
  MV roots[3];
  MrbbcGCFrame frame;
  const MRange *range;
  int64_t first, end;
  long n, i;
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  roots[1] = *index;
  range = (const MRange *)ptr_of(&roots[1]);
  /* The pinned mruby's integer conversion rejects the minimum signed-64 endpoint. */
  if ((tag_of(&range->first) == MRBBC_INT && int_of(&range->first) == INT64_MIN) ||
      (tag_of(&range->last) == MRBBC_INT && int_of(&range->last) == INT64_MIN))
    mrbbc_raise("RangeError", "integer out of range");
  n = tag_of(&roots[0]) == MRBBC_STR ? str_of(&roots[0])->len : ary_of(&roots[0])->len;
  first = tag_of(&range->first) == MRBBC_NIL ? 0 : int_of(&range->first);
  if (first < 0) first += n;
  if (first >= 0 && first <= n) {
    if (tag_of(&range->last) == MRBBC_NIL) end = n;
    else {
      end = int_of(&range->last);
      if (end < 0) end += n;
      if (end >= n) end = n;
      else if (!range->exclude) end++;
    }
    if (end < first) end = first;
    if (tag_of(&roots[0]) == MRBBC_STR) roots[2] = new_str_enc(str_of(&roots[0])->enc, str_of(&roots[0])->p + first, (long)(end - first));
    else {
      roots[2] = new_ary_value((long)(end - first));
      for (i = (long)first; i < end; i++) mrbbc_ary_push(&roots[2], &ary_of(&roots[0])->items[i]);
    }
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* A missing key of a Hash with a default proc (Hash.new { |h, k| }): the proc is yielded the hash and the key, and its value
 * is the [] result. The proc is closed (mrb_lower.cpp, hash_default_closed), so it reads no frame of its creator. */
static void hash_default(MV *dst, const MV *recv, const MV *key) {
  MV roots[8];
  MrbbcGCFrame frame;
  mrbbc_gc_enter(&frame, roots, 8);
  roots[0] = *recv;
  roots[1] = *key;
  roots[2] = hash_of(&roots[0])->dflt;
  roots[5] = roots[0]; /* argv[1] the hash, argv[2] the key; argv[0] (roots[4]) is the block's self */
  roots[6] = roots[1];
  mrbbc_yield(&roots[3], &roots[2], &roots[4], 2);
  *dst = roots[3];
  mrbbc_gc_leave(&frame);
}

static void getidx_full(MV *dst, const MV *recv, const MV *idx) __attribute__((noinline));
/* the common case here, in a small frame (Array#[] of an Integer; getidx_full's other checks are of other receivers) */
void mrbbc_getidx_at(MV *a) { mrbbc_getidx(a, a, a + 1); }

void mrbbc_getidx(MV *dst, const MV *recv, const MV *idx) {
  if (tag_of(recv) == MRBBC_ARY && tag_of(idx) == MRBBC_INT) {
    const MAry *a = ary_of(recv);
    long i = (long)int_of(idx);
    if (i < 0) i += a->len;
    *dst = i >= 0 && i < a->len ? a->items[i] : nil_value();
    return;
  }
  if (tag_of(recv) == MRBBC_CLS && set_class_aref(dst, recv, idx, 1)) return;  /* Set[x] */
  getidx_full(dst, recv, idx);
}

static void getidx_full(MV *dst, const MV *recv, const MV *idx) {
  MV r;
  int id;
  r = nil_value();
  if (thread_obj(recv)) {
    thread_aref(dst, idx);
    return;
  }
  /* a program's own [] on an object (the receiver's class, or a superclass of it) */
  if (tag_of(recv) == MRBBC_OBJ && (id = user_method(recv, "[]", 1)) >= 0) {
    call_user(dst, id, recv, idx);
    return;
  }
  if (tag_of(recv) == MRBBC_HASH) {
    const MHash *h = hash_of(recv);
    long k = hash_index(h, idx);
    if (k < 0 && tag_of(&h->dflt) == MRBBC_BLK) {
      hash_default(dst, recv, idx);
      return;
    }
    if (k < 0 && h->has_dflt) {
      *dst = h->dflt_val;
      return;
    }
    *dst = k < 0 ? r : h->vals[k];
    return;
  }
  if ((tag_of(recv) == MRBBC_STR || tag_of(recv) == MRBBC_ARY) && tag_of(idx) == MRBBC_RANGE) {
    range_slice(dst, recv, idx);
    return;
  }
  if (tag_of(recv) == MRBBC_ARY && tag_of(idx) == MRBBC_INT) {
    const MAry *a = ary_of(recv);
    long i;
    if (ary_index(a, (long)int_of(idx), &i) && i < a->len) r = a->items[i];
    *dst = r;
    return;
  }
  if (tag_of(recv) == MRBBC_INT && tag_of(idx) == MRBBC_INT) {
    /* Integer#[](n): bit n of the two's complement (0 for a negative n; past the 64 bits, the sign) */
    int64_t v = int_of(recv), i = int_of(idx);
    *dst = int_value(i < 0 ? 0 : i >= 63 ? (v < 0 ? 1 : 0) : (int64_t)((v >> i) & 1));
    return;
  }
  if (tag_of(recv) == MRBBC_STR && tag_of(idx) == MRBBC_STR) {
    const MStr *s = str_of(recv), *pattern = str_of(idx);
    long i;
    if (pattern->len <= s->len) {
      for (i = 0; i <= s->len - pattern->len; i++) {
        if (memcmp(s->p + i, pattern->p, (size_t)pattern->len) == 0) {
          /* String#[] returns a fresh, unfrozen copy, including an empty pattern or frozen receiver/pattern. */
          /* the copy of the argument: CRuby's str_duplicate keeps the pattern's tag, not the receiver's */
          r = new_str_enc(pattern->enc, pattern->p, pattern->len);
          break;
        }
      }
    }
    *dst = r;
    return;
  }
  if (tag_of(recv) == MRBBC_STR && tag_of(idx) == MRBBC_INT) {
    const MStr *s = str_of(recv);
    long i = (long)int_of(idx);
    if (i < 0) i += s->len;
    if (i >= 0 && i < s->len) r = new_str_enc(s->enc, s->p + i, 1);
    *dst = r;
    return;
  }
  if (tag_of(recv) == MRBBC_MATCH) {
    long n, i;
    if (tag_of(idx) != MRBBC_INT) mrbbc_raise("NotImplementedError", "[] with a non-integer index of a MatchData is not lowered yet");
    n = match_of(recv)->n;
    i = (long)int_of(idx);
    if (i < 0) i += n;
    *dst = i >= 0 && i < n ? match_group(recv, i) : nil_value();
    return;
  }
  if (tag_of(recv) == MRBBC_ARY || tag_of(recv) == MRBBC_STR) {
    mrbbc_raise("NotImplementedError", "[] with a non-integer index is not implemented by mrbbc");
  }
  if (tag_of(recv) == MRBBC_INT || tag_of(recv) == MRBBC_BIG) {
    /* Integer#[](n): the bit n of the two's complement (0 below bit 0, the sign bit past the 64 bits) */
    int64_t x, n;
    if (tag_of(recv) == MRBBC_BIG) mrbbc_raise("NotImplementedError", "Integer#[] of a Bignum is not lowered yet");
    if (tag_of(idx) != MRBBC_INT) mrbbc_raise("NotImplementedError", "Integer#[] of a non-Integer index is not lowered yet");
    x = int_of(recv);
    n = int_of(idx);
    *dst = int_value(n < 0 ? 0 : n >= 64 ? (x < 0 ? 1 : 0) : (int64_t)(((uint64_t)x >> n) & 1));
    return;
  }
  if (tag_of(recv) == MRBBC_BLK) {
    /* Proc#[] and Method#[]: the call with the index */
    MV argv[2];
    argv[0] = nil_value();
    argv[1] = *idx;
    mrbbc_yield(dst, recv, argv, 1);
    return;
  }
  if (tag_of(recv) == MRBBC_CLS && strcmp(cls_of(recv)->name, "Dir") == 0) {
    /* Dir[pattern]: Dir.glob's (mrbbc_host_const_send) */
    MV argv[2];
    argv[0] = *recv;
    argv[1] = *idx;
    mrbbc_host_const_send(dst, argv, 1, "[]");
    return;
  }
  no_method("[]", recv);
}

void mrbbc_getidx0(MV *dst, const MV *recv) {
  MV zero = int_value(0);
  mrbbc_getidx(dst, recv, &zero);
}

void mrbbc_setidx(const MV *recv, const MV *idx, const MV *v) {
  MAry *a;
  long i;
  MV item = *v;
  if (tag_of(recv) == MRBBC_ARY && tag_of(idx) == MRBBC_INT && !HDR(ptr_of(recv))->frozen) {
    a = ary_of(recv);
    i = (long)int_of(idx);
    if ((unsigned long)i < (unsigned long)a->len) {
      a->items[i] = item;
      return;
    }
  }
  if (thread_obj(recv)) {
    thread_aset(idx, v);
    return;
  }
  if (tag_of(recv) == MRBBC_OBJ) {
    /* a program's own []= on an object: called with the index and the value, its result is the assignment's (ignored) */
    int id = user_method(recv, "[]=", 2);
    if (id >= 0) {
      MV argv[3], blk, ret;
      argv[0] = *recv;
      argv[1] = *idx;
      argv[2] = *v;
      blk = nil_value();
      ret = nil_value();
      mrbbc_user_call(id, &ret, argv, &blk, 2);
      return;
    }
  }
  if (tag_of(recv) == MRBBC_HASH) {
    mrbbc_hash_set((MV *)recv, idx, v);
    return;
  }
  if (tag_of(recv) != MRBBC_ARY) {
    if (tag_of(recv) == MRBBC_STR) mrbbc_raise("NotImplementedError", "String#[]= is not implemented by mrbbc");
    no_method("[]=", recv);
  }
  if (tag_of(idx) != MRBBC_INT) mrbbc_raise("NotImplementedError", "[]= with a non-integer index is not implemented by mrbbc");
  check_mutable(recv);
  a = ary_of(recv);
  i = (long)int_of(idx);
  if (i < 0) {
    char msg[96];
    if (i + a->len < 0) {
      snprintf(msg, sizeof msg, "index %ld out of array", i);
      mrbbc_raise("IndexError", msg);
    }
    i += a->len;
  }
  if (i >= a->len) {
    long k;
    ary_reserve(a, i + 1);
    for (k = a->len; k <= i; k++) {
      a->items[k] = nil_value();
    }
    a->len = i + 1;
  }
  a->items[i] = item;
}

void mrbbc_strcat(MV *dst, const MV *src) {
  Buf b = BUF_INIT;
  MV roots[3];
  MrbbcGCFrame frame;
  if (tag_of(dst) != MRBBC_STR) mrbbc_raise("TypeError", "expected String");
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *dst;
  roots[1] = *src;
  /* the operand as a string: itself, or its to_s (mrb_obj_as_string) */
  roots[2] = to_s_string(&roots[1]);
  if (mrbbc_unwinding()) { mrbbc_gc_leave(&frame); return; }
  buf_put(&b, str_of(&roots[0])->p, (size_t)str_of(&roots[0])->len);
  buf_put(&b, str_of(&roots[2])->p, (size_t)str_of(&roots[2])->len);
  *dst = new_str_value(b.p ? b.p : "", (long)b.n);
  buf_release(&b);
  mrbbc_gc_leave(&frame);
}

/* The builtin classes of the values that are not program objects or classes, and BasicObject. They are made on first use
 * and rooted by the collector (mark_roots). core_class exposes only the supported subset as constants.
 * Their superclass chain is mruby's: Integer < Numeric < Object, and Class < Module < Object; Object's superclass is BasicObject (super_cls). */
static MClass *bcls[BC_COUNT];
static MClass *basic_cls;

static MClass *basic_object_cls(void) {
  if (basic_cls == NULL) {
    MClass *c = gc_alloc(GC_CLS, sizeof *c);
    c->key = c->name = "BasicObject";
    basic_cls = c;
  }
  return basic_cls;
}

/* BasicObject is exposed in ancestors without changing Object's method lookup. */
static MV ancestors_of(const MV *recv) {
  MClass **mro, *c;
  long n = 0, i;
  int has_object = 0;
  MV out;
  if (tag_of(recv) != MRBBC_CLS) no_method("ancestors", recv);
  for (c = cls_of(recv); c != NULL; c = c->super) {
    if (c == builtin_cls(BC_NUMERIC) || c == builtin_cls(BC_STRING) || c == builtin_cls(BC_ARRAY) ||
        c == builtin_cls(BC_HASH) || c == builtin_cls(BC_RANGE) || c == builtin_cls(BC_STRUCT))
      mrbbc_raise("NotImplementedError", "ancestors of this builtin class is not lowered yet");
    if (c == object_cls()) has_object = 1;
  }
  if (has_object) (void)kernel_module();
  (void)basic_object_cls();
  mro = mro_of(cls_of(recv), &n);
  out = new_ary_value(n + has_object);
  for (i = 0; i < n; i++) ary_of(&out)->items[ary_of(&out)->len++] = ptr_value(MRBBC_CLS, mro[i]);
  if (has_object) ary_of(&out)->items[ary_of(&out)->len++] = ptr_value(MRBBC_CLS, basic_cls);
  free(mro);
  return out;
}

/* Encoding objects: one per encoding (ASCII_8BIT is BINARY too), each an instance of Encoding with its name in @name. They are
 * the values of the Encoding constants, so the class roots them. */
static MV enc_objects[3];
static void init_encodings(MClass *c) {
  static const char *const names[3] = {"UTF-8", "ASCII-8BIT", "US-ASCII"};
  static const char *const consts[3] = {"UTF_8", "ASCII_8BIT", "US_ASCII"};
  MV roots[3], cls;
  MrbbcGCFrame frame;
  int k;
  mrbbc_gc_enter(&frame, roots, 3);
  set_obj(&cls, MRBBC_CLS, c);
  for (k = 0; k < 3; k++) {
    MObj *o = gc_alloc(GC_OBJ, sizeof *o);
    o->cls = c;
    o->ivars = NULL;
    o->sdefs = NULL;
    set_obj(&roots[0], MRBBC_OBJ, o);
    roots[1] = nil_value();
    mrbbc_str_new(&roots[1], names[k], (long)strlen(names[k]));
    mrbbc_setiv(&roots[0], "@name", &roots[1]);
    enc_objects[k] = roots[0];
    mrbbc_setconst(&cls, consts[k], &roots[0]);
    if (k == 1) mrbbc_setconst(&cls, "BINARY", &roots[0]);
  }
  mrbbc_gc_leave(&frame);
}

/* An Encoding object (one of the builtin Encoding class's instances). */
static int is_encoding_object(const MV *v) {
  return tag_of(v) == MRBBC_OBJ && obj_of(v)->cls == builtin_cls(BC_ENCODING);
}

RT_SHARED MClass *builtin_cls(int k) {
  static const char *const names[BC_COUNT] = {"Integer", "Numeric", "NilClass", "TrueClass", "FalseClass", "String",
                                               "Array",   "Hash",    "Symbol",  "Proc",       "Class",      "Module",
                                               "Regexp",  "MatchData", "Range", "Exception", "StandardError", "RuntimeError", "ArgumentError",
                                               "TypeError", "SystemCallError", "Struct", "Encoding", "NameError", "NoMethodError", "ZeroDivisionError",
                                               "IndexError", "EncodingError", "Encoding::UndefinedConversionError",
                                               "Encoding::InvalidByteSequenceError", "Encoding::CompatibilityError", "Float",
                                               "Math::DomainError", "Method", "Fiber", "FiberError", "Complex", "LocalJumpError",
                                               "Data", "FrozenError", "Set", "Thread::Mutex", "Monitor",
                                                "MonitorMixin", "ThreadError", "UncaughtThrowError",
                                                "Thread::Backtrace::Location", "Random", "Enumerator::Lazy", "Time",
                                                "NoMatchingPatternError"};
  MClass *sup, *c;
  if (bcls[k] != NULL) return bcls[k];
  sup = k == BC_INTEGER || k == BC_FLOAT || k == BC_COMPLEX ? builtin_cls(BC_NUMERIC) : k == BC_CLASS ? builtin_cls(BC_MODULE) : object_cls();
  if (k == BC_STANDARD_ERROR) sup = builtin_cls(BC_EXCEPTION);
  if (k == BC_RUNTIME_ERROR || k == BC_ARGUMENT_ERROR || k == BC_TYPE_ERROR || k == BC_SYSTEM_CALL_ERROR ||
      k == BC_NAME_ERROR || k == BC_ZERO_DIVISION_ERROR || k == BC_INDEX_ERROR || k == BC_FIBER_ERROR ||
      k == BC_LOCAL_JUMP_ERROR || k == BC_THREAD_ERROR)
    sup = builtin_cls(BC_STANDARD_ERROR);
  if (k == BC_MONITOR_MIXIN) sup = NULL;
  if (k == BC_NO_METHOD_ERROR) sup = builtin_cls(BC_NAME_ERROR);
  if (k == BC_FROZEN_ERROR) sup = builtin_cls(BC_RUNTIME_ERROR);
  if (k == BC_MATH_DOMAIN_ERROR || k == BC_UNCAUGHT_THROW_ERROR) sup = builtin_cls(BC_ARGUMENT_ERROR);
  /* case/in's error (MATCHERR), as mruby's */
  if (k == BC_NO_MATCHING_PATTERN_ERROR) sup = builtin_cls(BC_STANDARD_ERROR);
  if (k == BC_ENCODING_ERROR) sup = builtin_cls(BC_STANDARD_ERROR);
  if (k == BC_ENC_UNDEF || k == BC_ENC_INVALID || k == BC_ENC_COMPAT) sup = builtin_cls(BC_ENCODING_ERROR);
  c = gc_alloc(GC_CLS, sizeof *c);
  c->key = c->name = names[k];
  c->super = sup;
  meth_epoch++;
  if (k == BC_MONITOR_MIXIN) c->is_module = 1;
  bcls[k] = c;
  if (k == BC_ENCODING) init_encodings(c);
  return c;
}

/* the superclass mruby gives a class: Object's is BasicObject, and BasicObject has none */
static MClass *super_cls(MClass *c) {
  if (c == object_cls()) return basic_object_cls();
  return c->super;
}

/* the class Object#class gives a value: a program object's class, Class or Module for a class value (by is_module), and the
 * builtin class of the other tags. NULL for a foreign value. */
static MClass *class_of_value(const MV *v) {
  switch (tag_of(v)) {
    case MRBBC_OBJ: return obj_of(v)->cls;
    case MRBBC_CLS: return builtin_cls(cls_of(v)->is_module ? BC_MODULE : BC_CLASS);
    case MRBBC_NIL: return builtin_cls(BC_NIL);
    case MRBBC_TRUE: return builtin_cls(BC_TRUE);
    case MRBBC_FALSE: return builtin_cls(BC_FALSE);
    case MRBBC_INT: return builtin_cls(BC_INTEGER);
    case MRBBC_BIG: return builtin_cls(BC_INTEGER);
    case MRBBC_FLT: return builtin_cls(BC_FLOAT);
    case MRBBC_STR: return builtin_cls(BC_STRING);
    case MRBBC_ARY: return builtin_cls(BC_ARRAY);
    case MRBBC_HASH: return builtin_cls(BC_HASH);
    case MRBBC_SYM: return builtin_cls(BC_SYMBOL);
    case MRBBC_BLK: return builtin_cls(clo_of(v)->meth ? BC_METHOD : BC_PROC);
    case MRBBC_REGEXP: return builtin_cls(BC_REGEXP);
    case MRBBC_MATCH: return builtin_cls(BC_MATCH);
    case MRBBC_RANGE: return builtin_cls(BC_RANGE);
    case MRBBC_CPX: return builtin_cls(BC_COMPLEX);
    case MRBBC_TIME: return builtin_cls(BC_TIME);
    default: return NULL;
  }
}

/* String#to_f: the longest prefix CRuby reads (leading whitespace, a sign, decimal digits with single underscores between
 * them, a fraction, an exponent), converted by strtod; no prefix is 0.0. Hexadecimal, inf and nan are not read, as in CRuby. */
static double str_to_f(const MStr *s) {
  char buf[512];
  long i = 0, n = 0, end = s->len;
  int digits = 0;
#define TO_F_PUT(ch) do { if (n < (long)sizeof buf - 1) buf[n++] = (ch); } while (0)
#define TO_F_DIGITS() do { \
    while (i < end) { \
      if (s->p[i] >= '0' && s->p[i] <= '9') { TO_F_PUT(s->p[i]); i++; digits++; } \
      else if (s->p[i] == '_' && i > 0 && s->p[i - 1] >= '0' && s->p[i - 1] <= '9' && i + 1 < end && s->p[i + 1] >= '0' && \
               s->p[i + 1] <= '9') i++; \
      else break; \
    } } while (0)
  while (i < end && awk_space(s->p[i])) i++;
  if (i < end && (s->p[i] == '+' || s->p[i] == '-')) { TO_F_PUT(s->p[i]); i++; }
  TO_F_DIGITS();
  if (i + 1 < end && s->p[i] == '.' && s->p[i + 1] >= '0' && s->p[i + 1] <= '9') {
    TO_F_PUT('.');
    i++;
    TO_F_DIGITS();
  }
  if (digits && i + 1 < end && (s->p[i] == 'e' || s->p[i] == 'E')) {
    long save_i = i, save_n = n;
    int before = digits;
    TO_F_PUT('e');
    i++;
    if (i < end && (s->p[i] == '+' || s->p[i] == '-')) { TO_F_PUT(s->p[i]); i++; }
    TO_F_DIGITS();
    if (digits == before) { i = save_i; n = save_n; }
  }
#undef TO_F_DIGITS
#undef TO_F_PUT
  buf[n] = '\0';
  return digits ? strtod(buf, NULL) : 0.0;
}

static void send0_more(MV *dst, const MV *recv, int m);
void mrbbc_send0(MV *dst, const MV *recv, int m) {
#ifdef MRBBC_USED_SEND0
  BUILTIN_USED(MRBBC_USED_SEND0, "mrbbc_send0", m);
#endif
  MV r;
  if (tag_of(recv) == MRBBC_CPX && cpx_send0(dst, recv, m)) return;
  if (tag_of(recv) == MRBBC_TIME && time_send0(dst, recv, m)) return;
  if (tag_of(recv) == MRBBC_OBJ && is_set(recv) && set_send0(dst, recv, m)) return;
  if (m >= MRBBC_M_CHR) {
    send0_more(dst, recv, m);
    return;
  }
  switch (m) {
    case MRBBC_M_RANGE_BEGIN:
    case MRBBC_M_RANGE_END:
    case MRBBC_M_RANGE_EXCLUDE: {
      const MRange *range;
      if (tag_of(recv) != MRBBC_RANGE) no_method(m == MRBBC_M_RANGE_BEGIN ? "begin" : m == MRBBC_M_RANGE_END ? "end" : "exclude_end?", recv);
      range = (const MRange *)ptr_of(recv);
      r = m == MRBBC_M_RANGE_BEGIN ? range->first : m == MRBBC_M_RANGE_END ? range->last : bool_value(range->exclude);
      break;
    }
    case MRBBC_M_NAME:
      /* Method#name: the name, a Symbol */
      if (tag_of(recv) == MRBBC_BLK && clo_of(recv)->meth) {
        r = sym_value(intern(clo_of(recv)->mname));
        break;
      }
      /* an Encoding object's name (its @name); otherwise this mruby (4.0) defines no Module#name, so every other receiver
       * raises NoMethodError, as it does */
      if (is_encoding_object(recv)) {
        mrbbc_getiv(&r, recv, "@name");
        break;
      }
      /* Module#name (a class or a module): its name, frozen, as CRuby 4.0 gives it; nil for a Struct class no constant has
       * named yet. Every other receiver raises NoMethodError. */
      if (tag_of(recv) == MRBBC_CLS) {
        MClass *c = cls_of(recv);
        if (c->anon || c->name == NULL) {
          r = nil_value();
          break;
        }
        r = new_str_value(c->name, (long)strlen(c->name));
        HDR(ptr_of(&r))->frozen = 1;
        break;
      }
      no_method("name", recv);
      break;
    case MRBBC_M_SUPERCLASS:
      if (tag_of(recv) != MRBBC_CLS || cls_of(recv)->is_module) no_method("superclass", recv);
      if (super_cls(cls_of(recv)) == NULL) r = nil_value();
      else set_obj(&r, MRBBC_CLS, super_cls(cls_of(recv)));
      break;
    case MRBBC_M_CLASS: {
      MClass *c = class_of_value(recv);
      if (c == NULL) mrbbc_raise("NotImplementedError", "class of this value is not lowered yet");
      set_obj(&r, MRBBC_CLS, c);
      break;
    }
    case MRBBC_M_NIL_P:
      r = bool_value(tag_of(recv) == MRBBC_NIL);
      break;
    case MRBBC_M_EMPTY_P:
      switch (tag_of(recv)) {
        case MRBBC_STR: r = bool_value(str_of(recv)->len == 0); break;
        case MRBBC_ARY: r = bool_value(ary_of(recv)->len == 0); break;
        case MRBBC_HASH: r = bool_value(hash_of(recv)->len == 0); break;
        case MRBBC_SYM: r = bool_value(sym_of(recv)[0] == '\0'); break;
        default: no_method("empty?", recv);
      }
      break;
    case MRBBC_M_TO_SYM:
    case MRBBC_M_INTERN:
      if (tag_of(recv) == MRBBC_SYM) r = *recv;
      else if (tag_of(recv) == MRBBC_STR) mrbbc_intern(&r, recv);
      else no_method(m == MRBBC_M_TO_SYM ? "to_sym" : "intern", recv);
      break;
    case MRBBC_M_FROZEN:
      r = bool_value(value_frozen(recv));
      break;
    case MRBBC_M_FREEZE:
      if (!value_frozen(recv)) HDR(ptr_of(recv))->frozen = 1;
      r = *recv;
      break;
    case MRBBC_M_TO_S:
      if (is_encoding_object(recv)) {
        mrbbc_getiv(&r, recv, "@name");
        break;
      }
      switch (tag_of(recv)) {
        case MRBBC_STR: r = *recv; break;
        case MRBBC_NIL: r = new_str_value("", 0); break;
        case MRBBC_TRUE: r = new_str_value("true", 4); break;
        case MRBBC_FALSE: r = new_str_value("false", 5); break;
        case MRBBC_FLT: {
          char h[96];
          flo_format(h, flt_of(recv));
          r = new_str_value(h, (long)strlen(h));
          break;
        }
        case MRBBC_SYM: r = new_str_value(sym_of(recv), (long)strlen(sym_of(recv))); break;
        case MRBBC_CLS: r = new_str_value(cls_of(recv)->name, (long)strlen(cls_of(recv)->name)); break;
        case MRBBC_OBJ: {
          /* the main object's to_s is "main"; else the program's to_s (the default one prints an address, not lowered) */
          int id;
          MV out;
          if (is_main_object(recv)) {
            r = new_str_value("main", 4);
            break;
          }
          id = user_method(recv, "to_s", 0);
          if (id < 0 && is_uri_object(recv)) {
            r = uri_to_s_value(recv);
            break;
          }
          if (id < 0 && status_obj(recv)) {
            Buf b = BUF_INIT;
            status_text(&b, recv, 0);
            r = new_str_value(b.p ? b.p : "", (long)b.n);
            buf_release(&b);
            break;
          }
          if (id < 0 && (obj_of(recv)->cls->is_struct || obj_of(recv)->cls->is_data)) {
            Buf b = BUF_INIT;
            if (obj_of(recv)->cls->is_data) data_inspect(&b, recv);
            else struct_inspect(&b, recv);
            r = new_str_value(b.p ? b.p : "", (long)b.n);
            buf_release(&b);
            break;
          }
          if (id < 0 && exception_value(recv)) {
            /* Exception#to_s: the mesg, or the class's name without one */
            mrbbc_getiv(&r, recv, "mesg");
            if (tag_of(&r) == MRBBC_NIL) r = new_str_value(obj_of(recv)->cls->name, (long)strlen(obj_of(recv)->cls->name));
            break;
          }
          if (id < 0) {
            char msg[256];
            snprintf(msg, sizeof msg, "to_s of an instance of %.150s is not lowered yet", obj_of(recv)->cls->name);
            mrbbc_raise("NotImplementedError", msg);
          }
          call_user(&out, id, recv, NULL);
          r = out;
          break;
        }
        case MRBBC_INT: {
          char h[32];
          int n = snprintf(h, sizeof h, "%lld", (long long)int_of(recv));
          r = new_str_value(h, n);
          break;
        }
        default: {  /* Array#to_s is inspect */
          Buf b = BUF_INIT;
          inspect_value(&b, recv);
          r = new_str_value(b.p, (long)b.n);
          buf_release(&b);
          break;
        }
      }
      break;
    case MRBBC_M_BINARY:
      if (tag_of(recv) != MRBBC_STR) no_method("b", recv);
      /* a fresh, unfrozen copy of the bytes, tagged BINARY (ASCII-8BIT), as String#b makes it */
      r = new_str_value(str_of(recv)->p, str_of(recv)->len);
      str_of(&r)->enc = MRBBC_ENC_BINARY;
      break;
    case MRBBC_M_BYTESIZE:
      if (tag_of(recv) == MRBBC_STR) r = int_value(str_of(recv)->len);
      else no_method("bytesize", recv);
      break;
    case MRBBC_M_MESSAGE:
      /* the mesg, else the class's name (raise Klass, Klass.new). A program's to_s is not called: CRuby's message calls it,
       * mruby's does not, and the lowering does not choose between them here */
      if (tag_of(recv) != MRBBC_OBJ) no_method("message", recv);
      mrbbc_getiv(dst, recv, "mesg");
      if (tag_of(dst) == MRBBC_NIL && exception_value(recv)) {
        const char *cn = obj_of(recv)->cls->name;
        *dst = new_str_value(cn, (long)strlen(cn));
      }
      return;
    case MRBBC_M_SIZE:
    case MRBBC_M_LENGTH:
      if (tag_of(recv) == MRBBC_STR) r = int_value(str_of(recv)->len);
      else if (tag_of(recv) == MRBBC_ARY) r = int_value(ary_of(recv)->len);
      else if (tag_of(recv) == MRBBC_HASH) r = int_value(hash_of(recv)->len);
      else if (tag_of(recv) == MRBBC_SYM) r = int_value((int64_t)strlen(sym_of(recv)));
      else if (m == MRBBC_M_SIZE && tag_of(recv) == MRBBC_INT) r = int_value(8);  /* sizeof(mrb_int) */
      else if (m == MRBBC_M_SIZE && stat_obj_p(recv)) stat_read(&r, recv, "size");  /* File::Stat#size */
      else no_method(m == MRBBC_M_SIZE ? "size" : "length", recv);
      break;
    case MRBBC_M_NOT:
      r = bool_value(tag_of(recv) == MRBBC_NIL || tag_of(recv) == MRBBC_FALSE);
      break;
    case MRBBC_M_INSPECT: {
      Buf b = BUF_INIT;
      inspect_value(&b, recv);
      r = new_str_value(b.p ? b.p : "", (long)b.n);
      buf_release(&b);
      break;
    }
    case MRBBC_M_INVERT:
      /* Integer#~ (the bitwise complement); no other receiver of the program's lowering answers it */
      if (tag_of(recv) == MRBBC_BIG) {
        /* ~x is -x - 1 */
        MV zero = int_value(0), one = int_value(1);
        MV neg;
        int mark;
        big_binop(MRBBC_OP_SUB, &neg, &zero, recv);
        mark = gc_protect(&neg);
        big_binop(MRBBC_OP_SUB, &r, &neg, &one);
        gc_unprotect(mark);
        break;
      }
      if (tag_of(recv) != MRBBC_INT) no_method("~", recv);
      r = int_value(~int_of(recv));
      break;
    case MRBBC_M_ABS:
      /* Integer#abs and Float#abs; a negative Bignum and the least Integer (whose magnitude is past int64) negate as Bignums */
      if (tag_of(recv) == MRBBC_BIG || (tag_of(recv) == MRBBC_INT && int_of(recv) == INT64_MIN)) {
        MV zero = int_value(0);
        if (tag_of(recv) == MRBBC_BIG && big_double_mv(recv) > 0) r = *recv;
        else big_binop(MRBBC_OP_SUB, &r, &zero, recv);
      } else if (tag_of(recv) == MRBBC_INT) {
        int64_t i = int_of(recv);
        r = int_value(i < 0 ? -i : i);
      } else if (tag_of(recv) == MRBBC_FLT) {
        r = flt_value(fabs(flt_of(recv)));
      } else {
        no_method("abs", recv);
      }
      break;
    case MRBBC_M_EVEN_P:
    case MRBBC_M_ODD_P:
      /* Integer#even? and odd? (an Integer only; a Float has neither) */
      if (tag_of(recv) != MRBBC_INT) no_method(m == MRBBC_M_EVEN_P ? "even?" : "odd?", recv);
      r = bool_value(((int_of(recv) % 2) == 0) == (m == MRBBC_M_EVEN_P));
      break;
    case MRBBC_M_UNIQ:
      /* Array#uniq without a block: each element kept at its first eql? occurrence (CRuby's hash and eql?: 1 and 1.0 are
       * two, and a program's eql? and hash are honored) */
      if (tag_of(recv) != MRBBC_ARY) no_method("uniq", recv);
      ary_uniq_by(&r, recv, NULL, 0);
      break;
    case MRBBC_M_TALLY: {
      /* Array#tally: a Hash from each element to the count of its occurrences, in order of first appearance */
      MV roots[4];
      MrbbcGCFrame tframe;
      long i, idx;
      if (tag_of(recv) != MRBBC_ARY) no_method("tally", recv);
      mrbbc_gc_enter(&tframe, roots, 4);
      roots[0] = *recv;
      mrbbc_hash_new(&roots[1], 0);
      for (i = 0; i < ary_of(&roots[0])->len; i++) {
        roots[2] = ary_of(&roots[0])->items[i];
        idx = hash_index(hash_of(&roots[1]), &roots[2]);
        if (idx < 0) {
          roots[3] = int_value(1);
        } else {
          roots[3] = int_value(int_of(&hash_of(&roots[1])->vals[idx]) + 1);
        }
        mrbbc_hash_set(&roots[1], &roots[2], &roots[3]);
      }
      r = roots[1];
      mrbbc_gc_leave(&tframe);
      break;
    }
    case MRBBC_M_SORT: {
      /* Array#sort without a block: Integers and Floats compare as numbers, Strings bytewise, Arrays element by element
       * (<=>); any other pair (or a mix of a String with a number) is an ArgumentError, as CRuby's comparison failure. A
       * stable insertion sort of a copy. Hash#sort is the sort of its [key, value] pairs. */
      MV out, src;
      long i, j;
      int mark;
      if (tag_of(recv) != MRBBC_ARY && tag_of(recv) != MRBBC_HASH) no_method("sort", recv);
      src = enum_elements(recv, "sort");
      mark = gc_protect(&src);
      out = new_ary_value(0);
      gc_unprotect(mark);
      if (tag_of(recv) == MRBBC_HASH) out = src;
      else for (i = 0; i < ary_of(recv)->len; i++) mrbbc_ary_push(&out, &ary_of(recv)->items[i]);
      for (i = 1; i < ary_of(&out)->len; i++) {
        MV key = ary_of(&out)->items[i];
        j = i;
        while (j > 0) {
          MV prev = ary_of(&out)->items[j - 1];
          int gt;
          if ((tag_of(&prev) == MRBBC_INT || tag_of(&prev) == MRBBC_FLT) && (tag_of(&key) == MRBBC_INT || tag_of(&key) == MRBBC_FLT)) {
            double pa = tag_of(&prev) == MRBBC_INT ? (double)int_of(&prev) : flt_of(&prev);
            double pb = tag_of(&key) == MRBBC_INT ? (double)int_of(&key) : flt_of(&key);
            gt = pa > pb;
          } else if (tag_of(&prev) == MRBBC_STR && tag_of(&key) == MRBBC_STR) {
            const MStr *sa = str_of(&prev), *sb = str_of(&key);
            long common = sa->len < sb->len ? sa->len : sb->len;
            int c = memcmp(sa->p, sb->p, (size_t)common);
            gt = c > 0 || (c == 0 && sa->len > sb->len);
          } else if (tag_of(&prev) == MRBBC_ARY && tag_of(&key) == MRBBC_ARY) {
            int c = ary_spaceship(&prev, &key);
            if (c == 2) mrbbc_raise("ArgumentError", "comparison of Array with Array failed");
            gt = c > 0;
          } else if (tag_of(&prev) == MRBBC_SYM && tag_of(&key) == MRBBC_SYM) {
            gt = strcmp(sym_of(&prev), sym_of(&key)) > 0;  /* Symbol#<=>: their names, bytewise */
          } else if (tag_of(&prev) == MRBBC_TIME && tag_of(&key) == MRBBC_TIME) {
            gt = time_key_cmp(&prev, &key) > 0;
          } else {
            char message[160];
            snprintf(message, sizeof message, "comparison of %s with %s failed", class_name(&prev), class_name(&key));
            mrbbc_raise("ArgumentError", message);
            gt = 0;
          }
          if (!gt) break;
          ary_of(&out)->items[j] = ary_of(&out)->items[j - 1];
          j--;
        }
        ary_of(&out)->items[j] = key;
      }
      r = out;
      break;
    }
    case MRBBC_M_KEYS:
    case MRBBC_M_VALUES: {
      /* Hash#keys and Hash#values: a new Array of the keys (or the values) in insertion order */
      MV out = new_ary_value(0);
      long i;
      if (tag_of(recv) != MRBBC_HASH) no_method(m == MRBBC_M_KEYS ? "keys" : "values", recv);
      for (i = 0; i < hash_of(recv)->len; i++) {
        MV item = m == MRBBC_M_KEYS ? hash_of(recv)->keys[i] : hash_of(recv)->vals[i];
        mrbbc_ary_push(&out, &item);
      }
      r = out;
      break;
    }
    case MRBBC_M_SHIFT:
      /* Array#shift (no argument): the first element, which is removed (nil for an empty Array); the others move down */
      if (tag_of(recv) != MRBBC_ARY) no_method("shift", recv);
      if (ary_of(recv)->len == 0) {
        r = nil_value();
      } else {
        MAry *a = ary_of(recv);
        r = a->items[0];
        memmove(a->items, a->items + 1, (size_t)(a->len - 1) * sizeof a->items[0]);
        a->len--;
      }
      break;
    case MRBBC_M_CLEAR:
      /* Array#clear and Hash#clear: empty, and the receiver is the result */
      if (tag_of(recv) == MRBBC_ARY) ary_of(recv)->len = 0;
      else if (tag_of(recv) == MRBBC_HASH) {
        hash_of(recv)->len = 0;
        hash_dirty(hash_of(recv));
      }
      else no_method("clear", recv);
      r = *recv;
      break;
    case MRBBC_M_TRUNCATE:
      /* Float#truncate (toward zero, as to_i; a FloatDomainError for NaN and the infinities) and Integer#truncate (itself) */
      if (tag_of(recv) == MRBBC_FLT) r = flo_to_int(flt_of(recv));
      else if (tag_of(recv) == MRBBC_INT) r = *recv;
      else no_method("truncate", recv);
      break;
    case MRBBC_M_NAN_P:
      /* Float#nan? only (Integer has no nan? in CRuby) */
      if (tag_of(recv) == MRBBC_FLT) r = bool_value(isnan(flt_of(recv)));
      else no_method("nan?", recv);
      break;
    case MRBBC_M_UMINUS:
      if (tag_of(recv) == MRBBC_STR) {
        r = value_frozen(recv) ? *recv : new_str_enc(str_of(recv)->enc, str_of(recv)->p, str_of(recv)->len);
        HDR(ptr_of(&r))->frozen = 1;
        break;
      }
      /* -x for an Integer and a Float; the most negative int64 and a Bignum are 0 - x (a Bignum result) */
      if (tag_of(recv) == MRBBC_INT && int_of(recv) != INT64_MIN) {
        r = int_value(-int_of(recv));
      } else if (tag_of(recv) == MRBBC_INT || tag_of(recv) == MRBBC_BIG) {
        MV zero = int_value(0);
        big_binop(MRBBC_OP_SUB, &r, &zero, recv);
      } else if (tag_of(recv) == MRBBC_FLT) r = flt_value(-flt_of(recv));
      else no_method("-@", recv);
      break;
    case MRBBC_M_INFINITE_P:
      /* Float#infinite?: 1, -1, or nil (an Integer is never infinite) */
      if (tag_of(recv) == MRBBC_FLT) {
        double f = flt_of(recv);
        r = isinf(f) ? int_value(f > 0 ? 1 : -1) : nil_value();
      } else if (tag_of(recv) == MRBBC_INT) {
        r = nil_value();
      } else no_method("infinite?", recv);
      break;
    case MRBBC_M_TO_F:
      /* Integer#to_f, Float#to_f (the Float itself) and String#to_f (str_to_f) */
      if (tag_of(recv) == MRBBC_INT) r = flt_value((double)int_of(recv));
      else if (tag_of(recv) == MRBBC_FLT) r = *recv;
      else if (tag_of(recv) == MRBBC_STR) r = flt_value(str_to_f(str_of(recv)));
      else if (tag_of(recv) == MRBBC_BIG) r = flt_value(big_double_mv(recv));
      else no_method("to_f", recv);
      break;
    case MRBBC_M_ZERO_P:
      /* Integer and Float only (Numeric#zero?) */
      if (tag_of(recv) == MRBBC_INT) r = bool_value(int_of(recv) == 0);
      else if (tag_of(recv) == MRBBC_FLT) r = bool_value(flt_of(recv) == 0);
      else no_method("zero?", recv);
      break;
    case MRBBC_M_POSITIVE_P:
    case MRBBC_M_NEGATIVE_P:
    case MRBBC_M_NONZERO_P: {
      /* Integer and Float only (mruby's Numeric methods; NaN is positive? and negative? false, and nonzero? itself) */
      const char *name = m == MRBBC_M_POSITIVE_P ? "positive?" : m == MRBBC_M_NEGATIVE_P ? "negative?" : "nonzero?";
      int truth;
      if (tag_of(recv) == MRBBC_INT) {
        int64_t i = int_of(recv);
        truth = m == MRBBC_M_POSITIVE_P ? i > 0 : m == MRBBC_M_NEGATIVE_P ? i < 0 : i != 0;
      } else if (tag_of(recv) == MRBBC_FLT) {
        double f = flt_of(recv);
        truth = m == MRBBC_M_POSITIVE_P ? f > 0 : m == MRBBC_M_NEGATIVE_P ? f < 0 : f != 0;
      } else {
        no_method(name, recv);
      }
      if (m == MRBBC_M_NONZERO_P) r = truth ? *recv : nil_value();
      else r = bool_value(truth);
      break;
    }
    case MRBBC_M_TO_A: {
      if (lazy_value(recv)) {
        lazy_force(dst, recv, -1, NULL, 0);
        return;
      }
      /* Array#to_a is the receiver. Hash#to_a is an Array of [key, value] pairs in the hash's order; the roots keep the hash
       * and the results across the allocations. Any other receiver is not lowered (a Range included). */
      MV roots[3];
      MrbbcGCFrame frame;
      long i;
      if (tag_of(recv) == MRBBC_ARY) {
        /* an Array that stands for an Enumerator (GCHdr.multi): its to_a is a plain Array of the same elements */
        if (HDR(ptr_of(recv))->multi) {
          long len = ary_of(recv)->len;
          MV copy = new_ary_value(len);
          for (i = 0; i < len; i++) mrbbc_ary_push(&copy, &ary_of(recv)->items[i]);
          r = copy;
          break;
        }
        r = *recv;
        break;
      }
      if (tag_of(recv) == MRBBC_RANGE) {
        /* Range#to_a of Integer bounds: the Integers in order (an endless Range is CRuby's RangeError); other bounds are not
         * lowered */
        const MRange *range = (const MRange *)ptr_of(recv);
        int64_t from, to, k;
        if (tag_of(&range->first) == MRBBC_INT && tag_of(&range->last) == MRBBC_NIL)
          mrbbc_raise("RangeError", "cannot convert endless range to an array");
        if (tag_of(&range->first) != MRBBC_INT || tag_of(&range->last) != MRBBC_INT)
          mrbbc_raise("NotImplementedError", "Range#to_a over non-Integer bounds is not lowered yet");
        from = int_of(&range->first);
        to = int_of(&range->last) - (range->exclude ? 1 : 0);
        if (to >= from && to - from >= (1LL << 24))
          mrbbc_raise("NotImplementedError", "Range#to_a over more than 2**24 values is not lowered yet");
        r = new_ary_value(to >= from ? (long)(to - from + 1) : 0);
        for (k = from; k <= to; k++) ary_of(&r)->items[ary_of(&r)->len++] = int_value(k);
        break;
      }
      if (tag_of(recv) != MRBBC_HASH) mrbbc_raise("NotImplementedError", "to_a is lowered for an Array, a Hash and an Integer Range only");
      mrbbc_gc_enter(&frame, roots, 3);
      roots[0] = *recv;
      mrbbc_ary_new(&roots[1], hash_of(&roots[0])->len);
      for (i = 0; i < hash_of(&roots[0])->len; i++) {
        mrbbc_ary_new(&roots[2], 2);
        mrbbc_ary_push(&roots[2], &hash_of(&roots[0])->keys[i]);
        mrbbc_ary_push(&roots[2], &hash_of(&roots[0])->vals[i]);
        mrbbc_ary_push(&roots[1], &roots[2]);
      }
      r = roots[1];
      mrbbc_gc_leave(&frame);
      break;
    }
    case MRBBC_M_VALID_ENCODING_P: {
      /* String#valid_encoding?: UTF-8 bytes are walked with the strict decoder (the same rules as scrub); US-ASCII needs
       * every byte below 128; ASCII-8BIT is always valid. */
      long i, n;
      int ok = 1;
      if (tag_of(recv) != MRBBC_STR) no_method("valid_encoding?", recv);
      n = str_of(recv)->len;
      if (str_of(recv)->enc == MRBBC_ENC_UTF8) {
        for (i = 0; i < n && ok;) {
          long span = utf8_span(str_of(recv)->p + i, n - i);
          if (span <= 0) ok = 0;
          else i += span;
        }
      } else if (str_of(recv)->enc == MRBBC_ENC_USASCII) {
        for (i = 0; i < n; i++) {
          if ((unsigned char)str_of(recv)->p[i] >= 0x80) {
            ok = 0;
            break;
          }
        }
      }
      r = bool_value(ok);
      break;
    }
    case MRBBC_M_ENCODING:
      /* String#encoding: the Encoding object of the string's tag */
      if (tag_of(recv) != MRBBC_STR) no_method("encoding", recv);
      builtin_cls(BC_ENCODING);  /* builds the Encoding objects on first use */
      if (str_of(recv)->enc == MRBBC_ENC_BINARY) r = enc_objects[1];
      else if (str_of(recv)->enc == MRBBC_ENC_USASCII) r = enc_objects[2];
      else r = enc_objects[0];
      break;
    case MRBBC_M_FIRST:
      if (lazy_value(recv)) {
        lazy_force(dst, recv, 1, NULL, 1);
        return;
      }
      if (tag_of(recv) != MRBBC_ARY) no_method("first", recv);
      r = ary_of(recv)->len ? ary_of(recv)->items[0] : nil_value();
      break;
    case MRBBC_M_ORD:
      /* the codepoint of the first byte (strings are bytes here); an empty string is an ArgumentError */
      if (tag_of(recv) != MRBBC_STR) no_method("ord", recv);
      if (str_of(recv)->len == 0) mrbbc_raise("ArgumentError", "empty string");
      r = int_value((unsigned char)str_of(recv)->p[0]);
      break;
    case MRBBC_M_MAX: {
      long i;
      if (tag_of(recv) != MRBBC_ARY) no_method("max", recv);
      r = ary_of(recv)->len ? ary_of(recv)->items[0] : nil_value();
      for (i = 1; i < ary_of(recv)->len; i++) {
        const MV *item = &ary_of(recv)->items[i];
        int greater;
        if (tag_of(item) == MRBBC_INT && tag_of(&r) == MRBBC_INT) greater = int_of(item) > int_of(&r);
        else if (is_num(item) && is_num(&r)) {
          double x = num_double(item), y = num_double(&r);
          if (isnan(x) || isnan(y)) mrbbc_raise("ArgumentError", "comparison of Float with Float failed");
          greater = x > y;
        } else if (tag_of(item) == MRBBC_STR && tag_of(&r) == MRBBC_STR) greater = str_order(item, &r) > 0;
        else if (tag_of(item) == MRBBC_SYM && tag_of(&r) == MRBBC_SYM) greater = strcmp(sym_of(item), sym_of(&r)) > 0;
        else if (tag_of(item) == MRBBC_TIME && tag_of(&r) == MRBBC_TIME) greater = time_key_cmp(item, &r) > 0;
        else mrbbc_raise("NotImplementedError", "Array#max comparison of these values is not lowered yet");
        if (greater) r = *item;
      }
      break;
    }
    case MRBBC_M_REVERSE: {
      /* Array#reverse: a new Array of the elements from the last, unfrozen; String#reverse: the characters reversed */
      int mark;
      long k;
      if (tag_of(recv) == MRBBC_STR) {
        r = str_reverse(recv);
        break;
      }
      if (tag_of(recv) != MRBBC_ARY) no_method("reverse", recv);
      r = new_ary_value(ary_of(recv)->len);
      mark = gc_protect(&r);
      for (k = ary_of(recv)->len - 1; k >= 0; k--) mrbbc_ary_push(&r, &ary_of(recv)->items[k]);
      gc_unprotect(mark);
      break;
    }
    case MRBBC_M_LAST:
      if (tag_of(recv) != MRBBC_ARY) no_method("last", recv);
      r = ary_of(recv)->len ? ary_of(recv)->items[ary_of(recv)->len - 1] : nil_value();
      break;
    case MRBBC_M_POP:
      if (tag_of(recv) != MRBBC_ARY) no_method("pop", recv);
      check_mutable(recv);
      r = ary_of(recv)->len ? ary_of(recv)->items[--ary_of(recv)->len] : nil_value();
      break;
    case MRBBC_M_TO_I:
      if (tag_of(recv) == MRBBC_INT || tag_of(recv) == MRBBC_BIG) {
        r = *recv;
      } else if (tag_of(recv) == MRBBC_NIL) {
        r = int_value(0); /* NilClass#to_i */
      } else if (tag_of(recv) == MRBBC_FLT) {
        r = flo_to_int(flt_of(recv));
      } else if (tag_of(recv) == MRBBC_STR) {
        str_to_i(&r, str_of(recv));
      } else if (status_obj(recv)) {
        r = int_value(status_raw(recv)); /* Process::Status#to_i: the wait status */
      } else {
        char msg[160];
        snprintf(msg, sizeof msg, "to_i of %s is not lowered yet", class_name(recv));
        mrbbc_raise("NotImplementedError", msg);
      }
      break;
    case MRBBC_M_OBJECT_ID:
      /* every value's identity word (integers by value, heap objects by address): stable for the same object */
      r = int_value((int64_t)mrbbc_obj_identity(recv));
      break;
    case MRBBC_M_DUP:
    case MRBBC_M_CLONE: {
      /* dup and clone (a shallow copy; clone keeps the frozen state, dup does not): immediates are themselves, as
       * mruby answers them; a program-defined initialize_copy runs on the copy */
      int clone = m == MRBBC_M_CLONE, mark;
      MV copy;
      if (tag_of(recv) == MRBBC_INT || tag_of(recv) == MRBBC_FLT || tag_of(recv) == MRBBC_SYM ||
          tag_of(recv) == MRBBC_NIL || tag_of(recv) == MRBBC_TRUE || tag_of(recv) == MRBBC_FALSE) {
        r = *recv;
        break;
      }
      if (tag_of(recv) != MRBBC_OBJ && tag_of(recv) != MRBBC_ARY && tag_of(recv) != MRBBC_STR &&
          tag_of(recv) != MRBBC_HASH) {
        char message[160];
        snprintf(message, sizeof message, "dup of %s is not lowered yet", class_name(recv));
        mrbbc_raise("NotImplementedError", message);
      }
      if (tag_of(recv) == MRBBC_STR) {
        copy = new_str_value(str_of(recv)->p, str_of(recv)->len);
        str_of(&copy)->enc = str_of(recv)->enc;  /* the copy keeps the encoding tag */
      } else if (tag_of(recv) == MRBBC_ARY) {
        long k;
        copy = new_ary_value(ary_of(recv)->len);
        mark = gc_protect(&copy);
        for (k = 0; k < ary_of(recv)->len; k++) mrbbc_ary_push(&copy, &ary_of(recv)->items[k]);
        gc_unprotect(mark);
      } else if (tag_of(recv) == MRBBC_HASH) {
        MHash *h = hash_of(recv), *n;
        long k;
        n = gc_alloc(GC_HASH, sizeof *n);
        n->len = h->len;
        n->dflt = h->dflt;
        n->dflt_val = h->dflt_val;
        n->has_dflt = h->has_dflt;
        n->cap = h->len;
        n->keys = alloc(sizeof(MV) * (size_t)(h->len ? h->len : 1));
        n->vals = alloc(sizeof(MV) * (size_t)(h->len ? h->len : 1));
        gc_grow(n, sizeof(MV) * (size_t)(h->len ? h->len : 1) * 2);
        for (k = 0; k < h->len; k++) {
          n->keys[k] = h->keys[k];
          n->vals[k] = h->vals[k];
        }
        set_obj(&copy, MRBBC_HASH, n);
      } else {
        MObj *o = gc_alloc(GC_OBJ, sizeof *o);
        MIvar *v;
        o->cls = obj_of(recv)->cls;
        o->ivars = NULL;
        o->sdefs = NULL;
        set_obj(&copy, MRBBC_OBJ, o);
        mark = gc_protect(&copy);
        for (v = obj_of(recv)->ivars; v != NULL; v = v->next) {
          MIvar *w = gc_alloc(GC_IVAR, sizeof *w);
          w->name = v->name;
          w->sym = v->sym;
          w->val = v->val;
          w->next = obj_of(&copy)->ivars;
          obj_of(&copy)->ivars = w;
        }
        gc_unprotect(mark);
      }
      if (clone && value_frozen(recv)) HDR(ptr_of(&copy))->frozen = 1;
      *dst = copy;
      {
        /* initialize_copy runs when the program defines it, as mruby's init_copy calls it */
        int id = user_method(&copy, "initialize_copy", 1);
        if (id >= 0) {
          MV ignored;
          call_user(&ignored, id, &copy, recv);
        }
      }
      /* dst already holds the copy; r is not initialized on this path. */
      return;
    }
    case MRBBC_M_JOIN:
      join_value(dst, recv);
      return;
    case MRBBC_M_SOURCE:
      if (tag_of(recv) != MRBBC_REGEXP) no_method("source", recv);
      r = new_str_value(rx_of(recv)->src, rx_of(recv)->srclen);
      break;
    case MRBBC_M_CAPTURES: {
      long k, n;
      MV item;
      int mark;
      if (tag_of(recv) != MRBBC_MATCH) no_method("captures", recv);
      n = match_of(recv)->n;
      r = new_ary_value(n - 1);
      mark = gc_protect(&r);
      for (k = 1; k < n; k++) {
        item = match_group(recv, k);
        mrbbc_ary_push(&r, &item);
      }
      gc_unprotect(mark);
      break;
    }
    case MRBBC_M_PRE_MATCH:
    case MRBBC_M_POST_MATCH: {
      const MMatch *x;
      const MStr *s;
      long from, to;
      if (tag_of(recv) != MRBBC_MATCH) no_method(m == MRBBC_M_PRE_MATCH ? "pre_match" : "post_match", recv);
      x = match_of(recv);
      s = str_of(&x->str);
      from = m == MRBBC_M_PRE_MATCH ? 0 : x->pos[1];
      to = m == MRBBC_M_PRE_MATCH ? x->pos[0] : s->len;
      r = new_str_enc(s->enc, s->p + from, to - from);
      break;
    }
    default: mrbbc_raise("RuntimeError", "unknown method code");
  }
  *dst = r;
}

/* recv.round(digits) (flo_round in mruby's numeric.c). An Integer's round is itself. A Float rounds half away from zero to
 * digits decimal places (a Float when there are more than 0, an Integer when there are none, or a Float when the Integer would
 * not fit 64 bits); a Float digits argument is truncated. dst may alias recv. */
/* half: 0 rounds a half away from zero (the default), 1 to the even neighbour, 2 toward zero */
static void round_impl(MV *dst, const MV *recv, long n, const MV *digits, int half) {
  MV self = *recv;
  int64_t nd = 0, i;
  double number, f;
  if (tag_of(recv) == MRBBC_TIME) {
    MV v[2];
    if (half) mrbbc_raise("ArgumentError", "unknown keyword: :half");
    v[0] = *recv;
    v[1] = n > 0 ? *digits : nil_value();
    mrbbc_time_send(dst, v, n > 0 ? 1 : 0, 0, "round");
    return;
  }
  if (n > 0) {
    if (tag_of(digits) == MRBBC_INT) {
      nd = int_of(digits);
    } else if (tag_of(digits) == MRBBC_FLT) {
      double t = flt_of(digits);
      if (!(t >= -9223372036854775808.0 && t < 9223372036854775808.0)) {
        mrbbc_raise("NotImplementedError", "round with digits out of range is not lowered yet");
      }
      nd = (int64_t)t;
    } else if (tag_of(digits) == MRBBC_NIL) {
      mrbbc_raise("TypeError", "nil cannot be converted to Integer");
    } else {
      mrbbc_raise("NotImplementedError", "round with a non-number argument is not lowered yet");
    }
  }
  if (tag_of(&self) == MRBBC_INT) {
    *dst = self;
    return;
  }
  if (tag_of(&self) != MRBBC_FLT) mrbbc_raise("NotImplementedError", "round of this value is not lowered yet");
  number = flt_of(&self);
  if (nd > 0 && (isinf(number) || isnan(number))) {
    *dst = self;
    return;
  }
  if (isnan(number)) mrbbc_raise("FloatDomainError", "NaN");
  if (isinf(number)) mrbbc_raise("FloatDomainError", number < 0 ? "-Infinity" : "Infinity");
  if (nd > DBL_DIG + 2) {
    *dst = self;
    return;
  }
  /* f = 10 ** |nd| (an infinite f stays infinite, so the loop stops there) */
  i = nd >= 0 ? nd : (nd < -400 ? 400 : -nd);
  f = 1.0;
  while (--i >= 0 && !isinf(f)) f = f * 10.0;
  if (isinf(f)) {
    if (nd < 0) number = 0;
  } else {
    double d;
    if (nd < 0) number /= f;
    else number *= f;
    /* a half rounds away from zero (as mruby's home-made round does), to even, or toward zero, by half */
    if (number != 0.0) {
      double m = fabs(number), frac;
      d = floor(m);
      frac = m - d;
      if (frac > 0.5 || (frac == 0.5 && (half == 0 || (half == 1 && fmod(d, 2.0) != 0.0)))) d += 1.0;
      number = number < 0.0 ? -d : d;
    }
    if (nd < 0) number *= f;
    else number /= f;
  }
  if (nd > 0) {
    if (!isfinite(number)) {
      *dst = self;
      return;
    }
    *dst = flt_value(number);
    return;
  }
  if (number >= -9223372036854775808.0 && number < 9223372036854775808.0) *dst = int_value((int64_t)number);
  else *dst = flt_value(number);
}
void mrbbc_round(MV *dst, const MV *recv, long n, const MV *digits) { round_impl(dst, recv, n, digits, 0); }
void mrbbc_round_half(MV *dst, const MV *recv, long n, const MV *digits, const MV *key, const MV *mode) {
  int half;
  char msg[160];
  if (tag_of(key) != MRBBC_SYM || strcmp(sym_of(key), "half") != 0) {
    Buf b = BUF_INIT;
    inspect_value(&b, key);
    snprintf(msg, sizeof msg, "unknown keyword: %.*s", (int)(b.n < 120 ? b.n : 120), b.p ? b.p : "");
    buf_release(&b);
    mrbbc_raise("ArgumentError", msg);
  }
  if (tag_of(mode) == MRBBC_NIL || (tag_of(mode) == MRBBC_SYM && strcmp(sym_of(mode), "up") == 0)) half = 0;
  else if (tag_of(mode) == MRBBC_SYM && strcmp(sym_of(mode), "even") == 0) half = 1;
  else if (tag_of(mode) == MRBBC_SYM && strcmp(sym_of(mode), "down") == 0) half = 2;
  else if (tag_of(mode) == MRBBC_SYM) {
    snprintf(msg, sizeof msg, "invalid rounding mode: %.100s", sym_of(mode));
    mrbbc_raise("ArgumentError", msg);
  } else {
    mrbbc_raise("NotImplementedError", "round with a rounding mode of this kind is not lowered yet");
  }
  round_impl(dst, recv, n, digits, half);
}

/* An index argument as mrb_as_int gives it (getbyte, byteslice, index): an Integer itself, a Float truncated toward zero
 * (a NaN or an infinity is a RangeError, a value past 64 bits too), and any other value a TypeError naming it. dst may
 * alias nothing: the value is a C long long. */
static long long str_to_index(const MV *v) {
  if (tag_of(v) == MRBBC_INT) return (long long)int_of(v);
  if (tag_of(v) == MRBBC_FLT) {
    double f = flt_of(v);
    char message[64];
    if (isnan(f)) mrbbc_raise("RangeError", "float NaN out of range");
    if (isinf(f)) {
      snprintf(message, sizeof message, "float %sInfinity out of range", f < 0 ? "-" : "");
      mrbbc_raise("RangeError", message);
    }
    if (!(f >= -9223372036854775808.0 && f < 9223372036854775808.0))
      mrbbc_raise("RangeError", "integer out of range");
    return (long long)(f > 0.0 ? floor(f) : ceil(f));
  }
  {
    char message[160];
    snprintf(message, sizeof message, "%s cannot be converted to Integer", type_text(v));
    mrbbc_raise("TypeError", message);
  }
}

/* memmem: the first byte offset of needle (length nlen) in haystack (length hlen) at or after from, or -1. */
static long str_search(const char *haystack, long hlen, const char *needle, long nlen, long from) {
  long k;
  if (nlen == 0) return from <= hlen ? from : -1;
  for (k = from; k + nlen <= hlen; k++) {
    if (memcmp(haystack + k, needle, (size_t)nlen) == 0) return k;
  }
  return -1;
}

/* The one-argument String (and Array) builtins (lower_send's str1): include?, delete_prefix, delete_suffix, partition,
 * rpartition, casecmp, casecmp?, equal? and getbyte. No program code runs in these (Array#include? uses ==, which calls
 * a program == only for an instance, as the operator does). */
/* The encoding named by an argument: a String (one of the three encodings, in any letter case, with the aliases BINARY and
 * ASCII) or an Encoding object. Any other name raises ArgumentError. */
static unsigned char encoding_arg(const MV *arg) {
  char name[32];
  long k, len;
  const char *text;
  MV n = nil_value(); /* function scope: arg may point at it */
  if (is_encoding_object(arg)) {
    mrbbc_getiv(&n, arg, "@name");
    arg = &n;
  }
  if (tag_of(arg) != MRBBC_STR) mrbbc_raise("TypeError", "no implicit conversion into String");
  len = str_of(arg)->len;
  text = str_of(arg)->p;
  if (len >= (long)sizeof name) mrbbc_raise("ArgumentError", "unknown encoding name");
  for (k = 0; k < len; k++) {
    unsigned char c = (unsigned char)text[k];
    name[k] = (char)(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
  }
  name[len] = '\0';
  if (strcmp(name, "UTF-8") == 0) return MRBBC_ENC_UTF8;
  if (strcmp(name, "ASCII-8BIT") == 0 || strcmp(name, "BINARY") == 0) return MRBBC_ENC_BINARY;
  if (strcmp(name, "US-ASCII") == 0 || strcmp(name, "ASCII") == 0) return MRBBC_ENC_USASCII;
  {
    char msg[80];
    snprintf(msg, sizeof msg, "unknown encoding name - %s", text);
    mrbbc_raise("ArgumentError", msg);
  }
  return MRBBC_ENC_UTF8;
}

/* The keyword option name (a Symbol key of the options hash), or nil when it is absent. */
static MV enc_option(const MV *opts, const char *name) {
  long i;
  if (opts == NULL || tag_of(opts) != MRBBC_HASH) return nil_value();
  for (i = 0; i < hash_of(opts)->len; i++) {
    const MV *key = &hash_of(opts)->keys[i];
    if (tag_of(key) == MRBBC_SYM && strcmp(sym_of(key), name) == 0) return hash_of(opts)->vals[i];
  }
  return nil_value();
}

/* invalid: and undef: take nil (the default: the bytes raise) or :replace. Any other value is an ArgumentError. */
static int enc_replace_option(const MV *opts, const char *name) {
  MV v = enc_option(opts, name);
  if (tag_of(&v) == MRBBC_NIL) return 0;
  if (tag_of(&v) == MRBBC_SYM && strcmp(sym_of(&v), "replace") == 0) return 1;
  {
    char msg[96];
    snprintf(msg, sizeof msg, "unknown value for %s", name);
    mrbbc_raise("ArgumentError", msg);
  }
  return 0;
}

/* The bytes of recv converted to `to`, into out. Converted without a transcoding table, so only these pairs are lowered:
 * the same encoding; UTF-8, BINARY and US-ASCII bytes into the ASCII range (a non-ASCII character is undefined in the
 * target); and BINARY or US-ASCII high bytes into UTF-8 (undefined in BINARY, invalid in US-ASCII). inv (invalid: :replace)
 * replaces each invalid UTF-8 sequence, and each invalid US-ASCII byte, with the target's replacement: U+FFFD into UTF-8, "?"
 * otherwise. undef (undef: :replace) replaces each undefined character or byte the same way. Without a replacement those
 * raise, as CRuby's do (with its own messages, which are not reproduced). */
/* The length of the maximal invalid subpart that starts at p (a lead byte or a byte that cannot start a sequence, and the
 * continuation bytes that a valid prefix of a sequence takes): the unit one replacement stands for. At least 1. */
static long utf8_subpart(const char *p, long n) {
  unsigned char lead = (unsigned char)p[0];
  long need = 1, k, len = 1;
  unsigned char lo = 0x80, hi = 0xBF;
  if (lead >= 0xC2 && lead <= 0xDF) need = 2;
  else if (lead >= 0xE0 && lead <= 0xEF) need = 3;
  else if (lead >= 0xF0 && lead <= 0xF4) need = 4;
  else return 1;
  /* the second byte's range rules out overlong forms, surrogates and code points past U+10FFFF */
  if (lead == 0xE0) lo = 0xA0;
  else if (lead == 0xED) hi = 0x9F;
  else if (lead == 0xF0) lo = 0x90;
  else if (lead == 0xF4) hi = 0x8F;
  for (k = 1; k < need && k < n; k++) {
    unsigned char c = (unsigned char)p[k];
    if (c < (k == 1 ? lo : 0x80) || c > (k == 1 ? hi : 0xBF)) break;
    len++;
  }
  return len;
}

/* The length of the UTF-8 sequence a lead byte starts (1 for a byte no sequence starts with). */
static long utf8_need(unsigned char lead) {
  if (lead >= 0xC2 && lead <= 0xDF) return 2;
  if (lead >= 0xE0 && lead <= 0xEF) return 3;
  if (lead >= 0xF0 && lead <= 0xF4) return 4;
  return 1;
}

/* The len bytes at s as String#dump shows them in a message (the escapes of \" \\ \n \r \t \f \v \b \a \e, \xHH for the other
 * bytes that are not printable ASCII), into dst. Each byte takes at most four characters, so dst holds up to 4 * len. */
static void bytes_dump(char *dst, size_t cap, const char *s, long len) {
  size_t o = 0;
  long k;
  for (k = 0; k < len; k++) {
    unsigned char c = (unsigned char)s[k];
    char tmp[8];
    switch (c) {
      case '"': case '\\': snprintf(tmp, sizeof tmp, "\\%c", c); break;
      case '\n': snprintf(tmp, sizeof tmp, "\\n"); break;
      case '\r': snprintf(tmp, sizeof tmp, "\\r"); break;
      case '\t': snprintf(tmp, sizeof tmp, "\\t"); break;
      case '\f': snprintf(tmp, sizeof tmp, "\\f"); break;
      case '\v': snprintf(tmp, sizeof tmp, "\\v"); break;
      case '\b': snprintf(tmp, sizeof tmp, "\\b"); break;
      case '\a': snprintf(tmp, sizeof tmp, "\\a"); break;
      case 033: snprintf(tmp, sizeof tmp, "\\e"); break;
      default:
        if (c >= 0x20 && c < 0x7F) snprintf(tmp, sizeof tmp, "%c", c);
        else snprintf(tmp, sizeof tmp, "\\x%02X", c);
    }
    if (o + strlen(tmp) + 1 > cap) break;
    memcpy(dst + o, tmp, strlen(tmp));
    o += strlen(tmp);
  }
  dst[o] = '\0';
}

/* The code point of a well-formed UTF-8 sequence of len bytes (utf8_span checked it). */
static unsigned long utf8_codepoint(const char *p, long len) {
  const unsigned char *u = (const unsigned char *)p;
  if (len == 2) return ((unsigned long)(u[0] & 0x1F) << 6) | (u[1] & 0x3F);
  if (len == 3) return ((unsigned long)(u[0] & 0x0F) << 12) | ((unsigned long)(u[1] & 0x3F) << 6) | (u[2] & 0x3F);
  if (len == 4) return ((unsigned long)(u[0] & 0x07) << 18) | ((unsigned long)(u[1] & 0x3F) << 12) |
                       ((unsigned long)(u[2] & 0x3F) << 6) | (u[3] & 0x3F);
  return u[0];
}

static void str_encode_buf(Buf *out, const MV *recv, unsigned char from, unsigned char to, int inv, int undef) {
  const char *p = str_of(recv)->p;
  long n = str_of(recv)->len, i = 0;
  MV scrubbed = nil_value(), nilv = nil_value();
  if (from == to) {
    if (from == MRBBC_ENC_UTF8 && inv) {
      /* the same encoding: its invalid sequences are replaced, one U+FFFD per maximal subpart */
      MV view = *recv;
      /* gc_protect's mark is 0 when nothing else is protected: whether view is protected is its own flag */
      int mark = 0, protect = str_of(recv)->enc != MRBBC_ENC_UTF8;
      if (protect) {
        view = new_str_enc(MRBBC_ENC_UTF8, p, n);
        mark = gc_protect(&view);
      }
      mrbbc_str_scrub(&scrubbed, &view, &nilv, 0);
      if (protect) gc_unprotect(mark);
      p = str_of(&scrubbed)->p;
      n = str_of(&scrubbed)->len;
    }
    if (n > 0) buf_put(out, p, (size_t)n);
    return;
  }
  while (i < n) {
    unsigned char c = (unsigned char)p[i];
    if (c < 0x80) {
      buf_put(out, p + i, 1);
      i++;
      continue;
    }
    if (from == MRBBC_ENC_UTF8) {
      long span = utf8_span(p + i, n - i);
      if (span < 0) {
        /* an invalid subpart: replaced by the target's replacement (the one "?" per subpart, as U+FFFD cannot be stored) */
        if (!inv) {
          /* CRuby's texts: a lone byte that no sequence starts with ("\xFF" on UTF-8); a lead byte whose sequence the string
           * ends inside (incomplete "\xE3\x81" on UTF-8); and a lead byte whose sequence the next byte breaks (the subpart
           * followed by that byte, dumped as String#dump would: "\xE3\x81" followed by "A" on UTF-8) */
          unsigned char b = (unsigned char)p[i];
          long len = utf8_subpart(p + i, n - i);
          char msg[96], bytes[40], next[16];
          if (b < 0xC2 || b > 0xF4) snprintf(msg, sizeof msg, "\"\\x%02X\" on UTF-8", b);
          else if (i + len == n && len < utf8_need(b)) {
            bytes_dump(bytes, sizeof bytes, p + i, len);
            snprintf(msg, sizeof msg, "incomplete \"%s\" on UTF-8", bytes);
          } else {
            bytes_dump(bytes, sizeof bytes, p + i, len);
            bytes_dump(next, sizeof next, p + i + len, 1);
            snprintf(msg, sizeof msg, "\"%s\" followed by \"%s\" on UTF-8", bytes, next);
          }
          mrbbc_raise("Encoding::InvalidByteSequenceError", msg);
        }
        buf_put(out, "?", 1);
        i += utf8_subpart(p + i, n - i);
        continue;
      }
      if (!undef) {
        /* CRuby's message: the code point, as U+XXXX (at least four hex digits), and the target's name */
        char msg[96];
        unsigned long cp = utf8_codepoint(p + i, span);
        snprintf(msg, sizeof msg, "U+%04lX from UTF-8 to %s", cp, enc_conv_name(to));
        mrbbc_raise("Encoding::UndefinedConversionError", msg);
      }
      buf_put(out, "?", 1);
      i += span;
      continue;
    }
    if (from == MRBBC_ENC_BINARY) {
      if (!undef) {
        /* the first byte, which has no conversion: to UTF-8 directly, or in the two steps CRuby takes to US-ASCII */
        char msg[160];
        if (to == MRBBC_ENC_UTF8) snprintf(msg, sizeof msg, "\"\\x%02X\" from ASCII-8BIT to UTF-8", (unsigned char)p[i]);
        else snprintf(msg, sizeof msg, "\"\\x%02X\" to UTF-8 in conversion from ASCII-8BIT to UTF-8 to %s",
                      (unsigned char)p[i], enc_conv_name(to));
        mrbbc_raise("Encoding::UndefinedConversionError", msg);
      }
      if (to == MRBBC_ENC_UTF8) buf_put(out, "\xef\xbf\xbd", 3);
      else buf_put(out, "?", 1);
      i++;
      continue;
    }
    /* US-ASCII high byte: invalid, not undefined (CRuby reports the first one, "\xC3" on US-ASCII) */
    if (!inv) {
      char msg[64];
      snprintf(msg, sizeof msg, "\"\\x%02X\" on US-ASCII", c);
      mrbbc_raise("Encoding::InvalidByteSequenceError", msg);
    }
    if (to == MRBBC_ENC_UTF8) buf_put(out, "\xef\xbf\xbd", 3);
    else buf_put(out, "?", 1);
    i++;
  }
}

/* Store the converted bytes in recv (the receiver is mutable, checked by the caller), with the encoding enc. */
static void str_store(MV *dst, MV *recv, const Buf *b, unsigned char enc) {
  mrbbc_str_resize(recv, (long)b->n);
  if (b->n > 0) memcpy(str_of(recv)->p, b->p, b->n);
  str_of(recv)->enc = enc;
  *dst = *recv;
}

/* encode(to, **opts) and encode!(to, **opts): the converted copy, or the receiver rewritten in place (encode!). opts may be
 * NULL (no options). */
void mrbbc_str_encode2(MV *dst, const MV *recv, const MV *to_arg, const MV *from_arg, const MV *opts, int bang) {
  Buf out = BUF_INIT;
  unsigned char from, to;
  int inv, undef;
  if (tag_of(recv) != MRBBC_STR) no_method(bang ? "encode!" : "encode", recv);
  if (bang) check_mutable(recv);
  to = (to_arg == NULL || tag_of(to_arg) == MRBBC_NIL) ? MRBBC_ENC_UTF8 : encoding_arg(to_arg);
  from = (from_arg == NULL || tag_of(from_arg) == MRBBC_NIL) ? str_of(recv)->enc : encoding_arg(from_arg);
  inv = enc_replace_option(opts, "invalid");
  undef = enc_replace_option(opts, "undef");
  str_encode_buf(&out, recv, from, to, inv, undef);
  if (bang) {
    str_store(dst, (MV *)recv, &out, to);
  } else {
    *dst = new_str_value(out.p ? out.p : "", (long)out.n);
    str_of(dst)->enc = to;
  }
  buf_release(&out);
}

void mrbbc_str_encode_opts(MV *dst, const MV *recv, const MV *arg, const MV *opts, int bang) {
  mrbbc_str_encode2(dst, recv, arg, NULL, opts, bang);
}

/* scrub! (the replacement as scrub takes it): the receiver's invalid UTF-8 replaced in place; it gives the receiver */
void mrbbc_str_scrub_bang(MV *dst, const MV *recv, const MV *replacement, long n) {
  Buf out = BUF_INIT;
  MV scrubbed = nil_value();
  if (tag_of(recv) != MRBBC_STR) no_method("scrub!", recv);
  check_mutable(recv);
  mrbbc_str_scrub(&scrubbed, recv, replacement, n);
  if (str_of(&scrubbed)->len > 0) buf_put(&out, str_of(&scrubbed)->p, (size_t)str_of(&scrubbed)->len);
  str_store(dst, (MV *)recv, &out, str_of(recv)->enc);
  buf_release(&out);
}

void mrbbc_str_one(MV *dst, const MV *recv, const MV *arg, int which) {
  if (which == MRBBC_S_FORCE_ENCODING) {
    /* force_encoding(name): retags the receiver's bytes in place (the bytes are not converted). */
    if (tag_of(recv) != MRBBC_STR) no_method("force_encoding", recv);
    check_mutable(recv);
    str_of(recv)->enc = encoding_arg(arg);
    *dst = *recv;
    return;
  }
  if (which == MRBBC_S_ENCODE || which == MRBBC_S_ENCODE_BANG) {
    mrbbc_str_encode_opts(dst, recv, arg, NULL, which == MRBBC_S_ENCODE_BANG);
    return;
  }
  if (which == MRBBC_S_EQUAL) {
    *dst = bool_value(same_value(recv, arg));
    return;
  }
  if (which == MRBBC_S_INCLUDE && is_set(recv)) {
    /* Set#include? (member?, ===): an element eql? to the argument */
    *dst = bool_value(set_member(recv, arg));
    return;
  }
  if (which == MRBBC_S_INCLUDE && tag_of(recv) == MRBBC_CLS) {
    /* Module#include?: the module is one the class (or module), a superclass or an included module includes */
    if (tag_of(arg) != MRBBC_CLS || !cls_of(arg)->is_module) {
      char msg[256];
      snprintf(msg, sizeof msg, "wrong argument type %s (expected Module)", tag_of(arg) == MRBBC_CLS ? "Class" : class_name(arg));
      mrbbc_raise("TypeError", msg);
    }
    *dst = bool_value(cls_of(recv) != cls_of(arg) && has_ancestor(cls_of(recv), cls_of(arg)));
    return;
  }
  if (which == MRBBC_S_INCLUDE && tag_of(recv) == MRBBC_HASH) {
    /* Hash#include?: key? (a key eql? to the argument) */
    *dst = bool_value(hash_index(hash_of(recv), arg) >= 0);
    return;
  }
  if (which == MRBBC_S_INCLUDE && tag_of(recv) == MRBBC_ARY) {
    long k;
    for (k = 0; k < ary_of(recv)->len; k++) {
      if (value_eq(&ary_of(recv)->items[k], arg)) {
        *dst = bool_value(1);
        return;
      }
    }
    *dst = bool_value(0);
    return;
  }
  if (which >= MRBBC_S_ANYBITS) {
    /* Integer#anybits?, allbits? and nobits? of an Integer mask; a Float or other mask is not lowered (mruby converts it) */
    const char *name = which == MRBBC_S_ANYBITS ? "anybits?" : which == MRBBC_S_ALLBITS ? "allbits?" : "nobits?";
    int64_t a, b;
    if (tag_of(recv) != MRBBC_INT) no_method(name, recv);
    if (tag_of(arg) != MRBBC_INT) mrbbc_raise("NotImplementedError", "a non-Integer mask of an Integer bit test is not lowered yet");
    a = int_of(recv);
    b = int_of(arg);
    *dst = bool_value(which == MRBBC_S_ANYBITS ? (a & b) != 0 : which == MRBBC_S_ALLBITS ? (a & b) == b : (a & b) == 0);
    return;
  }
  if (tag_of(recv) != MRBBC_STR) {
    no_method(which == MRBBC_S_INCLUDE ? "include?" :
              which == MRBBC_S_DEL_PREFIX ? "delete_prefix" :
              which == MRBBC_S_DEL_SUFFIX ? "delete_suffix" :
              which == MRBBC_S_DEL_PREFIX_BANG ? "delete_prefix!" :
              which == MRBBC_S_DEL_SUFFIX_BANG ? "delete_suffix!" :
              which == MRBBC_S_PARTITION ? "partition" :
              which == MRBBC_S_RPARTITION ? "rpartition" :
              which == MRBBC_S_CASECMP ? "casecmp" :
              which == MRBBC_S_CASECMP_P ? "casecmp?" : "getbyte", recv);
  }
  {
    const char *p = str_of(recv)->p;
    long len = str_of(recv)->len;
    if (which == MRBBC_S_INCLUDE || which == MRBBC_S_PARTITION || which == MRBBC_S_RPARTITION ||
        which == MRBBC_S_DEL_PREFIX || which == MRBBC_S_DEL_SUFFIX || which == MRBBC_S_DEL_PREFIX_BANG ||
        which == MRBBC_S_DEL_SUFFIX_BANG || which == MRBBC_S_CASECMP || which == MRBBC_S_CASECMP_P) {
      const char *q;
      long n;
      if (which == MRBBC_S_CASECMP || which == MRBBC_S_CASECMP_P) {
        long k = 0, common, order = 0;
        /* a non-String compares as nil (both forms), not a TypeError, as mruby answers it */
        if (tag_of(arg) != MRBBC_STR) {
          *dst = nil_value();
          return;
        }
        q = str_of(arg)->p;
        n = str_of(arg)->len;
        common = len < n ? len : n;
        for (; k < common; k++) {
          unsigned char a = (unsigned char)p[k], b = (unsigned char)q[k];
          if (a >= 'A' && a <= 'Z') a += (unsigned char)('a' - 'A');
          if (b >= 'A' && b <= 'Z') b += (unsigned char)('a' - 'A');
          if (a != b) {
            order = a < b ? -1 : 1;
            break;
          }
        }
        if (order == 0 && len != n) order = len < n ? -1 : 1;
        *dst = which == MRBBC_S_CASECMP_P ? bool_value(order == 0) : int_value(order);
        return;
      }
      if (tag_of(arg) != MRBBC_STR) {
        char message[160];
        snprintf(message, sizeof message, "%s cannot be converted to String", type_text(arg));
        mrbbc_raise("TypeError", message);
      }
      q = str_of(arg)->p;
      n = str_of(arg)->len;
      if (which == MRBBC_S_INCLUDE) {
        *dst = bool_value(str_search(p, len, q, n, 0) >= 0);
        return;
      }
      if (which == MRBBC_S_DEL_PREFIX) {
        *dst = (n <= len && memcmp(p, q, (size_t)n) == 0) ? new_str_enc(str_of(recv)->enc, p + n, len - n)
                                                          : new_str_enc(str_of(recv)->enc, p, len);
        return;
      }
      if (which == MRBBC_S_DEL_SUFFIX) {
        *dst = (n <= len && memcmp(p + len - n, q, (size_t)n) == 0) ? new_str_enc(str_of(recv)->enc, p, len - n)
                                                                    : new_str_enc(str_of(recv)->enc, p, len);
        return;
      }
      /* delete_prefix! checks the match first (nil on a frozen string with no match), delete_suffix! the frozen state:
       * asymmetric, as mruby orders them */
      if (which == MRBBC_S_DEL_PREFIX_BANG || which == MRBBC_S_DEL_SUFFIX_BANG) {
        int match = which == MRBBC_S_DEL_PREFIX_BANG ? (n <= len && memcmp(p, q, (size_t)n) == 0)
                                                     : (n <= len && memcmp(p + len - n, q, (size_t)n) == 0);
        if (which == MRBBC_S_DEL_SUFFIX_BANG) check_mutable(recv);
        if (!match) {
          *dst = nil_value();
          return;
        }
        if (which == MRBBC_S_DEL_PREFIX_BANG) check_mutable(recv);
        *dst = *recv;
        if (which == MRBBC_S_DEL_PREFIX_BANG && n > 0) memmove(str_of(dst)->p, str_of(dst)->p + n, (size_t)(len - n));
        mrbbc_str_resize(dst, len - n);
        return;
      }
      {
        /* partition and rpartition: the head, the separator and the tail (a missing separator leaves the whole string
         * in the head for partition, in the tail for rpartition, as mruby splits it) */
        long at = which == MRBBC_S_PARTITION ? str_search(p, len, q, n, 0) : -1, k;
        MV out, head, sep, tail;
        int mark;
        if (which == MRBBC_S_RPARTITION) {
          for (k = len - n; k >= 0; k--) {
            if (n == 0 || memcmp(p + k, q, (size_t)n) == 0) {
              at = k;
              break;
            }
          }
        }
        if (at < 0) {
          head = which == MRBBC_S_PARTITION ? new_str_enc(str_of(recv)->enc, p, len) : new_str_enc(str_of(recv)->enc, "", 0);
          mark = gc_protect(&head);
          sep = new_str_enc(str_of(recv)->enc, "", 0);
          gc_protect(&sep);
          tail = which == MRBBC_S_PARTITION ? new_str_enc(str_of(recv)->enc, "", 0) : new_str_enc(str_of(recv)->enc, p, len);
          gc_protect(&tail);
        } else {
          head = new_str_enc(str_of(recv)->enc, p, at);
          mark = gc_protect(&head);
          /* the separator is a copy of the argument, so it keeps the argument's tag (a missing one is the receiver's, empty) */
          sep = new_str_enc(str_of(arg)->enc, p + at, n);
          gc_protect(&sep);
          tail = new_str_enc(str_of(recv)->enc, p + at + n, len - at - n);
          gc_protect(&tail);
        }
        out = new_ary_value(3);
        gc_protect(&out);
        mrbbc_ary_push(&out, &head);
        mrbbc_ary_push(&out, &sep);
        mrbbc_ary_push(&out, &tail);
        gc_unprotect(mark);
        *dst = out;
        return;
      }
    }
    /* getbyte: the byte at the index (negative wraps), or nil past the ends */
    {
      long long idx = str_to_index(arg);
      if (idx < 0) idx += len;
      if (idx < 0 || idx >= len) *dst = nil_value();
      else *dst = int_value((unsigned char)p[(long)idx]);
      return;
    }
  }
}

/* start_with? and end_with? (lower_send's str_any): whether R[a] starts or ends with any of the argv[1..argc-1] prefixes.
 * Each prefix must be a String (a TypeError for any other, in order, as mruby converts them); none matches, or none
 * given, is false. */
void mrbbc_str_any(MV *dst, const MV *argv, long argc, int which) {
  const MV *recv = &argv[0];
  const char *p;
  long len, k;
  /* a Symbol's name too (CRuby's Symbol#start_with? and end_with?) */
  if (tag_of(recv) == MRBBC_STR) {
    p = str_of(recv)->p;
    len = str_of(recv)->len;
  } else if (tag_of(recv) == MRBBC_SYM) {
    p = sym_of(recv);
    len = (long)strlen(p);
  } else {
    no_method(which == 0 ? "start_with?" : "end_with?", recv);
  }
  for (k = 1; k < argc; k++) {
    const char *q;
    long n;
    if (tag_of(&argv[k]) != MRBBC_STR) {
      char message[160];
      snprintf(message, sizeof message, "%s cannot be converted to String", type_text(&argv[k]));
      mrbbc_raise("TypeError", message);
    }
    q = str_of(&argv[k])->p;
    n = str_of(&argv[k])->len;
    if (n > len) continue;
    if (which == 0 ? memcmp(p, q, (size_t)n) == 0 : memcmp(p + len - n, q, (size_t)n) == 0) {
      *dst = bool_value(1);
      return;
    }
  }
  *dst = bool_value(0);
}

/* start_with?(*prefixes) and end_with?(*suffixes): the splat's Array is the prefixes (mrbbc_str_any's vector is made of
 * self and its elements) */
void mrbbc_str_any_splat(MV *dst, const MV *recv, const MV *ary, int which) {
  MV *argv = mrbbc_splat_argv(recv, ary);
  mrbbc_str_any(dst, argv, ary_of(ary)->len + 1, which);
}

/* String#squeeze(*sets) and squeeze!(*sets) (argv[0] is the receiver, argc counts it): a run of one character that is in
 * every set (any character without one) becomes one; the sets are count's (ASCII, ^ and ranges; a multi-byte character is
 * in a negated set only). squeeze! changes the receiver (FrozenError first, as CRuby's) and gives nil when nothing changed. */
void mrbbc_str_squeeze(MV *dst, const MV *argv, long argc, int bang) {
  const MV *recv = &argv[0];
  unsigned char in[256], table[256];
  const MStr *s;
  Buf b = BUF_INIT;
  long i, k, prev = -1, prev_span = 0;
  int changed = 0;
  if (tag_of(recv) != MRBBC_STR) no_method(bang ? "squeeze!" : "squeeze", recv);
  memset(in, 1, sizeof in);
  for (k = 1; k < argc; k++) {
    int c;
    if (tag_of(&argv[k]) != MRBBC_STR) {
      char msg[160];
      snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(&argv[k]));
      mrbbc_raise("TypeError", msg);
    }
    count_set(table, str_of(&argv[k]));
    for (c = 0; c < 256; c++) in[c] = in[c] && table[c];
  }
  if (bang) check_mutable(recv);
  s = str_of(recv);
  for (i = 0; i < s->len;) {
    long span = str_char_span(s, i);
    int member = span == 1 ? in[(unsigned char)s->p[i]] : in[0x80];
    if (member && prev >= 0 && prev_span == span && memcmp(s->p + prev, s->p + i, (size_t)span) == 0) {
      changed = 1;
    } else {
      buf_put(&b, s->p + i, (size_t)span);
    }
    prev = i;
    prev_span = span;
    i += span;
  }
  if (bang) {
    if (!changed) {
      buf_release(&b);
      *dst = nil_value();
      return;
    }
    mrbbc_str_resize((MV *)recv, 0);
    mrbbc_str_append((MV *)recv, b.p ? b.p : "", (long)b.n);
    buf_release(&b);
    *dst = *recv;
    return;
  }
  {
    MV out = new_str_enc(s->enc, b.p ? b.p : "", (long)b.n);
    buf_release(&b);
    *dst = out;
  }
}

/* String#codepoints: the Integer of each character (a UTF-8 String's code points, CRuby's ArgumentError "invalid byte
 * sequence in UTF-8" for a broken one; the bytes of a BINARY or US-ASCII String) */
void mrbbc_str_codepoints(MV *dst, const MV *recv) {
  MV roots[2];
  MrbbcGCFrame frame;
  long i = 0;
  if (tag_of(recv) != MRBBC_STR) no_method("codepoints", recv);
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *recv;
  roots[1] = new_ary_value(0);
  while (i < str_of(&roots[0])->len) {
    const MStr *s = str_of(&roots[0]);
    MV cp;
    if (s->enc == MRBBC_ENC_UTF8) {
      long span = utf8_span(s->p + i, s->len - i);
      if (span <= 0) mrbbc_raise("ArgumentError", "invalid byte sequence in UTF-8");
      cp = int_value(utf8_decode((const unsigned char *)s->p, s->len, &i));
    } else {
      cp = int_value((unsigned char)s->p[i]);
      i++;
    }
    mrbbc_ary_push(&roots[1], &cp);
  }
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

/* String#grapheme_clusters: UAX #29 extended grapheme clusters (\X in UTF-8 via Onigmo, single bytes on invalid UTF-8
 * or BINARY/US-ASCII). */
void mrbbc_str_grapheme_clusters(MV *dst, const MV *recv) {
  static OnigRegex grapheme_rx = NULL;
  MV roots[2];
  MrbbcGCFrame frame;
  long i = 0;
  if (tag_of(recv) != MRBBC_STR) no_method("grapheme_clusters", recv);
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *recv;
  roots[1] = new_ary_value(0);
  if (str_of(&roots[0])->enc == MRBBC_ENC_UTF8 && str_of(&roots[0])->len > 0) {
#if MRBBC_NO_REGEXP
    (void)grapheme_rx;
    mrbbc_raise("NotImplementedError", "grapheme_clusters of UTF-8 is not in this build of the runtime (MRBBC_NO_REGEXP)");
#else
    OnigRegion *reg;
    if (grapheme_rx == NULL) {
      OnigErrorInfo einfo;
      int st = onig_new(&grapheme_rx, (const OnigUChar *)"\\X", (const OnigUChar *)"\\X" + 2, ONIG_OPTION_NONE,
                        ONIG_ENCODING_UTF8, ONIG_SYNTAX_RUBY, &einfo);
      if (st != ONIG_NORMAL) mrbbc_raise("RuntimeError", "failed to compile grapheme cluster regexp");
    }
    reg = onig_region_new();
    while (i < str_of(&roots[0])->len) {
      const MStr *s = str_of(&roots[0]);
      const OnigUChar *p = (const OnigUChar *)s->p;
      int r = onig_match(grapheme_rx, p, p + s->len, p + i, reg, ONIG_OPTION_NONE);
      long span = r > 0 ? (long)r : 1;
      MV cl = new_str_enc(MRBBC_ENC_UTF8, s->p + i, span);
      mrbbc_ary_push(&roots[1], &cl);
      i += span;
    }
    onig_region_free(reg, 1);
#endif
  } else {
    while (i < str_of(&roots[0])->len) {
      const MStr *s = str_of(&roots[0]);
      MV cl = new_str_enc(s->enc, s->p + i, 1);
      mrbbc_ary_push(&roots[1], &cl);
      i++;
    }
  }
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

/* method_defined? and const_defined? (lower_send's mod_query): whether the class or module has the instance method
 * (any visibility, as mruby answers it), or the constant (the inherit flag counts, when given; a name that is no
 * constant is a NameError). */
void mrbbc_mod_query(MV *dst, const MV *recv, const MV *arg, long n, const MV *second, int which) {
  const char *name;
  char held[256];
  MClass *c;
  if (tag_of(recv) != MRBBC_CLS) {
    no_method(which == MRBBC_S_METHOD_DEFINED ? "method_defined?" : "const_defined?", recv);
  }
  c = cls_of(recv);
  if (tag_of(arg) == MRBBC_SYM) name = sym_of(arg);
  else if (tag_of(arg) == MRBBC_STR) name = name_cstr(arg, held, sizeof held);
  else not_a_name(arg);
  if (which == MRBBC_S_METHOD_DEFINED) {
    *dst = bool_value(find_chain(c, name, NULL) != NULL);
    return;
  }
  if (!(name[0] >= 'A' && name[0] <= 'Z')) {
    char message[300];
    snprintf(message, sizeof message, "wrong constant name %s", name);
    mrbbc_raise("NameError", message);
    return;
  }
  for (const char *p = name + 1; *p; p++) {
    if (!(*p == '_' || (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9'))) {
      char message[300];
      snprintf(message, sizeof message, "wrong constant name %s", name);
      mrbbc_raise("NameError", message);
      return;
    }
  }
  {
    int inherit = n == 1 || (tag_of(second) != MRBBC_NIL && tag_of(second) != MRBBC_FALSE);
    MClass *at;
    for (at = c; at != NULL; at = super_cls(at)) {
      MConst *e;
      for (e = at->consts; e != NULL; e = e->next) {
        if (strcmp(e->name, name) == 0) {
          *dst = bool_value(1);
          return;
        }
      }
      {
        /* a nested class or module of this name (a full name of OUTER::NAME) */
        MClass *k;
        size_t outer = strlen(at->name);
        for (k = class_registry; k != NULL; k = k->next) {
          if (strncmp(k->name, at->name, outer) == 0 && k->name[outer] == ':' && k->name[outer + 1] == ':' &&
              strcmp(k->name + outer + 2, name) == 0) {
            *dst = bool_value(1);
            return;
          }
        }
      }
      if (!inherit) break;
    }
    *dst = bool_value(0);
    return;
  }
}

/* tap (lower_send's tap): yields the receiver to the block and gives the receiver (without a block it is LocalJumpError,
 * as a yield without one is). */
void mrbbc_tap(MV *dst, const MV *recv, const MV *blk) {
  MV argv[2], ignored;
  int mark;
  if (tag_of(blk) == MRBBC_NIL) mrbbc_raise("LocalJumpError", "unexpected yield");
  *dst = *recv;
  argv[1] = *recv;
  mark = gc_protect(&argv[1]);
  mrbbc_yield(&ignored, blk, argv, 1);
  gc_unprotect(mark);
}

/* then and yield_self (lower_send's then): give the block's value for the receiver. */
void mrbbc_then(MV *dst, const MV *recv, const MV *blk) {
  MV argv[2];
  int mark = gc_protect(recv);
  argv[1] = *recv;
  gc_protect(&argv[1]);
  mrbbc_yield(dst, blk, argv, 1);
  gc_unprotect(mark);
}

void mrbbc_instance_eval(MV *dst, const MV *recv, const MV *blk) {
  MV roots[3];
  MrbbcGCFrame frame;
  if (tag_of(blk) == MRBBC_NIL) mrbbc_raise("ArgumentError", "no block given");
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *blk;
  roots[2] = *recv;
  if (tag_of(&roots[0]) == MRBBC_BLK && !clo_of(&roots[0])->meth && !clo_of(&roots[0])->collect) {
    /* Rebinding must not change self in an existing Proc that the caller can reuse. */
    Clo *copy = gc_alloc(GC_CLO, sizeof *copy);
    *copy = *clo_of(&roots[0]);
    copy->self = roots[2];
    set_obj(&roots[0], MRBBC_BLK, copy);
  }
  mrbbc_yield(dst, &roots[0], &roots[1], 1);
  mrbbc_gc_leave(&frame);
}

/* instance_exec(args) { } (argv[0] the receiver, argv[1..argc] the arguments): the block runs with the receiver as self, as
 * mrbbc_instance_eval's does, and gets the arguments. */
void mrbbc_instance_exec(MV *dst, MV *argv, long argc, const MV *blk) {
  MV roots[2];
  MrbbcGCFrame frame;
  if (tag_of(blk) == MRBBC_NIL) mrbbc_raise("LocalJumpError", "no block given (yield)");
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *blk;
  roots[1] = argv[0];
  if (tag_of(&roots[0]) == MRBBC_BLK && !clo_of(&roots[0])->meth && !clo_of(&roots[0])->collect) {
    Clo *copy = gc_alloc(GC_CLO, sizeof *copy);
    *copy = *clo_of(&roots[0]);
    copy->self = roots[1];
    set_obj(&roots[0], MRBBC_BLK, copy);
  }
  mrbbc_yield(dst, &roots[0], argv, argc);
  mrbbc_gc_leave(&frame);
}

/* instance_exec with keyword arguments (their hash is argv[argc+1], kw the call's flag: mrbbc_kw_flag). A block runs as
 * mrbbc_instance_exec runs it: one with keyword parameters (its parameter list in bshapes, mrb_lower.cpp's param_shape) takes the
 * hash as its keywords (dm_entry_kw, which its prologue reads: mrbbc_dm_kw), any other as one more positional argument (an
 * empty `**h` is none), as CRuby's. A Method of a program method (a block given as &obj.method(:m)) keeps its receiver: the
 * lookup is checked with the keywords and its number returned, which the lowering calls with the keyword flag
 * (mrbbc_user_call_kw); -1 when the block has run. */
static const char *shape_line(const char *shapes, long id);
static void method_def(const Clo *c, MDef *d);
static int kw_block_run(MV *dst, MV *argv, long argc, const MV *blk, long kw, const char *bshapes, int rebind) {
  const char *line;
  int keywords = 0;
  if (tag_of(blk) == MRBBC_BLK && clo_of(blk)->meth) {
    const Clo *c = clo_of(blk);
    MDef d;
    if (c->mid < 0) mrbbc_raise("NotImplementedError", "a call with keyword arguments of a builtin's Method is not lowered yet");
    argv[0] = c->self;
    method_def(c, &d);
    return check_arity(&d, argc, kw);
  }
  if (tag_of(blk) == MRBBC_BLK && !clo_of(blk)->collect && !clo_of(blk)->spread) {
    line = shape_line(bshapes, clo_of(blk)->id);
    if (line == NULL || line[0] == 'U') mrbbc_raise("NotImplementedError", "a call with keyword arguments of this block is not lowered yet");
    {
      const char *k = strstr(line, " key"), *eol = strchr(line, '\n');
      keywords = k != NULL && (eol == NULL || k < eol);
    }
  }
  if (keywords) dm_entry_kw = kw;
  else if (kw == 1) argc += 1;
  if (rebind) mrbbc_instance_exec(dst, argv, argc, blk);
  else mrbbc_yield(dst, blk, argv, argc);
  dm_entry_kw = 0;
  return -1;
}

int mrbbc_instance_exec_kw(MV *dst, MV *argv, long argc, const MV *blk, long kw, const char *bshapes) {
  if (tag_of(blk) == MRBBC_NIL) mrbbc_raise("LocalJumpError", "no block given (yield)");
  return kw_block_run(dst, argv, argc, blk, kw, bshapes, 1);
}

/* recv.call(args, **kw) of a block value or a Method (Proc#call with keyword arguments): as mrbbc_instance_exec_kw, with the
 * block's own self. */
int mrbbc_call_kw(MV *dst, MV *argv, long argc, const MV *recv, long kw, const char *bshapes) {
  if (tag_of(recv) != MRBBC_BLK) no_method("call", recv);
  return kw_block_run(dst, argv, argc, recv, kw, bshapes, 0);
}

/* class_eval, module_eval, class_exec and module_exec with a block that is not a class block (a block value): the block runs
 * with the receiver argv[0] as self, as instance_exec's does, and gets the receiver (kind 0) or the arguments argv[1..argc]
 * (kind 1). The receiver must be a class or a module (NoMethodError otherwise, as CRuby's); a builtin class is not lowered. */
static int builtin_class(const MClass *c);
void mrbbc_eval_blk_val(MV *dst, MV *argv, long argc, const MV *blk, int kind, const char *name) {
  MV args[2];
  if (tag_of(&argv[0]) != MRBBC_CLS) no_method(name, &argv[0]);
  if (builtin_class(cls_of(&argv[0]))) {
    char msg[256];
    snprintf(msg, sizeof msg, "%s of the builtin class %s is not lowered yet", name, cls_of(&argv[0])->name);
    mrbbc_raise("NotImplementedError", msg);
  }
  if (tag_of(blk) == MRBBC_NIL) mrbbc_raise("ArgumentError", "no block given");
  if (kind == 1) {
    mrbbc_instance_exec(dst, argv, argc, blk);
    return;
  }
  args[0] = argv[0];
  args[1] = argv[0];
  mrbbc_instance_exec(dst, args, 1, blk);
}

typedef struct LoopCall {
  MV roots[5]; /* block, self, ignored yield result, pending exit value, exception */
  long status;
  MV *home;
} LoopCall;

static void loop_body(void *data) {
  LoopCall *call = data;
  for (;;) {
    mrbbc_yield(&call->roots[2], &call->roots[0], &call->roots[1], 0);
    if (mrbbc_unwinding()) {
      mrbbc_unwind_hold(&call->status, &call->roots[3], &call->home);
      return;
    }
  }
}

void mrbbc_loop(MV *dst, const MV *blk) {
  LoopCall call;
  MrbbcGCFrame frame;
  MrbbcCallError error;
  MClass *stop, *from;
  int id;
  mrbbc_gc_enter(&frame, call.roots, 5);
  mrbbc_error_roots(&frame, &error, &error);
  call.roots[0] = *blk;
  call.status = 0;
  call.home = NULL;
  mrbbc_blk_args(&call.roots[1], &call.roots[0]);
  if (mrbbc_protect(loop_body, &call, &error)) {
    if (call.status != 0) mrbbc_unwind_release(call.status, &call.roots[3], &call.home);
  } else {
    mrbbc_rescue_class(&call.roots[4], &error);
    stop = find_class("StopIteration");
    from = tag_of(&call.roots[4]) == MRBBC_OBJ ? obj_of(&call.roots[4])->cls : NULL;
    while (from != NULL && from != stop) from = from->super;
    if (stop == NULL || from == NULL) mrbbc_reraise(&error);
    id = mrbbc_find_send(&call.roots[4], "result", 0, 0);
    if (id < 0) no_method("result", &call.roots[4]);
    call_user(dst, id, &call.roots[4], NULL);
  }
  mrbbc_gc_leave(&frame);
}

/* ---- catch and throw ----
 * catch(tag) { |tag| ... } (no tag: a new Object) runs the block in a protected region (mrbbc_protect) with a record of its
 * tag on the context's catch chain. throw(tag[, value]) looks for the innermost catch of that tag (the same object: CRuby
 * compares the tags by identity) and, when there is one, raises an error of the kind THROW_KIND with no exception object:
 * no rescue clause matches it (its exception is nil, see mrbbc_rescue_class), the ensure clauses on the way run, and the
 * catch's region takes it and gives the thrown value (nil without one). With no catch of the tag it is UncaughtThrowError,
 * "uncaught throw " and the tag's inspect, an ArgumentError (rescuable as one). A catch of a fiber does not take a throw of
 * another fiber's (the chain is per context), as in CRuby. A break, a next or a return out of the block passes through. */
typedef struct CatchRec {
  const MV *tag;
  struct CatchRec *prev;
} CatchRec;

typedef struct CatchCall {
  MV roots[5]; /* block, self, tag, the block's value, pending exit value */
  long status;
  MV *home;
} CatchCall;

static void catch_body(void *data) {
  CatchCall *call = data;
  mrbbc_yield(&call->roots[3], &call->roots[0], &call->roots[1], 1);
  if (mrbbc_unwinding()) mrbbc_unwind_hold(&call->status, &call->roots[4], &call->home);
}

void mrbbc_catch(MV *dst, const MV *tag, long n, const MV *blk) {
  CatchCall call;
  CatchRec rec;
  MrbbcGCFrame frame;
  MrbbcCallError error;
  int ok;
  if (tag_of(blk) == MRBBC_NIL) mrbbc_raise("LocalJumpError", "no block given");
  mrbbc_gc_enter(&frame, call.roots, 5);
  mrbbc_error_roots(&frame, &error, &error);
  call.roots[0] = *blk;
  call.status = 0;
  call.home = NULL;
  if (n >= 1) {
    call.roots[2] = *tag;
  } else {
    MObj *o = gc_alloc(GC_OBJ, sizeof *o);
    o->cls = object_cls();
    o->ivars = NULL;
    o->sdefs = NULL;
    o->ext = NULL;
    set_obj(&call.roots[2], MRBBC_OBJ, o);
  }
  mrbbc_blk_args(&call.roots[1], &call.roots[0]);
  rec.tag = &call.roots[2];
  rec.prev = catch_top;
  catch_top = &rec;
  ok = mrbbc_protect(catch_body, &call, &error);
  catch_top = rec.prev;
  if (ok) {
    *dst = call.roots[3];
    if (call.status != 0) mrbbc_unwind_release(call.status, &call.roots[4], &call.home);
  } else if (strcmp(error.kind, THROW_KIND) == 0 && throw_target == &rec) {
    *dst = throw_value;
    throw_target = NULL;
    throw_value = nil_value();
  } else {
    mrbbc_reraise(&error);
  }
  mrbbc_gc_leave(&frame);
}

void mrbbc_throw(const MV *tag, long n, const MV *value) {
  CatchRec *r;
  for (r = catch_top; r != NULL; r = r->prev) {
    if (same_value(r->tag, tag)) break;
  }
  if (r == NULL) {
    Buf b = BUF_INIT;
    char msg[300];
    inspect_value(&b, tag);
    snprintf(msg, sizeof msg, "uncaught throw %.*s", (int)(b.n < 260 ? b.n : 260), b.p ? b.p : "");
    buf_release(&b);
    mrbbc_raise("UncaughtThrowError", msg);
  }
  throw_ready = 1;
  throw_value = n >= 2 ? *value : nil_value();
  throw_target = r;
  mrbbc_raise(THROW_KIND, "");
}

/* alias_method, module_function and private_class_method (lowering's metadef): the declarations of a self call in the
 * main program or a class body, with the names in argv[1..argc-1] (argv[0] is the receiver's class or module).
 * alias_method copies the visible program method (a missing one is a NameError); module_function only runs on a module
 * (a class is a NoMethodError, as mruby undefines it there) and copies each named instance method to a singleton one;
 * private_class_method makes each named method private (an inherited one is copied locally first, as named visibility
 * declarations do). The class or module is the value. */
void mrbbc_metadef(MV *dst, const MV *recv, const MV *argv, long argc, int which) {
  MClass *c;
  long k;
  if (tag_of(recv) != MRBBC_CLS) {
    no_method(which == MRBBC_S_META_ALIAS ? "alias_method" :
              which == MRBBC_S_META_MODULE_FUNC ? "module_function" : "private_class_method", recv);
  }
  c = cls_of(recv);
  if (which == MRBBC_S_META_MODULE_FUNC) {
    if (!c->is_module) no_method("module_function", recv);
    check_mutable(recv);
  }
  if (which == MRBBC_S_META_PRIVATE_CLASS) {
    MV owner = *recv;
    check_mutable(&owner);
  }
  if (which == MRBBC_S_META_ALIAS) {
    const char *old, *new_name;
    char held[256], held_old[256];
    if (argc != 2) {
      char message[128];
      snprintf(message, sizeof message, "wrong number of arguments (given %ld, expected 2)", argc);
      mrbbc_raise("ArgumentError", message);
    }
    if (tag_of(&argv[1]) == MRBBC_SYM) new_name = sym_of(&argv[1]);
    else if (tag_of(&argv[1]) == MRBBC_STR) new_name = name_cstr(&argv[1], held, sizeof held);
    else not_a_name(&argv[1]);
    if (tag_of(&argv[2]) == MRBBC_SYM) old = sym_of(&argv[2]);
    else if (tag_of(&argv[2]) == MRBBC_STR) old = name_cstr(&argv[2], held_old, sizeof held_old);
    else not_a_name(&argv[2]);
    mrbbc_alias(recv, new_name, old);
    *dst = *recv;
    return;
  }
  for (k = 1; k <= argc; k++) {
    if (which == MRBBC_S_META_MODULE_FUNC) {
      const char *name;
      MDef *d;
      if (tag_of(&argv[k]) != MRBBC_SYM) {
        char message[160];
        snprintf(message, sizeof message, "wrong argument type %s (expected Symbol)", type_text(&argv[k]));
        mrbbc_raise("TypeError", message);
      }
      name = sym_of(&argv[k]);
      d = find_chain(c, name, NULL);
      if (d == NULL) {
        char message[512];
        snprintf(message, sizeof message, "undefined method '%s' for class %s", name, c->name);
        mrbbc_raise("NameError", message);
      }
      {
        int id = d->id, flags = d->kd | (d->fast ? 2 : 0);
        const char *ivar = d->ivar;
        MDef from = *d;
        add_def(&c->sdefs, name, id, from.min, from.max, flags);
        find_def(c->sdefs, name)->ivar = ivar;
        dm_copy(find_def(c->sdefs, name), &from);
      }
      continue;
    }
    /* private_class_method works on the singleton methods (the class methods): an inherited one is copied locally */
    {
      const char *name;
      char held[256];
      MDef *d, saved;
      MClass *where = NULL;
      if (tag_of(&argv[k]) == MRBBC_SYM) name = sym_of(&argv[k]);
      else if (tag_of(&argv[k]) == MRBBC_STR) name = name_cstr(&argv[k], held, sizeof held);
      else not_a_name(&argv[k]);
      d = find_def(c->sdefs, name);
      if (d == NULL) {
        for (MClass *sup = c->super; sup != NULL; sup = sup->super) {
          d = find_def(sup->sdefs, name);
          if (d != NULL) {
            where = sup;
            break;
          }
        }
        if (d == NULL) {
          char message[512];
          snprintf(message, sizeof message, "undefined method '%s' for class %s", name, c->name);
          mrbbc_raise("NameError", message);
        }
        saved = *d;
        add_def(&c->sdefs, name, saved.id, saved.min, saved.max, saved.kd | (saved.fast ? 2 : 0));
        d = find_def(c->sdefs, name);
        dm_copy(d, &saved);
        d->alias_owner = where == c ? saved.alias_owner : c;
      }
      d->visibility = 1;
    }
  }
  *dst = *recv;
}

/* chomp, chomp!, chop and chop! (lower_send's str_chomp): chomp removes one trailing record separator (the argument when
 * n is 1, a String, else a TypeError; none with 0), chop removes the last byte (\r\n counting as one). The bang forms
 * mutate the receiver (a FrozenError, even with nothing to remove) and give nil with no change; the others copy. */
void mrbbc_str_chomp(MV *dst, const MV *recv, const MV *arg, long n, int which) {
  const char *p;
  long len;
  int bang = which == MRBBC_S_CHOMP_BANG || which == MRBBC_S_CHOP_BANG;
  if (tag_of(recv) != MRBBC_STR)
    no_method(which == MRBBC_S_CHOMP ? "chomp" : which == MRBBC_S_CHOMP_BANG ? "chomp!" : which == MRBBC_S_CHOP ? "chop" : "chop!", recv);
  if (bang) check_mutable(recv);
  p = str_of(recv)->p;
  len = str_of(recv)->len;
  if (which == MRBBC_S_CHOP || which == MRBBC_S_CHOP_BANG) {
    long cut = len == 0 ? 0 : len - 1;
    if (len > 1 && p[len - 1] == '\n' && p[len - 2] == '\r') cut = len - 2;
    if (bang) {
      if (len == 0) {
        *dst = nil_value();
        return;
      }
      *dst = *recv;
      mrbbc_str_resize(dst, cut);
      return;
    }
    *dst = new_str_enc(str_of(recv)->enc, p, cut);
    return;
  }
  if (n == 0) {
    long cut = len;
    if (cut > 0 && p[cut - 1] == '\n') {
      cut--;
      if (cut > 0 && p[cut - 1] == '\r') cut--;
    } else if (cut > 0 && p[cut - 1] == '\r') {
      cut--;
    }
    if (bang) {
      if (cut == len) {
        *dst = nil_value();
        return;
      }
      *dst = *recv;
      mrbbc_str_resize(dst, cut);
      return;
    }
    *dst = new_str_enc(str_of(recv)->enc, p, cut);
    return;
  } else {
    const char *q;
    long nlen, cut = len;
    if (tag_of(arg) != MRBBC_STR) {
      char message[160];
      snprintf(message, sizeof message, "%s cannot be converted to String", type_text(arg));
      mrbbc_raise("TypeError", message);
    }
    q = str_of(arg)->p;
    nlen = str_of(arg)->len;
    if (nlen == 0) {
      while (cut > 0 && p[cut - 1] == '\n') {
        cut--;
        if (cut > 0 && p[cut - 1] == '\r') cut--;
      }
    } else if (nlen == 1 && q[0] == '\n') {
      if (cut > 0 && p[cut - 1] == '\n') {
        cut--;
        if (cut > 0 && p[cut - 1] == '\r') cut--;
      }
    } else if (nlen <= len && p[len - 1] == q[nlen - 1] && (nlen == 1 || memcmp(q, p + len - nlen, (size_t)nlen) == 0)) {
      cut = len - nlen;
    }
    if (bang) {
      if (cut == len) {
        *dst = nil_value();
        return;
      }
      *dst = *recv;
      mrbbc_str_resize(dst, cut);
      return;
    }
    *dst = new_str_enc(str_of(recv)->enc, p, cut);
    return;
  }
}

/* strip, lstrip, rstrip and the case mappings downcase, upcase, capitalize and swapcase, and their bang forms
 * (lower_send's str_mut): the bang forms mutate the receiver (a FrozenError, even with no change) and give nil with no
 * change; the others copy. Whitespace is C isspace; case folds ASCII only, as mruby does. */
void mrbbc_str_mut(MV *dst, const MV *recv, int which) {
  const char *p;
  long len, from = 0, to;
  int bang = which == MRBBC_S_STRIP_BANG || which == MRBBC_S_LSTRIP_BANG || which == MRBBC_S_RSTRIP_BANG ||
             which == MRBBC_S_DOWNCASE_BANG || which == MRBBC_S_UPCASE_BANG || which == MRBBC_S_CAPITALIZE_BANG ||
             which == MRBBC_S_SWAPCASE_BANG;
  if (tag_of(recv) != MRBBC_STR) {
    no_method(which == MRBBC_S_STRIP ? "strip" :
              which == MRBBC_S_LSTRIP ? "lstrip" :
              which == MRBBC_S_RSTRIP ? "rstrip" :
              which == MRBBC_S_STRIP_BANG ? "strip!" :
              which == MRBBC_S_LSTRIP_BANG ? "lstrip!" :
              which == MRBBC_S_RSTRIP_BANG ? "rstrip!" :
              which == MRBBC_S_DOWNCASE ? "downcase" :
              which == MRBBC_S_UPCASE ? "upcase" :
              which == MRBBC_S_CAPITALIZE ? "capitalize" :
              which == MRBBC_S_SWAPCASE ? "swapcase" :
              which == MRBBC_S_DOWNCASE_BANG ? "downcase!" :
              which == MRBBC_S_UPCASE_BANG ? "upcase!" :
              which == MRBBC_S_CAPITALIZE_BANG ? "capitalize!" : "swapcase!", recv);
  }
  if (bang) check_mutable(recv);
  p = str_of(recv)->p;
  len = str_of(recv)->len;
  to = len;
  if (which <= MRBBC_S_RSTRIP_BANG) {
    if (which == MRBBC_S_STRIP || which == MRBBC_S_STRIP_BANG || which == MRBBC_S_LSTRIP || which == MRBBC_S_LSTRIP_BANG) {
      while (from < len && isspace((unsigned char)p[from])) from++;
    }
    if (which == MRBBC_S_STRIP || which == MRBBC_S_STRIP_BANG || which == MRBBC_S_RSTRIP || which == MRBBC_S_RSTRIP_BANG) {
      /* the trailing set also strips NUL bytes, as mruby does */
      while (to > from && (p[to - 1] == '\0' || isspace((unsigned char)p[to - 1]))) to--;
    }
    if (bang) {
      if (from == 0 && to == len) {
        *dst = nil_value();
        return;
      }
      *dst = *recv;
      if (from > 0) memmove(str_of(dst)->p, str_of(dst)->p + from, (size_t)(to - from));
      mrbbc_str_resize(dst, to - from);
      return;
    }
    *dst = new_str_enc(str_of(recv)->enc, p + from, to - from);
    return;
  }
  {
    /* the case mappings: a changed byte count, or -1 when nothing changes (a bang then gives nil) */
    long k = 0, changed = 0;
    MV out;
    if (!bang) {
      out = new_str_enc(str_of(recv)->enc, p, len);
      p = str_of(recv)->p;
    } else {
      *dst = *recv;
    }
    char *q = bang ? str_of(dst)->p : str_of(&out)->p;
    if (which == MRBBC_S_CAPITALIZE || which == MRBBC_S_CAPITALIZE_BANG) {
      if (len > 0) {
        unsigned char c = (unsigned char)p[0], up = c >= 'a' && c <= 'z' ? (unsigned char)(c - ('a' - 'A')) : c;
        q[0] = (char)up;
        changed += up != c;
        for (k = 1; k < len; k++) {
          c = (unsigned char)p[k];
          unsigned char low = c >= 'A' && c <= 'Z' ? (unsigned char)(c + ('a' - 'A')) : c;
          q[k] = (char)low;
          changed += low != c;
        }
      }
    } else {
      for (; k < len; k++) {
        unsigned char c = (unsigned char)p[k], mapped = c;
        if (which == MRBBC_S_DOWNCASE || which == MRBBC_S_DOWNCASE_BANG) {
          if (c >= 'A' && c <= 'Z') mapped = (unsigned char)(c + ('a' - 'A'));
        } else if (which == MRBBC_S_UPCASE || which == MRBBC_S_UPCASE_BANG) {
          if (c >= 'a' && c <= 'z') mapped = (unsigned char)(c - ('a' - 'A'));
        } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
          mapped = (unsigned char)(c ^ 0x20);
        }
        q[k] = (char)mapped;
        changed += mapped != c;
      }
    }
    if (bang) {
      if (!changed) {
        *dst = nil_value();
        return;
      }
      return;
    }
    *dst = out;
    return;
  }
}

/* The case mappings with CRuby's option arguments (downcase(:turkic), upcase(:ascii), downcase(:fold), ...; lower_send's
 * str_case_opt): argv is the receiver and its argc - 1 options. The options are checked as CRuby's check_case_options does
 * (the same ArgumentError messages, before the FrozenError of a bang form). :ascii, and a receiver that is not UTF-8, map
 * ASCII letters only (mrbbc_str_mut). Otherwise the receiver must be valid UTF-8 ("input string invalid"), and each
 * character is mapped by CRuby's Unicode rules where they are implemented: the ASCII letters (with :turkic, I lowers to
 * U+0131 and i uppers to U+0130), U+0130 and U+0131 themselves, and the characters of blocks that have no case (checked
 * against CRuby 4.0.6 for every option). Any other non-ASCII character raises NotImplementedError instead of being left
 * unchanged. */
static int case_opt_sym(const MV *v, const char *name) { return tag_of(v) == MRBBC_SYM && strcmp(sym_of(v), name) == 0; }

static int case_opt_caseless(uint32_t cp) {
  static const uint32_t ranges[][2] = {{0x80, 0xB4},     {0xB6, 0xBF},     {0xD7, 0xD7},     {0xF7, 0xF7},
                                       {0x2000, 0x206F}, {0x3000, 0x30FF}, {0x4E00, 0x9FFF}, {0xAC00, 0xD7A3},
                                       {0xFE00, 0xFE0F}, {0x1F300, 0x1FAFF}};
  size_t i;
  for (i = 0; i < sizeof ranges / sizeof ranges[0]; i++)
    if (cp >= ranges[i][0] && cp <= ranges[i][1]) return 1;
  return 0;
}

static uint32_t case_opt_cp(const unsigned char *p, long span) {
  uint32_t cp;
  long i;
  if (span == 1) return p[0];
  cp = p[0] & (span == 2 ? 0x1f : span == 3 ? 0x0f : 0x07);
  for (i = 1; i < span; i++) cp = (cp << 6) | (p[i] & 0x3f);
  return cp;
}

static void case_opt_put(Buf *b, uint32_t cp) {
  char u[4];
  if (cp < 0x80) {
    u[0] = (char)cp;
    buf_put(b, u, 1);
  } else if (cp < 0x800) {
    u[0] = (char)(0xc0 | (cp >> 6));
    u[1] = (char)(0x80 | (cp & 0x3f));
    buf_put(b, u, 2);
  } else if (cp < 0x10000) {
    u[0] = (char)(0xe0 | (cp >> 12));
    u[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
    u[2] = (char)(0x80 | (cp & 0x3f));
    buf_put(b, u, 3);
  } else {
    u[0] = (char)(0xf0 | (cp >> 18));
    u[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
    u[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
    u[3] = (char)(0x80 | (cp & 0x3f));
    buf_put(b, u, 4);
  }
}

void mrbbc_str_case_opts(MV *dst, const MV *argv, long argc, int which) {
  static const char *const names[] = {"downcase", "upcase", "capitalize", "swapcase",
                                      "downcase!", "upcase!", "capitalize!", "swapcase!"};
  const MV *recv = &argv[0];
  const int bang = which >= MRBBC_S_DOWNCASE_BANG;
  const int base = bang ? which - (MRBBC_S_DOWNCASE_BANG - MRBBC_S_DOWNCASE) : which;
  const long n = argc - 1;
  int ascii = 0, turkic = 0;
  const unsigned char *p;
  long len, i, at;
  Buf out = BUF_INIT;
  if (tag_of(recv) != MRBBC_STR) no_method(names[which - MRBBC_S_DOWNCASE], recv);
  if (n > 2) mrbbc_raise("ArgumentError", "too many options");
  if (case_opt_sym(&argv[1], "turkic") || case_opt_sym(&argv[1], "lithuanian")) {
    turkic = case_opt_sym(&argv[1], "turkic");
    if (n == 2 && !case_opt_sym(&argv[2], turkic ? "lithuanian" : "turkic"))
      mrbbc_raise("ArgumentError", "invalid second option");
    if (n == 2) turkic = 1;
  } else if (n > 1) {
    mrbbc_raise("ArgumentError", "too many options");
  } else if (case_opt_sym(&argv[1], "ascii")) {
    ascii = 1;
  } else if (case_opt_sym(&argv[1], "fold")) {
    /* case folding: for the characters mapped here, the same as downcase */
    if (base != MRBBC_S_DOWNCASE) mrbbc_raise("ArgumentError", "option :fold only allowed for downcasing");
  } else {
    mrbbc_raise("ArgumentError", "invalid option");
  }
  if (bang) check_mutable(recv);
  if (ascii || str_of(recv)->enc != MRBBC_ENC_UTF8) {
    mrbbc_str_mut(dst, recv, which);
    return;
  }
  p = (const unsigned char *)str_of(recv)->p;
  len = str_of(recv)->len;
  for (i = 0; i < len;) {
    long span = utf8_span((const char *)p + i, len - i);
    uint32_t cp;
    if (span < 1) mrbbc_raise("ArgumentError", "input string invalid");
    cp = case_opt_cp(p + i, span);
    if (cp >= 0x80 && cp != 0x130 && cp != 0x131 && !case_opt_caseless(cp)) {
      char msg[160];
      snprintf(msg, sizeof msg, "String#%s with an option of the character U+%04lX is not lowered yet",
               names[which - MRBBC_S_DOWNCASE], (unsigned long)cp);
      mrbbc_raise("NotImplementedError", msg);
    }
    i += span;
  }
  for (i = 0, at = 0; i < len; at++) {
    long span = utf8_span((const char *)p + i, len - i);
    uint32_t cp = case_opt_cp(p + i, span);
    const int upper = (cp >= 'A' && cp <= 'Z') || cp == 0x130, lower = (cp >= 'a' && cp <= 'z') || cp == 0x131;
    const int down = base == MRBBC_S_DOWNCASE || (base == MRBBC_S_CAPITALIZE && at > 0) || (base == MRBBC_S_SWAPCASE && upper);
    const int up = base == MRBBC_S_UPCASE || (base == MRBBC_S_CAPITALIZE && at == 0) || (base == MRBBC_S_SWAPCASE && lower);
    if (down && cp >= 'A' && cp <= 'Z') {
      case_opt_put(&out, turkic && cp == 'I' ? 0x131 : cp + ('a' - 'A'));
    } else if (down && cp == 0x130) {
      /* U+0130 lowers to i with U+0307 (combining dot above), and to i alone with :turkic */
      case_opt_put(&out, 'i');
      if (!turkic) case_opt_put(&out, 0x307);
    } else if (up && cp >= 'a' && cp <= 'z') {
      case_opt_put(&out, turkic && cp == 'i' ? 0x130 : cp - ('a' - 'A'));
    } else if (up && cp == 0x131) {
      case_opt_put(&out, 'I');
    } else {
      buf_put(&out, (const char *)p + i, (size_t)span);
    }
    i += span;
  }
  if (bang) {
    if (out.n == (size_t)len && (len == 0 || memcmp(out.p, p, (size_t)len) == 0)) *dst = nil_value();
    else str_store(dst, (MV *)recv, &out, MRBBC_ENC_UTF8);
  } else {
    *dst = new_str_enc(MRBBC_ENC_UTF8, out.p ? out.p : "", (long)out.n);
  }
  buf_release(&out);
}

/* Array#index with an argument shares the index lowering, but compares values instead of String bytes. */
static void array_index(MV *dst, const MV *recv, const MV *arg) {
  MV roots[3];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  roots[1] = *arg;
  *dst = nil_value();
  for (i = 0; i < ary_of(&roots[0])->len; i++) {
    roots[2] = ary_of(&roots[0])->items[i];
    int equal = value_eq(&roots[2], &roots[1]);
    if (mrbbc_unwinding()) break;
    if (equal) {
      *dst = int_value(i);
      break;
    }
  }
  mrbbc_gc_leave(&frame);
}

/* Append count characters of the pad (p, pl bytes, tagged penc), cycled from its start. */
static void justify_fill(Buf *out, const char *p, long pl, unsigned char penc, long count) {
  long i = 0, k;
  for (k = 0; k < count; k++) {
    long span = 1;
    if (penc == MRBBC_ENC_UTF8) {
      span = utf8_span(p + i, pl - i);
      if (span < 0) span = 1;
    }
    buf_put(out, p + i, (size_t)span);
    i += span;
    if (i >= pl) i = 0;
  }
}

/* center, ljust and rjust (lower_send's str_just): the width (converted as byteslice's is) and an optional pad String
 * (default " "). The width and the padding count characters under the result's tag, and a broken UTF-8 byte is one
 * character. The result is the receiver's tag, except that an ASCII-only receiver takes a non-ASCII pad's, as String#+
 * takes the common encoding; two non-ASCII operands of different tags raise Encoding::CompatibilityError (first, even
 * when nothing is padded). A receiver the width does not pad is copied with its own tag. */
void mrbbc_str_justify(MV *dst, const MV *recv, const MV *first, long n, const MV *second, int which) {
  const MStr *s;
  const char *pp = " ";
  long pl = 1, width, len, need, left, right, k;
  unsigned char penc = MRBBC_ENC_UTF8, enc;
  int recv_hi = 0, pad_hi = 0;
  Buf out = BUF_INIT;
  MV r;
  char msg[160];
  const char *name = which == MRBBC_S_CENTER ? "center" : which == MRBBC_S_LJUST ? "ljust" : "rjust";
  if (tag_of(recv) != MRBBC_STR) no_method(name, recv);
  width = (long)str_to_index(first);
  if (n == 2) {
    if (tag_of(second) != MRBBC_STR) {
      if (user_method(second, "to_str", 0) >= 0)
        mrbbc_raise("NotImplementedError", "justify pad to_str coercion is not lowered yet");
      snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(second));
      mrbbc_raise("TypeError", msg);
    }
    pp = str_of(second)->p;
    pl = str_of(second)->len;
    penc = str_of(second)->enc;
  }
  if (pl == 0) mrbbc_raise("ArgumentError", "zero width padding");
  s = str_of(recv);
  for (k = 0; k < s->len; k++) if ((unsigned char)s->p[k] >= 0x80) { recv_hi = 1; break; }
  for (k = 0; k < pl; k++) if ((unsigned char)pp[k] >= 0x80) { pad_hi = 1; break; }
  if (recv_hi && pad_hi && s->enc != penc) raise_incompatible(s->enc, penc);
  len = str_char_count(s);
  if (width < 0 || len >= width) {
    *dst = new_str_enc(s->enc, s->p, s->len);
    return;
  }
  enc = (!recv_hi && pad_hi) ? penc : s->enc;
  need = width - len;
  left = which == MRBBC_S_RJUST ? need : which == MRBBC_S_CENTER ? need / 2 : 0;
  right = need - left;
  justify_fill(&out, pp, pl, penc, left);
  buf_put(&out, s->p, (size_t)s->len);
  justify_fill(&out, pp, pl, penc, right);
  r = new_str_enc(enc, out.p ? out.p : "", (long)out.n);
  buf_release(&out);
  *dst = r;
}

/* byteslice, index and rindex (lower_send's str_idx): the first argument is the index or pattern, the second (when n is
 * 2) the length or offset. A non-String pattern is a TypeError; an index converts as mrb_as_int does. */
void mrbbc_str_idx(MV *dst, const MV *recv, const MV *first, long n, const MV *second, int which) {
  if ((tag_of(recv) == MRBBC_ARY && which == MRBBC_S_INDEX) || which == MRBBC_S_FIND_INDEX) {
    /* Array#index(value), and find_index(value) of an Array, a Hash (its pairs) or a Range of Integers */
    MV r[1];
    MrbbcGCFrame frame;
    if (n != 1) mrbbc_raise("ArgumentError", "wrong number of arguments (given 2, expected 0..1)");
    if (tag_of(recv) == MRBBC_ARY) {
      array_index(dst, recv, first);
      return;
    }
    mrbbc_gc_enter(&frame, r, 1);
    r[0] = enum_elements(recv, "find_index");
    array_index(dst, &r[0], first);
    mrbbc_gc_leave(&frame);
    return;
  }
  const char *p;
  long len;
  if (tag_of(recv) != MRBBC_STR) {
    no_method(which == MRBBC_S_BYTESLICE ? "byteslice" : which == MRBBC_S_INDEX ? "index" : "rindex", recv);
  }
  p = str_of(recv)->p;
  len = str_of(recv)->len;
  if (which == MRBBC_S_BYTESLICE) {
    long long i = str_to_index(first), l = n == 2 ? str_to_index(second) : 1;
    if (i < 0) i += len;
    if (n == 1) {
      if (i < 0 || i >= len) *dst = nil_value();
      else *dst = new_str_enc(str_of(recv)->enc, p + (long)i, 1);
      return;
    }
    if (i < 0 || i > len || l < 0) {
      *dst = nil_value();
      return;
    }
    if (i + l > len) l = len - i;
    *dst = new_str_enc(str_of(recv)->enc, p + (long)i, (long)l);
    return;
  }
  {
    /* index and rindex of the String pattern (a TypeError for any other): the first start at or after the offset, the
     * last start at or before it (past the end clamps to the end, before the start finds nothing). */
    const char *q;
    long nlen, from;
    if (tag_of(first) != MRBBC_STR) {
      char message[160];
      snprintf(message, sizeof message, "%s cannot be converted to String", type_text(first));
      mrbbc_raise("TypeError", message);
    }
    q = str_of(first)->p;
    nlen = str_of(first)->len;
    from = n == 2 ? (long)str_to_index(second) : (which == MRBBC_S_INDEX ? 0 : len);
    if (from < 0) from += len;
    if (which == MRBBC_S_INDEX) {
      long at;
      if (from < 0) at = -1;
      else at = str_search(p, len, q, nlen, from);
      *dst = at < 0 ? nil_value() : int_value(at);
      return;
    }
    {
      long k, start;
      if (from < 0) {
        *dst = nil_value();
        return;
      }
      if (from > len) from = len;
      if (nlen == 0) {
        *dst = int_value(from);
        return;
      }
      /* the last start at or before the offset */
      start = from - nlen + 1;
      if (start > len - nlen) start = len - nlen;
      for (k = start; k >= 0; k--) {
        if (memcmp(p + k, q, (size_t)nlen) == 0) {
          *dst = int_value(k);
          return;
        }
      }
      *dst = nil_value();
      return;
    }
  }
}

/* setbyte (lower_send's str_setbyte): writes the value (an Integer, truncated to a byte) into recv at the index and
 * gives the written byte. Past the ends is an IndexError. */
void mrbbc_str_setbyte(MV *dst, const MV *recv, const MV *at, const MV *value) {
  long long idx, byte;
  if (tag_of(recv) != MRBBC_STR) no_method("setbyte", recv);
  idx = str_to_index(at);
  byte = str_to_index(value);
  if (idx < 0) idx += str_of(recv)->len;
  if (idx < 0 || idx >= str_of(recv)->len) {
    char message[64];
    snprintf(message, sizeof message, "index %lld out of string", idx);
    mrbbc_raise("IndexError", message);
  }
  check_mutable(recv);
  str_of(recv)->p[(long)idx] = (char)(byte & 0xFF);
  *dst = int_value(byte & 0xFF);
}

/* The string of a value as mrb_obj_as_string gives it (an interpolation, a p of a value): a string itself, else its to_s.
 * A to_s that gives no string falls back to mruby's default one, which prints an address: not lowered. */
RT_SHARED MV to_s_string(const MV *v) {
  MV r;
  if (tag_of(v) == MRBBC_STR) return *v;
  mrbbc_send0(&r, v, MRBBC_M_TO_S);
  if (tag_of(&r) != MRBBC_STR) mrbbc_raise("NotImplementedError", "to_s of an instance that gives no string is not lowered yet");
  return r;
}

/* Method names known only at run time (send, public_send, __send__, instance_variable_get and the others, const_get, and
 * respond_to? with a name value). The lowering passes the name's value (a Symbol or a String) or the name of a dispatch
 * it has picked. A name that is no method of the receiver is a NoMethodError, except a builtin name
 * (mrbbc_builtin_names.inc, the method names of mruby's builtin classes): the lowering runs the builtins it implements,
 * and any other is refused at run time with NotImplementedError, since mruby would call that builtin. */
#include "mrbbc_builtin_names.inc"

static int cmp_builtin_name(const void *a, const void *b) {
  return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int builtin_name(const char *name) {
  const char *key = name;
  return bsearch(&key, mrbbc_builtin_names, sizeof mrbbc_builtin_names / sizeof mrbbc_builtin_names[0],
                 sizeof mrbbc_builtin_names[0], cmp_builtin_name) != NULL;
}

static void not_a_name(const MV *v) {
  /* mruby's TypeError for a method name that is neither a Symbol nor a String */
  Buf b = BUF_INIT;
  char msg[256];
  inspect_value(&b, v);
  snprintf(msg, sizeof msg, "%.*s is not a symbol nor a string", (int)(b.n < 200 ? b.n : 200), b.p ? b.p : "");
  buf_release(&b);
  mrbbc_raise("TypeError", msg);
}

/* The C name of a Symbol or a String value: a Symbol's own name, or a String's bytes copied into buf. */
static const char *name_cstr(const MV *v, char *buf, size_t size) {
  if (tag_of(v) == MRBBC_SYM) return sym_of(v);
  if (tag_of(v) != MRBBC_STR) not_a_name(v);
  if (str_of(v)->len >= (long)size) mrbbc_raise("NameError", "a name this long is not lowered yet");
  if (str_of(v)->len > 0) memcpy(buf, str_of(v)->p, (size_t)str_of(v)->len);
  buf[str_of(v)->len] = '\0';
  return buf;
}

/* A copy of a name that outlives the caller's buffer: ivars and constants keep the name by pointer. The symbol table
 * keeps the first copy of each name, so a copy it already has is freed. */
static const char *persist_name(const char *s) {
  size_t n = strlen(s);
  char *copy = malloc(n + 1);
  long i;
  if (copy == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  memcpy(copy, s, n + 1);
  i = intern(copy);
  if (sym_names[i] != copy) free(copy);
  return sym_names[i];
}

void mrbbc_intern(MV *dst, const MV *string) {
  const MStr *str;
  const char *name;
  if (tag_of(string) != MRBBC_STR)
    mrbbc_raise("NotImplementedError", "INTERN of a non-String is not lowered yet");
  str = str_of(string);
  if (memchr(str->p, '\0', (size_t)str->len) != NULL)
    mrbbc_raise("NotImplementedError", "symbols with a NUL byte are not lowered yet");
  name = persist_name(str->p);
  *dst = sym_value(intern(name));
}

/* The dispatch of the lowering tests the name value against each name it lowers: true when it is the name s. */
int mrbbc_name_is(const MV *name, const char *s) {
  if (tag_of(name) == MRBBC_SYM) return strcmp(sym_of(name), s) == 0;
  if (tag_of(name) != MRBBC_STR) not_a_name(name);
  return str_of(name)->len == (long)strlen(s) &&
         (str_of(name)->len == 0 || memcmp(str_of(name)->p, s, (size_t)str_of(name)->len) == 0);
}

/* send with an explicit receiver: the method of the name on the receiver's class chain (a top-level def included, as send
 * calls private methods), or -1 when there is none. A wrong count is an ArgumentError. Unlike mrbbc_find_send, a top-level
 * method is found for any receiver, not only for an object or a class. */
int mrbbc_find_any(const MV *recv, const char *name, long argc, long kw) {
  MClass *start = object_cls();
  MDef *d;
  if (tag_of(recv) == MRBBC_CLS) {
    MDef *s = find_sdef_chain(cls_of(recv), name);
    if (s != NULL) return check_arity(s, argc, kw);
  }
  if (tag_of(recv) == MRBBC_OBJ) {
    MDef *s = find_obj_sdef(recv, name);
    if (s != NULL) return check_arity(s, argc, kw);
    start = obj_of(recv)->cls;
  }
  if (tag_of(recv) != MRBBC_OBJ && tag_of(recv) != MRBBC_CLS && class_of_value(recv) != NULL) {
    if (!builtin_name(name)) start = class_of_value(recv);
    else if ((d = core_override(recv, name)) != NULL) return check_arity(d, argc, kw);
  }
  d = find_chain(start, name, NULL);
  if (d != NULL) return check_arity(d, argc, kw);
  return -1;
}

/* send of a name known at run time (a Symbol or a String): the number of the receiver's program method of the name, by
 * send's lookup (mrbbc_find_any: private and top-level methods too) or public_send's (mrbbc_find_send, pub), or -1. */
/* The inline cache of a send site (mrbbc_find_ic): an object receiver with no singleton methods and no extended modules
 * finds the method of its class (find_chain), whichever the finder, so the site keeps that class and the method under the
 * method epoch (bumped by every change of a method list, include list or superclass, and by a collection). A hit checks
 * the count (and the visibility for mrbbc_find_send) as the lookup does; anything else takes the finder. */
typedef struct SendIC { MClass *cls; MDef *def; unsigned long epoch; MV recv; } SendIC;
typedef char send_ic_fits[sizeof(SendIC) <= MRBBC_SEND_IC_BYTES ? 1 : -1];

/* (the receiver the cell was filled for is checked first, by its value: in the same method epoch neither its class, nor its
 * singleton methods, nor its extended modules have changed, since a def or an extend bumps the epoch) */
/* mrbbc_find_ic, with the caller's self for finder 1 (NULL: none) */
static int find_ic_from(int finder, const MV *caller, const MV *recv, const char *name, long argc, long kw, void *cell) {
  SendIC *ic = cell;
  int plain, id;
  if (ic->epoch == meth_epoch) {
    if (same_value(&ic->recv, recv))
      return finder == 1 ? visible_arity_from(ic->def, caller, recv, name, argc, kw) : check_arity(ic->def, argc, kw);
    plain = tag_of(recv) == MRBBC_OBJ && obj_of(recv)->sdefs == NULL && obj_of(recv)->ext == NULL;
    if (plain && ic->cls == obj_of(recv)->cls) {
      ic->recv = *recv;
      return finder == 1 ? visible_arity_from(ic->def, caller, recv, name, argc, kw) : check_arity(ic->def, argc, kw);
    }
  } else {
    plain = tag_of(recv) == MRBBC_OBJ && obj_of(recv)->sdefs == NULL && obj_of(recv)->ext == NULL;
  }
  id = finder == 0 ? mrbbc_find(recv, name, argc, kw) : finder == 1 ? find_send_from(caller, recv, name, argc, kw)
                                                     : mrbbc_find_any(recv, name, argc, kw);
  if (plain && id >= 0) {
    MDef *d = find_chain(obj_of(recv)->cls, name, NULL);
    if (d != NULL) {
      ic->cls = obj_of(recv)->cls;
      ic->def = d;
      ic->epoch = meth_epoch;
      ic->recv = *recv;
    }
  }
  return id;
}

int mrbbc_find_ic(int finder, const MV *recv, const char *name, long argc, long kw, void *cell) {
  return find_ic_from(finder, NULL, recv, name, argc, kw, cell);
}

int mrbbc_find_ic_self(const MV *self, const MV *recv, const char *name, long argc, long kw, void *cell) {
  return find_ic_from(1, self, recv, name, argc, kw, cell);
}

int mrbbc_find_dyn(const MV *recv, const MV *name, long argc, long kw, int pub) {
  char buf[256];
  const char *key = name_cstr(name, buf, sizeof buf);
  int id = pub ? mrbbc_find_send(recv, key, argc, kw) : mrbbc_find_any(recv, key, argc, kw);
  if (id < 0 && gem_nlayers != 0 && gem_removed_dyn(recv, key)) no_method(key, recv);
  return id;
}

/* ---- mrbgem layers ----
 * A gem the program's build leaves out (mrbbc_lower --without-gem, --gems; tools/mrbbc/mrb_gems.hpp) takes its builtins
 * away, although the runtime implements them. The lowering resolves each name against mruby's builtin classes and passes
 * the receivers that lose it as " C D. " tokens: "C" an instance of the builtin class C, "D." the class D itself. A receiver
 * whose program methods (its singleton's, its class chain's, a reopened builtin's) do not answer the name, and whose first
 * builtin class (after the program classes it inherits from, and their included builtin modules) is a token, has no such
 * method: NoMethodError, as mruby built without the gem. */
static int gem_token(const char *tokens, const char *cls, int singleton) {
  size_t n = strlen(cls);
  const char *p = tokens;
  while ((p = strstr(p, cls)) != NULL) {
    if (p[-1] == ' ' && (singleton ? p[n] == '.' && p[n + 1] == ' ' : p[n] == ' ')) return 1;
    p += n;
  }
  return 0;
}

static int program_class(const MClass *c) {
  const MClass *r;
  if (c->anon || c->is_struct || c->is_data) return 1;
  for (r = class_registry; r != NULL; r = r->next) {
    if (r == c) return 1;
  }
  return 0;
}

static int gem_removed(const MV *recv, const char *name, const char *tokens) {
  MClass *c;
  long i;
  if (tag_of(recv) == MRBBC_CLS) {
    if (find_sdef_chain(cls_of(recv), name) != NULL || find_chain(class_of_value(recv), name, NULL) != NULL) return 0;
    for (c = cls_of(recv); c != NULL; c = c->super) {
      if (!program_class(c)) return gem_token(tokens, c->name, 1);
    }
    return gem_token(tokens, "Module", 0);  /* a program module: Module's instance methods */
  }
  if (tag_of(recv) == MRBBC_OBJ && find_obj_sdef(recv, name) != NULL) return 0;
  c = class_of_value(recv);
  if (c == NULL || find_chain(c, name, NULL) != NULL) return 0;
  for (; c != NULL; c = c->super) {
    if (!program_class(c)) return gem_token(tokens, c->name, 0);
    for (i = 0; i < c->ninc; i++) {
      if (!program_class(c->incs[i]) && gem_token(tokens, c->incs[i]->name, 0)) return 1;
    }
  }
  return 0;
}

/* a send site of a name some removed gem defines */
void mrbbc_gem_guard(const MV *recv, const char *name, const char *tokens) {
  if (gem_removed(recv, name, tokens)) no_method(name, recv);
}

/* The names of the program's symbols that removed gems define, with their tokens, registered at the start of the program:
 * a dynamic send (mrbbc_find_dyn) and respond_to? of one check them as a send site does. */
typedef struct GemLayer { const char *name, *tokens; } GemLayer;
static GemLayer *gem_layers;
static long gem_nlayers;
void mrbbc_gem_layer(const char *name, const char *tokens) {
  GemLayer *v = realloc(gem_layers, (size_t)(gem_nlayers + 1) * sizeof *v);
  if (v == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  gem_layers = v;
  gem_layers[gem_nlayers].name = name;
  gem_layers[gem_nlayers++].tokens = tokens;
}
static int gem_removed_dyn(const MV *recv, const char *name) {
  long i;
  for (i = 0; i < gem_nlayers; i++) {
    if (strcmp(gem_layers[i].name, name) == 0) return gem_removed(recv, name, gem_layers[i].tokens);
  }
  return 0;
}

/* The call of a name that no program method of the receiver answers and no builtin the lowering runs: a top-level def
 * under public_send is private; a builtin name is refused; anything else is mruby's NoMethodError. */
static void send_fail(const MV *recv, const char *key, int pub) __attribute__((noreturn));

static void send_fail(const MV *recv, const char *key, int pub) {
  if (pub) {
    MDef *d = find_def(object_cls()->defs, key);
    if (d != NULL && d->visibility != 0) visibility_error(recv, key, d->visibility);
  }
  if (builtin_name(key)) {
    char msg[256];
    snprintf(msg, sizeof msg, "send of the builtin method '%s' is not lowered yet", key);
    mrbbc_raise("NotImplementedError", msg);
  }
  no_method(key, recv);
}

void mrbbc_send_fail(const MV *recv, const char *name, int pub) { send_fail(recv, name, pub); }

/* The arities of the builtins that exist on one class only (the lowering sends a count outside them here, see lower_send). */
void mrbbc_arity_fail(const MV *recv, const char *name, long given) {
  static const struct {
    int tag;
    const char *name;
    long lo, hi; /* hi -1: any number from lo */
  } tbl[] = {
      {MRBBC_STR, "hash", 0, 0},       {MRBBC_STR, "bytesize", 0, 0},   {MRBBC_STR, "byteslice", 1, 2}, {MRBBC_STR, "chomp", 0, 1},
      {MRBBC_STR, "ord", 0, 0},        {MRBBC_STR, "rpartition", 1, 1}, {MRBBC_STR, "setbyte", 2, 2},
      {MRBBC_STR, "split", 0, 2},      {MRBBC_STR, "strip", 0, 0},     {MRBBC_ARY, "join", 0, 1},
      {MRBBC_ARY, "pop", 0, 1},
      /* include? takes one argument on each receiver that has it (a Module's too); fetch and delete on Array and Hash */
      {MRBBC_STR, "include?", 1, 1},   {MRBBC_ARY, "include?", 1, 1},   {MRBBC_HASH, "include?", 1, 1},
      {MRBBC_RANGE, "include?", 1, 1}, {MRBBC_CLS, "include?", 1, 1},   {MRBBC_ARY, "fetch", 1, 2},
      {MRBBC_HASH, "fetch", 1, 2},     {MRBBC_ARY, "delete", 1, 1},     {MRBBC_HASH, "delete", 1, 1},
      /* Hash#key takes the value, Module#ancestors nothing, and truncate at most the digits */
      {MRBBC_HASH, "key", 1, 1},       {MRBBC_CLS, "ancestors", 0, 0},  {MRBBC_INT, "truncate", 0, 1},
      {MRBBC_FLT, "truncate", 0, 1},   {MRBBC_BIG, "truncate", 0, 1}};
  size_t k;
  for (k = 0; k < sizeof tbl / sizeof tbl[0]; k++) {
    char msg[96];
    if (tag_of(recv) != tbl[k].tag || strcmp(tbl[k].name, name) != 0) continue;
    /* mruby names only the required count of fetch (its one-or-two arguments are a Ruby optional), and the one count otherwise */
    if (tbl[k].lo == tbl[k].hi || strcmp(name, "fetch") == 0) snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld)", given, tbl[k].lo);
    else snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld..%ld)", given, tbl[k].lo, tbl[k].hi);
    if (given < tbl[k].lo || (tbl[k].hi >= 0 && given > tbl[k].hi)) mrbbc_raise("ArgumentError", msg);
    break;
  }
  no_method(name, recv);
}

/* A call no method answered, in a program that defines method_missing: the receiver's method_missing (a private one too)
 * with the name as a Symbol before the arguments (argv[1..argc]); NoMethodError when it has none. */
void mrbbc_method_missing(MV *ret, const MV *argv, MV *blk, long argc, const char *name) {
  const MV *recv = &argv[0];
  MDef *d = NULL;
  MV *v;
  long k;
  if (tag_of(recv) == MRBBC_OBJ) {
    d = find_obj_sdef(recv, "method_missing");
    if (d == NULL) d = find_chain(obj_of(recv)->cls, "method_missing", NULL);
  } else if (tag_of(recv) == MRBBC_CLS) {
    d = find_sdef_chain(cls_of(recv), "method_missing");
  } else {
    d = find_chain(class_of_value(recv) != NULL ? class_of_value(recv) : object_cls(), "method_missing", NULL);
  }
  if (d == NULL || d->id < 0) no_method(name, recv);
  check_arity(d, argc + 1, 0);
  if (argc < 7) {
    MV local[8];
    MrbbcGCFrame frame;
    mrbbc_gc_enter(&frame, local, argc + 2);
    local[0] = *recv;
    local[1] = sym_value(intern(name));
    for (k = 0; k < argc; k++) local[k + 2] = argv[k + 1];
    mrbbc_user_call(d->id, ret, local, blk, argc + 1);
    mrbbc_gc_leave(&frame);
    return;
  }
  v = gc_alloc(GC_VEC, (size_t)(argc + 2) * sizeof(MV));
  v[0] = *recv;
  v[1] = sym_value(intern(name));
  for (k = 0; k < argc; k++) v[k + 2] = argv[k + 1];
  if (gc_top != NULL) gc_top->pin = v;
  mrbbc_user_call(d->id, ret, v, blk, argc + 1);
}

int mrbbc_send_splat(MV *ret, const MV *recv, const MV *ary, MV *blk, int pub) {
  char buf[256];
  const char *key;
  const MAry *a;
  MV *argv;
  long k, n;
  int id;
  if (tag_of(ary) != MRBBC_ARY) mrbbc_raise("TypeError", "expected Array");
  a = ary_of(ary);
  if (a->len == 0) mrbbc_raise("ArgumentError", "wrong number of arguments (given 0, expected 1+)");
  key = name_cstr(&a->items[0], buf, sizeof buf);
  n = a->len - 1;
  id = pub ? mrbbc_find_send(recv, key, n, 0) : mrbbc_find_any(recv, key, n, 0);
  if (id < 0) return 0;
  if (n < 8) {
    /* a few arguments (optcarrot's `send(*DISPATCH[op])` per instruction): the vector is a GC frame on this stack, left
     * when the method returns (an error's longjmp restores gc_top past it) */
    MV local[8];
    MrbbcGCFrame frame;
    mrbbc_gc_enter(&frame, local, n + 1);
    a = ary_of(ary);
    local[0] = *recv;
    for (k = 0; k < n; k++) local[k + 1] = a->items[k + 1];
    mrbbc_user_call(id, ret, local, blk, n);
    mrbbc_gc_leave(&frame);
    return 1;
  }
  argv = gc_alloc(GC_VEC, (size_t)(n + 1) * sizeof(MV));
  a = ary_of(ary);
  argv[0] = *recv;
  for (k = 0; k < n; k++) argv[k + 1] = a->items[k + 1];
  /* the vector is a root of the caller's frame while the method runs (as mrbbc_splat_argv's) */
  if (gc_top != NULL) gc_top->pin = argv;
  mrbbc_user_call(id, ret, argv, blk, n);
  return 1;
}

long mrbbc_splat_shift(MV *name, MV *arg1, const MV *ary) {
  const MAry *a;
  if (tag_of(ary) != MRBBC_ARY) mrbbc_raise("TypeError", "expected Array");
  a = ary_of(ary);
  if (a->len == 0) mrbbc_raise("ArgumentError", "wrong number of arguments (given 0, expected 1+)");
  *name = a->items[0];
  if (a->len > 1) *arg1 = a->items[1];
  return a->len - 1;
}

void mrbbc_alloc_splat(MV *dst, const MV *cls) {
  if (tag_of(cls) == MRBBC_CLS && (cls_of(cls) == builtin_cls(BC_CLASS) || cls_of(cls) == builtin_cls(BC_HASH) ||
                                   cls_of(cls) == builtin_cls(BC_ARRAY)))
    mrbbc_raise("NotImplementedError", "new of a builtin class with a splat of arguments is not lowered yet");
  mrbbc_alloc(dst, cls);
}

void mrbbc_send_fail_dyn(const MV *recv, const MV *name, int pub) {
  char buf[256];
  send_fail(recv, name_cstr(name, buf, sizeof buf), pub);
}

static int ivar_defined(const MV *self, const char *key) {
  MIvar **head = ivars_of(self), *v;
  if (head == NULL) return 0;
  for (v = *head; v != NULL; v = v->next) {
    if (strcmp(v->name, key) == 0) return 1;
  }
  return 0;
}

/* instance_variable_get (op MRBBC_IVAR_GET), instance_variable_set (SET, with val) and instance_variable_defined?
 * (DEFINED) of a name value. A name that is not an instance variable name (@ and an identifier) is a NameError. */
void mrbbc_ivar_dyn(MV *dst, const MV *self, const MV *name, const MV *val, int op) {
  char buf[256];
  const char *key = name_cstr(name, buf, sizeof buf);
  size_t i;
  int ok = key[0] == '@' && key[1] != '\0' && key[1] != '@' && !(key[1] >= '0' && key[1] <= '9');
  for (i = 1; ok && key[i] != '\0'; i++) {
    unsigned char ch = (unsigned char)key[i];
    ok = ch == '_' || ch >= 0x80 || (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
  }
  if (!ok) {
    char msg[300];
    snprintf(msg, sizeof msg, "'%s' is not allowed as an instance variable name", key);
    mrbbc_raise("NameError", msg);
  }
  if (op == MRBBC_IVAR_SET) {
    key = persist_name(key);
    mrbbc_setiv(self, key, val);
    *dst = *val;
  } else if (op == MRBBC_IVAR_GET) {
    mrbbc_getiv(dst, self, key);
  } else {
    *dst = bool_value(ivar_defined(self, key));
  }
}

/* attr_reader, attr_writer and attr_accessor (kind 0, 1, 2) of names known at run time, argv[1..argc] (a Symbol or a
 * String each), on the class self: each accessor is an entry of the class's methods with the lowering's run-time reader
 * (rid) or writer (wid) body and the instance variable in MDef.ivar, which mrbbc_dyn_attr_call reads. mode is the class
 * body's visibility slot (NULL: public). shadow lists the names ("\nname\n") of the calls the lowering runs as builtins
 * without looking at the program's methods: an accessor of one of those names is refused (NotImplementedError), since
 * those calls would not reach it. The value is nil, as mruby's. */
void mrbbc_attr_dyn(MV *dst, const MV *self, const MV *argv, long argc, int kind, int rid, int wid, const MV *mode,
                    const char *shadow) {
  static const char *const calls[] = {"attr_reader", "attr_writer", "attr_accessor"};
  long i;
  if (tag_of(self) != MRBBC_CLS) no_method(calls[kind], self);
  for (i = 1; i <= argc; i++) {
    char buf[256], ivar[258], key[262];
    const char *name = name_cstr(&argv[i], buf, sizeof buf), *iv;
    size_t k;
    int ok = name[0] != '\0' && !(name[0] >= '0' && name[0] <= '9');
    if (strlen(name) >= sizeof buf) mrbbc_raise("NameError", "a name this long is not lowered yet");
    for (k = 0; ok && name[k] != '\0'; k++) {
      unsigned char ch = (unsigned char)name[k];
      ok = ch == '_' || ch >= 0x80 || (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
    }
    snprintf(ivar, sizeof ivar, "@%s", name);
    if (!ok) {
      char msg[400];
      snprintf(msg, sizeof msg, "'%s' is not allowed as an instance variable name", ivar);
      mrbbc_raise("NameError", msg);
    }
    iv = persist_name(ivar);
    if (kind != 1) {
      MDef *d;
      snprintf(key, sizeof key, "\n%s\n", name);
      if (shadow != NULL && strstr(shadow, key) != NULL) {
        char msg[400];
        snprintf(msg, sizeof msg, "%s of '%s', a name the lowering calls as a builtin, is not lowered yet", calls[kind], name);
        mrbbc_raise("NotImplementedError", msg);
      }
      mrbbc_def_in(self, persist_name(name), rid, 0, 0, 2);
      d = find_def(cls_of(self)->defs, name);
      d->ivar = iv;
      if (mode != NULL) set_def_mode(d, mode);
    }
    if (kind != 0) {
      MDef *d;
      char setter[258];
      snprintf(setter, sizeof setter, "%s=", name);
      snprintf(key, sizeof key, "\n%s\n", setter);
      if (shadow != NULL && strstr(shadow, key) != NULL) {
        char msg[400];
        snprintf(msg, sizeof msg, "%s of '%s', a name the lowering calls as a builtin, is not lowered yet", calls[kind], setter);
        mrbbc_raise("NotImplementedError", msg);
      }
      mrbbc_def_in(self, persist_name(setter), wid, 1, 1, 2);
      d = find_def(cls_of(self)->defs, setter);
      d->ivar = iv;
      if (mode != NULL) set_def_mode(d, mode);
    }
  }
  *dst = nil_value();
}

/* The body of a run-time accessor (mrbbc_attr_dyn): the lookup that chose it (check_arity) left its instance variable in
 * pending_dyn_ivar. The reader gives self's instance variable; the writer sets it to argv[1] and gives that. */
void mrbbc_dyn_attr_call(MV *ret, MV *argv, int writer) {
  const char *ivar = pending_dyn_ivar;
  pending_dyn_ivar = NULL;
  if (ivar == NULL) mrbbc_raise("NotImplementedError", "a run-time accessor was called without its lookup");
  if (writer) mrbbc_setiv(&argv[0], ivar, &argv[1]);
  mrbbc_getiv(ret, &argv[0], ivar);
}

/* send of a name value that is none of the names the lowering knows: the run-time accessor of the name on recv's class
 * chain (its id, checked for the count and, under public_send, the visibility), or -1. */
int mrbbc_dyn_attr_find(const MV *recv, const MV *name, long argc, int pub) {
  char buf[256];
  const char *key = name_cstr(name, buf, sizeof buf);
  MDef *d = NULL;
  if (tag_of(recv) == MRBBC_OBJ) {
    d = find_obj_sdef(recv, key);
    if (d == NULL) d = find_chain(obj_of(recv)->cls, key, NULL);
  } else if (tag_of(recv) == MRBBC_CLS) {
    d = find_sdef_chain(cls_of(recv), key);
  }
  if (d == NULL || d->ivar == NULL) return -1;
  if (pub && d->visibility != 0) visibility_error(recv, key, d->visibility);
  return check_arity(d, argc, 0);
}

/* define_method(name) { ... } (singleton 0) and define_singleton_method (singleton 1), of self or a receiver (self): an entry
 * of the class's methods (of a class's or an object's singleton methods) with the lowering's define_method body (id) and the
 * block in MDef.proc, which that body (mrbbc_dm_call) runs with the receiver as self. min and max are the block's arity
 * (a literal block's parameters, as the lowering read them, checked as a method's); min -1 is a block value the lowering does
 * not see: a lambda's arity, and any count for another block. A Symbol or a String is a name (TypeError otherwise); a nil
 * block is CRuby's ArgumentError, a Method or a Symbol block is refused (NotImplementedError). define_method needs a class
 * or module self (the main object defines on Object, public, as CRuby's main does; NoMethodError otherwise),
 * define_singleton_method a class or an object. mode is the class body's visibility slot (NULL: public). shadow lists the
 * names the lowering calls as builtins without a lookup (see mrbbc_attr_dyn): a method of one of those is refused, since
 * those calls would not reach it (NULL when every name the program defines this way is known to the lowering). The value is
 * the name's Symbol. */
void mrbbc_define_method(MV *dst, const MV *self, const MV *name, const MV *body, int id, long min, long max, int flags,
                         const MV *mode, const char *shadow) {
  const int singleton = flags & 1;
  MV roots[2];
  MrbbcGCFrame frame;
  char buf[256], key[262];
  const char *s, *call = singleton ? "define_singleton_method" : "define_method";
  MDef **list = NULL, *d;
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *self;
  roots[1] = *body;
  if (!singleton && tag_of(&roots[0]) != MRBBC_CLS && !is_main_object(&roots[0])) no_method(call, &roots[0]);
  if (singleton && tag_of(&roots[0]) != MRBBC_CLS && tag_of(&roots[0]) != MRBBC_OBJ)
    mrbbc_raise("TypeError", "a singleton method is defined on a class or an object (not lowered yet for this receiver)");
  s = persist_name(name_cstr(name, buf, sizeof buf));
  if (tag_of(&roots[1]) == MRBBC_NIL) mrbbc_raise("ArgumentError", "tried to create Proc object without a block");
  if (tag_of(&roots[1]) != MRBBC_BLK || clo_of(&roots[1])->meth || clo_of(&roots[1])->collect) {
    char msg[400];
    snprintf(msg, sizeof msg, "%s of '%s' with a body that is not a block is not lowered yet", call, s);
    mrbbc_raise("NotImplementedError", msg);
  }
  if (min < 0) {
    min = clo_of(&roots[1])->lambda ? clo_of(&roots[1])->lam_min : 0;
    max = clo_of(&roots[1])->lambda ? clo_of(&roots[1])->lam_max : -1;
  }
  snprintf(key, sizeof key, "\n%s\n", s);
  if (shadow != NULL && strstr(shadow, key) != NULL) {
    char msg[400];
    snprintf(msg, sizeof msg, "%s of '%s', a name the lowering calls as a builtin, is not lowered yet", call, s);
    mrbbc_raise("NotImplementedError", msg);
  }
  check_mutable(&roots[0]);
  if (tag_of(&roots[0]) == MRBBC_CLS) list = singleton ? &cls_of(&roots[0])->sdefs : &cls_of(&roots[0])->defs;
  else if (singleton) list = &obj_of(&roots[0])->sdefs;
  else list = &object_cls()->defs;
  add_def(list, s, id, min, max, (flags & 2) ? 1 : 0);
  d = find_def(*list, s);
  d->has_proc = 1;
  d->proc = roots[1];
  d->dm_sym = intern(s);
  if (tag_of(&roots[0]) == MRBBC_CLS) {
    d->dm_owner = cls_of(&roots[0]);
    d->dm_kind = singleton ? OWNER_CLASS_SINGLETON : OWNER_INSTANCE;
  } else {
    d->dm_owner = singleton ? NULL : object_cls();
    d->dm_kind = singleton ? OWNER_OBJECT_SINGLETON : OWNER_INSTANCE;
  }
  if (mode != NULL) set_def_mode(d, mode);
  *dst = sym_value(intern(s));
  mrbbc_gc_leave(&frame);
}

/* The body of a method define_method made (mrbbc_define_method): the lookup that chose it (check_arity) left its block in
 * pending_dm_proc. The block runs with self argv[0] (the receiver) and the arguments argv[1..argc], and the keyword hash of
 * the call (kw 1) as one more unless the block takes keywords (mrbbc_dm_kw). The block's value is the method's; a `return` in
 * a block within it (pending for the block's home, which the define_method block shares) ends it with its value, as a return
 * in a lambda does, and so does a `break` out of the block itself (one the lowering did not make a lambda body's: a block
 * value, `define_method(:m, &b)`; CRuby's). blk, the block the defined method's call gave, is the block's &b parameter
 * (block_param_next, which its prologue takes: mrbbc_blk_param).
 *
 * The call's record (a frame of DM_ROOTS values: the block, the marker dm_marker, the class the entry was defined on, the
 * name it defined and the owner's kind) is the frame just below the body's own (with the home's frame between them):
 * mrbbc_dm_super finds it from the body's frame. */
enum { DM_ROOTS = 5 };
static MV block_param_next;
static long dm_marker_sym = -1;
static MV dm_marker(void) {
  if (dm_marker_sym < 0) dm_marker_sym = intern("\001mrbbc define_method call");
  return sym_value(dm_marker_sym);
}
static int is_dm_record(const MrbbcGCFrame *f) {
  MV m;
  if (f == NULL || f->n != DM_ROOTS || dm_marker_sym < 0) return 0;
  m = dm_marker();
  return tag_of(&f->base[1]) == MRBBC_SYM && sym_of(&f->base[1]) == sym_of(&m);
}

void mrbbc_dm_call(MV *ret, MV *argv, const MV *blk, long argc, long kw) {
  MV roots[DM_ROOTS];
  MrbbcGCFrame frame, live;
  MV *home, *made;
  if (pending_dm_proc == NULL) mrbbc_raise("NotImplementedError", "a define_method body was called without its lookup");
  mrbbc_gc_enter(&frame, roots, DM_ROOTS);
  roots[0] = *pending_dm_proc;
  pending_dm_proc = NULL;
  roots[1] = dm_marker();
  roots[2] = pending_dm_owner != NULL ? ptr_value(MRBBC_CLS, pending_dm_owner) : nil_value();
  roots[3] = pending_dm_sym >= 0 ? sym_value(pending_dm_sym) : nil_value();
  roots[4] = int_value(pending_dm_kind);
  /* the keyword hash is a positional argument of a block without keyword parameters, else the block's prologue takes it */
  if (pending_dm_kd) dm_entry_kw = kw;
  else if (kw == 1) argc += 1;
  home = clo_of(&roots[0])->home;
  made = clo_of(&roots[0])->frame;
  /* the home is live while the method runs (frame_live: a return out of a block in the body is not a LocalJumpError, even
   * when the body that made the define_method block has returned): a frame of no roots whose base is the home */
  if (home != NULL) mrbbc_gc_enter(&live, home, 0);
  block_param_next = *blk;
  mrbbc_user_yield(ret, &roots[0], argv, argc);
  block_param_next = nil_value();
  if (unwind_pending && !unwind_break && home != NULL && unwind_home == home) {
    *ret = unwind_value;
    unwind_pending = 0;
  } else if (unwind_pending && unwind_break && made != NULL && unwind_home == made) {
    *ret = unwind_value;
    unwind_pending = 0;
    unwind_break = 0;
  }
  mrbbc_gc_leave(&frame);
}

/* The record of the define_method call (mrbbc_dm_call) whose body runs in frame body, or NULL. A region of the body (a rescue)
 * may register the same frame again, so each record of it is tried. */
static MrbbcGCFrame *dm_record(const MV *body) {
  MrbbcGCFrame *f, *p;
  for (f = gc_top; f != NULL; f = f->prev) {
    if (f->base != body) continue;
    p = f->prev;
    if (p != NULL && p->n == 0 && !is_dm_record(p)) p = p->prev;
    if (is_dm_record(p)) return p;
  }
  return NULL;
}

/* super(args) in a define_method body whose frame is body (or a block in it): the superclass method of the name define_method
 * defined, from the class it defined it on (an alias of it still looks up the defined name, as CRuby's does). Its number,
 * or -1 for the builtin initialize, as mrbbc_find_super's. */
int mrbbc_dm_super(const MV *self, const MV *body, long argc, long kw) {
  MrbbcGCFrame *r = dm_record(body);
  if (r == NULL || tag_of(&r->base[3]) != MRBBC_SYM)
    mrbbc_raise("NotImplementedError", "super in a define_method block called outside its method is not lowered yet");
  return super_lookup(self, tag_of(&r->base[2]) == MRBBC_CLS ? cls_of(&r->base[2]) : NULL, (int)int_of(&r->base[4]),
                      sym_of(&r->base[3]), argc, kw);
}

/* a zsuper in a define_method body: CRuby's RuntimeError */
void mrbbc_dm_zsuper(void) {
  mrbbc_raise("RuntimeError", "implicit argument passing of super from method defined by define_method() is not supported."
                              " Specify all arguments explicitly.");
}

long mrbbc_dm_kw(void) {
  long kw = dm_entry_kw;
  dm_entry_kw = 0;
  return kw;
}

/* The argument vector of a send of the family with a splat and keyword arguments (`public_send(*a, **kw)`, `send(name,
 * *args, k: 1)`: ary is [name, args...]): self, the elements after the name, then the keyword hash; the name goes to *name.
 * The count is the array's length less one (an empty array is ArgumentError, as mrbbc_splat_shift's). */
MV *mrbbc_splat_argv_name(MV *name, const MV *self, const MV *ary, const MV *kw) {
  const MAry *a;
  MV *argv;
  long k, n;
  if (tag_of(ary) != MRBBC_ARY) mrbbc_raise("TypeError", "expected Array");
  a = ary_of(ary);
  if (a->len == 0) mrbbc_raise("ArgumentError", "wrong number of arguments (given 0, expected 1+)");
  n = a->len - 1;
  *name = a->items[0];
  argv = gc_alloc(GC_VEC, (size_t)(n + 2) * sizeof(MV));
  a = ary_of(ary);
  argv[0] = *self;
  for (k = 0; k < n; k++) argv[k + 1] = a->items[k + 1];
  argv[n + 1] = *kw;
  if (gc_top != NULL) gc_top->pin = argv;
  return argv;
}
long mrbbc_splat_name_argc(const MV *ary) { return mrbbc_ary_len(ary) - 1; }

/* A constant of the class c, or of its superclasses, or of Object (the top level, where a class is found by its name).
 * Returns 0 when there is none. */
static int const_lookup(MV *out, MClass *c, const char *seg) {
  MClass *k;
  for (k = c; k != NULL; k = k->super) {
    MConst *e = const_find(k, seg);
    if (e != NULL) {
      *out = e->val;
      return 1;
    }
    if (k != object_cls()) {
      char full[512];
      MClass *f;
      snprintf(full, sizeof full, "%s::%s", k->name, seg);
      f = find_full(full);
      if (f != NULL) {
        set_obj(out, MRBBC_CLS, f);
        return 1;
      }
    }
  }
  if (c != object_cls()) return const_lookup(out, object_cls(), seg);
  if (strcmp(seg, "Object") == 0) {
    set_obj(out, MRBBC_CLS, object_cls());
    return 1;
  }
  {
    MClass *f = find_class(seg);
    if (f != NULL) {
      set_obj(out, MRBBC_CLS, f);
      return 1;
    }
  }
  return 0;
}

/* mod.const_get(name) for a Symbol or a String name, which may be a path (A::B; a leading :: is a wrong name, as in
 * mruby). Each segment is looked up in the class the one before it names. A missing constant is a NameError naming the
 * path. */
void mrbbc_const_get(MV *dst, const MV *mod, const MV *name) {
  char buf[256], path[256], seg[128];
  const char *key;
  char *p;
  MV cur = *mod;
  if (tag_of(mod) != MRBBC_CLS) mrbbc_no_method(mod, "const_get");
  key = name_cstr(name, buf, sizeof buf);
  snprintf(path, sizeof path, "%s", key);
  p = path;
  for (;;) {
    char *sep = strstr(p, "::");
    size_t n = sep != NULL ? (size_t)(sep - p) : strlen(p);
    MV val;
    if (n == 0 || n >= sizeof seg || p[0] < 'A' || p[0] > 'Z') {
      char msg[300];
      snprintf(msg, sizeof msg, "wrong constant name %s", key);
      mrbbc_raise("NameError", msg);
    }
    memcpy(seg, p, n);
    seg[n] = '\0';
    if (!const_lookup(&val, cls_of(&cur), seg)) {
      if (cls_of(&cur) == object_cls()) {
        mrbbc_getconst(&val, seg);  /* raises NameError, or NotImplementedError for a core constant */
      } else {
        char msg[600];
        snprintf(msg, sizeof msg, "uninitialized constant %s::%s", cls_of(&cur)->name, seg);
        mrbbc_raise("NameError", msg);
      }
    }
    if (sep == NULL) {
      *dst = val;
      return;
    }
    if (tag_of(&val) != MRBBC_CLS) {
      char msg[300];
      snprintf(msg, sizeof msg, "%s is not a class/module", seg);
      mrbbc_raise("TypeError", msg);
    }
    cur = val;
    p = sep + 2;
  }
}

/* recv.is_a?(arg) (vm.c's obj_is_kind_of): the class of recv or one of its superclasses is arg, or arg is a module one of them
 * includes (or the singleton of a class recv extends). recv.instance_of?(arg): the class of recv is arg. recv.respond_to?(arg) (mrb_respond_to): the program defines the name on
 * recv's class chain (a top-level def is public in this mruby, so it counts). Any other name is an error, as the builtin
 * names are not listed. */
/* respond_to?'s include_all while mrbbc_reflect answers it (the argument respond_to_missing? gets) */
static MV respond_all;
static int respond_all_on;
void mrbbc_reflect(MV *dst, const MV *recv, const MV *arg, int which) {
  MV roots[2];
  MrbbcGCFrame frame;
  MClass *from;
  int ans = 0;
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *recv;
  roots[1] = *arg;
  from = class_of_value(&roots[0]);
  if (from == NULL) mrbbc_raise("NotImplementedError", "a reflection method of this value is not lowered yet");
  if (which == MRBBC_R_IS_A || which == MRBBC_R_INSTANCE_OF) {
    if (tag_of(&roots[1]) != MRBBC_CLS) {
      /* mruby's message is the argument's to_s (mrb_obj_as_string) */
      MV s = to_s_string(&roots[1]);
      char msg[256];
      long n = str_of(&s)->len < 200 ? str_of(&s)->len : 200;
      if (mrbbc_unwinding()) { mrbbc_gc_leave(&frame); return; }
      snprintf(msg, sizeof msg, "%.*s is not class/module", (int)n, str_of(&s)->p);
      mrbbc_raise("TypeError", msg);
    }
    if (which == MRBBC_R_INSTANCE_OF) {
      ans = from == cls_of(&roots[1]);
    } else if (!cls_of(&roots[1])->is_module) {
      MClass *c;
      for (c = from; c != NULL && ans == 0; c = super_cls(c)) ans = c == cls_of(&roots[1]);
    } else {
      /* a module: one that the class or a superclass includes (or that the object's singleton extends) */
      ans = has_ancestor(from, cls_of(&roots[1])) || extends_module(&roots[0], cls_of(&roots[1]));
    }
  } else {
    char name[256];
    const char *key;
    MClass *where = NULL;
    if (tag_of(&roots[1]) == MRBBC_SYM) {
      key = sym_of(&roots[1]);
    } else if (tag_of(&roots[1]) == MRBBC_STR && str_of(&roots[1])->len < (long)sizeof name) {
      long n = str_of(&roots[1])->len;
      memcpy(name, str_of(&roots[1])->p, (size_t)n);
      name[n] = '\0';
      key = name;
    } else {
      Buf b = BUF_INIT;
      char msg[256];
      inspect_value(&b, &roots[1]);
      snprintf(msg, sizeof msg, "%.*s is not a symbol nor a string", (int)(b.n < 200 ? b.n : 200), b.p ? b.p : "");
      buf_release(&b);
      mrbbc_raise("TypeError", msg);
    }
    ans = find_chain(from, key, &where) != NULL;
    /* a class or module also answers its singleton methods (its own and its superclasses') */
    if (!ans && tag_of(&roots[0]) == MRBBC_CLS) {
      MClass *c;
      for (c = cls_of(&roots[0]); c != NULL && !ans; c = c->super) ans = find_def(c->sdefs, key) != NULL;
    }
    if (ans) {
      /* found */
    } else if (gem_nlayers != 0 && gem_removed_dyn(&roots[0], key)) {
      /* a builtin of a gem the build leaves out: false */
    } else if (find_chain(from, "respond_to_missing?", &where) != NULL) {
      /* the program's respond_to_missing?(name as a Symbol, include_all) answers (respond_all: respond_to?'s second
       * argument, false without one) */
      MDef *d = find_chain(from, "respond_to_missing?", &where);
      MV local[3], r = nil_value(), nil = nil_value();
      MrbbcGCFrame mframe;
      if (d->id < 0) mrbbc_raise("NotImplementedError", "respond_to? with respond_to_missing? is not lowered yet");
      check_arity(d, 2, 0);
      mrbbc_gc_enter(&mframe, local, 3);
      local[0] = roots[0];
      local[1] = sym_value(intern_copy(key));
      local[2] = respond_all_on ? respond_all : bool_value(0);
      mrbbc_user_call(d->id, &r, local, &nil, 2);
      mrbbc_gc_leave(&mframe);
      if (mrbbc_unwinding()) {
        mrbbc_gc_leave(&frame);
        return;
      }
      ans = tag_of(&r) != MRBBC_NIL && tag_of(&r) != MRBBC_FALSE;
    } else if (strcmp(key, "size") == 0) {
      int tag = tag_of(&roots[0]);
      if (tag == MRBBC_RANGE || tag == MRBBC_BIG || tag == MRBBC_MATCH || from->is_struct)
        mrbbc_raise("NotImplementedError", "respond_to? of a builtin method is not lowered yet");
      ans = tag == MRBBC_ARY || tag == MRBBC_HASH || tag == MRBBC_STR || tag == MRBBC_SYM || tag == MRBBC_INT || is_set(&roots[0]);
    } else if (strcmp(key, "force_encoding") == 0)
      ans = tag_of(&roots[0]) == MRBBC_STR;
    else if (tag_of(&roots[0]) == MRBBC_HASH &&
             (strcmp(key, "string") == 0 || strcmp(key, "parameters") == 0))
      ans = 0;  /* These names belong to other builtin classes, not Hash. */
    else if (tag_of(&roots[0]) == MRBBC_TIME && time_responds(key))
      ans = 1;
    /* a builtin method of mruby may answer true: refused, as the lowering does not run builtins by name */
    else if (builtin_name(key))
      mrbbc_raise("NotImplementedError", "respond_to? of a builtin method is not lowered yet");
    /* any other name the program does not define: false */
  }
  mrbbc_gc_leave(&frame);
  *dst = bool_value(ans);
}

/* respond_to?(name) and respond_to?(name, include_all) (n 1 or 2), of a receiver or of self: mrbbc_reflect's answer, then,
 * as CRuby's, a private or protected method of the program answers false unless include_all is truthy (the pinned mruby
 * counts them either way). */
void mrbbc_respond_to(MV *dst, const MV *recv, const MV *name, const MV *all, long n) {
  MV ans;
  respond_all = n >= 2 ? *all : bool_value(0);
  respond_all_on = 1;
  mrbbc_reflect(&ans, recv, name, MRBBC_R_RESPOND_TO);
  respond_all_on = 0;
  if (mrbbc_unwinding()) return;
  if (tag_of(&ans) == MRBBC_TRUE && (n < 2 || tag_of(all) == MRBBC_NIL || tag_of(all) == MRBBC_FALSE)) {
    char held[256];
    MClass *from = class_of_value(recv);
    const char *key = tag_of(name) == MRBBC_SYM ? sym_of(name) : name_cstr(name, held, sizeof held);
    MDef *d = from != NULL ? find_chain(from, key, NULL) : NULL;
    if (d != NULL && d->visibility != 0) ans = bool_value(0);
  }
  *dst = ans;
}

/* A block is either a closure of the module or a Symbol as vm.c's SENDB accepts (&:first, for example). */
/* Native methods: the hook of the gem that registered them (see mrbrt.h). */
static MrbbcNativeHook native_hook = NULL;
void mrbbc_set_native_hook(MrbbcNativeHook hook) { native_hook = hook; }
void mrbbc_native_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) {
  /* the lowered dispatcher calls this after its program branches, so a program method's id is already served: ignore it */
  if (id < MRBBC_NATIVE_ID_BASE) return;
  if (native_hook == NULL || !native_hook(id, ret, argv, blk, argc))
    mrbbc_raise("NotImplementedError", "a method of this program has no body in the runtime");
}
void mrbbc_native_user_call_kw(int id, MV *ret, MV *argv, MV *blk, long argc, long kw) {
  mrbbc_native_user_call(id, ret, argv, blk, argc + (kw == 1 ? 1 : 0));
}

static void method_invoke(MV *ret, const MV *m, MV *argv, long argc);

static int frame_live(const MV *home);
/* The block a call of a block value hands to it (`pr.call(args) { ... }`, mrbbc_call_any_blk): taken by the next yield, which
 * leaves it in block_param_next for the block's prologue (mrbbc_blk_param: its &b parameter). Every block function is entered
 * through mrbbc_yield, which sets block_param_next (nil when the call gave no block) just before it. */
static MV yield_given;
static int yield_given_on = 0;
static MV block_param_next;

void mrbbc_blk_param(MV *dst) {
  *dst = block_param_next;
  block_param_next = nil_value();
}

void mrbbc_call_any_blk(MV *ret, const MV *recv, MV *argv, long argc, const MV *blk) {
  if (tag_of(recv) != MRBBC_BLK) mrbbc_raise("NoMethodError", "undefined method 'call' for this value");
  if (tag_of(blk) != MRBBC_BLK && tag_of(blk) != MRBBC_NIL)
    mrbbc_raise("NotImplementedError", "a block given to the call of this value is not lowered yet");
  yield_given = *blk;
  yield_given_on = 1;
  mrbbc_yield(ret, recv, argv, argc);
}

void mrbbc_yield(MV *ret, const MV *blk, MV *argv, long argc) {
  MV roots[2];
  MrbbcGCFrame frame;
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *blk;
  roots[1] = nil_value();
  if (yield_given_on) {
    roots[1] = yield_given;
    yield_given_on = 0;
    yield_given = nil_value();
    if (tag_of(&roots[1]) != MRBBC_NIL && (tag_of(&roots[0]) != MRBBC_BLK || clo_of(&roots[0])->meth || clo_of(&roots[0])->collect))
      mrbbc_raise("NotImplementedError", "a block given to the call of this value is not lowered yet");
  }
  if (tag_of(&roots[0]) == MRBBC_SYM) {
    const char *name = sym_of(&roots[0]);
    int id, method = -1;
    if (argc == 0) mrbbc_raise("ArgumentError", "no receiver given");
    /* Symbol#to_proc uses funcall, including private Object methods, as mruby's generated proc does. */
    id = user_method(&argv[1], name, argc - 1);
    if (id >= 0) {
      MV nil = nil_value();
      mrbbc_user_call(id, ret, argv + 1, &nil, argc - 1);
    } else {
      /* the zero-argument builtins a Symbol block names (mrbbc_send0 by code) */
      static const struct { const char *name; int code; } sym_methods[] = {
        {"first", MRBBC_M_FIRST}, {"pop", MRBBC_M_POP}, {"size", MRBBC_M_SIZE}, {"bytesize", MRBBC_M_BYTESIZE}, {"__to_int", MRBBC_M_TO_INT}, {"__svalue", MRBBC_M_SVALUE}, {"hash", MRBBC_M_HASH}, {"path", MRBBC_M_PATH},
        {"b", MRBBC_M_BINARY}, {"last", MRBBC_M_LAST}, {"begin", MRBBC_M_RANGE_BEGIN}, {"end", MRBBC_M_RANGE_END},
        {"exclude_end?", MRBBC_M_RANGE_EXCLUDE}, {"max", MRBBC_M_MAX}, {"length", MRBBC_M_LENGTH}, {"to_s", MRBBC_M_TO_S},
        {"inspect", MRBBC_M_INSPECT}, {"!", MRBBC_M_NOT}, {"join", MRBBC_M_JOIN}, {"nil?", MRBBC_M_NIL_P},
        {"empty?", MRBBC_M_EMPTY_P}, {"to_sym", MRBBC_M_TO_SYM}, {"intern", MRBBC_M_INTERN}, {"abs", MRBBC_M_ABS},
        {"to_i", MRBBC_M_TO_I}, {"to_f", MRBBC_M_TO_F}, {"to_a", MRBBC_M_TO_A}, {"ord", MRBBC_M_ORD}, {"chr", MRBBC_M_CHR},
        {"bit_length", MRBBC_M_BIT_LENGTH}, {"zero?", MRBBC_M_ZERO_P}, {"positive?", MRBBC_M_POSITIVE_P},
        {"negative?", MRBBC_M_NEGATIVE_P}, {"even?", MRBBC_M_EVEN_P}, {"odd?", MRBBC_M_ODD_P}, {"min", MRBBC_M_MIN},
        {"keys", MRBBC_M_KEYS}, {"values", MRBBC_M_VALUES}, {"sort", MRBBC_M_SORT}, {"uniq", MRBBC_M_UNIQ},
        {"compact", MRBBC_M_COMPACT}, {"flatten", MRBBC_M_FLATTEN}, {"chars", MRBBC_M_CHARS}, {"bytes", MRBBC_M_BYTES},
        {"reverse", MRBBC_M_REVERSE}, {"dup", MRBBC_M_DUP}, {"freeze", MRBBC_M_FREEZE}, {"class", MRBBC_M_CLASS},
        {"name", MRBBC_M_NAME}, {"-@", MRBBC_M_UMINUS}, {"truncate", MRBBC_M_TRUNCATE}, {"tally", MRBBC_M_TALLY},
        {"message", MRBBC_M_MESSAGE}, {"split", MRBBC_M_SPLIT}};
      size_t t;
      for (t = 0; t < sizeof sym_methods / sizeof sym_methods[0] && method < 0; t++)
        if (strcmp(name, sym_methods[t].name) == 0) method = sym_methods[t].code;
      if (method < 0 || argc != 1) mrbbc_raise("NotImplementedError", "this Symbol block call is not lowered yet");
      mrbbc_send0(ret, &argv[1], method);
    }
  } else {
    if (tag_of(&roots[0]) != MRBBC_BLK) {
      char message[128];
      if (tag_of(&roots[0]) == MRBBC_NIL) mrbbc_raise("LocalJumpError", "unexpected yield");
      snprintf(message, sizeof message, "can't convert %s into Proc", class_name(&roots[0]));
      mrbbc_raise("TypeError", message);
    }
    if (clo_of(&roots[0])->collect) {
      /* the block of to_enum's call (mrbbc_to_enum): the yielded values are the Enumerator's elements */
      MV item;
      long k;
      if (argc < 2) clo_of(&roots[0])->collect_single = 1;
      if (argc == 1) {
        item = argv[1];
      } else {
        mrbbc_ary_new(&item, argc);
        for (k = 1; k <= argc; k++) mrbbc_ary_push(&item, &argv[k]);
      }
      mrbbc_ary_push(&clo_of(&roots[0])->self, &item);
      *ret = nil_value();
      mrbbc_gc_leave(&frame);
      return;
    }
    if (clo_of(&roots[0])->spread) {
      /* the block of a call on an Enumerator's values that are several per element (enum_multi_block): the element's items
       * are the arguments, as the Enumerator's yield of several values gives them (|x| takes the first, |*x| all) */
      MV sargv[17];
      MrbbcGCFrame sframe;
      long k, n;
      if (tag_of(&roots[1]) != MRBBC_NIL) mrbbc_raise("NotImplementedError", "a block given to the call of this value is not lowered yet");
      if (argc != 1 || tag_of(&argv[1]) != MRBBC_ARY) {
        MV inner = clo_of(&roots[0])->self;
        mrbbc_yield(ret, &inner, argv, argc);
        mrbbc_gc_leave(&frame);
        return;
      }
      n = ary_of(&argv[1])->len;
      if (n > 16) mrbbc_raise("NotImplementedError", "an Enumerator's yield of more than 16 values is not lowered yet");
      mrbbc_gc_enter(&sframe, sargv, 17);
      sargv[0] = argv[0];
      for (k = 0; k < n; k++) sargv[k + 1] = ary_of(&argv[1])->items[k];
      for (k = n + 1; k < 17; k++) sargv[k] = nil_value();
      roots[1] = clo_of(&roots[0])->self;
      mrbbc_yield(ret, &roots[1], sargv, n);
      mrbbc_gc_leave(&sframe);
      mrbbc_gc_leave(&frame);
      return;
    }
    if (clo_of(&roots[0])->meth) {
      /* a Method given as a block (&m), or called (call, [], .()): the method runs with the arguments */
      method_invoke(ret, &roots[0], argv, argc);
      mrbbc_gc_leave(&frame);
      return;
    }
    if (clo_of(&roots[0])->lambda &&
        (argc < clo_of(&roots[0])->lam_min || (clo_of(&roots[0])->lam_max >= 0 && argc > clo_of(&roots[0])->lam_max))) {
      char msg[96];
      if (clo_of(&roots[0])->lam_max == clo_of(&roots[0])->lam_min) snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld)", argc, clo_of(&roots[0])->lam_min);
      else if (clo_of(&roots[0])->lam_max < 0) snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld+)", argc, clo_of(&roots[0])->lam_min);
      else snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld..%ld)", argc, clo_of(&roots[0])->lam_min, clo_of(&roots[0])->lam_max);
      mrbbc_raise("ArgumentError", msg);
    }
    mrbbc_blk_args(argv, &roots[0]);
    block_param_next = roots[1];
    mrbbc_user_yield(ret, &roots[0], argv, argc);
    /* a return in the body of lambda { } (pending for the lambda's home) ends the lambda with its value */
    if (clo_of(&roots[0])->returns_here && unwind_pending && !unwind_break && unwind_home == clo_of(&roots[0])->home) {
      *ret = unwind_value;
      unwind_pending = 0;
    }
    /* a block kept past its home's call (a method's block parameter stored, then called): a return or break out of it has
     * no frame to take it, mruby's LocalJumpError */
    if (unwind_pending && !frame_live(unwind_home)) {
      int was_break = unwind_break;
      unwind_pending = 0;
      unwind_break = 0;
      mrbbc_raise("LocalJumpError", was_break ? "break from proc-closure" : "unexpected return");
    }
  }
  mrbbc_gc_leave(&frame);
}

/* Use the linked Enumerator when available. Standalone programs without it still collect eagerly. */
void mrbbc_to_enum(MV *ret, MV *argv, long argc) {
  MV roots[3 + 16];
  MrbbcGCFrame frame;
  MClass *enumerator = find_class("Enumerator");
  char buf[256];
  const char *key = "each";
  long n = argc > 0 ? argc - 1 : 0, k;
  int id;
  mrbbc_gc_enter(&frame, roots, 3 + 16);
  if (argc > 14) mrbbc_raise("NotImplementedError", "to_enum with more than 14 arguments is not lowered yet");
  if (enumerator != NULL) {
    set_obj(&roots[0], MRBBC_CLS, enumerator);
    for (k = 0; k <= argc; k++) roots[4 + k] = argv[k];
    mrbbc_alloc(&roots[3], &roots[0]);
    id = mrbbc_find_init(&roots[3], argc + 1, 0);
    if (id >= 0) mrbbc_user_call(id, &roots[2], &roots[3], &roots[1], argc + 1);
    *ret = roots[3];
    mrbbc_gc_leave(&frame);
    return;
  }
  if (argc > 0) key = persist_name(name_cstr(&argv[1], buf, sizeof buf));
  id = user_method(&argv[0], key, n);
  if (id < 0) {
    char msg[320];
    snprintf(msg, sizeof msg, "to_enum of '%s' is not lowered yet (only a program method of an object)", key);
    mrbbc_raise("NotImplementedError", msg);
  }
  mrbbc_ary_new(&roots[0], 0);
  mrbbc_block(&roots[1], NULL, -1, &roots[0], NULL, NULL);
  clo_of(&roots[1])->collect = 1;
  roots[3] = argv[0];
  for (k = 0; k < n; k++) roots[4 + k] = argv[k + 2];
  mrbbc_user_call(id, &roots[2], &roots[3], &roots[1], n);
  /* every yield gave two or more values: the Enumerator yields them as several (enum_multi_block) */
  if (!clo_of(&roots[1])->collect_single && ary_of(&roots[0])->len > 0) HDR(ptr_of(&roots[0]))->multi = MULTI_VALUES;
  *ret = roots[0];
  mrbbc_gc_leave(&frame);
}

/* to_enum(name = :each, *args).each { ... } and enum_for (the lowering's enum_each_site; argv[0] the receiver, argv[1..argc] the
 * name and the arguments): the program method `name` called with the arguments and the block, so the each yields what the
 * method yields and its value is the method's, as CRuby's Enumerator#each. A builtin method is not lowered. */
void mrbbc_enum_each(MV *ret, MV *argv, long argc, const MV *blk) {
  MV roots[1 + 16];
  MrbbcGCFrame frame;
  char buf[256];
  const char *key = "each";
  long n = argc > 0 ? argc - 1 : 0, k;
  int id;
  if (n > 15) mrbbc_raise("NotImplementedError", "to_enum with more than 15 arguments is not lowered yet");
  if (argc > 0) key = persist_name(name_cstr(&argv[1], buf, sizeof buf));
  id = user_method(&argv[0], key, n);
  if (id < 0) {
    char msg[320];
    snprintf(msg, sizeof msg, "to_enum of '%s' is not lowered yet (only a program method of an object)", key);
    mrbbc_raise("NotImplementedError", msg);
  }
  mrbbc_gc_enter(&frame, roots, 1 + 16);
  roots[0] = *blk;
  roots[1] = argv[0];
  for (k = 0; k < n; k++) roots[2 + k] = argv[k + 2];
  mrbbc_user_call(id, ret, &roots[1], &roots[0], n);
  mrbbc_gc_leave(&frame);
}

/* Method objects (Kernel#method and recv.method, with a Symbol or String name). The lookup is the one a call with self (or
 * the explicit receiver) makes, private methods included: an object's singleton methods, then its class chain; a class's
 * singleton methods, then Object's; any other value: a builtin of method_builtins, else Object's (the program's top-level
 * methods). Another builtin name raises NotImplementedError, and a name nothing answers NameError (mruby-method's message).
 * Calling a Method (mrbbc_yield) checks the count against the arity the lookup found and runs that body. */
static const struct {
  int tag;
  const char *name;
  long min, max, arity;
} method_builtins[] = {{MRBBC_ARY, "[]", 1, 2, -1}, {MRBBC_ARY, "[]=", 2, 3, -1}, {MRBBC_HASH, "[]", 1, 1, 1},
                       {MRBBC_HASH, "[]=", 2, 2, 2},  {MRBBC_STR, "[]", 1, 2, -1}};

void mrbbc_method_new(MV *dst, const MV *recv, const MV *name) {
  MV roots[2];
  MrbbcGCFrame frame;
  char buf[256];
  const char *key;
  MDef *d = NULL;
  MClass *where = NULL;
  Clo *c;
  int builtin = -1;
  size_t k;
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *recv;
  roots[1] = *name;
  key = persist_name(name_cstr(&roots[1], buf, sizeof buf));
  if (tag_of(&roots[0]) == MRBBC_OBJ) {
    d = find_obj_sdef(&roots[0], key);
    if (d == NULL) d = find_chain(obj_of(&roots[0])->cls, key, &where);
  } else if (tag_of(&roots[0]) == MRBBC_CLS) {
    d = find_sdef_chain(cls_of(&roots[0]), key);
    if (d == NULL) d = find_chain(object_cls(), key, &where);
  } else {
    /* the core methods of a primitive precede Object's methods */
    for (k = 0; k < sizeof method_builtins / sizeof method_builtins[0]; k++) {
      if (method_builtins[k].tag == tag_of(&roots[0]) && strcmp(method_builtins[k].name, key) == 0) builtin = (int)k;
    }
    if (builtin < 0 && !builtin_name(key)) d = find_chain(object_cls(), key, &where);
  }
  if (d == NULL && builtin < 0) {
    char msg[512];
    if (builtin_name(key)) {
      snprintf(msg, sizeof msg, "method of the builtin method '%s' is not lowered yet", key);
      mrbbc_raise("NotImplementedError", msg);
    }
    if (tag_of(&roots[0]) == MRBBC_CLS)
      snprintf(msg, sizeof msg, "undefined method '%s' for class '#<Class:%s>'", key, cls_of(&roots[0])->name);
    else
      snprintf(msg, sizeof msg, "undefined method '%s' for class '%s'", key, class_name(&roots[0]));
    mrbbc_raise("NameError", msg);
  }
  mrbbc_block(dst, NULL, -1, &roots[0], NULL, NULL);
  c = clo_of(dst);
  c->meth = 1;
  c->mname = key;
  c->mid = -1;
  c->mbuiltin = builtin;
  if (d != NULL) {
    c->mid = d->id;
    c->mmin = d->min;
    c->mmax = d->max;
    c->mkd = d->kd;
    c->mfast = d->fast;
    c->malias = d->alias_owner;
    {
      int kind;
      c->mowner = owner_of(d->id, &kind);
      c->mowner_kind = kind;
    }
    if (d->has_proc) {
      /* a define_method entry: its body is the block, and its owner the class the lookup found it in (an instance method),
       * else a singleton method's (owner_of has the one define_method number of every such method) */
      c->mhas_proc = 1;
      c->mproc = d->proc;
      c->mdm_owner = d->dm_owner;
      c->mdm_sym = d->dm_sym;
      c->mdm_kind = d->dm_kind;
      c->mowner = where;
      c->mowner_kind = where != NULL ? OWNER_INSTANCE : OWNER_OBJECT_SINGLETON;
    }
  }
  mrbbc_gc_leave(&frame);
}

/* The call of a Method with argc arguments in argv[1..argc] (argv[0] is set to the receiver). */
/* The entry of a program method a Method keeps (mid >= 0), as the lookup that made it found it. */
static void method_def(const Clo *c, MDef *d) {
  memset(d, 0, sizeof *d);
  d->name = c->mname;
  d->id = c->mid;
  d->min = c->mmin;
  d->max = c->mmax;
  d->kd = c->mkd;
  d->fast = c->mfast;
  d->alias_owner = c->malias;
  d->has_proc = c->mhas_proc;
  d->proc = c->mproc;
  d->dm_owner = c->mdm_owner;
  d->dm_sym = c->mdm_sym;
  d->dm_kind = c->mdm_kind;
}

static void method_invoke(MV *ret, const MV *m, MV *argv, long argc) {
  const Clo *c = clo_of(m);
  argv[0] = c->self;
  if (c->mid >= 0) {
    MDef d;
    MV blk = nil_value();
    method_def(c, &d);
    mrbbc_user_call(check_arity(&d, argc, 0), ret, argv, &blk, argc);
    return;
  }
  {
    long lo = method_builtins[c->mbuiltin].min, hi = method_builtins[c->mbuiltin].max;
    if (argc < lo || argc > hi) {
      char msg[96];
      if (lo == hi) snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld)", argc, lo);
      else snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld..%ld)", argc, lo, hi);
      mrbbc_raise("ArgumentError", msg);
    }
    if (strcmp(c->mname, "[]") == 0) {
      if (argc == 1) mrbbc_getidx(ret, &argv[0], &argv[1]);
      else mrbbc_acc_fn(ret, &argv[0], &argv[1], argc, MRBBC_A_SLICE);
    } else if (argc == 2) {
      mrbbc_setidx(&argv[0], &argv[1], &argv[2]);
      *ret = argv[2];
    } else {
      mrbbc_ary_splice(ret, &argv[0], &argv[1], &argv[2], &argv[3]);
    }
  }
}

/* recv[] or recv[a, b, c, ...] (argv[0] is recv, argc the arguments): only a Proc or a Method takes these counts (its call);
 * Array and String take one or two, Hash one. */
void mrbbc_aref_any(MV *dst, MV *argv, long argc) {
  const MV *recv = &argv[0];
  if (set_class_aref(dst, recv, argv + 1, argc)) return;  /* Set[] and Set[a, b, c, ...] */
  if (tag_of(recv) == MRBBC_BLK) {
    MV blk = *recv;
    mrbbc_yield(dst, &blk, argv, argc);
    return;
  }
  if (tag_of(recv) == MRBBC_ARY || tag_of(recv) == MRBBC_STR || tag_of(recv) == MRBBC_HASH) {
    char msg[96];
    if (tag_of(recv) == MRBBC_HASH) snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1)", argc);
    else snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1..2)", argc);
    mrbbc_raise("ArgumentError", msg);
  }
  no_method("[]", recv);
}

/* Method#arity, owner, receiver and to_proc (mrbrt.h, enum mrbbc_method_query); a Proc's to_proc is itself. */
void mrbbc_method_query(MV *dst, const MV *recv, int which) {
  static const char *const names[] = {"arity", "owner", "receiver", "to_proc"};
  const Clo *c;
  if (tag_of(recv) != MRBBC_BLK) {
    if (tag_of(recv) == MRBBC_SYM && which == MRBBC_MQ_TO_PROC)
      mrbbc_raise("NotImplementedError", "Symbol#to_proc is not lowered yet");
    no_method(names[which], recv);
  }
  c = clo_of(recv);
  if (which == MRBBC_MQ_TO_PROC) {
    *dst = *recv;
    return;
  }
  if (!c->meth) {
    char msg[96];
    snprintf(msg, sizeof msg, "Proc#%s is not lowered yet", names[which]);
    mrbbc_raise("NotImplementedError", msg);
  }
  switch (which) {
    case MRBBC_MQ_ARITY:
      if (c->mid < 0) *dst = int_value(method_builtins[c->mbuiltin].arity);
      else if (c->mkd) mrbbc_raise("NotImplementedError", "Method#arity of a method with keyword parameters is not lowered yet");
      else *dst = int_value(c->mmin == c->mmax ? c->mmin : -(c->mmin + 1));
      break;
    case MRBBC_MQ_OWNER: {
      MClass *owner = c->mid < 0 ? class_of_value(&c->self) : c->mowner;
      if (c->mid >= 0 && (c->mowner_kind != OWNER_INSTANCE || owner == NULL))
        mrbbc_raise("NotImplementedError", "Method#owner of a singleton method is not lowered yet");
      *dst = ptr_value(MRBBC_CLS, owner);
      break;
    }
    default: *dst = c->self; break;
  }
}

/* A symbol of a name in a transient buffer (interned as a copy when it is new). */
static long intern_copy(const char *name) {
  long id = intern_lookup(name);
  return id >= 0 ? id : intern(persist_name(name));
}

/* The line of number id of a parameter-list data item (mrbbc_blk_shapes, mrbbc_meth_shapes: a line per block or method), or
 * NULL when there is none. The item is mrb_lower.cpp's shape_table: the count n and n line indexes as little-endian 16-bit
 * words, then the distinct lines. */
static const char *shape_line(const char *shapes, long id) {
  const unsigned char *u = (const unsigned char *)shapes;
  long n, k;
  if (shapes == NULL || id < 0) return NULL;
  n = u[0] | u[1] << 8;
  if (id >= n) return NULL;
  k = u[2 + 2 * id] | u[3 + 2 * id] << 8;
  shapes += 2 + 2 * n;
  while (k-- > 0) shapes = strchr(shapes, '\n') + 1;
  return shapes;
}

/* Proc#arity, parameters and lambda?, and Method#arity and parameters, of the lowering's parameter lists (mrb_lower.cpp's
 * param_shape: "L" or "P", then " kind" or " kind:name" per parameter). The arity is CRuby's: min is the required
 * parameters (and one for required keywords), max the required and optional ones (and one for any keyword), unlimited with
 * a rest; a lambda's or a method's is min when min == max, a proc's when max is limited, else -min-1. A proc lists its
 * required parameters as opt. A Symbol (a block given as &:name, Symbol#to_proc's lambda) is arity -2, [[:req], [:rest]]. */
void mrbbc_proc_query(MV *dst, const MV *recv, int which, const char *bshapes, const char *mshapes) {
  static const char *const names[] = {"arity", "parameters", "lambda?"};
  MV roots[3];
  MrbbcGCFrame frame;
  const Clo *c;
  const char *line = NULL;
  int lambda;
  long req = 0, opt = 0, rest = 0, keyreq = 0, key = 0, min, max;
  if (which < 0 || which > 2) mrbbc_raise("ArgumentError", "mrbbc_proc_query: unknown query");
  if (tag_of(recv) == MRBBC_SYM) {
    if (which == 0) *dst = int_value(-2);
    else if (which == 2) *dst = bool_value(1);
    else {
      MV pair, item;
      mrbbc_gc_enter(&frame, roots, 3);
      roots[0] = new_ary_value(2);
      roots[1] = new_ary_value(1);
      item = sym_value(intern("req"));
      mrbbc_ary_push(&roots[1], &item);
      mrbbc_ary_push(&roots[0], &roots[1]);
      roots[1] = new_ary_value(1);
      item = sym_value(intern("rest"));
      mrbbc_ary_push(&roots[1], &item);
      mrbbc_ary_push(&roots[0], &roots[1]);
      pair = roots[0];
      *dst = pair;
      mrbbc_gc_leave(&frame);
    }
    return;
  }
  if (tag_of(recv) != MRBBC_BLK) no_method(names[which], recv);
  c = clo_of(recv);
  if (c->collect || c->spread) mrbbc_raise("NotImplementedError", "Proc#arity of this block is not lowered yet");
  if (c->meth) {
    if (which == 2) mrbbc_raise("NotImplementedError", "lambda? of a Method is not lowered yet");
    lambda = 1;
    if (c->mid < 0) {
      /* a builtin of method_builtins: its arity (-1: a rest) */
      long a = method_builtins[c->mbuiltin].arity;
      if (a < 0) rest = 1;
      else req = a;
    } else if (c->mhas_proc && tag_of(&c->mproc) == MRBBC_BLK) {
      line = shape_line(bshapes, clo_of(&c->mproc)->id);
    } else {
      line = shape_line(mshapes, c->mid);
      if (line != NULL && line[0] == 'U') {
        /* an accessor or a body the lowering makes: its counts */
        if (c->mkd) mrbbc_raise("NotImplementedError", "Method#arity of a method with keyword parameters is not lowered yet");
        line = NULL;
        req = c->mmin;
        if (c->mmax < 0) rest = 1;
        else opt = c->mmax - c->mmin;
      } else if (line == NULL) {
        mrbbc_raise("NotImplementedError", "Method#parameters of this method is not lowered yet");
      }
    }
  } else {
    line = shape_line(bshapes, c->id);
    if (line == NULL || line[0] == 'U') {
      char msg[96];
      snprintf(msg, sizeof msg, "Proc#%s of this block is not lowered yet", names[which]);
      mrbbc_raise("NotImplementedError", msg);
    }
    lambda = c->lambda || line[0] == 'L';
  }
  if (which == 2) {
    *dst = bool_value(lambda);
    return;
  }
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = new_ary_value(0);
  if (line == NULL) {
    /* counts only: unnamed parameters */
    long k;
    for (k = 0; k < req + opt + rest; k++) {
      MV item = sym_value(intern(k < req ? "req" : k < req + opt ? "opt" : "rest"));
      roots[1] = new_ary_value(1);
      mrbbc_ary_push(&roots[1], &item);
      mrbbc_ary_push(&roots[0], &roots[1]);
    }
  } else {
    const char *p = line + 1;
    req = opt = rest = 0;
    while (*p == ' ') {
      char kind[16], name[256];
      size_t kn = 0, nn = 0;
      MV item;
      p++;
      while (*p != ' ' && *p != ':' && *p != '\n' && *p != '\0') {
        if (kn + 1 < sizeof kind) kind[kn++] = *p;
        p++;
      }
      kind[kn] = '\0';
      if (*p == ':') {
        p++;
        while (*p != ' ' && *p != '\n' && *p != '\0') {
          if (nn + 1 < sizeof name) name[nn++] = *p;
          p++;
        }
      }
      name[nn] = '\0';
      if (strcmp(kind, "req") == 0) req++;
      else if (strcmp(kind, "opt") == 0) opt++;
      else if (strcmp(kind, "rest") == 0) rest = 1;
      else if (strcmp(kind, "keyreq") == 0) keyreq++;
      else if (strcmp(kind, "key") == 0 || strcmp(kind, "keyrest") == 0) key++;
      if (which != 1) continue;
      /* a proc's required parameters are optional ones */
      item = sym_value(intern_copy(!lambda && strcmp(kind, "req") == 0 ? "opt" : kind));
      roots[1] = new_ary_value(2);
      mrbbc_ary_push(&roots[1], &item);
      if (nn > 0) {
        item = sym_value(intern_copy(name));
        mrbbc_ary_push(&roots[1], &item);
      }
      mrbbc_ary_push(&roots[0], &roots[1]);
    }
  }
  if (which == 1) {
    *dst = roots[0];
  } else {
    min = req + (keyreq > 0 ? 1 : 0);
    max = rest ? -1 : req + opt + (keyreq > 0 || key > 0 ? 1 : 0);
    *dst = int_value((lambda ? min == max : max >= 0) ? min : -min - 1);
  }
  mrbbc_gc_leave(&frame);
}

/* The pinned mruby's Hash#each walks a shallow to_a snapshot. Capture every pair before the first yield so
 * deletions, additions and value replacement during a block do not change the current pass. */
static void hash_iter(MV *dst, const MV *recv, const MV *blk, const MV *memo) {
  MV roots[9];
  MrbbcGCFrame frame;
  long i;
  if (tag_of(blk) == MRBBC_NIL) mrbbc_raise("NotImplementedError", "blockless Hash iteration is not lowered yet");
  mrbbc_gc_enter(&frame, roots, 9);
  roots[0] = *recv;
  roots[1] = *blk;
  if (memo != NULL) roots[2] = *memo;
  roots[3] = new_ary_value(hash_of(&roots[0])->len);
  for (i = 0; i < hash_of(&roots[0])->len; i++) {
    roots[4] = new_ary_value(2);
    mrbbc_ary_push(&roots[4], &hash_of(&roots[0])->keys[i]);
    mrbbc_ary_push(&roots[4], &hash_of(&roots[0])->vals[i]);
    mrbbc_ary_push(&roots[3], &roots[4]);
  }
  for (i = 0; i < ary_of(&roots[3])->len; i++) {
    roots[7] = ary_of(&roots[3])->items[i];
    roots[8] = roots[2];
    mrbbc_yield(&roots[5], &roots[1], &roots[6], memo != NULL ? 2 : 1);
    if (mrbbc_unwinding()) break;
  }
  *dst = memo != NULL ? roots[2] : roots[0];
  mrbbc_gc_leave(&frame);
}

/* Hash#select / filter (keep = 1) and Hash#reject (keep = 0) with a block: a new Hash of the pairs whose block result has
 * the wanted truthiness, in order. The block gets the pair as one argument (it splats to |k, v|). */
static void hash_filter(MV *dst, const MV *recv, const MV *blk, int keep) {
  MV roots[8];
  MrbbcGCFrame frame;
  long i;
  if (tag_of(blk) == MRBBC_NIL) mrbbc_raise("NotImplementedError", "blockless Hash iteration is not lowered yet");
  mrbbc_gc_enter(&frame, roots, 8);
  roots[0] = *recv;
  roots[1] = *blk;
  mrbbc_hash_new(&roots[2], 0);
  for (i = 0; i < hash_of(&roots[0])->len; i++) {
    int truthy;
    roots[3] = hash_of(&roots[0])->keys[i];
    roots[4] = hash_of(&roots[0])->vals[i];
    roots[6] = new_ary_value(2);
    mrbbc_ary_push(&roots[6], &roots[3]);
    mrbbc_ary_push(&roots[6], &roots[4]);
    mrbbc_yield(&roots[7], &roots[1], &roots[5], 1); /* argv is roots[6] (the pair), self roots[5] */
    if (mrbbc_unwinding()) break;
    truthy = tag_of(&roots[7]) != MRBBC_NIL && tag_of(&roots[7]) != MRBBC_FALSE;
    if (truthy == keep) mrbbc_hash_set(&roots[2], &roots[3], &roots[4]);
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* Array#group_by { |x| key }: a Hash from each key to the Array of the elements that gave it, in order of first appearance. */
static void ary_group_by(MV *dst, const MV *recv, const MV *blk) {
  MV roots[8];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, roots, 8);
  roots[0] = *recv;
  roots[1] = *blk;
  mrbbc_hash_new(&roots[2], 0);
  for (i = 0; i < ary_of(&roots[0])->len; i++) {
    long idx;
    roots[5] = ary_of(&roots[0])->items[i];
    mrbbc_yield(&roots[3], &roots[1], &roots[4], 1); /* argv is roots[4] (self), the element roots[5] */
    if (mrbbc_unwinding()) break;
    idx = hash_index(hash_of(&roots[2]), &roots[3]);
    if (idx < 0) {
      roots[6] = new_ary_value(0);
      mrbbc_hash_set(&roots[2], &roots[3], &roots[6]);
    } else {
      roots[6] = hash_of(&roots[2])->vals[idx];
    }
    mrbbc_ary_push(&roots[6], &roots[5]);
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* Hash#transform_values { |v| ... }: a new Hash with the same keys and the block's value for each. */
static void hash_transform_values(MV *dst, const MV *recv, const MV *blk) {
  MV roots[8];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, roots, 8);
  roots[0] = *recv;
  roots[1] = *blk;
  mrbbc_hash_new(&roots[2], 0);
  for (i = 0; i < hash_of(&roots[0])->len; i++) {
    roots[6] = hash_of(&roots[0])->keys[i];
    roots[5] = hash_of(&roots[0])->vals[i];
    mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
    if (mrbbc_unwinding()) break;
    mrbbc_hash_set(&roots[2], &roots[6], &roots[3]);
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* Hash#transform_keys { |k| ... }: a new Hash of the block's keys with the same values, in order (a later pair whose new key
 * is an earlier one's replaces its value) */
static void hash_transform_keys(MV *dst, const MV *recv, const MV *blk) {
  MV roots[8];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, roots, 8);
  roots[0] = *recv;
  roots[1] = *blk;
  mrbbc_hash_new(&roots[2], 0);
  for (i = 0; i < hash_of(&roots[0])->len; i++) {
    roots[6] = hash_of(&roots[0])->vals[i];
    roots[5] = hash_of(&roots[0])->keys[i];
    mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
    if (mrbbc_unwinding()) break;
    mrbbc_hash_set(&roots[2], &roots[3], &roots[6]);
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* String#each_char without a block: the one-byte Strings of the receiver, in order (as mrbbc_iter's each_char yields them) */
void mrbbc_str_chars(MV *dst, const MV *recv) {
  MV roots[3];
  MrbbcGCFrame frame;
  long i;
  if (tag_of(recv) != MRBBC_STR) mrbbc_no_method(recv, "each_char");
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  roots[1] = new_ary_value(0);
  for (i = 0; i < str_of(&roots[0])->len; i++) {
    roots[2] = new_str_enc(str_of(&roots[0])->enc, str_of(&roots[0])->p + i, 1);
    mrbbc_ary_push(&roots[1], &roots[2]);
  }
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

/* String#each_line without a block: the newline-delimited Strings of the receiver, in order. */
void mrbbc_str_lines(MV *dst, const MV *recv) {
  MV roots[3];
  MrbbcGCFrame frame;
  long i = 0, len;
  if (tag_of(recv) != MRBBC_STR) mrbbc_no_method(recv, "each_line");
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  roots[1] = new_ary_value(0);
  len = str_of(&roots[0])->len;
  while (i < len) {
    const MStr *s = str_of(&roots[0]);
    long start = i;
    while (i < len && s->p[i] != '\n') i++;
    if (i < len && s->p[i] == '\n') i++;
    roots[2] = new_str_enc(s->enc, s->p + start, i - start);
    mrbbc_ary_push(&roots[1], &roots[2]);
  }
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

/* Array#all? { |x| ... }: false at the first falsy block result (the loop stops there), else true */
static void ary_all(MV *dst, const MV *recv, const MV *blk) {
  MV roots[6];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, roots, 6);
  roots[0] = *recv;
  roots[1] = *blk;
  mrbbc_set_bool(&roots[2], 1);
  for (i = 0; i < ary_of(&roots[0])->len; i++) {
    roots[5] = ary_of(&roots[0])->items[i];
    mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
    if (mrbbc_unwinding()) break;
    if (tag_of(&roots[3]) == MRBBC_NIL || tag_of(&roots[3]) == MRBBC_FALSE) {
      mrbbc_set_bool(&roots[2], 0);
      break;
    }
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* Hash#each_key and Hash#each_value { |x| ... }: the block gets each key (or value) in insertion order, from a count taken
 * first; the result is the Hash */
static void hash_each_side(MV *dst, const MV *recv, const MV *blk, int values) {
  MV roots[6];
  MrbbcGCFrame frame;
  long i, n;
  mrbbc_gc_enter(&frame, roots, 6);
  roots[0] = *recv;
  roots[1] = *blk;
  n = hash_of(&roots[0])->len;
  for (i = 0; i < n; i++) {
    roots[5] = values ? hash_of(&roots[0])->vals[i] : hash_of(&roots[0])->keys[i];
    mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
    if (mrbbc_unwinding()) break;
  }
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

/* Array#take_while { |x| ... }: the elements up to the first falsy block result (the loop stops there) */
static void ary_take_while(MV *dst, const MV *recv, const MV *blk) {
  MV roots[6];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, roots, 6);
  roots[0] = *recv;
  roots[1] = *blk;
  roots[2] = new_ary_value(0);
  for (i = 0; i < ary_of(&roots[0])->len; i++) {
    roots[5] = ary_of(&roots[0])->items[i];
    mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
    if (mrbbc_unwinding()) break;
    if (tag_of(&roots[3]) == MRBBC_NIL || tag_of(&roots[3]) == MRBBC_FALSE) break;
    mrbbc_ary_push(&roots[2], &roots[5]);
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* Array#drop_while { |x| ... }: skips elements while block is truthy, returns the rest */
static void ary_drop_while(MV *dst, const MV *recv, const MV *blk) {
  MV roots[6];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, roots, 6);
  roots[0] = *recv;
  roots[1] = *blk;
  roots[2] = new_ary_value(0);
  for (i = 0; i < ary_of(&roots[0])->len; i++) {
    roots[5] = ary_of(&roots[0])->items[i];
    mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
    if (mrbbc_unwinding()) break;
    if (tag_of(&roots[3]) == MRBBC_NIL || tag_of(&roots[3]) == MRBBC_FALSE) {
      long j;
      for (j = i; j < ary_of(&roots[0])->len; j++) {
        MV elem = ary_of(&roots[0])->items[j];
        mrbbc_ary_push(&roots[2], &elem);
      }
      break;
    }
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* Array#slice_when { |a, b| ... }: splits between adjacent elements where the block is truthy */
static void ary_slice_when(MV *dst, const MV *recv, const MV *blk) {
  MV roots[9];
  MrbbcGCFrame frame;
  long i, n;
  if (tag_of(blk) != MRBBC_BLK) {
    if (tag_of(blk) == MRBBC_NIL) mrbbc_raise("NotImplementedError", "blockless Array iteration is not lowered yet");
    mrbbc_raise("NotImplementedError", "Symbol block with two arguments is not lowered yet");
  }
  mrbbc_gc_enter(&frame, roots, 9);
  roots[0] = *recv;
  roots[1] = *blk;
  roots[2] = new_ary_value(0); /* out */
  n = ary_of(&roots[0])->len;
  if (n > 0) {
    roots[3] = new_ary_value(1); /* current slice */
    roots[4] = ary_of(&roots[0])->items[0];
    mrbbc_ary_push(&roots[3], &roots[4]);
    for (i = 1; i < n; i++) {
      roots[7] = ary_of(&roots[0])->items[i - 1];
      roots[8] = ary_of(&roots[0])->items[i];
      mrbbc_yield(&roots[5], &roots[1], &roots[6], 2);
      if (mrbbc_unwinding()) break;
      if (tag_of(&roots[5]) != MRBBC_NIL && tag_of(&roots[5]) != MRBBC_FALSE) {
        mrbbc_ary_push(&roots[2], &roots[3]);
        roots[3] = new_ary_value(1);
      }
      roots[4] = ary_of(&roots[0])->items[i];
      mrbbc_ary_push(&roots[3], &roots[4]);
    }
    if (!mrbbc_unwinding()) mrbbc_ary_push(&roots[2], &roots[3]);
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* Array#chunk { |x| ... }: groups consecutive elements with == block values; nil and :_separator drop, :_alone isolates */
static void ary_chunk(MV *dst, const MV *recv, const MV *blk) {
  MV roots[10];
  MrbbcGCFrame frame;
  long i;
  int has_group = 0;
  mrbbc_gc_enter(&frame, roots, 10);
  roots[0] = *recv;
  roots[1] = *blk;
  roots[2] = new_ary_value(0); /* out */
  /* roots[3] = cur_key, roots[4] = cur_items, roots[5] = pair */
  for (i = 0; i < ary_of(&roots[0])->len; i++) {
    roots[9] = ary_of(&roots[0])->items[i];
    mrbbc_yield(&roots[6], &roots[1], &roots[8], 1);
    if (mrbbc_unwinding()) break;
    if (tag_of(&roots[6]) == MRBBC_NIL ||
        (tag_of(&roots[6]) == MRBBC_SYM && strcmp(sym_of(&roots[6]), "_separator") == 0)) {
      if (has_group) {
        roots[5] = new_ary_value(2);
        mrbbc_ary_push(&roots[5], &roots[3]);
        mrbbc_ary_push(&roots[5], &roots[4]);
        mrbbc_ary_push(&roots[2], &roots[5]);
        has_group = 0;
      }
      continue;
    }
    if (tag_of(&roots[6]) == MRBBC_SYM && strcmp(sym_of(&roots[6]), "_alone") == 0) {
      if (has_group) {
        roots[5] = new_ary_value(2);
        mrbbc_ary_push(&roots[5], &roots[3]);
        mrbbc_ary_push(&roots[5], &roots[4]);
        mrbbc_ary_push(&roots[2], &roots[5]);
        has_group = 0;
      }
      roots[7] = new_ary_value(1);
      roots[9] = ary_of(&roots[0])->items[i];
      mrbbc_ary_push(&roots[7], &roots[9]);
      roots[5] = new_ary_value(2);
      mrbbc_ary_push(&roots[5], &roots[6]);
      mrbbc_ary_push(&roots[5], &roots[7]);
      mrbbc_ary_push(&roots[2], &roots[5]);
      continue;
    }
    if (has_group && value_eq(&roots[3], &roots[6])) {
      roots[9] = ary_of(&roots[0])->items[i];
      mrbbc_ary_push(&roots[4], &roots[9]);
    } else {
      if (has_group) {
        roots[5] = new_ary_value(2);
        mrbbc_ary_push(&roots[5], &roots[3]);
        mrbbc_ary_push(&roots[5], &roots[4]);
        mrbbc_ary_push(&roots[2], &roots[5]);
      }
      roots[3] = roots[6];
      roots[4] = new_ary_value(1);
      roots[9] = ary_of(&roots[0])->items[i];
      mrbbc_ary_push(&roots[4], &roots[9]);
      has_group = 1;
    }
  }
  if (!mrbbc_unwinding() && has_group) {
    roots[5] = new_ary_value(2);
    mrbbc_ary_push(&roots[5], &roots[3]);
    mrbbc_ary_push(&roots[5], &roots[4]);
    mrbbc_ary_push(&roots[2], &roots[5]);
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

static int iter_find_found = 0;

void mrbbc_iter(MV *dst, const MV *recv, const MV *blk, int method) {
#ifdef MRBBC_USED_ITER
  BUILTIN_USED(MRBBC_USED_ITER, "mrbbc_iter", method);
#endif
  MV roots[7];
  MrbbcGCFrame frame;
  long i, original_len;
  iter_find_found = 0;
  if (lazy_value(recv)) {
    /* Enumerator::Lazy: map, select (filter), reject, filter_map and take_while add a stage; each and find (detect)
     * run it */
    int op = method == MRBBC_I_MAP ? LZ_MAP : method == MRBBC_I_SELECT || method == MRBBC_I_FILTER ? LZ_SELECT :
             method == MRBBC_I_REJECT ? LZ_REJECT : method == MRBBC_I_FILTER_MAP ? LZ_FILTER_MAP :
             method == MRBBC_I_TAKE_WHILE ? LZ_TAKE_WHILE : method == MRBBC_I_DROP_WHILE ? LZ_DROP_WHILE : -1;
    if (tag_of(blk) == MRBBC_NIL) mrbbc_raise("ArgumentError", "tried to call lazy map without a block");
    if (op >= 0) {
      lazy_add(dst, recv, op, blk);
    } else if (method == MRBBC_I_EACH) {
      MV keep = *recv;
      int mark = gc_protect(&keep);
      lazy_force(dst, recv, -1, blk, 0);
      if (!mrbbc_unwinding()) *dst = keep;
      gc_unprotect(mark);
    } else if (method == MRBBC_I_FIND || method == MRBBC_I_DETECT) {
      MV lz;
      int mark;
      lazy_add(&lz, recv, LZ_SELECT, blk);
      mark = gc_protect(&lz);
      lazy_force(dst, &lz, 1, NULL, 1);
      gc_unprotect(mark);
    } else {
      mrbbc_raise("NotImplementedError", "this method of Enumerator::Lazy is not lowered yet");
    }
    return;
  }
  if (tag_of(recv) == MRBBC_RANGE && tag_of(blk) == MRBBC_BLK) {
    /* A block method over a Range of Integers (each, all?, any?, map, select, ...): the values are made as an Array (bounded)
     * and the Array's method runs on them; each gives the Range itself. */
    const MRange *range = (const MRange *)ptr_of(recv);
    MV vals[2];
    MrbbcGCFrame rframe;
    int64_t from, to, k;
    if (tag_of(&range->first) != MRBBC_INT || tag_of(&range->last) != MRBBC_INT)
      mrbbc_raise("NotImplementedError", "Range#each over non-Integer bounds is not lowered yet");
    from = int_of(&range->first);
    to = int_of(&range->last) - (range->exclude ? 1 : 0);
    if (to >= from && to - from >= (1LL << 20))
      mrbbc_raise("NotImplementedError", "Range#each over more than 2**20 values is not lowered yet");
    mrbbc_gc_enter(&rframe, vals, 2);
    vals[0] = *recv;
    vals[1] = new_ary_value(to >= from ? (long)(to - from + 1) : 0);
    for (k = from; k <= to; k++) {
      MV item = int_value(k);
      mrbbc_ary_push(&vals[1], &item);
    }
    mrbbc_iter(dst, &vals[1], blk, method);
    if (method == MRBBC_I_EACH) *dst = vals[0];
    mrbbc_gc_leave(&rframe);
    return;
  }
  int chars = method == MRBBC_I_EACH_CHAR;
  int bytes = method == MRBBC_I_EACH_BYTE || chars;
  const char *name = method == MRBBC_I_SELECT ? "select" : method == MRBBC_I_MAP ? "map" : method == MRBBC_I_FIND ? "find" : method == MRBBC_I_EACH ? "each" :
                     method == MRBBC_I_REJECT ? "reject" : method == MRBBC_I_MAP_BANG ? "map!" :
                     method == MRBBC_I_FILTER ? "filter" : method == MRBBC_I_FLAT_MAP ? "flat_map" : method == MRBBC_I_FILTER_MAP ? "filter_map" :
                     method == MRBBC_I_ANY ? "any?" : method == MRBBC_I_GROUP_BY ? "group_by" :
                     method == MRBBC_I_TRANSFORM_VALUES ? "transform_values" : method == MRBBC_I_TO_H ? "to_h" :
                     method == MRBBC_I_ALL ? "all?" : method == MRBBC_I_TAKE_WHILE ? "take_while" : method == MRBBC_I_DROP_WHILE ? "drop_while" :
                     method == MRBBC_I_SLICE_WHEN ? "slice_when" : method == MRBBC_I_CHUNK ? "chunk" :
                     method == MRBBC_I_EACH_KEY ? "each_key" : method == MRBBC_I_EACH_VALUE ? "each_value" : method == MRBBC_I_EACH_INDEX ? "each_index" :
                     method == MRBBC_I_DETECT ? "detect" : method == MRBBC_I_FIND_ALL ? "find_all" : method == MRBBC_I_TRANSFORM_KEYS ? "transform_keys" :
                     chars ? "each_char" : "each_byte";
  if (is_set(recv)) {
    /* a Set's Enumerable methods run on its elements; map! and reject! change the Set (set_mutate) */
    if (method == MRBBC_I_MAP_BANG || method == MRBBC_I_REJECT_BANG) {
      set_mutate(dst, recv, blk, method == MRBBC_I_MAP_BANG ? 0 : 1, method == MRBBC_I_REJECT_BANG);
      return;
    }
    if (method == MRBBC_I_TRANSFORM_VALUES || method == MRBBC_I_EACH_BYTE || method == MRBBC_I_EACH_CHAR ||
        method == MRBBC_I_EACH_KEY || method == MRBBC_I_EACH_VALUE || method == MRBBC_I_EACH_INDEX ||
        method == MRBBC_I_TRANSFORM_VALUES_BANG || method == MRBBC_I_TRANSFORM_KEYS || method == MRBBC_I_EACH_OBJ)
      no_method(name, recv);
    SET_AS_ARRAY(recv, method == MRBBC_I_EACH, mrbbc_iter(dst, set_ary_, blk, method));
    return;
  }
  if (method == MRBBC_I_SELECT) method = MRBBC_I_FILTER;
  /* detect is find; find_all is select, except on a Hash, where it is Enumerable's (an Array of the pairs kept) */
  if (method == MRBBC_I_DETECT) method = MRBBC_I_FIND;
  if (method == MRBBC_I_FIND_ALL && tag_of(recv) == MRBBC_HASH && tag_of(blk) == MRBBC_BLK) {
    MV pairs[3];
    MrbbcGCFrame pframe;
    mrbbc_gc_enter(&pframe, pairs, 3);
    pairs[0] = *recv;
    mrbbc_send0(&pairs[1], &pairs[0], MRBBC_M_TO_A);
    mrbbc_iter(dst, &pairs[1], blk, MRBBC_I_FILTER);
    mrbbc_gc_leave(&pframe);
    return;
  }
  if (method == MRBBC_I_FIND_ALL && tag_of(recv) != MRBBC_HASH) method = MRBBC_I_FILTER;
  if (method == MRBBC_I_TRANSFORM_KEYS) {
    if (tag_of(recv) != MRBBC_HASH) no_method(name, recv);
    if (tag_of(blk) != MRBBC_BLK && tag_of(blk) != MRBBC_SYM)
      mrbbc_raise("NotImplementedError", "transform_keys without a block is not lowered yet");
    hash_transform_keys(dst, recv, blk);
    return;
  }
  /* SENDB validates an explicit block even for an empty receiver. A nil block would return an Enumerator. */
  if (tag_of(blk) != MRBBC_BLK && tag_of(blk) != MRBBC_SYM && tag_of(blk) != MRBBC_NIL) {
    char message[128];
    if (tag_of(blk) == MRBBC_OBJ && user_method(blk, "to_proc", 0) >= 0)
      mrbbc_raise("NotImplementedError", "block to_proc coercion is not lowered yet");
    snprintf(message, sizeof message, "can't convert %s into Proc", class_name(blk));
    mrbbc_raise("TypeError", message);
  }
  if (method == MRBBC_I_MAP || method == MRBBC_I_EACH || method == MRBBC_I_FLAT_MAP || method == MRBBC_I_FILTER_MAP ||
      method == MRBBC_I_ANY || method == MRBBC_I_ALL || method == MRBBC_I_TAKE_WHILE || method == MRBBC_I_DROP_WHILE ||
      method == MRBBC_I_CHUNK) {
    MV sp[3];
    MrbbcGCFrame sframe;
    mrbbc_gc_enter(&sframe, sp, 3);
    if (enum_multi_block(&sp[1], recv, blk)) {
      sp[0] = *recv;
      mrbbc_iter(&sp[2], &sp[0], &sp[1], method);
      if (method == MRBBC_I_EACH && !mrbbc_unwinding() && HDR(ptr_of(&sp[0]))->multi == MULTI_PAIRS)
        multi_pairs_firsts(&sp[2], &sp[0]);
      *dst = sp[2];
      mrbbc_gc_leave(&sframe);
      return;
    }
    mrbbc_gc_leave(&sframe);
  }
  if (tag_of(recv) == MRBBC_HASH && method == MRBBC_I_EACH) {
    hash_iter(dst, recv, blk, NULL);
    return;
  }
  if (tag_of(recv) == MRBBC_HASH && (method == MRBBC_I_FILTER || method == MRBBC_I_REJECT)) {
    hash_filter(dst, recv, blk, method == MRBBC_I_FILTER);
    return;
  }
  if (method == MRBBC_I_TO_H && tag_of(recv) == MRBBC_ARY && tag_of(blk) == MRBBC_BLK) {
    /* Array#to_h { |x| [key, value] }: the block's pairs (a map), then the pairs' Hash */
    MV mapped[2];
    MrbbcGCFrame mframe;
    mrbbc_gc_enter(&mframe, mapped, 2);
    mapped[0] = *recv;
    mrbbc_iter(&mapped[1], &mapped[0], blk, MRBBC_I_MAP);
    if (!mrbbc_unwinding()) mrbbc_ary_to_h(dst, &mapped[1]);
    else *dst = mapped[1];
    mrbbc_gc_leave(&mframe);
    return;
  }
  if (method == MRBBC_I_TRANSFORM_VALUES_BANG && tag_of(recv) == MRBBC_HASH && tag_of(blk) == MRBBC_BLK) {
    /* Hash#transform_values! { |v| ... }: each value is replaced by the block's value, in place; the result is the Hash */
    MV r4[6];
    MrbbcGCFrame f4;
    long i, n;
    mrbbc_gc_enter(&f4, r4, 6);
    r4[0] = *recv;
    r4[1] = *blk;
    n = hash_of(&r4[0])->len;
    for (i = 0; i < n; i++) {
      r4[5] = hash_of(&r4[0])->vals[i];
      mrbbc_yield(&r4[3], &r4[1], &r4[4], 1);
      if (mrbbc_unwinding()) break;
      hash_of(&r4[0])->vals[i] = r4[3];
    }
    *dst = r4[0];
    mrbbc_gc_leave(&f4);
    return;
  }
  if (method == MRBBC_I_REJECT_BANG && tag_of(recv) == MRBBC_ARY && tag_of(blk) == MRBBC_BLK) {
    /* Array#reject! { |x| ... }: the elements whose block result is falsy stay, in order; the result is the Array, or nil when
     * nothing was rejected. The kept elements are collected first (rooted), then written back. */
    MV r3[6];
    MrbbcGCFrame f3;
    long i, n, rejected = 0;
    mrbbc_gc_enter(&f3, r3, 6);
    r3[0] = *recv;
    r3[1] = *blk;
    r3[2] = new_ary_value(0);
    n = ary_of(&r3[0])->len;
    for (i = 0; i < n; i++) {
      r3[5] = ary_of(&r3[0])->items[i];
      mrbbc_yield(&r3[3], &r3[1], &r3[4], 1);
      if (mrbbc_unwinding()) break;
      if (tag_of(&r3[3]) == MRBBC_NIL || tag_of(&r3[3]) == MRBBC_FALSE) {
        mrbbc_ary_push(&r3[2], &r3[5]);
      } else {
        rejected++;
      }
    }
    if (rejected == 0) {
      *dst = nil_value();
    } else {
      MAry *a = ary_of(&r3[0]);
      long k;
      a->len = 0;
      for (k = 0; k < ary_of(&r3[2])->len; k++) {
        r3[5] = ary_of(&r3[2])->items[k];
        mrbbc_ary_push(&r3[0], &r3[5]);
      }
      *dst = r3[0];
    }
    mrbbc_gc_leave(&f3);
    return;
  }
  if (method == MRBBC_I_EACH_INDEX && tag_of(recv) == MRBBC_ARY && tag_of(blk) == MRBBC_BLK) {
    /* Array#each_index { |i| ... }: each index from a count taken first; the result is the Array */
    MV r2[5];
    MrbbcGCFrame f2;
    long i, n;
    mrbbc_gc_enter(&f2, r2, 5);
    r2[0] = *recv;
    r2[1] = *blk;
    n = ary_of(&r2[0])->len;
    for (i = 0; i < n; i++) {
      r2[4] = int_value(i);
      mrbbc_yield(&r2[2], &r2[1], &r2[3], 1);
      if (mrbbc_unwinding()) break;
    }
    *dst = r2[0];
    mrbbc_gc_leave(&f2);
    return;
  }
  if ((method == MRBBC_I_EACH_KEY || method == MRBBC_I_EACH_VALUE) && tag_of(recv) == MRBBC_HASH && tag_of(blk) == MRBBC_BLK) {
    hash_each_side(dst, recv, blk, method == MRBBC_I_EACH_VALUE);
    return;
  }
  if (method == MRBBC_I_TAKE_WHILE && tag_of(recv) == MRBBC_ARY && (tag_of(blk) == MRBBC_BLK || tag_of(blk) == MRBBC_SYM)) {
    ary_take_while(dst, recv, blk);
    return;
  }
  if (method == MRBBC_I_DROP_WHILE && tag_of(recv) == MRBBC_ARY && (tag_of(blk) == MRBBC_BLK || tag_of(blk) == MRBBC_SYM)) {
    ary_drop_while(dst, recv, blk);
    return;
  }
  if (method == MRBBC_I_SLICE_WHEN && tag_of(recv) == MRBBC_ARY) {
    ary_slice_when(dst, recv, blk);
    return;
  }
  if (method == MRBBC_I_CHUNK && tag_of(recv) == MRBBC_ARY && (tag_of(blk) == MRBBC_BLK || tag_of(blk) == MRBBC_SYM)) {
    ary_chunk(dst, recv, blk);
    return;
  }
  if (method == MRBBC_I_ALL && tag_of(recv) == MRBBC_ARY && (tag_of(blk) == MRBBC_BLK || tag_of(blk) == MRBBC_SYM)) {
    ary_all(dst, recv, blk);
    return;
  }
  if (method == MRBBC_I_GROUP_BY && tag_of(recv) == MRBBC_ARY && (tag_of(blk) == MRBBC_BLK || tag_of(blk) == MRBBC_SYM)) {
    ary_group_by(dst, recv, blk);
    return;
  }
  if (method == MRBBC_I_TRANSFORM_VALUES && tag_of(recv) == MRBBC_HASH && tag_of(blk) == MRBBC_BLK) {
    hash_transform_values(dst, recv, blk);
    return;
  }
  if (tag_of(recv) == MRBBC_HASH &&
      (method == MRBBC_I_FIND || method == MRBBC_I_ANY || method == MRBBC_I_ALL || method == MRBBC_I_DROP_WHILE ||
       method == MRBBC_I_SLICE_WHEN || method == MRBBC_I_CHUNK)) {
    /* Hash#find, any? and all?: the block gets each [key, value] pair, and the Array method decides on those pairs
     * (find's value is the pair itself, as in Ruby). */
    MV pairs[3];
    MrbbcGCFrame pframe;
    long i;
    mrbbc_gc_enter(&pframe, pairs, 3);
    pairs[0] = *recv;
    pairs[1] = new_ary_value(hash_of(&pairs[0])->len);
    for (i = 0; i < hash_of(&pairs[0])->len; i++) {
      pairs[2] = new_ary_value(2);
      mrbbc_ary_push(&pairs[2], &hash_of(&pairs[0])->keys[i]);
      mrbbc_ary_push(&pairs[2], &hash_of(&pairs[0])->vals[i]);
      mrbbc_ary_push(&pairs[1], &pairs[2]);
    }
    mrbbc_iter(dst, &pairs[1], blk, method);
    mrbbc_gc_leave(&pframe);
    return;
  }
  if (tag_of(recv) == MRBBC_HASH && method == MRBBC_I_MAP) {
    /* Hash#map: the block gets each [key, value] pair, as Hash#each gives them, and the value is an Array of the block's
     * results. The pairs are made first (rooted here), then mapped as an Array. */
    MV pairs[3];
    MrbbcGCFrame pframe;
    long i;
    mrbbc_gc_enter(&pframe, pairs, 3);
    pairs[0] = *recv;
    pairs[1] = new_ary_value(hash_of(&pairs[0])->len);
    for (i = 0; i < hash_of(&pairs[0])->len; i++) {
      pairs[2] = new_ary_value(2);
      mrbbc_ary_push(&pairs[2], &hash_of(&pairs[0])->keys[i]);
      mrbbc_ary_push(&pairs[2], &hash_of(&pairs[0])->vals[i]);
      mrbbc_ary_push(&pairs[1], &pairs[2]);
    }
    mrbbc_iter(dst, &pairs[1], blk, MRBBC_I_MAP);
    mrbbc_gc_leave(&pframe);
    return;
  }
  if (bytes ? tag_of(recv) != MRBBC_STR : tag_of(recv) != MRBBC_ARY) {
    if (!bytes && tag_of(recv) == MRBBC_HASH) {
      char msg[160];
      snprintf(msg, sizeof msg, "Hash#%s is not lowered yet", name);
      mrbbc_raise("NotImplementedError", msg);
    }
    no_method(name, recv);
  }
  if (tag_of(blk) == MRBBC_NIL) mrbbc_raise("NotImplementedError", bytes ? "blockless String iteration is not lowered yet" : "blockless Array iteration is not lowered yet");
  /* the loop below answers these; another method of a block of this kind (a Symbol's to_proc) is not lowered */
  if (!bytes && method != MRBBC_I_MAP && method != MRBBC_I_FIND && method != MRBBC_I_EACH && method != MRBBC_I_REJECT &&
      method != MRBBC_I_MAP_BANG && method != MRBBC_I_FILTER && method != MRBBC_I_FLAT_MAP && method != MRBBC_I_FILTER_MAP &&
      method != MRBBC_I_ANY) {
    char msg[160];
    if (method == MRBBC_I_TRANSFORM_VALUES || method == MRBBC_I_TRANSFORM_VALUES_BANG || method == MRBBC_I_TRANSFORM_KEYS ||
        method == MRBBC_I_EACH_KEY || method == MRBBC_I_EACH_VALUE)
      no_method(name, recv);  /* a Hash's */
    snprintf(msg, sizeof msg, "Array#%s with a block of this kind is not lowered yet", name);
    mrbbc_raise("NotImplementedError", msg);
  }
  mrbbc_gc_enter(&frame, roots, 7);
  roots[0] = *recv;
  roots[1] = *blk;
  original_len = bytes ? str_of(&roots[0])->len : ary_of(&roots[0])->len;
  /* A map result must stay rooted while the block allocates; argv and its result are roots as well. */
  if (method == MRBBC_I_MAP || method == MRBBC_I_REJECT || method == MRBBC_I_FILTER ||
      method == MRBBC_I_FLAT_MAP || method == MRBBC_I_FILTER_MAP)
    roots[2] = new_ary_value(ary_of(&roots[0])->len);
  /* any? with a block: false unless a block result is truthy (the loop stops there) */
  if (method == MRBBC_I_ANY) roots[2] = bool_value(0);
  for (i = 0; i < (bytes ? str_of(&roots[0])->len : method == MRBBC_I_MAP_BANG ? original_len : ary_of(&roots[0])->len); i++) {
    /* The pinned non-UTF8 mruby each_char yields fresh one-byte Strings and reads live length. */
    roots[3] = chars ? new_str_enc(str_of(&roots[0])->enc, str_of(&roots[0])->p + i, 1) :
               bytes ? int_value((unsigned char)str_of(&roots[0])->p[i]) :
               i < ary_of(&roots[0])->len ? ary_of(&roots[0])->items[i] : nil_value();
    roots[6] = roots[3];
    mrbbc_yield(&roots[4], &roots[1], &roots[5], 1);
    if (mrbbc_unwinding()) break;
    if (method == MRBBC_I_MAP ||
        (method == MRBBC_I_FILTER_MAP && tag_of(&roots[4]) != MRBBC_NIL && tag_of(&roots[4]) != MRBBC_FALSE))
      mrbbc_ary_push(&roots[2], &roots[4]);
    if (method == MRBBC_I_FLAT_MAP) {
      if (tag_of(&roots[4]) == MRBBC_ARY) {
        long j;
        for (j = 0; j < ary_of(&roots[4])->len; j++) {
          roots[5] = ary_of(&roots[4])->items[j];
          mrbbc_ary_push(&roots[2], &roots[5]);
        }
      } else {
        if (user_method(&roots[4], "to_ary", 0) >= 0)
          mrbbc_raise("NotImplementedError", "flat_map to_ary coercion is not lowered yet");
        mrbbc_ary_push(&roots[2], &roots[4]);
      }
    }
    if (method == MRBBC_I_MAP_BANG) {
      roots[5] = int_value(i);
      mrbbc_setidx(&roots[0], &roots[5], &roots[4]);
    }
    if (method == MRBBC_I_REJECT && (tag_of(&roots[4]) == MRBBC_NIL || tag_of(&roots[4]) == MRBBC_FALSE))
      mrbbc_ary_push(&roots[2], &roots[3]);
    if (method == MRBBC_I_FILTER && tag_of(&roots[4]) != MRBBC_NIL && tag_of(&roots[4]) != MRBBC_FALSE)
      mrbbc_ary_push(&roots[2], &roots[3]);
    if (method == MRBBC_I_FIND && tag_of(&roots[4]) != MRBBC_NIL && tag_of(&roots[4]) != MRBBC_FALSE) {
      roots[2] = roots[3];
      iter_find_found = 1;
      break;
    }
    if (method == MRBBC_I_ANY && tag_of(&roots[4]) != MRBBC_NIL && tag_of(&roots[4]) != MRBBC_FALSE) {
      roots[2] = bool_value(1);
      break;
    }
  }
  *dst = bytes || method == MRBBC_I_EACH || method == MRBBC_I_MAP_BANG ? roots[0] : roots[2];
  mrbbc_gc_leave(&frame);
}

/* each_with_object yields the element/pair with extra and returns extra. Lowered closure blocks are supported;
 * Symbol blocks and blockless enumeration remain unsupported. */
void mrbbc_iter2(MV *dst, const MV *recv, const MV *blk, const MV *extra, int method) {
  MV roots[9];
  MrbbcGCFrame frame;
  long i;
  if (method == MRBBC_I_FIND || method == MRBBC_I_DETECT) {
    MV ifnone_roots[1];
    MrbbcGCFrame ifnone_frame;
    mrbbc_gc_enter(&ifnone_frame, ifnone_roots, 1);
    ifnone_roots[0] = *extra;
    mrbbc_iter(dst, recv, blk, MRBBC_I_FIND);
    if (!mrbbc_unwinding() && !iter_find_found && tag_of(&ifnone_roots[0]) != MRBBC_NIL) {
      if (tag_of(&ifnone_roots[0]) == MRBBC_BLK) {
        mrbbc_blk_call(dst, &ifnone_roots[0], 0);
      } else {
        int cid = user_method(&ifnone_roots[0], "call", 0);
        if (cid >= 0) {
          MV nblk = nil_value();
          mrbbc_user_call(cid, dst, &ifnone_roots[0], &nblk, 0);
        } else {
          no_method("call", &ifnone_roots[0]);
        }
      }
    }
    mrbbc_gc_leave(&ifnone_frame);
    return;
  }
  if (is_set(recv)) {
    SET_AS_ARRAY(recv, 0, mrbbc_iter2(dst, set_ary_, blk, extra, method));
    return;
  }
  if (tag_of(blk) != MRBBC_BLK) {
    if (tag_of(blk) == MRBBC_NIL) mrbbc_raise("NotImplementedError", "blockless Array iteration is not lowered yet");
    if (tag_of(blk) == MRBBC_SYM) mrbbc_raise("NotImplementedError", "Symbol block with two arguments is not lowered yet");
    if (tag_of(blk) == MRBBC_OBJ && user_method(blk, "to_proc", 0) >= 0)
      mrbbc_raise("NotImplementedError", "block to_proc coercion is not lowered yet");
    {
      char message[128];
      snprintf(message, sizeof message, "can't convert %s into Proc", class_name(blk));
      mrbbc_raise("TypeError", message);
    }
  }
  if (tag_of(recv) == MRBBC_HASH) {
    hash_iter(dst, recv, blk, extra);
    return;
  }
  if (tag_of(recv) != MRBBC_ARY) no_method("each_with_object", recv);
  mrbbc_gc_enter(&frame, roots, 9);
  roots[0] = *recv;
  roots[1] = *blk;
  roots[2] = *extra;
  for (i = 0; i < ary_of(&roots[0])->len; i++) {
    roots[3] = ary_of(&roots[0])->items[i];
    roots[4] = roots[2];
    roots[7] = roots[3];
    roots[8] = roots[4];
    mrbbc_yield(&roots[5], &roots[1], &roots[6], 2);
    if (mrbbc_unwinding()) break;
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* The block of an Array iteration with a block of one or two arguments (the checks of mrbbc_iter and mrbbc_iter2). */
/* An Enumerator approximated by an Array whose elements stand for several yielded values (GCHdr.multi): a blockless
 * each_with_index's [element, index] pairs and to_enum's values. Enumerable's map, flat_map, each, filter_map, find_index,
 * count, all?, any?, none?, one?, take_while and uniq yield those values as several arguments (CRuby's rb_yield_values: a
 * |x| block gets the element, |*x| all of them, a lambda checks the count), where select, find, sort_by, ... (and an
 * Array) yield the element as one. For such a call on such an Array, *out is blk made to spread the element's items as its
 * arguments (a Clo with spread set; mrbbc_yield), and the result is 1; else 0 and *out is untouched. */
static int enum_multi_block(MV *out, const MV *recv, const MV *blk) {
  Clo *c;
  if (tag_of(recv) != MRBBC_ARY || !HDR(ptr_of(recv))->multi) return 0;
  if (tag_of(blk) != MRBBC_SYM && (tag_of(blk) != MRBBC_BLK || clo_of(blk)->spread)) return 0;
  {
    MV roots[1];
    MrbbcGCFrame frame;
    mrbbc_gc_enter(&frame, roots, 1);
    roots[0] = *blk;
    c = gc_alloc(GC_CLO, sizeof(Clo));
    c->id = -1;
    c->self = roots[0];
    c->spread = 1;
    set_obj(out, MRBBC_BLK, c);
    mrbbc_gc_leave(&frame);
  }
  return 1;
}

/* An Array of a blockless each_with_index's pairs (MULTI_PAIRS) as the receiver of each_with_index: each with a block gives
 * that receiver, the pairs' elements (an equal Array). */
static void multi_pairs_firsts(MV *dst, const MV *pairs) {
  MV roots[2];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *pairs;
  roots[1] = new_ary_value(ary_of(&roots[0])->len);
  for (i = 0; i < ary_of(&roots[0])->len; i++) {
    const MV *e = &ary_of(&roots[0])->items[i];
    MV first = tag_of(e) == MRBBC_ARY && ary_of(e)->len > 0 ? ary_of(e)->items[0] : nil_value();
    mrbbc_ary_push(&roots[1], &first);
  }
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

static void iter_block_check(const MV *blk) {
  if (tag_of(blk) == MRBBC_NIL) mrbbc_raise("NotImplementedError", "blockless Array iteration is not lowered yet");
  if (tag_of(blk) != MRBBC_BLK && tag_of(blk) != MRBBC_SYM) {
    char message[128];
    if (tag_of(blk) == MRBBC_OBJ && user_method(blk, "to_proc", 0) >= 0)
      mrbbc_raise("NotImplementedError", "block to_proc coercion is not lowered yet");
    snprintf(message, sizeof message, "can't convert %s into Proc", class_name(blk));
    mrbbc_raise("TypeError", message);
  }
}

/* Hash#reverse_each and Hash#each_with_index: the pairs are made as an Array of [key, value] and the Array method runs on
 * them; the value is the Hash itself, as in Ruby. */
static void hash_pairs_then(MV *dst, const MV *recv, const MV *blk, void (*fn)(MV *, const MV *, const MV *)) {
  MV roots[3];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  roots[1] = new_ary_value(hash_of(&roots[0])->len);
  for (i = 0; i < hash_of(&roots[0])->len; i++) {
    roots[2] = new_ary_value(2);
    mrbbc_ary_push(&roots[2], &hash_of(&roots[0])->keys[i]);
    mrbbc_ary_push(&roots[2], &hash_of(&roots[0])->vals[i]);
    mrbbc_ary_push(&roots[1], &roots[2]);
  }
  fn(&roots[2], &roots[1], blk);
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

/* Array#reverse_each with a block: the block gets each element from the last to the first, reading the live array
 * (an index past its end is nil), and the value is the receiver (mruby's Enumerable version, which calls to_a: the Array
 * itself). A Hash receiver is refused. */
void mrbbc_reverse_each(MV *dst, const MV *recv, const MV *blk) {
  MV roots[5];
  MrbbcGCFrame frame;
  long i;
  iter_block_check(blk);
  if (is_set(recv)) {
    SET_AS_ARRAY(recv, 1, mrbbc_reverse_each(dst, set_ary_, blk));
    return;
  }
  if (tag_of(recv) == MRBBC_HASH) { hash_pairs_then(dst, recv, blk, mrbbc_reverse_each); return; }
  if (tag_of(recv) != MRBBC_ARY) no_method("reverse_each", recv);
  mrbbc_gc_enter(&frame, roots, 5);
  roots[0] = *recv;
  roots[1] = *blk;
  for (i = ary_of(&roots[0])->len - 1; i >= 0; i--) {
    /* roots[3] is argv[0] (the self, set by the yield), roots[4] the element */
    roots[4] = i < ary_of(&roots[0])->len ? ary_of(&roots[0])->items[i] : nil_value();
    mrbbc_yield(&roots[2], &roots[1], &roots[3], 1);
    if (mrbbc_unwinding()) break;
  }
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

/* Array#each_with_index with a block: the block gets each element and its index, reading the live array as each does,
 * and the value is the receiver. A Hash receiver is refused. */
void mrbbc_each_with_index(MV *dst, const MV *recv, const MV *blk) {
  MV roots[7];
  MrbbcGCFrame frame;
  long i;
  iter_block_check(blk);
  if (is_set(recv)) {
    SET_AS_ARRAY(recv, 1, mrbbc_each_with_index(dst, set_ary_, blk));
    return;
  }
  if (tag_of(recv) == MRBBC_HASH) { hash_pairs_then(dst, recv, blk, mrbbc_each_with_index); return; }
  if (tag_of(recv) != MRBBC_ARY) no_method("each_with_index", recv);
  mrbbc_gc_enter(&frame, roots, 7);
  roots[0] = *recv;
  roots[1] = *blk;
  for (i = 0; i < ary_of(&roots[0])->len; i++) {
    /* roots[4] is argv[0] (the self), roots[5] the element and roots[6] the index */
    roots[5] = ary_of(&roots[0])->items[i];
    roots[6] = int_value(i);
    mrbbc_yield(&roots[2], &roots[1], &roots[4], 2);
    if (mrbbc_unwinding()) break;
  }
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

/* recv.key?(key) of a Hash; any other receiver has no key?, so it is a NoMethodError. */
void mrbbc_hash_has_key(MV *dst, const MV *recv, const MV *key) {
  if (tag_of(recv) != MRBBC_HASH) no_method("key?", recv);
  *dst = bool_value(hash_index(hash_of(recv), key) >= 0);
}

/* Hash.new with a block: a new empty Hash whose default proc is the block. The receiver must be the builtin Hash class;
 * the lowering passes only a closed block (hash_default_closed in mrb_lower.cpp). Fiber.new { } comes here too (the same
 * call form): a new fiber whose body is the block (fiber_new, see "Fiber"). */
static void fiber_new(MV *dst, const MV *blk);
void mrbbc_hash_new_blk(MV *dst, const MV *cls, const MV *blk) {
  MV roots[2];
  MrbbcGCFrame frame;
  if (tag_of(cls) != MRBBC_CLS) mrbbc_no_method(cls, "new");
  if (cls_of(cls) == builtin_cls(BC_FIBER)) {
    fiber_new(dst, blk);
    return;
  }
  if (cls_of(cls) == builtin_cls(BC_SET)) {
    /* Set.new { }: no values to map */
    set_new(dst, cls_of(cls));
    return;
  }
  if (cls_of(cls) != builtin_cls(BC_HASH)) mrbbc_raise("NotImplementedError", "new with a block is not lowered yet");
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("NotImplementedError", "Hash.new with a block of this kind is not lowered yet");
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *blk;
  mrbbc_hash_new(&roots[1], 0);
  hash_of(&roots[1])->dflt = roots[0];
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

void mrbbc_new_blk(MV *dst, const MV *cls, const MV *blk) {
  MV roots[3];
  MrbbcGCFrame frame;
  MClass *c;
  int id;
  if (tag_of(cls) != MRBBC_CLS) mrbbc_no_method(cls, "new");
  c = cls_of(cls);
  if (c->is_module) mrbbc_no_method(cls, "new");
  if (c == builtin_cls(BC_CLASS) || c == builtin_cls(BC_MODULE))
    mrbbc_raise("NotImplementedError", "new with a block is not lowered for this receiver");
  if (c == builtin_cls(BC_HASH) || c == builtin_cls(BC_FIBER)) {
    mrbbc_hash_new_blk(dst, cls, blk);
    return;
  }
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *blk;
  mrbbc_alloc(&roots[1], cls);
  id = mrbbc_find_init(&roots[1], 0, 0);
  if (id >= 0) mrbbc_user_call(id, &roots[2], &roots[1], &roots[0], 0);
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

/* Integer(string, base) of a String: an optional sign, surrounding ASCII whitespace, a base prefix (0x, 0b, 0o, 0 for octal,
 * or a prefix matching the given base), and digits with single underscores between them. A base of 0 (none given) is
 * decimal unless a prefix says otherwise. Anything else is ArgumentError, as CRuby's message gives it. Values outside int64
 * are a Bignum. */
/* x = x * m + a, in place (a temporary of the bignum core) */
static void bn_muladd(MBig *x, uint32_t m, uint32_t a) {
  MBig t;
  uint64_t c = a;
  size_t i;
  bn_zero(&t, x->n + 1);
  for (i = 0; i < x->n; i++) {
    uint64_t v = (uint64_t)x->d[i] * m + c;
    t.d[i] = (uint32_t)v;
    c = v >> 32;
  }
  t.d[x->n] = (uint32_t)c;
  bn_trim(&t);
  bn_free(x);
  *x = t;
}

/* exc 0 (Integer(s, exception: false)): an invalid String is nil, not an ArgumentError; a bad radix still raises */
static void kernel_integer_str(MV *dst, const MV *str, long base, int exc) {
  const MStr *s = str_of(str);
  long i = 0, end = s->len, digits = 0;
  int neg = 0;
  MBig acc;
  char text[160];
  if (base == 1 || base > 36 || base < -36) {
    snprintf(text, sizeof text, "invalid radix %ld", base);
    mrbbc_raise("ArgumentError", text);
  }
  if (base < 0) mrbbc_raise("NotImplementedError", "Integer() with a negative base is not lowered yet");
  bn_zero(&acc, 0);
  while (i < end && awk_space(s->p[i])) i++;
  while (end > i && awk_space(s->p[end - 1])) end--;
  if (i < end && (s->p[i] == '+' || s->p[i] == '-')) { neg = s->p[i] == '-'; i++; }
  if (i + 1 < end && s->p[i] == '0') {
    char p = (char)(s->p[i + 1] | 0x20);
    int pb = p == 'x' ? 16 : p == 'b' ? 2 : p == 'o' ? 8 : p == 'd' ? 10 : 0;
    if (pb != 0 && (base == 0 || base == pb)) { base = pb; i += 2; }
    else if (base == 0) base = 8;
  }
  if (base == 0) base = 10;
  for (; i < end; i++) {
    char c = (char)s->p[i];
    int d;
    if (c == '_' && digits > 0 && i + 1 < end && s->p[i + 1] != '_') continue;
    if (c >= '0' && c <= '9') d = c - '0';
    else if ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') d = (c | 0x20) - 'a' + 10;
    else break;
    if (d >= base) break;
    bn_muladd(&acc, (uint32_t)base, (uint32_t)d);
    digits++;
  }
  if (digits == 0 || i != end) {
    size_t n = (size_t)s->len < sizeof text - 32 ? (size_t)s->len : sizeof text - 32;
    bn_free(&acc);
    if (!exc) { *dst = nil_value(); return; }
    snprintf(text, sizeof text, "invalid value for Integer(): \"%.*s\"", (int)n, s->p);
    mrbbc_raise("ArgumentError", text);
  }
  acc.neg = neg;
  bn_trim(&acc);
  bn_to_mv(dst, &acc);
  bn_free(&acc);
}

/* String#to_i (base 10): leading whitespace, an optional sign, then digits with single underscores between them;
 * the first other character ends the number, and a string with no digits is 0. */
static void str_to_i(MV *dst, const MStr *s) {
  long i = 0, end = s->len, digits = 0;
  int neg = 0;
  MBig acc;
  bn_zero(&acc, 0);
  while (i < end && awk_space(s->p[i])) i++;
  if (i < end && (s->p[i] == '+' || s->p[i] == '-')) { neg = s->p[i] == '-'; i++; }
  for (; i < end; i++) {
    char c = (char)s->p[i];
    if (c == '_' && digits > 0 && i + 1 < end && s->p[i + 1] >= '0' && s->p[i + 1] <= '9') continue;
    if (c < '0' || c > '9') break;
    bn_muladd(&acc, 10, (uint32_t)(c - '0'));
    digits++;
  }
  acc.neg = neg;
  bn_trim(&acc);
  bn_to_mv(dst, &acc);
  bn_free(&acc);
}

/* CRuby's TypeError of Integer() and Float() for a value with no conversion: "can't convert X into Integer" */
static void kernel_conv_type_error(const MV *v, const char *to) {
  char msg[160];
  snprintf(msg, sizeof msg, "can't convert %s into %s", type_text(v), to);
  mrbbc_raise("TypeError", msg);
}

/* Kernel#Integer(value[, base]) (CRuby's rb_f_integer): a String read strictly (an optional base, an Integer or a Float
 * truncated; nil and any other kind is CRuby's TypeError), an Integer itself, a Float truncated (FloatDomainError for NaN
 * and the infinities). exc 0 is exception: false: a value that does not convert gives nil (a bad radix still raises). An
 * object of the program with to_int or to_i, and the runtime's other values, raise NotImplementedError. */
static void kernel_integer(MV *dst, MV *argv, long argc, int exc) {
  const MV *v = &argv[1];
  long base = 0;
  char msg[160];
  if (argc == 2) {
    const MV *b = &argv[2];
    if (tag_of(b) == MRBBC_INT) base = (long)int_of(b);
    else if (tag_of(b) == MRBBC_FLT && isfinite(flt_of(b)) && fabs(flt_of(b)) < 1e9) base = (long)flt_of(b);
    else if (tag_of(b) == MRBBC_NIL) mrbbc_raise("TypeError", "no implicit conversion from nil to integer");
    else if (tag_of(b) == MRBBC_FLT || tag_of(b) == MRBBC_BIG || tag_of(b) == MRBBC_OBJ)
      mrbbc_raise("NotImplementedError", "Integer() with a base of this kind is not lowered yet");
    else {
      snprintf(msg, sizeof msg, "no implicit conversion of %s into Integer", type_text(b));
      mrbbc_raise("TypeError", msg);
    }
  }
  if (tag_of(v) == MRBBC_STR) {
    kernel_integer_str(dst, v, base, exc);
    return;
  }
  if (base != 0) {
    if (!exc) { *dst = nil_value(); return; }
    mrbbc_raise("ArgumentError", "base specified for non string value");
  }
  switch (tag_of(v)) {
    case MRBBC_INT:
    case MRBBC_BIG: *dst = *v; return;
    case MRBBC_FLT:
      if (!exc && !isfinite(flt_of(v))) { *dst = nil_value(); return; }
      *dst = flo_to_int(flt_of(v));
      return;
    case MRBBC_OBJ:
      if (user_method(v, "to_int", 0) >= 0 || user_method(v, "to_i", 0) >= 0)
        mrbbc_raise("NotImplementedError", "Integer() of an object with to_int or to_i is not lowered yet");
      /* fall through */
    case MRBBC_NIL: case MRBBC_TRUE: case MRBBC_FALSE: case MRBBC_SYM: case MRBBC_ARY: case MRBBC_HASH: case MRBBC_RANGE:
    case MRBBC_CLS: case MRBBC_BLK: case MRBBC_REGEXP: case MRBBC_MATCH:
      if (!exc) { *dst = nil_value(); return; }
      kernel_conv_type_error(v, "Integer");
      return;
    default: mrbbc_raise("NotImplementedError", "Integer() of this value is not lowered yet");
  }
}

void mrbbc_kernel_integer(MV *dst, MV *argv, long argc) { kernel_integer(dst, argv, argc, 1); }

void mrbbc_int_step(MV *dst, const MV *recv, const MV *limit, const MV *blk, int up) {
  MV roots[5];
  MrbbcGCFrame frame;
  int64_t i, to;
  if (tag_of(recv) != MRBBC_INT) mrbbc_no_method(recv, up ? "upto" : "downto");
  if (tag_of(limit) != MRBBC_INT) mrbbc_raise("NotImplementedError", "upto or downto with a limit of this kind is not lowered yet");
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("NotImplementedError", "upto or downto with a block of this kind is not lowered yet");
  mrbbc_gc_enter(&frame, roots, 5);
  roots[0] = *recv;
  roots[1] = *blk;
  i = int_of(&roots[0]);
  to = int_of(limit);
  while (up ? i <= to : i >= to) {
    roots[4] = int_value(i);
    mrbbc_yield(&roots[2], &roots[1], &roots[3], 1);
    if (mrbbc_unwinding()) break;
    i = up ? i + 1 : i - 1;
  }
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

/* Integer#times { |i| ... }: the block gets 0 up to the receiver (exclusive); the result is the receiver */
void mrbbc_int_times(MV *dst, const MV *recv, const MV *blk) {
  MV roots[5];
  MrbbcGCFrame frame;
  int64_t i, to;
  if (tag_of(recv) != MRBBC_INT) mrbbc_no_method(recv, "times");
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("NotImplementedError", "times without a block of this kind is not lowered yet");
  mrbbc_gc_enter(&frame, roots, 5);
  roots[0] = *recv;
  roots[1] = *blk;
  to = int_of(&roots[0]);
  for (i = 0; i < to; i++) {
    roots[4] = int_value(i);
    mrbbc_yield(&roots[2], &roots[1], &roots[3], 1);
    if (mrbbc_unwinding()) break;
  }
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

/* Hash#fetch(key) { |key| ... }: the value of a present key, else the block's value for the key. */
void mrbbc_hash_fetch_blk(MV *dst, const MV *recv, const MV *key, const MV *blk) {
  MV roots[6];
  MrbbcGCFrame frame;
  long idx;
  if (tag_of(recv) != MRBBC_HASH) mrbbc_raise("NotImplementedError", "fetch with a block of a receiver other than a Hash is not lowered yet");
  idx = hash_index(hash_of(recv), key);
  if (idx >= 0) { *dst = hash_of(recv)->vals[idx]; return; }
  mrbbc_gc_enter(&frame, roots, 6);
  roots[0] = *blk;
  roots[1] = *key;
  /* argv is the block's self slot (roots[2]) and the key after it (roots[3]) */
  roots[3] = roots[1];
  mrbbc_yield(&roots[4], &roots[0], &roots[2], 1);
  *dst = roots[4];
  mrbbc_gc_leave(&frame);
}

static int utf8_encode(unsigned char *out, int64_t cp) {
  if (cp < 0x80) { out[0] = (unsigned char)cp; return 1; }
  if (cp < 0x800) { out[0] = (unsigned char)(0xc0 | (cp >> 6)); out[1] = (unsigned char)(0x80 | (cp & 0x3f)); return 2; }
  if (cp < 0x10000) {
    out[0] = (unsigned char)(0xe0 | (cp >> 12)); out[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3f));
    out[2] = (unsigned char)(0x80 | (cp & 0x3f));
    return 3;
  }
  out[0] = (unsigned char)(0xf0 | (cp >> 18)); out[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3f));
  out[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3f)); out[3] = (unsigned char)(0x80 | (cp & 0x3f));
  return 4;
}

/* Decodes one UTF-8 character at p[*pos]; raises ArgumentError when it is malformed (as unpack("U*") does). */
static int64_t utf8_decode(const unsigned char *p, long n, long *pos) {
  unsigned char c = p[*pos];
  int len, i;
  int64_t cp;
  if (c < 0x80) { (*pos)++; return c; }
  if (c >= 0xc2 && c < 0xe0) { len = 2; cp = c & 0x1f; }
  else if (c >= 0xe0 && c < 0xf0) { len = 3; cp = c & 0x0f; }
  else if (c >= 0xf0 && c < 0xf5) { len = 4; cp = c & 0x07; }
  else mrbbc_raise("ArgumentError", "malformed UTF-8 character");
  if (*pos + len > n) mrbbc_raise("ArgumentError", "malformed UTF-8 character");
  for (i = 1; i < len; i++) {
    if ((p[*pos + i] & 0xc0) != 0x80) mrbbc_raise("ArgumentError", "malformed UTF-8 character");
    cp = (cp << 6) | (p[*pos + i] & 0x3f);
  }
  *pos += len;
  return cp;
}

/* Array#pack and String#unpack: a directive interpreter, as CRuby's for these directives. Integers: C c (8 bits), S s v n (16),
 * L l V N I i (32), Q q J j (64); S s L l I i Q q J j take _ or ! (native size: L and l are then 64 bits) and < or >
 * (little- or big-endian; the default, as for v and V, is the host's little-endian order; n and N are big-endian).
 * U: a UTF-8 code point. Floats: e (32-bit little-endian), E (64-bit little-endian), g G (big-endian), f F (32-bit native),
 * d D (64-bit native). x: a NUL byte (pack) or a skipped byte (unpack). Each takes a count or * (every remaining element, or
 * byte); spaces between directives are ignored. The packed String is ASCII-8BIT, or UTF-8 when its first directive is U.
 * H and h (pack only): a String of hex digits; m (pack only): base64. Strings: a (NUL padded), A (space padded; unpack strips trailing spaces and NULs) and Z (NUL padded; unpack stops
 * at the first NUL), whose count is a width in bytes (* the whole String; pack's Z* adds a NUL).
 * Other directives (B b M u w, @ X, P p) are not lowered. */
typedef struct PackDir { char ch; int size, sign, big, flt; long count; int star, str; } PackDir;

/* The next directive of fmt at *pos (0 at the end). */
static int pack_next(const MStr *fmt, long *pos, PackDir *d) {
  long i = *pos;
  char msg[96];
  while (i < fmt->len && (fmt->p[i] == ' ' || fmt->p[i] == '\t' || fmt->p[i] == '\n')) i++;
  if (i >= fmt->len) { *pos = i; return 0; }
  memset(d, 0, sizeof *d);
  d->ch = fmt->p[i++];
  switch (d->ch) {
    case 'C': d->size = 1; break;
    case 'c': d->size = 1; d->sign = 1; break;
    case 'S': case 'v': d->size = 2; break;
    case 's': d->size = 2; d->sign = 1; break;
    case 'n': d->size = 2; d->big = 1; break;
    case 'L': case 'V': case 'I': d->size = 4; break;
    case 'l': case 'i': d->size = 4; d->sign = 1; break;
    case 'N': d->size = 4; d->big = 1; break;
    case 'Q': case 'J': d->size = 8; break;
    case 'q': case 'j': d->size = 8; d->sign = 1; break;
    case 'U': d->size = 0; break;
    case 'e': case 'f': case 'F': d->size = 4; d->flt = 1; break;
    case 'g': d->size = 4; d->flt = 1; d->big = 1; break;
    case 'E': case 'd': case 'D': d->size = 8; d->flt = 1; break;
    case 'G': d->size = 8; d->flt = 1; d->big = 1; break;
    case 'x': d->size = 1; break;
    case 'H': case 'h': d->size = 0; break; /* a hex String (pack only): its count is of nibbles */
    case 'm': d->size = 0; break; /* base64 of a String (pack only): its count is the bytes of a line */
    case 'a': case 'A': case 'Z': d->size = 1; d->str = 1; break;
    default:
      snprintf(msg, sizeof msg, "pack/unpack directive '%c' is not lowered yet", d->ch);
      mrbbc_raise("NotImplementedError", msg);
  }
  while (i < fmt->len && strchr("_!<>", fmt->p[i])) {
    char m = fmt->p[i++];
    if (!strchr("SsLlIiQqJj", d->ch)) {
      snprintf(msg, sizeof msg, "'%c' allowed only after types sSiIlLqQjJ", m);
      mrbbc_raise("ArgumentError", msg);
    }
    if (m == '<') d->big = 0;
    else if (m == '>') d->big = 1;
    else if (d->ch == 'L' || d->ch == 'l') d->size = 8;
  }
  d->count = 1;
  if (i < fmt->len && fmt->p[i] == '*') {
    d->star = 1;
    i++;
  } else if (i < fmt->len && fmt->p[i] >= '0' && fmt->p[i] <= '9') {
    d->count = 0;
    while (i < fmt->len && fmt->p[i] >= '0' && fmt->p[i] <= '9') {
      if (d->count > (1L << 24)) mrbbc_raise("RangeError", "pack length too big");
      d->count = d->count * 10 + (fmt->p[i++] - '0');
    }
  }
  *pos = i;
  return 1;
}

static const MStr *pack_fmt(const MV *fmt) {
  char msg[160];
  if (tag_of(fmt) != MRBBC_STR) {
    snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(fmt));
    mrbbc_raise("TypeError", msg);
  }
  return str_of(fmt);
}

void mrbbc_pack(MV *dst, const MV *recv, const MV *fmt_v) {
  MV out;
  const MStr *fmt;
  PackDir d;
  long pos = 0, item = 0, k, first = 1;
  unsigned char enc = MRBBC_ENC_BINARY;
  int mark;
  if (tag_of(recv) != MRBBC_ARY) mrbbc_no_method(recv, "pack");
  fmt = pack_fmt(fmt_v);
  out = new_str_enc(MRBBC_ENC_BINARY, "", 0);
  mark = gc_protect(&out);
  while (pack_next(fmt, &pos, &d)) {
    long count = d.star ? (d.ch == 'x' ? 0 : ary_of(recv)->len - item) : d.count;
    if (first && d.ch == 'U') enc = MRBBC_ENC_UTF8;
    first = 0;
    if (d.str) {
      /* a, A, Z: one String element, its bytes cut or padded to the width */
      const MV *v;
      long have, width, pad;
      if (item >= ary_of(recv)->len) mrbbc_raise("ArgumentError", "too few arguments");
      v = &ary_of(recv)->items[item++];
      if (tag_of(v) != MRBBC_STR) {
        char msg[160];
        snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(v));
        mrbbc_raise("TypeError", msg);
      }
      have = str_of(v)->len;
      width = d.star ? have + (d.ch == 'Z' ? 1 : 0) : d.count;
      if (have > width) have = width;
      mrbbc_str_append(&out, str_of(v)->p, have);
      for (pad = have; pad < width; pad++) mrbbc_str_append(&out, d.ch == 'A' ? " " : "", 1);
      continue;
    }
    if (d.ch == 'm') {
      /* one String in base64 (RFC 2045): lines of count / 3 * 3 bytes (45 for a count under 3 or none), each ended by a
       * newline; m0 is one unbroken line */
      static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
      const MV *v;
      long len, line, i, at = 0;
      if (item >= ary_of(recv)->len) mrbbc_raise("ArgumentError", "too few arguments");
      v = &ary_of(recv)->items[item++];
      if (tag_of(v) != MRBBC_STR) {
        char msg[160];
        snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(v));
        mrbbc_raise("TypeError", msg);
      }
      len = str_of(v)->len;
      line = !d.star && d.count == 0 ? 0 : (d.star || d.count < 3 ? 45 : d.count / 3 * 3);
      while (at < len) {
        long end = line == 0 || len - at < line ? len : at + line;
        for (i = at; i < end; i += 3) {
          const unsigned char *p = (const unsigned char *)str_of(v)->p + i;
          long left = end - i;
          char q[4];
          q[0] = b64[p[0] >> 2];
          q[1] = b64[((p[0] & 3) << 4) | (left > 1 ? p[1] >> 4 : 0)];
          q[2] = left > 1 ? b64[((p[1] & 15) << 2) | (left > 2 ? p[2] >> 6 : 0)] : '=';
          q[3] = left > 2 ? b64[p[2] & 63] : '=';
          mrbbc_str_append(&out, q, 4);
        }
        if (line != 0) mrbbc_str_append(&out, "\n", 1);
        at = end;
      }
      continue;
    }
    if (d.ch == 'H' || d.ch == 'h') {
      /* one String of hex digits, high nibble first (H) or low first (h); count nibbles (* all), missing ones are 0, as
       * CRuby's (a letter is its low four bits plus 9) */
      const MV *v;
      const MStr *t;
      long nib, i;
      if (item >= ary_of(recv)->len) mrbbc_raise("ArgumentError", "too few arguments");
      v = &ary_of(recv)->items[item++];
      if (tag_of(v) != MRBBC_STR) {
        char msg[160];
        snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(v));
        mrbbc_raise("TypeError", msg);
      }
      t = str_of(v);
      nib = d.star ? t->len : count;
      for (i = 0; i < nib; i += 2) {
        unsigned char hi = 0, lo = 0, ch;
        int j;
        for (j = 0; j < 2 && i + j < nib; j++) {
          unsigned char c = i + j < t->len ? (unsigned char)t->p[i + j] : 0;
          unsigned char x = (unsigned char)(((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) ? ((c & 15) + 9) & 15 : c & 15);
          if (j == 0) hi = x; else lo = x;
        }
        ch = d.ch == 'H' ? (unsigned char)(hi << 4 | lo) : (unsigned char)(lo << 4 | hi);
        mrbbc_str_append(&out, (const char *)&ch, 1);
      }
      continue;
    }
    for (k = 0; k < count; k++) {
      unsigned char buf[8];
      const MV *v;
      int b;
      if (d.ch == 'x') {
        mrbbc_str_append(&out, "", 1);
        continue;
      }
      if (item >= ary_of(recv)->len) mrbbc_raise("ArgumentError", "too few arguments");
      v = &ary_of(recv)->items[item++];
      if (d.ch == 'U') {
        unsigned char u[4];
        int64_t cp;
        if (tag_of(v) == MRBBC_FLT) cp = (int64_t)flt_of(v);
        else if (tag_of(v) == MRBBC_INT) cp = int_of(v);
        else {
          char msg[160];
          snprintf(msg, sizeof msg, "no implicit conversion of %s into Integer", type_text(v));
          mrbbc_raise("TypeError", msg);
        }
        if (cp < 0 || cp > 0x10ffff) mrbbc_raise("RangeError", "pack(U): value out of range");
        mrbbc_str_append(&out, (const char *)u, utf8_encode(u, cp));
        continue;
      }
      if (d.flt) {
        double x = 0;
        if (tag_of(v) == MRBBC_FLT) x = flt_of(v);
        else if (tag_of(v) == MRBBC_INT) x = (double)int_of(v);
        else if (tag_of(v) == MRBBC_BIG) x = big_double_mv(v);
        else {
          char msg[160];
          snprintf(msg, sizeof msg, "can't convert %s into Float", type_text(v));
          mrbbc_raise("TypeError", msg);
        }
        if (d.size == 4) {
          float f = (float)x;
          uint32_t w;
          memcpy(&w, &f, 4);
          for (b = 0; b < 4; b++) buf[d.big ? 3 - b : b] = (unsigned char)(w >> (8 * b));
        } else {
          uint64_t w;
          memcpy(&w, &x, 8);
          for (b = 0; b < 8; b++) buf[d.big ? 7 - b : b] = (unsigned char)(w >> (8 * b));
        }
      } else {
        uint64_t w = 0;
        if (tag_of(v) == MRBBC_INT) w = (uint64_t)int_of(v);
        else if (tag_of(v) == MRBBC_FLT) w = (uint64_t)(int64_t)flt_of(v);
        else if (tag_of(v) == MRBBC_BIG) mrbbc_raise("NotImplementedError", "Array#pack of a Bignum is not lowered yet");
        else {
          char msg[160];
          snprintf(msg, sizeof msg, "no implicit conversion of %s into Integer", type_text(v));
          mrbbc_raise("TypeError", msg);
        }
        for (b = 0; b < d.size; b++) buf[d.big ? d.size - 1 - b : b] = (unsigned char)(w >> (8 * b));
      }
      mrbbc_str_append(&out, (const char *)buf, d.size);
    }
  }
  str_of(&out)->enc = enc;
  gc_unprotect(mark);
  *dst = out;
}

/* The values of unpack pushed onto out, or (one) only the first one, into *first. A short string gives nil for each missing
 * value of a counted directive; a * stops at the end. */
static void unpack_into(MV *out, const MStr *s, const MStr *fmt, int one, MV *first) {
  PackDir d;
  long pos = 0, at = 0, k;
  while (pack_next(fmt, &pos, &d)) {
    if (d.ch == 'H' || d.ch == 'h' || d.ch == 'm') {
      char msg[96];
      snprintf(msg, sizeof msg, "unpack directive '%c' is not lowered yet", d.ch);
      mrbbc_raise("NotImplementedError", msg);
    }
    if (d.str) {
      /* a, A, Z: one ASCII-8BIT String of the next count bytes (* the rest) */
      long n = d.star ? s->len - at : d.count, keep;
      MV v;
      if (n > s->len - at) n = s->len - at;
      keep = n;
      if (d.ch == 'Z') {
        long z;
        for (z = 0; z < n && s->p[at + z] != '\0'; z++) {}
        keep = z;
        if (d.star && z < n) n = z + 1;
      } else if (d.ch == 'A') {
        while (keep > 0 && (s->p[at + keep - 1] == ' ' || s->p[at + keep - 1] == '\0')) keep--;
      }
      v = new_str_enc(MRBBC_ENC_BINARY, s->p + at, keep);
      at += n;
      if (one) { *first = v; return; }
      mrbbc_ary_push(out, &v);
      continue;
    }
    if (d.ch == 'x') {
      long count = d.star ? 0 : d.count;
      if (at + count > s->len) mrbbc_raise("ArgumentError", "x outside of string");
      at += count;
      continue;
    }
    for (k = 0; d.star || k < d.count; k++) {
      MV v = nil_value();
      if (d.ch == 'U') {
        if (at >= s->len) {
          if (d.star) break;
        } else {
          v = int_value(utf8_decode((const unsigned char *)s->p, s->len, &at));
        }
      } else if (at + d.size > s->len) {
        if (d.star) break;  /* the bytes left stay for the next directive (CRuby and mruby read them there) */
      } else {
        uint64_t w = 0;
        int b;
        for (b = 0; b < d.size; b++) w |= (uint64_t)(unsigned char)s->p[at + (d.big ? d.size - 1 - b : b)] << (8 * b);
        at += d.size;
        if (d.flt) {
          if (d.size == 4) {
            uint32_t w32 = (uint32_t)w;
            float f;
            memcpy(&f, &w32, 4);
            v = flt_value((double)f);
          } else {
            double x;
            memcpy(&x, &w, 8);
            v = flt_value(x);
          }
        } else if (d.sign) {
          int64_t x = d.size == 8 ? (int64_t)w
                                  : (int64_t)(w ^ (1ULL << (8 * d.size - 1))) - (int64_t)(1ULL << (8 * d.size - 1));
          v = int_value(x);
        } else if (d.size == 8 && w > (uint64_t)INT64_MAX) {
          MBig big;
          bn_zero(&big, 0);
          bn_muladd(&big, 1, (uint32_t)(w >> 32));
          bn_muladd(&big, 0x10000u, 0);
          bn_muladd(&big, 0x10000u, (uint32_t)(w & 0xffffffffu));
          bn_trim(&big);
          bn_to_mv(&v, &big);
          bn_free(&big);
        } else {
          v = int_value((int64_t)w);
        }
      }
      if (one) { *first = v; return; }
      mrbbc_ary_push(out, &v);
    }
  }
}

void mrbbc_unpack(MV *dst, const MV *recv, const MV *fmt) {
  MV roots[3];
  MrbbcGCFrame frame;
  if (tag_of(recv) != MRBBC_STR) mrbbc_no_method(recv, "unpack");
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  roots[2] = *fmt;
  pack_fmt(&roots[2]);
  roots[1] = new_ary_value(0);
  unpack_into(&roots[1], str_of(&roots[0]), str_of(&roots[2]), 0, NULL);
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

void mrbbc_unpack1(MV *dst, const MV *recv, const MV *fmt) {
  MV first = nil_value();
  if (tag_of(recv) != MRBBC_STR) mrbbc_no_method(recv, "unpack1");
  unpack_into(NULL, str_of(recv), pack_fmt(fmt), 1, &first);
  *dst = first;
}

void mrbbc_between(MV *dst, const MV *recv, const MV *lo, const MV *hi) {
  MV roots[4];
  MrbbcGCFrame frame;
  int truth;
  mrbbc_gc_enter(&frame, roots, 4);
  roots[0] = *recv;
  roots[1] = *lo;
  roots[2] = *hi;
  mrbbc_binop(7, &roots[3], &roots[0], &roots[1]); /* recv >= lo (kOpGe) */
  truth = mrbbc_truthy_ptr(&roots[3]);
  if (truth) {
    mrbbc_binop(5, &roots[3], &roots[0], &roots[2]); /* recv <= hi (kOpLe) */
    truth = mrbbc_truthy_ptr(&roots[3]);
  }
  mrbbc_set_bool(dst, truth);
  mrbbc_gc_leave(&frame);
}

int mrbbc_is_class_new(const MV *recv) {
  return tag_of(recv) == MRBBC_CLS && cls_of(recv) == builtin_cls(BC_CLASS);
}

/* The kind of a new call with argc arguments (emit_new): 1 for Class.new (none or one argument), 2 for Hash.new(default), 3 for
 * Array.new (up to two arguments), 0 for any other receiver. */
int mrbbc_new_kind(const MV *recv, long argc) {
  if (tag_of(recv) != MRBBC_CLS) return 0;
  if (cls_of(recv) == builtin_cls(BC_CLASS)) return argc <= 1 ? 1 : 0;
  if (argc == 1 && cls_of(recv) == builtin_cls(BC_HASH)) return 2;
  if (argc <= 2 && cls_of(recv) == builtin_cls(BC_ARRAY)) return 3;
  return 0;
}

/* Array.new, Array.new(size) and Array.new(size, value): size copies of the value (nil by default; the same object each
 * time, as in Ruby). Array.new(array) is a copy of the array. The lowering calls it only for the builtin Array class. */
void mrbbc_array_new(MV *dst, long argc, const MV *size, const MV *val) {
  MV out, v = argc == 2 ? *val : nil_value();
  long i, n;
  char msg[160];
  if (argc == 0) { *dst = new_ary_value(0); return; }
  if (argc == 1 && tag_of(size) == MRBBC_ARY) {
    n = ary_of(size)->len;
    out = new_ary_value(n);
    for (i = 0; i < n; i++) ary_of(&out)->items[ary_of(&out)->len++] = ary_of(size)->items[i];
    *dst = out;
    return;
  }
  if (tag_of(size) != MRBBC_INT) {
    snprintf(msg, sizeof msg, "no implicit conversion of %s into Integer", type_text(size));
    mrbbc_raise("TypeError", msg);
  }
  if (int_of(size) < 0) mrbbc_raise("ArgumentError", "negative array size");
  if (int_of(size) > (1LL << 26)) mrbbc_raise("NotImplementedError", "Array.new of this size is not lowered yet");
  n = (long)int_of(size);
  {
    int mark = gc_protect(&v);
    out = new_ary_value(n);
    gc_unprotect(mark);
  }
  for (i = 0; i < n; i++) ary_of(&out)->items[ary_of(&out)->len++] = v;
  *dst = out;
}

/* Hash.new(value): a new empty Hash whose default is the value (returned by [] for a missing key). The receiver must be the
 * builtin Hash class; the lowering calls it only for that (mrbbc_new_kind). */
void mrbbc_hash_new_dflt(MV *dst, const MV *cls, const MV *val) {
  MV roots[2];
  MrbbcGCFrame frame;
  if (tag_of(cls) != MRBBC_CLS || cls_of(cls) != builtin_cls(BC_HASH)) mrbbc_raise("NotImplementedError", "new with a default is not lowered yet");
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *val;
  mrbbc_hash_new(&roots[1], 0);
  hash_of(&roots[1])->dflt_val = roots[0];
  hash_of(&roots[1])->has_dflt = 1;
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

void mrbbc_class_new(MV *dst, const MV *recv, long argc, const MV *superclass) {
  MClass *c, *sup = object_cls();
  (void)recv;
  if (argc == 1) {
    if (tag_of(superclass) != MRBBC_CLS || cls_of(superclass)->is_module) mrbbc_raise("TypeError", "superclass must be a Class");
    sup = cls_of(superclass);
  }
  c = gc_alloc(GC_CLS, sizeof *c);
  c->key = c->name = "Class";
  c->super = sup;
  inherit_members(c, sup);
  meth_epoch++;
  c->anon = 1;
  /* registered (as a class is, for the name lookups of a raise and a rescue): named by its constant, see mrbbc_setconst */
  c->next = class_registry;
  class_registry = c;
  set_obj(dst, MRBBC_CLS, c);
}

/* The block of Class.new { } or Struct.new(:a) { } (the lowering's class blocks) run with the new class cls as self and as its
 * argument, as CRuby's class_eval of the block (module_exec) does; its value is dropped. A pending break or return is left
 * for the call's site. */
void mrbbc_class_exec(const MV *cls, const MV *blk) {
  MV roots[4];
  MrbbcGCFrame frame;
  if (tag_of(blk) != MRBBC_BLK || clo_of(blk)->meth || clo_of(blk)->collect || clo_of(blk)->lambda)
    mrbbc_raise("NotImplementedError", "a class's block of this kind is not lowered yet");
  mrbbc_gc_enter(&frame, roots, 4);
  roots[0] = *blk;
  roots[1] = *cls;
  roots[2] = *cls;
  block_param_next = nil_value();
  mrbbc_user_yield(&roots[3], &roots[0], &roots[1], 1);
  mrbbc_gc_leave(&frame);
}

/* Class.new { } and Class.new(superclass) { } (argc 0 or 1): the new class (mrbbc_class_new), then its block
 * (mrbbc_class_exec). Another receiver than the builtin Class is not lowered. */
void mrbbc_class_new_blk(MV *dst, const MV *recv, long argc, const MV *superclass, const MV *blk) {
  if (argc == 0 && tag_of(recv) == MRBBC_CLS && cls_of(recv) == builtin_cls(BC_MODULE)) {
    /* Module.new { }: an anonymous module (named by the constant that first holds it), its block run with it as self */
    MClass *c = gc_alloc(GC_CLS, sizeof *c);
    c->key = c->name = "Module";
    c->is_module = 1;
    c->anon = 1;
    meth_epoch++;
    c->next = class_registry;
    class_registry = c;
    set_obj(dst, MRBBC_CLS, c);
    mrbbc_class_exec(dst, blk);
    return;
  }
  if (mrbbc_new_kind(recv, argc) != 1) mrbbc_raise("NotImplementedError", "new with a block is not lowered yet");
  mrbbc_class_new(dst, recv, argc, superclass);
  mrbbc_class_exec(dst, blk);
}

/* A def in a class block: a method of self, the class the block runs for (mrbbc_class_exec), with the block's default
 * visibility. A self that is not a class (the block run some other way) is not lowered. */
void mrbbc_def_in_block(const MV *self, const char *name, int id, long min, long max, int flags, const MV *mode) {
  if (tag_of(self) != MRBBC_CLS) mrbbc_raise("NotImplementedError", "a def in a block run with a self that is not a class is not lowered yet");
  mrbbc_def_in_mode(self, name, id, min, max, flags, mode);
}

/* whether c is one of the runtime's builtin classes (Object, Integer, String, Struct, Data, ...), which a class_eval's
 * defs do not reopen */
static int builtin_class(const MClass *c) {
  int k;
  if (c == object_cls()) return 1;
  for (k = 0; k < BC_COUNT; k++) {
    if (bcls[k] == c) return 1;
  }
  return 0;
}

/* recv.class_eval { }, module_eval, class_exec(args) { } and module_exec with the lowering's literal block (a class block):
 * argv is the receiver then the call's arguments (argc of them). kind 0 (class_eval, module_eval) gives the block the
 * receiver as its argument, 1 (the _exec forms) the arguments. The receiver is self in the block and must be a class or a
 * module (NoMethodError for another value, as CRuby's; a builtin class is not reopened). The block's value is the call's. */
void mrbbc_eval_blk(MV *dst, MV *argv, long argc, const MV *blk, int kind, const char *name) {
  MV roots[4];
  MrbbcGCFrame frame;
  if (tag_of(&argv[0]) != MRBBC_CLS) no_method(name, &argv[0]);
  if (builtin_class(cls_of(&argv[0]))) {
    char msg[256];
    snprintf(msg, sizeof msg, "%s of the builtin class %s is not lowered yet", name, cls_of(&argv[0])->name);
    mrbbc_raise("NotImplementedError", msg);
  }
  if (tag_of(blk) != MRBBC_BLK || clo_of(blk)->meth || clo_of(blk)->collect || clo_of(blk)->lambda)
    mrbbc_raise("NotImplementedError", "a block of this kind for class_eval is not lowered yet");
  block_param_next = nil_value();
  if (kind == 0) {
    mrbbc_gc_enter(&frame, roots, 4);
    roots[0] = *blk;
    roots[1] = argv[0];
    roots[2] = argv[0];
    mrbbc_user_yield(&roots[3], &roots[0], &roots[1], 1);
    *dst = roots[3];
    mrbbc_gc_leave(&frame);
    return;
  }
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *blk;
  mrbbc_user_yield(&roots[1], &roots[0], argv, argc);
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

/* ---- Data: the classes of Data.define with literal member names (the lowering gives each reader its method number) ---- */
void mrbbc_data_define(MV *dst, const MV *recv) {
  MClass *c;
  if (tag_of(recv) != MRBBC_CLS || cls_of(recv) != builtin_cls(BC_DATA))
    mrbbc_raise("NotImplementedError", "define of a receiver other than the builtin Data is not lowered yet");
  c = gc_alloc(GC_CLS, sizeof *c);
  c->key = c->name = "Data";
  c->super = builtin_cls(BC_DATA);
  meth_epoch++;
  c->is_data = 1;
  c->anon = 1;
  c->next = class_registry;
  class_registry = c;
  set_obj(dst, MRBBC_CLS, c);
}

/* One member of a Data class: its reader (the lowered accessor of get_id, which reads the member by its plain name) */
void mrbbc_data_member(const MV *cls, const char *name, long get_id) {
  MClass *c = cls_of(cls);
  const char **m;
  mrbbc_def_in(cls, name, (int)get_id, 0, 0, 2);
  m = realloc(c->smembers, (size_t)(c->nsmembers + 1) * sizeof *m);
  if (m == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  c->smembers = m;
  c->smembers[c->nsmembers++] = name;
}

/* the class of a Struct or Data class or instance, or NULL */
static MClass *member_class(const MV *v) {
  MClass *c = tag_of(v) == MRBBC_OBJ ? obj_of(v)->cls : tag_of(v) == MRBBC_CLS ? cls_of(v) : NULL;
  return c != NULL && (c->is_struct || c->is_data) ? c : NULL;
}

/* members of a Data or Struct class or instance: the Symbols of its members, in order */
void mrbbc_data_members(MV *dst, const MV *recv) {
  MClass *c = member_class(recv);
  MV roots[2];
  MrbbcGCFrame frame;
  long i;
  if (c == NULL) no_method("members", recv);
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = new_ary_value(c->nsmembers);
  for (i = 0; i < c->nsmembers; i++) {
    roots[1] = sym_value(intern(member_name(c, i)));
    mrbbc_ary_push(&roots[0], &roots[1]);
  }
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

/* to_h of a Data or Struct instance: {member: value, ...} */
static void data_to_h(MV *dst, const MV *recv) {
  MClass *c = obj_of(recv)->cls;
  MV roots[4];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, roots, 4);
  roots[0] = *recv;
  mrbbc_hash_new(&roots[1], c->nsmembers);
  for (i = 0; i < c->nsmembers; i++) {
    roots[2] = sym_value(intern(member_name(c, i)));
    roots[3] = nil_value();
    mrbbc_getiv(&roots[3], &roots[0], c->smembers[i]);
    mrbbc_hash_set(&roots[1], &roots[2], &roots[3]);
  }
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

/* Data#with(**kwargs): the receiver itself with no keywords, else a new instance of its class with the receiver's members
 * and the keywords' values (the same checks as new's); positional arguments are an ArgumentError */
void mrbbc_data_with(MV *dst, MV *argv, long argc, long kw) {
  MV roots[4];
  MrbbcGCFrame frame;
  MClass *c;
  long i;
  if (tag_of(&argv[0]) != MRBBC_OBJ || !obj_of(&argv[0])->cls->is_data) no_method("with", &argv[0]);
  if (argc > 0) {
    char msg[128];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0)", argc + (kw == 1));
    mrbbc_raise("ArgumentError", msg);
  }
  if (kw != 1) {
    *dst = argv[0];
    return;
  }
  c = obj_of(&argv[0])->cls;
  mrbbc_gc_enter(&frame, roots, 4);
  roots[0] = argv[0];
  data_to_h(&roots[1], &roots[0]);
  for (i = 0; i < hash_of(&argv[1])->len; i++) mrbbc_hash_set(&roots[1], &hash_of(&argv[1])->keys[i], &hash_of(&argv[1])->vals[i]);
  {
    MV cls = ptr_value(MRBBC_CLS, c);
    mrbbc_alloc(&roots[2], &cls);
  }
  roots[3] = roots[1];
  /* the new instance's arguments: no positional ones, the merged hash as the keywords (roots[2..3] is that vector) */
  data_init(&roots[2], 0, 1);
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

void mrbbc_eql(MV *dst, const MV *recv, const MV *other) { *dst = bool_value(key_eql(recv, other)); }

/* Data#hash and Struct#hash: the same for instances that are eql? (the class and the members' codes) */
static int64_t data_hash(const MV *v, int depth) {
  const MClass *c = obj_of(v)->cls;
  uint64_t h = mix64((uint64_t)(uintptr_t)c);
  long i;
  for (i = 0; i < c->nsmembers; i++) {
    MV item = nil_value();
    uint64_t e = 0;
    mrbbc_getiv(&item, v, c->smembers[i]);
    if (tag_of(&item) == MRBBC_OBJ && member_class(&item) != NULL && depth < 8) e = (uint64_t)data_hash(&item, depth + 1);
    else if (!key_code(&item, &e, 0)) e = 0;
    h = mix64(h * 31 + e);
  }
  return (int64_t)(h >> 2);
}

/* The superclass method the lookup chose for a Data's or a Struct's method (super_lookup): its builtin of the name, which
 * mrbbc_super_builtin runs; NULL when the lookup chose none (the builtin initialize, whose value is nil). */
static const char *super_builtin_name = NULL;

static int data_builtin_name(const char *name) {
  static const char *const names[] = {"to_h", "inspect", "to_s", "==", "eql?", "hash", "members"};
  size_t i;
  for (i = 0; i < sizeof names / sizeof names[0]; i++) {
    if (strcmp(names[i], name) == 0) return 1;
  }
  return 0;
}

/* The value of a SUPER whose lookup found no program method (-1): nil for the builtin initialize, else the builtin of a Data
 * or a Struct the lookup chose (super_builtin_name) on self (argv[0]) and the arguments */
void mrbbc_super_builtin(MV *dst, MV *argv, long argc, long kw) {
  const char *name = super_builtin_name;
  super_builtin_name = NULL;
  if (name == NULL) {
    *dst = nil_value();
    return;
  }
  if (strcmp(name, "respond_to_missing?") == 0) {
    *dst = bool_value(0);
    return;
  }
  if (strcmp(name, "method_missing") == 0) {
    char held[256];
    no_method(tag_of(&argv[1]) == MRBBC_SYM ? sym_of(&argv[1]) : name_cstr(&argv[1], held, sizeof held), &argv[0]);
  }
  if (strcmp(name, "initialize") == 0) {
    exception_init(&argv[0], &argv[1], argc, kw);
    *dst = argv[0];
    return;
  }
  if (argc + (kw == 1) != ((strcmp(name, "==") == 0 || strcmp(name, "eql?") == 0) ? 1 : 0)) {
    char msg[128];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %d)", argc + (kw == 1),
             (strcmp(name, "==") == 0 || strcmp(name, "eql?") == 0) ? 1 : 0);
    mrbbc_raise("ArgumentError", msg);
  }
  if ((strcmp(name, "message") == 0 || strcmp(name, "to_s") == 0) && !obj_of(&argv[0])->cls->is_data &&
      !obj_of(&argv[0])->cls->is_struct) {
    /* an exception's message: its mesg, or its class's name without one (CRuby's Exception#to_s) */
    mrbbc_getiv(dst, &argv[0], "mesg");
    if (tag_of(dst) == MRBBC_NIL) {
      const char *cn = obj_of(&argv[0])->cls->name;
      *dst = new_str_value(cn, (long)strlen(cn));
    }
  } else if (strcmp(name, "to_h") == 0) {
    data_to_h(dst, &argv[0]);
  } else if (strcmp(name, "members") == 0) {
    mrbbc_data_members(dst, &argv[0]);
  } else if (strcmp(name, "hash") == 0) {
    *dst = int_value(data_hash(&argv[0], 0));
  } else if (strcmp(name, "inspect") == 0 || strcmp(name, "to_s") == 0) {
    Buf b = BUF_INIT;
    if (obj_of(&argv[0])->cls->is_data) data_inspect(&b, &argv[0]);
    else struct_inspect(&b, &argv[0]);
    *dst = new_str_value(b.p ? b.p : "", (long)b.n);
    buf_release(&b);
  } else {
    /* == and eql?: the same class and every member == (eql?) */
    const MV *a = &argv[0], *o = &argv[1];
    const MClass *c = obj_of(a)->cls;
    int eq = same_value(a, o);
    long i;
    if (!eq && tag_of(o) == MRBBC_OBJ && obj_of(o)->cls == c) {
      eq = 1;
      for (i = 0; i < c->nsmembers && eq; i++) {
        MV x = nil_value(), y = nil_value();
        mrbbc_getiv(&x, a, c->smembers[i]);
        mrbbc_getiv(&y, o, c->smembers[i]);
        eq = strcmp(name, "==") == 0 ? value_eq(&x, &y) : key_eql(&x, &y);
      }
    }
    *dst = bool_value(eq);
  }
}

void mrbbc_hash_merge_bang(MV *dst, const MV *recv, const MV *other) {
  MV roots[4];
  MrbbcGCFrame frame;
  long i;
  if (tag_of(recv) != MRBBC_HASH && uri_hook(dst, recv, other, "merge!")) return;
  if (tag_of(recv) != MRBBC_HASH) mrbbc_no_method(recv, "merge!");
  if (tag_of(other) != MRBBC_HASH) mrbbc_raise("NotImplementedError", "Hash#merge! of a non-Hash is not lowered yet");
  mrbbc_gc_enter(&frame, roots, 4);
  roots[0] = *recv;
  roots[1] = *other;
  for (i = 0; i < hash_of(&roots[1])->len; i++) {
    roots[2] = hash_of(&roots[1])->keys[i];
    roots[3] = hash_of(&roots[1])->vals[i];
    mrbbc_hash_set(&roots[0], &roots[2], &roots[3]);
  }
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

/* Hash#merge(other): a new Hash with the receiver's pairs and default, then other's pairs set into it. */
/* A bigint literal past 64 bits (the pool record of codegen.c's new_litbint: the length byte, the base byte, which is
 * negative for a negative value, then the digits): the Bignum it names. */
void mrbbc_bigint_lit(MV *dst, const unsigned char *rec, long len) {
  MBig acc;
  long i;
  int radix, neg;
  if (len < 2 || rec[0] + 2 != len) mrbbc_raise("RuntimeError", "malformed bigint literal");
  neg = (signed char)rec[1] < 0;
  radix = neg ? -(signed char)rec[1] : (signed char)rec[1];
  if (radix < 2 || radix > 36) mrbbc_raise("RuntimeError", "malformed bigint literal");
  bn_zero(&acc, 0);
  for (i = 2; i < len; i++) {
    int c = rec[i], d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
    else if (c >= 'A' && c <= 'Z') d = c - 'A' + 10;
    else d = radix;
    if (d >= radix) {
      bn_free(&acc);
      mrbbc_raise("RuntimeError", "malformed bigint literal");
    }
    bn_muladd(&acc, (uint32_t)radix, (uint32_t)d);
  }
  acc.neg = neg;
  bn_trim(&acc);
  bn_to_mv(dst, &acc);
  bn_free(&acc);
}

/* Array#max with a block: the block gets (element, current maximum) and a positive result makes the element the
 * maximum, as rb_ary_max does. An empty Array gives nil. */
void mrbbc_ary_max_blk(MV *dst, const MV *recv, const MV *blk) {
  MV roots[8];
  MrbbcGCFrame frame;
  long i;
  if (is_set(recv)) {
    SET_AS_ARRAY(recv, 0, mrbbc_ary_max_blk(dst, set_ary_, blk));
    return;
  }
  if (tag_of(recv) != MRBBC_ARY) mrbbc_no_method(recv, "max");
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("NotImplementedError", "Array#max without a block is not lowered here");
  mrbbc_gc_enter(&frame, roots, 8);
  roots[0] = *recv;
  roots[1] = *blk;
  roots[2] = nil_value();  /* the maximum */
  roots[3] = nil_value();  /* the block's value */
  if (ary_of(&roots[0])->len > 0) roots[2] = ary_of(&roots[0])->items[0];
  for (i = 1; i < ary_of(&roots[0])->len; i++) {
    roots[5] = ary_of(&roots[0])->items[i];  /* argv[1]: the element */
    roots[6] = roots[2];                      /* argv[2]: the maximum */
    mrbbc_yield(&roots[3], &roots[1], &roots[4], 2);
    if (mrbbc_unwinding()) break;
    if (tag_of(&roots[3]) != MRBBC_INT) mrbbc_raise("NotImplementedError", "Array#max block returning a non-Integer is not lowered yet");
    if (int_of(&roots[3]) > 0) roots[2] = roots[5];
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* a <=> b of builtin values for sorting: -1, 0 or 1, or 2 when they do not compare (<=> would be nil). Numbers compare by
 * value, Strings and Symbols bytewise, Arrays element by element and then by length. */
static int ary_spaceship(const MV *a, const MV *b) {
  int ta = tag_of(a), tb = tag_of(b);
  if ((ta == MRBBC_INT || ta == MRBBC_FLT || ta == MRBBC_BIG) && (tb == MRBBC_INT || tb == MRBBC_FLT || tb == MRBBC_BIG)) {
    if (ta == MRBBC_INT && tb == MRBBC_INT) return int_of(a) < int_of(b) ? -1 : int_of(a) > int_of(b);
    if ((ta == MRBBC_BIG || tb == MRBBC_BIG) && ta != MRBBC_FLT && tb != MRBBC_FLT) {
      int c = big_cmp_mv(a, b);
      return c < 0 ? -1 : c > 0;
    }
    {
      double x = num_double(a), y = num_double(b);
      if (isnan(x) || isnan(y)) return 2;
      return x < y ? -1 : x > y;
    }
  }
  if ((ta == MRBBC_STR && tb == MRBBC_STR) || (ta == MRBBC_SYM && tb == MRBBC_SYM)) {
    const char *p = ta == MRBBC_STR ? str_of(a)->p : sym_of(a), *q = tb == MRBBC_STR ? str_of(b)->p : sym_of(b);
    long n = ta == MRBBC_STR ? str_of(a)->len : (long)strlen(p), m = tb == MRBBC_STR ? str_of(b)->len : (long)strlen(q);
    int c = memcmp(p, q, (size_t)(n < m ? n : m));
    if (c != 0) return c < 0 ? -1 : 1;
    return n < m ? -1 : n > m;
  }
  if (ta == MRBBC_TIME && tb == MRBBC_TIME) return time_key_cmp(a, b);
  if (ta == MRBBC_ARY && tb == MRBBC_ARY) {
    long i, n = ary_of(a)->len, m = ary_of(b)->len;
    for (i = 0; i < n && i < m; i++) {
      int c = ary_spaceship(&ary_of(a)->items[i], &ary_of(b)->items[i]);
      if (c != 0) return c;
    }
    return n < m ? -1 : n > m;
  }
  return 2;
}

/* Array#sort_by { |x| key }: a new Array of the elements in the order of their block values (a stable insertion sort; the
 * keys compare with <, so Integers, Floats and Strings are sorted, and anything else is not lowered). */
void mrbbc_ary_sort_by_blk(MV *dst, const MV *recv, const MV *blk) {
  MV roots[10];
  MrbbcGCFrame frame;
  long i, j, n;
  int *idx;
  if (is_set(recv)) {
    SET_AS_ARRAY(recv, 0, mrbbc_ary_sort_by_blk(dst, set_ary_, blk));
    return;
  }
  if (tag_of(recv) != MRBBC_ARY) mrbbc_no_method(recv, "sort_by");
  if (tag_of(blk) != MRBBC_BLK && tag_of(blk) != MRBBC_SYM)
    mrbbc_raise("NotImplementedError", "Array#sort_by without a block is not lowered here");
  mrbbc_gc_enter(&frame, roots, 10);
  roots[0] = *recv;
  roots[1] = *blk;
  roots[2] = new_ary_value(0);  /* the block values, one per element */
  roots[3] = nil_value();
  n = ary_of(&roots[0])->len;
  roots[4] = nil_value();  /* argv[0] of the yield: the receiver slot */
  for (i = 0; i < n; i++) {
    roots[5] = ary_of(&roots[0])->items[i];  /* argv[1]: the element */
    mrbbc_yield(&roots[6], &roots[1], &roots[4], 1);
    if (mrbbc_unwinding()) { *dst = nil_value(); mrbbc_gc_leave(&frame); return; }
    mrbbc_ary_push(&roots[2], &roots[6]);
  }
  idx = malloc((size_t)(n > 0 ? n : 1) * sizeof *idx);
  if (!idx) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  for (i = 0; i < n; i++) idx[i] = (int)i;
  for (i = 1; i < n; i++) {
    int cur = idx[i];
    for (j = i; j > 0; j--) {
      MV lt;
      roots[6] = ary_of(&roots[2])->items[cur];
      roots[7] = ary_of(&roots[2])->items[idx[j - 1]];
      /* key(cur) < key(previous): move it before. Array keys compare by <=> element by element (Array has no <). */
      if (tag_of(&roots[6]) == MRBBC_ARY && tag_of(&roots[7]) == MRBBC_ARY) {
        int c = ary_spaceship(&roots[6], &roots[7]);
        if (c == 2) mrbbc_raise("ArgumentError", "comparison of Array with Array failed");
        if (c >= 0) break;
      } else {
        mrbbc_binop(MRBBC_OP_LT, &lt, &roots[6], &roots[7]);
        if (!mrbbc_truthy_ptr(&lt)) break;
      }
      idx[j] = idx[j - 1];
    }
    idx[j] = cur;
  }
  roots[3] = new_ary_value(0);
  for (i = 0; i < n; i++) {
    roots[8] = ary_of(&roots[0])->items[idx[i]];
    mrbbc_ary_push(&roots[3], &roots[8]);
  }
  free(idx);
  *dst = roots[3];
  mrbbc_gc_leave(&frame);
}

/* Array#index with a block: the index of the first element for which the block is truthy, or nil. */
void mrbbc_ary_index_blk(MV *dst, const MV *recv, const MV *blk) {
  MV roots[7];
  MrbbcGCFrame frame;
  long i;
  if (tag_of(recv) != MRBBC_ARY) mrbbc_no_method(recv, "index");
  if (tag_of(blk) != MRBBC_BLK && tag_of(blk) != MRBBC_SYM)
    mrbbc_raise("NotImplementedError", "Array#index without a block is not lowered here");
  mrbbc_gc_enter(&frame, roots, 7);
  roots[0] = *recv;
  roots[1] = *blk;
  roots[2] = nil_value();
  for (i = 0; i < ary_of(&roots[0])->len; i++) {
    roots[5] = ary_of(&roots[0])->items[i];  /* argv[1]: the element */
    mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
    if (mrbbc_unwinding()) break;
    if (tag_of(&roots[3]) != MRBBC_NIL && tag_of(&roots[3]) != MRBBC_FALSE) {
      roots[2] = int_value(i);
      break;
    }
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* Hash#delete(key) { |key| }: the removed value when the key is present; otherwise the block's value for the key. */
void mrbbc_hash_delete_blk(MV *dst, const MV *recv, const MV *key, const MV *blk) {
  MV roots[7];
  MrbbcGCFrame frame;
  MHash *h;
  long k;
  if (tag_of(recv) != MRBBC_HASH) mrbbc_raise("NotImplementedError", "delete with a block is only lowered for a Hash");
  check_mutable(recv);
  h = hash_of(recv);
  k = hash_index(h, key);
  if (k >= 0) {
    MV out = h->vals[k];
    hash_dirty(h);
    memmove(&h->keys[k], &h->keys[k + 1], (size_t)(h->len - k - 1) * sizeof(MV));
    memmove(&h->vals[k], &h->vals[k + 1], (size_t)(h->len - k - 1) * sizeof(MV));
    h->len--;
    *dst = out;
    return;
  }
  mrbbc_gc_enter(&frame, roots, 7);
  roots[0] = *blk;
  roots[1] = *key;
  roots[5] = roots[1];  /* argv[1]: the key; argv[0] (roots[4]) is the block's self */
  mrbbc_yield(&roots[3], &roots[0], &roots[4], 1);
  *dst = roots[3];
  mrbbc_gc_leave(&frame);
}

void mrbbc_hash_merge(MV *dst, const MV *recv, const MV *other) {
  MV roots[4];
  MrbbcGCFrame frame;
  long i;
  if (tag_of(recv) != MRBBC_HASH && uri_hook(dst, recv, other, "merge")) return;
  if (is_set(recv)) {
    /* Set#merge(enum): the values added, the Set */
    set_check_mutable(recv);
    set_merge_enum(recv, other, 0);
    *dst = *recv;
    return;
  }
  if (tag_of(recv) != MRBBC_HASH) mrbbc_no_method(recv, "merge");
  if (tag_of(other) != MRBBC_HASH) mrbbc_raise("NotImplementedError", "Hash#merge of a non-Hash is not lowered yet");
  mrbbc_gc_enter(&frame, roots, 4);
  roots[0] = *recv;
  roots[1] = *other;
  mrbbc_hash_new(&roots[2], hash_of(&roots[0])->len);
  hash_of(&roots[2])->dflt = hash_of(&roots[0])->dflt;
  hash_of(&roots[2])->dflt_val = hash_of(&roots[0])->dflt_val;
  hash_of(&roots[2])->has_dflt = hash_of(&roots[0])->has_dflt;
  for (i = 0; i < hash_of(&roots[0])->len; i++) {
    roots[3] = hash_of(&roots[0])->keys[i];
    mrbbc_hash_set(&roots[2], &roots[3], &hash_of(&roots[0])->vals[i]);
  }
  mrbbc_hash_merge_bang(&roots[2], &roots[2], &roots[1]);
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

void mrbbc_ary_insert(MV *dst, const MV *recv, const MV *index, const MV *value) {
  MV roots[3];
  MrbbcGCFrame frame;
  int64_t idx, len;
  if (tag_of(recv) == MRBBC_STR) {
    char msg[128];
    int64_t orig_idx;
    long vlen;
    if (tag_of(index) != MRBBC_INT) mrbbc_raise("NotImplementedError", "String#insert with an index of this kind is not lowered yet");
    if (tag_of(value) != MRBBC_STR) {
      snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(value));
      mrbbc_raise("TypeError", msg);
    }
    check_mutable(recv);
    len = str_of(recv)->len;
    orig_idx = int_of(index);
    idx = orig_idx < 0 ? len + orig_idx + 1 : orig_idx;
    if (idx < 0 || idx > len) {
      snprintf(msg, sizeof msg, "index %lld out of string", (long long)orig_idx);
      mrbbc_raise("IndexError", msg);
    }
    mrbbc_gc_enter(&frame, roots, 3);
    roots[0] = *recv;
    roots[1] = *value;
    vlen = str_of(&roots[1])->len;
    if (vlen > 0) {
      char *copy = (char *)malloc((size_t)vlen);
      if (copy == NULL) mrbbc_raise("NoMemoryError", "out of memory");
      memcpy(copy, str_of(&roots[1])->p, (size_t)vlen);
      mrbbc_str_resize(&roots[0], (long)len + vlen);
      memmove(str_of(&roots[0])->p + idx + vlen, str_of(&roots[0])->p + idx, (size_t)(len - idx));
      memcpy(str_of(&roots[0])->p + idx, copy, (size_t)vlen);
      free(copy);
    }
    *dst = roots[0];
    mrbbc_gc_leave(&frame);
    return;
  }
  if (tag_of(recv) != MRBBC_ARY) mrbbc_no_method(recv, "insert");
  if (tag_of(index) != MRBBC_INT) mrbbc_raise("NotImplementedError", "Array#insert with an index of this kind is not lowered yet");
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  roots[1] = *value;
  len = ary_of(&roots[0])->len;
  idx = int_of(index);
  if (idx < 0) {
    idx = len + idx + 1;
    if (idx < 0) mrbbc_raise("IndexError", "index is out of array");
  }
  while (ary_of(&roots[0])->len < idx) {
    roots[2] = nil_value();
    mrbbc_ary_push(&roots[0], &roots[2]);
  }
  mrbbc_ary_push(&roots[0], &roots[1]);
  {
    MAry *a = ary_of(&roots[0]);
    int64_t last = a->len - 1;
    for (int64_t j = last; j > idx; j--) a->items[j] = a->items[j - 1];
    a->items[idx] = roots[1];
  }
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

void mrbbc_hash_key_of(MV *dst, const MV *recv, const MV *value) {
  MV roots[4];
  MrbbcGCFrame frame;
  long i;
  if (tag_of(recv) != MRBBC_HASH) mrbbc_no_method(recv, "key");
  mrbbc_gc_enter(&frame, roots, 4);
  roots[0] = *recv;
  roots[1] = *value;
  roots[2] = nil_value();
  for (i = 0; i < hash_of(&roots[0])->len; i++) {
    roots[3] = hash_of(&roots[0])->vals[i];
    mrbbc_binop(MRBBC_OP_EQ, &roots[2], &roots[3], &roots[1]);
    if (mrbbc_truthy_ptr(&roots[2])) {
      roots[2] = hash_of(&roots[0])->keys[i];
      *dst = roots[2];
      mrbbc_gc_leave(&frame);
      return;
    }
  }
  *dst = nil_value();
  mrbbc_gc_leave(&frame);
}

void mrbbc_ary_first(MV *dst, const MV *recv, const MV *count) {
  MV roots[3];
  MrbbcGCFrame frame;
  int64_t n, i;
  if (lazy_value(recv) && tag_of(count) == MRBBC_INT) {
    if (int_of(count) < 0) mrbbc_raise("ArgumentError", "attempt to take negative size");
    lazy_force(dst, recv, (long)int_of(count), NULL, 0);
    return;
  }
  if (is_set(recv)) {
    SET_AS_ARRAY(recv, 0, mrbbc_ary_first(dst, set_ary_, count));
    return;
  }
  if (tag_of(recv) != MRBBC_ARY) mrbbc_no_method(recv, "first");
  if (tag_of(count) != MRBBC_INT) mrbbc_raise("NotImplementedError", "Array#first with a count of this kind is not lowered yet");
  n = int_of(count);
  if (n < 0) mrbbc_raise("ArgumentError", "negative array size");
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  roots[1] = new_ary_value(0);
  for (i = 0; i < n && i < ary_of(&roots[0])->len; i++) {
    roots[2] = ary_of(&roots[0])->items[i];
    mrbbc_ary_push(&roots[1], &roots[2]);
  }
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

/* Hash#fetch(key, default): the value of a present key, else default. */
void mrbbc_hash_fetch_dflt(MV *dst, const MV *recv, const MV *key, const MV *dflt) {
  long idx;
  if (tag_of(recv) != MRBBC_HASH) mrbbc_raise("NotImplementedError", "fetch with a default of a receiver other than a Hash is not lowered yet");
  idx = hash_index(hash_of(recv), key);
  *dst = idx >= 0 ? hash_of(recv)->vals[idx] : *dflt;
}

/* Integer#to_s(base) for an Integer receiver: the digits in base 2 to 36 (lowercase), a leading "-" when negative. */
static void big_to_s_base(MV *dst, const MV *recv, int64_t b) {
  MV roots[4];
  MrbbcGCFrame frame;
  MV t, bv, zero;
  Buf out = BUF_INIT;
  long i, len;
  int neg;
  mrbbc_gc_enter(&frame, roots, 4);
  roots[0] = *recv;
  roots[1] = int_value(b);
  zero = int_value(0);
  mrbbc_binop(MRBBC_OP_LT, &t, &roots[0], &zero);
  neg = mrbbc_truthy_ptr(&t);
  if (neg) {
    MV minus_one = int_value(-1);
    mrbbc_binop(MRBBC_OP_MUL, &t, &roots[0], &minus_one);
    roots[0] = t;
  }
  bv = roots[1];
  for (;;) {
    int d;
    mrbbc_binop(MRBBC_OP_EQ, &t, &roots[0], &zero);
    if (mrbbc_truthy_ptr(&t)) break;
    mrbbc_binop(MRBBC_OP_MOD, &t, &roots[0], &bv);
    if (tag_of(&t) != MRBBC_INT) mrbbc_raise("NotImplementedError", "to_s of this Bignum is not lowered yet");
    d = (int)int_of(&t);
    buf_char(&out, (char)(d < 10 ? '0' + d : 'a' + d - 10));
    mrbbc_binop(MRBBC_OP_DIV, &t, &roots[0], &bv);
    roots[0] = t;
  }
  if (out.n == 0) buf_char(&out, '0');
  len = (long)out.n;
  for (i = 0; i < len / 2; i++) { char c = out.p[i]; out.p[i] = out.p[len - 1 - i]; out.p[len - 1 - i] = c; }
  if (neg) {
    Buf sgn = BUF_INIT;
    buf_char(&sgn, '-');
    buf_put(&sgn, out.p, out.n);
    *dst = new_str_value(sgn.p, (long)sgn.n);
    buf_release(&sgn);
  } else {
    *dst = new_str_value(out.p, len);
  }
  buf_release(&out);
  mrbbc_gc_leave(&frame);
}

void mrbbc_int_to_s_base(MV *dst, const MV *recv, const MV *base) {
  char buf[72];
  int64_t b, v;
  uint64_t u;
  long pos = (long)sizeof buf;
  if (tag_of(base) != MRBBC_INT) mrbbc_raise("NotImplementedError", "to_s with a base of this kind is not lowered yet");
  b = int_of(base);
  if (b < 2 || b > 36) mrbbc_raise("ArgumentError", "invalid radix");
  if (tag_of(recv) == MRBBC_BIG) {
    big_to_s_base(dst, recv, b);
    return;
  }
  if (tag_of(recv) != MRBBC_INT) mrbbc_raise("NotImplementedError", "to_s with a base of a receiver other than an Integer is not lowered yet");
  v = int_of(recv);
  u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
  do {
    int d = (int)(u % (uint64_t)b);
    buf[--pos] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
    u /= (uint64_t)b;
  } while (u != 0);
  if (v < 0) buf[--pos] = '-';
  *dst = new_str_value(buf + pos, (long)sizeof buf - pos);
}

/* Integer#divmod(other): [a / other, a % other], both floored (mrbbc_binop, so Bignum operands work too) */
void mrbbc_divmod(MV *dst, const MV *recv, const MV *other) {
  MV roots[4];
  MrbbcGCFrame frame;
  mrbbc_gc_enter(&frame, roots, 4);
  roots[0] = *recv;
  roots[1] = *other;
  roots[2] = new_ary_value(0);
  mrbbc_binop(MRBBC_OP_DIV, &roots[3], &roots[0], &roots[1]);
  mrbbc_ary_push(&roots[2], &roots[3]);
  mrbbc_binop(MRBBC_OP_MOD, &roots[3], &roots[0], &roots[1]);
  mrbbc_ary_push(&roots[2], &roots[3]);
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* Float#finite? (which 0), Float#nan? (1) and Float#infinite? (2 gives nil for a finite value, else 1 or -1 by its sign);
 * an Integer is always finite and never a NaN. */
void mrbbc_flt_pred(MV *dst, const MV *recv, int which) {
  double d;
  if (tag_of(recv) == MRBBC_INT) d = 0;
  else if (tag_of(recv) == MRBBC_FLT) d = flt_of(recv);
  else mrbbc_no_method(recv, which == 0 ? "finite?" : which == 1 ? "nan?" : "infinite?");
  if (tag_of(recv) == MRBBC_INT) {
    if (which == 2) *dst = nil_value();
    else mrbbc_set_bool(dst, which == 0);
    return;
  }
  if (which == 0) mrbbc_set_bool(dst, isfinite(d) != 0);
  else if (which == 1) mrbbc_set_bool(dst, isnan(d) != 0);
  else if (isinf(d)) *dst = int_value(d > 0 ? 1 : -1);
  else *dst = nil_value();
}

/* Numeric#floor with no argument: an Integer receiver is itself; a Float gives the Integer below it. */
void mrbbc_floor(MV *dst, const MV *recv) {
  double f;
  if (tag_of(recv) == MRBBC_INT) { *dst = *recv; return; }
  if (tag_of(recv) == MRBBC_TIME) { time_floor_ceil(dst, recv, 1); return; }
  if (tag_of(recv) != MRBBC_FLT) mrbbc_no_method(recv, "floor");
  f = floor(flt_of(recv));
  if (f != f || f >= 9223372036854775808.0 || f < -9223372036854775808.0) mrbbc_raise("FloatDomainError", "float out of range of integer");
  *dst = int_value((int64_t)f);
}

/* The exit of a run of mrbbc_run_status (see there): run_status_depth counts the runs in progress, run_status_guard is the
 * protected region the outermost run was called in (NULL for a plain call), exit_pending is set by exit and exit! during a
 * run (exit_bang by exit! alone) and exit_code is their status. */
static int run_status_depth = 0;
static RuntimeGuard *run_status_guard = NULL;
static int exit_pending = 0, exit_bang = 0, exit_code = 0;

/* an exit status: an Integer is itself, false 1, true 0, anything else (no argument passes self) dflt */
static int exit_status_of(const MV *status, int dflt) {
  if (tag_of(status) == MRBBC_INT) return (int)int_of(status);
  if (tag_of(status) == MRBBC_FALSE) return 1;
  if (tag_of(status) == MRBBC_TRUE) return 0;
  return dflt;
}

/* Kernel#exit(status): the status is an Integer, true or false (no argument, or any other value, exits with 0).
 * Under mrbbc_run (a hosted program) it exits at once: no ensure clause runs and the exception handlers do not see it (a
 * deviation of the lowered program). Under mrbbc_run_status (a sketch) it raises SystemExit ("exit"), which no rescue
 * clause takes (the runtime has no SystemExit class, so not even `rescue Exception`) and for which each ensure clause on the
 * way out runs; mrbbc_run_status then returns MRBBC_RUN_EXIT, and mrbbc_run_exit_status() is the status. */
void mrbbc_exit(MV *dst, const MV *status) {
  int code = exit_status_of(status, 0);
  *dst = nil_value();
  if (run_status_depth > 0) {
    exit_pending = 1;
    exit_bang = 0;
    exit_code = code;
    mrbbc_raise("SystemExit", "exit");
  }
  fflush(stdout);
  exit(code);
}

/* Kernel#abort([msg]): writes String msg (with a trailing newline) to $stderr when given, then exits with status 1. */
void mrbbc_abort(MV *dst, const MV *msg, long argc) {
  *dst = nil_value();
  if (argc == 1) {
    MV argv[2];
    if (tag_of(msg) != MRBBC_STR) {
      char err[160];
      snprintf(err, sizeof err, "no implicit conversion of %s into String", type_text(msg));
      mrbbc_raise("TypeError", err);
    }
    argv[0] = nil_value();
    argv[1] = *msg;
    if (!stream_redirect("$stderr", 2, argv, 1, "puts") && !mrbbc_unwinding()) {
      const MStr *s = str_of(msg);
      fwrite(s->p, 1, (size_t)s->len, stderr);
      if (s->len == 0 || s->p[s->len - 1] != '\n') fputc('\n', stderr);
    }
    if (mrbbc_unwinding()) return;
  }
  if (run_status_depth > 0) {
    exit_pending = 1;
    exit_bang = 0;
    exit_code = 1;
    mrbbc_raise("SystemExit", "abort");
  }
  fflush(stdout);
  fflush(stderr);
  exit(1);
}

/* Kernel#exit!(status): exit without the at_exit handlers or ensure clauses; the status defaults to false (1). argc is the
 * call's count (0 or 1; status is unused for 0). Under mrbbc_run it flushes stdout and ends the process with _Exit (the
 * C atexit handlers do not run either); under mrbbc_run_status it ends the run as exit does, except that no ensure clause
 * runs: each protected region it leaves inside the run raises it on at once (mrbbc_protect). */
void mrbbc_exit_bang(MV *dst, const MV *status, long argc) {
  int code = argc == 0 ? 1 : exit_status_of(status, 0);
  *dst = nil_value();
  if (run_status_depth > 0) {
    exit_pending = 1;
    exit_bang = 1;
    exit_code = code;
    mrbbc_raise("SystemExit", "exit");
  }
  fflush(stdout);
  _Exit(code);
}

int mrbbc_run_exit_status(void) { return exit_code; }

void mrbbc_blk_call(MV *dst, MV *argv, long argc) {
  if (tag_of(&argv[0]) != MRBBC_BLK) mrbbc_no_method(&argv[0], "call");
  mrbbc_yield(dst, &argv[0], argv, argc);
}

/* any? without a block: a truthy element of an Array, or a non-empty Hash (its pairs are truthy). */
void mrbbc_any(MV *dst, const MV *recv) {
  long i;
  if (tag_of(recv) == MRBBC_HASH) { mrbbc_set_bool(dst, hash_of(recv)->len > 0); return; }
  if (is_set(recv)) {
    SET_AS_ARRAY(recv, 0, mrbbc_any(dst, set_ary_));
    return;
  }
  if (tag_of(recv) != MRBBC_ARY) mrbbc_no_method(recv, "any?");
  for (i = 0; i < ary_of(recv)->len; i++) {
    MV v = ary_of(recv)->items[i];
    if (tag_of(&v) != MRBBC_NIL && tag_of(&v) != MRBBC_FALSE) { mrbbc_set_bool(dst, 1); return; }
  }
  mrbbc_set_bool(dst, 0);
}

/* Array#to_h without a block: each element is a [key, value] pair (CRuby's messages for a bad element). A Hash is its own to_h. */
/* Kernel#Array(value): nil is [], an Array is itself, a Hash its [key, value] pairs, an Integer Range its Integers (to_a),
 * and any other value a one-element Array; an object of the program with to_ary or to_a would convert itself (not lowered) */
void mrbbc_kernel_array(MV *dst, MV *argv, long argc) {
  const MV *v = &argv[1];
  MV out;
  (void)argc;
  switch (tag_of(v)) {
    case MRBBC_NIL: *dst = new_ary_value(0); return;
    case MRBBC_ARY: *dst = *v; return;
    case MRBBC_HASH:
    case MRBBC_RANGE: mrbbc_send0(dst, v, MRBBC_M_TO_A); return;
    default: break;
  }
  if (tag_of(v) == MRBBC_OBJ && (user_method(v, "to_ary", 0) >= 0 || user_method(v, "to_a", 0) >= 0))
    mrbbc_raise("NotImplementedError", "Array() of an object with to_ary or to_a is not lowered yet");
  out = new_ary_value(1);
  mrbbc_ary_push(&out, v);
  *dst = out;
}

/* Kernel#Float(value) (CRuby's rb_f_float): a Float itself, an Integer converted, a String read strictly (CRuby's
 * ArgumentError otherwise), nil and the other kinds CRuby's TypeError; exc 0 (exception: false) gives nil for those. A String
 * with underscores, a hexadecimal one or NaN and Infinity spellings, a program object with to_f and the runtime's other
 * values raise NotImplementedError. */
static void kernel_float(MV *dst, const MV *v, int exc) {
  if (tag_of(v) == MRBBC_FLT) { *dst = *v; return; }
  if (tag_of(v) == MRBBC_INT) { *dst = flt_value((double)int_of(v)); return; }
  if (tag_of(v) == MRBBC_STR) {
    const MStr *s = str_of(v);
    char buf[128];
    double d;
    long i = 0, j = s->len, n = 0, digits = 0, k;
    int ok = 1;
    while (i < j && awk_space(s->p[i])) i++;
    while (j > i && awk_space(s->p[j - 1])) j--;
    if ((long)(j - i) >= (long)sizeof buf) mrbbc_raise("NotImplementedError", "Float() of a String this long is not lowered yet");
    /* CRuby's grammar: a sign, digits, a point and digits (one side may be empty), an exponent of digits; an underscore only
     * between two digits. A hexadecimal Float (0x) is not lowered. */
    k = i;
    if (k < j && (s->p[k] == '+' || s->p[k] == '-')) buf[n++] = s->p[k++];
    if (k + 1 < j && s->p[k] == '0' && (s->p[k + 1] | 0x20) == 'x')
      mrbbc_raise("NotImplementedError", "Float() of a hexadecimal String is not lowered yet");
    for (int part = 0; part < 3 && ok; part++) {
      long run = 0;
      if (part == 1) {
        if (k < j && s->p[k] == '.') buf[n++] = s->p[k++];
        else continue;
      }
      if (part == 2) {
        if (k < j && (s->p[k] | 0x20) == 'e' && digits > 0) {
          buf[n++] = s->p[k++];
          if (k < j && (s->p[k] == '+' || s->p[k] == '-')) buf[n++] = s->p[k++];
        } else {
          break;
        }
      }
      while (k < j) {
        char c = s->p[k];
        if (c >= '0' && c <= '9') { buf[n++] = c; run++; k++; }
        else if (c == '_' && run > 0 && k + 1 < j && s->p[k + 1] >= '0' && s->p[k + 1] <= '9') k++;
        else break;
      }
      if (part < 2) digits += run;
      else if (run == 0) ok = 0;
    }
    buf[n] = '\0';
    if (!ok || digits == 0 || k != j) {
      char message[160];
      if (!exc) { *dst = nil_value(); return; }
      snprintf(message, sizeof message, "invalid value for Float(): \"%.*s\"", (int)(s->len < 100 ? s->len : 100), s->p);
      mrbbc_raise("ArgumentError", message);
    }
    d = strtod(buf, NULL);
    /* out of range: strtod's HUGE_VAL (Infinity, as CRuby's Float() gives) or 0.0 */
    *dst = flt_value(d);
    return;
  }
  switch (tag_of(v)) {
    case MRBBC_OBJ:
      if (user_method(v, "to_f", 0) >= 0) mrbbc_raise("NotImplementedError", "Float() of an object with to_f is not lowered yet");
      /* fall through */
    case MRBBC_NIL: case MRBBC_TRUE: case MRBBC_FALSE: case MRBBC_SYM: case MRBBC_ARY: case MRBBC_HASH: case MRBBC_RANGE:
    case MRBBC_CLS: case MRBBC_BLK: case MRBBC_REGEXP: case MRBBC_MATCH:
      if (!exc) { *dst = nil_value(); return; }
      kernel_conv_type_error(v, "Float");
      return;
    default: mrbbc_raise("NotImplementedError", "Float() of this value is not lowered yet");
  }
}

void mrbbc_kernel_float(MV *dst, MV *argv, long argc) {
  (void)argc;
  kernel_float(dst, &argv[1], 1);
}

/* Integer(value[, base], exception: flag) and Float(value, exception: flag) (which 0 and 1): the one keyword is exception,
 * true or false (CRuby's ArgumentErrors otherwise); false gives nil for a value that does not convert. */
void mrbbc_kernel_conv_kw(MV *dst, MV *argv, long argc, const MV *key, const MV *flag, int which) {
  char msg[200];
  int exc;
  if (tag_of(key) != MRBBC_SYM || strcmp(sym_of(key), "exception") != 0) {
    Buf b = BUF_INIT;
    inspect_value(&b, key);
    snprintf(msg, sizeof msg, "unknown keyword: %.*s", (int)(b.n < 150 ? b.n : 150), b.p ? b.p : "");
    buf_release(&b);
    mrbbc_raise("ArgumentError", msg);
  }
  if (tag_of(flag) != MRBBC_TRUE && tag_of(flag) != MRBBC_FALSE) {
    Buf b = BUF_INIT;
    inspect_value(&b, flag);
    snprintf(msg, sizeof msg, "expected true or false as exception: %.*s", (int)(b.n < 150 ? b.n : 150), b.p ? b.p : "");
    buf_release(&b);
    mrbbc_raise("ArgumentError", msg);
  }
  exc = tag_of(flag) == MRBBC_TRUE;
  if (which == 0) kernel_integer(dst, argv, argc, exc);
  else kernel_float(dst, &argv[1], exc);
}

void mrbbc_ary_to_h(MV *dst, const MV *recv) {
  MV roots[4];
  MrbbcGCFrame frame;
  long i;
  if (tag_of(recv) == MRBBC_HASH) { *dst = *recv; return; }
  if (tag_of(recv) == MRBBC_OBJ && member_class(recv) != NULL) {
    data_to_h(dst, recv);
    return;
  }
  if (tag_of(recv) != MRBBC_ARY) mrbbc_no_method(recv, "to_h");
  mrbbc_gc_enter(&frame, roots, 4);
  roots[0] = *recv;
  mrbbc_hash_new(&roots[1], 0);
  for (i = 0; i < ary_of(&roots[0])->len; i++) {
    char message[160];
    roots[2] = ary_of(&roots[0])->items[i];
    if (tag_of(&roots[2]) != MRBBC_ARY) {
      snprintf(message, sizeof message, "wrong element type %s at %ld (expected array)", class_name(&roots[2]), i);
      mrbbc_raise("TypeError", message);
    }
    if (ary_of(&roots[2])->len != 2) {
      snprintf(message, sizeof message, "wrong array length at %ld (expected 2, was %ld)", i, (long)ary_of(&roots[2])->len);
      mrbbc_raise("ArgumentError", message);
    }
    roots[3] = ary_of(&roots[2])->items[1];
    roots[2] = ary_of(&roots[2])->items[0];
    mrbbc_hash_set(&roots[1], &roots[2], &roots[3]);
  }
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

/* Array#each_with_index without a block: [element, index] pairs (CRuby's Enumerator, for the chains of select, map and to_h
 * that consume them here; any other use of the enumerator is not the array's and is a program the lowering refuses or
 * the runtime rejects, not one it gets wrong silently). */
void mrbbc_ary_each_with_index(MV *dst, const MV *recv) {
  MV roots[4];
  MrbbcGCFrame frame;
  long i;
  if (is_set(recv)) {
    SET_AS_ARRAY(recv, 0, mrbbc_ary_each_with_index(dst, set_ary_));
    return;
  }
  mrbbc_gc_enter(&frame, roots, 4);
  /* a Hash's pairs and a Range's values too (enum_elements; NoMethodError for any other receiver) */
  roots[0] = enum_elements(recv, "each_with_index");
  roots[1] = new_ary_value(0);
  for (i = 0; i < ary_of(&roots[0])->len; i++) {
    roots[2] = new_ary_value(2);
    mrbbc_ary_push(&roots[2], &ary_of(&roots[0])->items[i]);
    roots[3] = int_value(i);
    mrbbc_ary_push(&roots[2], &roots[3]);
    mrbbc_ary_push(&roots[1], &roots[2]);
  }
  /* the Enumerator yields the element and the index as two values (enum_multi_block) */
  if (ary_of(&roots[1])->len > 0) HDR(ptr_of(&roots[1]))->multi = MULTI_PAIRS;
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

/* Array.new(size) { |i| ... }: the block gives the element for each index, in order. A negative size raises, as CRuby's does. */
void mrbbc_array_new_blk(MV *dst, const MV *cls, const MV *count, const MV *blk) {
  MV roots[5];
  MrbbcGCFrame frame;
  int64_t n, i;
  if (tag_of(cls) != MRBBC_CLS) mrbbc_no_method(cls, "new");
  if (cls_of(cls) == builtin_cls(BC_SET)) {
    /* Set.new(enum) { |x| }: each value mapped by the block */
    MV r[3];
    MrbbcGCFrame sframe;
    mrbbc_gc_enter(&sframe, r, 3);
    r[2] = *blk;
    set_new(&r[0], cls_of(cls));
    r[1] = *count;
    set_init(&r[0], 1, 0, &r[2]);
    *dst = r[0];
    mrbbc_gc_leave(&sframe);
    return;
  }
  if (cls_of(cls) != builtin_cls(BC_ARRAY)) mrbbc_raise("NotImplementedError", "new with a block is not lowered yet");
  if (tag_of(count) != MRBBC_INT) mrbbc_raise("NotImplementedError", "Array.new with a size of this kind is not lowered yet");
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("NotImplementedError", "Array.new with a block of this kind is not lowered yet");
  n = int_of(count);
  if (n < 0) mrbbc_raise("ArgumentError", "negative array size");
  /* argv is the block's self slot (roots[3], set by mrbbc_yield) and the argument after it (roots[4]) */
  mrbbc_gc_enter(&frame, roots, 5);
  roots[0] = *blk;
  roots[1] = new_ary_value(0);
  for (i = 0; i < n; i++) {
    roots[4] = int_value(i);
    mrbbc_yield(&roots[2], &roots[0], &roots[3], 1);
    if (mrbbc_unwinding()) break;
    mrbbc_ary_push(&roots[1], &roots[2]);
  }
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

static void str_reserve(MStr *s, size_t need) {
  size_t cap = s->cap;
  char *p;
  const size_t limit = UINT32_MAX - sizeof(MStr);
  if (need <= cap) return;
  if (need > limit) mrbbc_raise("ArgumentError", "argument too big");
  while (cap < need) cap = cap > limit / 2 ? need : cap * 2;
  if (s->p == s->inline_buf) {
    p = alloc(cap);
    memcpy(p, s->inline_buf, (size_t)s->len + 1);
  } else {
    p = realloc(s->p, cap);
    if (p == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  }
  s->p = p;
  gc_grow(s, cap - s->cap);
  s->cap = cap;
}

/* recv.push(value): an Array's push (mrbbc_append of an array); any other receiver has no push, so it is a NoMethodError. */
void mrbbc_push(MV *dst, const MV *recv, const MV *value) {
  if (tag_of(recv) != MRBBC_ARY) no_method("push", recv);
  mrbbc_append(dst, recv, value);
}

/* Array#concat(other) pushes each element of other (the length is taken first, so concat with itself doubles it); String#concat
 * is String#<< of one String. */
void mrbbc_concat(MV *dst, const MV *recv, const MV *other) {
  MV roots[3];
  MrbbcGCFrame frame;
  long i, n;
  if (tag_of(recv) == MRBBC_STR && tag_of(other) == MRBBC_STR) { mrbbc_append(dst, recv, other); return; }
  if (tag_of(recv) != MRBBC_ARY) mrbbc_raise("NotImplementedError", "concat of this receiver is not lowered yet");
  if (tag_of(other) != MRBBC_ARY) mrbbc_raise("NotImplementedError", "concat of a non-Array argument is not lowered yet");
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  roots[1] = *other;
  n = ary_of(&roots[1])->len;
  for (i = 0; i < n; i++) {
    roots[2] = ary_of(&roots[1])->items[i];
    mrbbc_ary_push(&roots[0], &roots[2]);
  }
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

static int stream_append(MV *dst, const MV *recv, const MV *value);
void mrbbc_append(MV *dst, const MV *recv, const MV *value) {
  MV roots[3];
  MrbbcGCFrame frame;
  MStr *s;
  long n;
  char byte = 0;
  int integer;
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  roots[1] = *value;
  if (is_set(&roots[0])) {
    /* Set#<< (add): the Set */
    set_check_mutable(&roots[0]);
    set_put(&roots[0], &roots[1]);
    *dst = roots[0];
    mrbbc_gc_leave(&frame);
    return;
  }
  if (tag_of(&roots[0]) == MRBBC_ARY) {
    mrbbc_ary_push(&roots[0], &roots[1]);
    *dst = roots[0];
    mrbbc_gc_leave(&frame);
    return;
  }
  if (tag_of(&roots[0]) != MRBBC_STR) {
    if (tag_of(&roots[0]) == MRBBC_INT || tag_of(&roots[0]) == MRBBC_BIG) {
      int_shift(dst, &roots[0], &roots[1], 1);
      mrbbc_gc_leave(&frame);
      return;
    }
    if (stream_append(dst, &roots[0], &roots[1])) {
      mrbbc_gc_leave(&frame);
      return;
    }
    no_method("<<", &roots[0]);
  }
  integer = tag_of(&roots[1]) == MRBBC_INT;
  if (integer) {
    int64_t code = int_of(&roots[1]);
    if (code < 0 || code > 255) {
      char message[96];
      snprintf(message, sizeof message, "%lld out of char range", (long long)code);
      mrbbc_raise("RangeError", message);
    }
    byte = (char)code;
  } else {
    /* mruby's String#<< accepts a String directly; it does not invoke an object's to_str. */
    if (tag_of(&roots[1]) != MRBBC_STR) {
      char message[128];
      snprintf(message, sizeof message, "%s cannot be converted to String", type_text(&roots[1]));
      mrbbc_raise("TypeError", message);
    }
  }
  s = str_of(&roots[0]);
  n = integer ? 1 : str_of(&roots[1])->len;
  /* mruby permits appending an empty String even to a frozen receiver. Conversion errors precede freeze checks. */
  if (n > 0) check_mutable(&roots[0]);
  if (n > LONG_MAX - s->len) mrbbc_raise("ArgumentError", "argument too big");
  str_reserve(s, (size_t)(s->len + n) + 1);
  /* Read the source buffer after reserve: self-append may have moved that same buffer. */
  if (n) memmove(s->p + s->len, integer ? &byte : str_of(&roots[1])->p, (size_t)n);
  s->len += n;
  s->p[s->len] = '\0';
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

typedef struct JoinFrame {
  const MAry *array;
  const struct JoinFrame *prev;
} JoinFrame;

static void join_into(Buf *buffer, const MV *value, const JoinFrame *prev, const MStr *sep) {
  MV roots[2];
  MrbbcGCFrame frame;
  JoinFrame here;
  const JoinFrame *p;
  long i;
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *value;
  here.array = ary_of(&roots[0]);
  here.prev = prev;
  for (p = prev; p != NULL; p = p->prev) {
    if (p->array == here.array) mrbbc_raise("ArgumentError", "recursive array join");
  }
  for (i = 0; i < here.array->len; i++) {
    /* join_ary of the pinned mruby: the separator goes before every element past the first, at every level. */
    if (i > 0 && sep != NULL) buf_put(buffer, sep->p, (size_t)sep->len);
    roots[1] = here.array->items[i];
    if (tag_of(&roots[1]) == MRBBC_ARY) {
      join_into(buffer, &roots[1], &here, sep);
    } else {
      /* mruby's Array#join uses to_s here, not CRuby's to_str/to_ary coercion protocol. */
      roots[1] = to_s_string(&roots[1]);
      if (!mrbbc_unwinding()) buf_put(buffer, str_of(&roots[1])->p, (size_t)str_of(&roots[1])->len);
    }
    if (mrbbc_unwinding()) break;
  }
  mrbbc_gc_leave(&frame);
}

static void join_value(MV *dst, const MV *recv) {
  Buf buffer = BUF_INIT;
  if (tag_of(recv) != MRBBC_ARY) no_method("join", recv);
  join_into(&buffer, recv, NULL, NULL);
  if (!mrbbc_unwinding()) *dst = new_str_value(buffer.p ? buffer.p : "", (long)buffer.n);
  buf_release(&buffer);
}

/* Array#join with a separator (nil, or a String, as mrb_get_args "|S!" gives): the separator between elements. */
void mrbbc_join(MV *dst, const MV *recv, const MV *sep) {
  Buf buffer = BUF_INIT;
  const MStr *s = NULL;
  if (tag_of(recv) != MRBBC_ARY && uri_hook(dst, recv, sep, "join")) return;  /* URI.join(str) */
  if (is_set(recv)) {
    SET_AS_ARRAY(recv, 0, mrbbc_join(dst, set_ary_, sep));
    return;
  }
  if (tag_of(recv) != MRBBC_ARY) no_method("join", recv);
  if (tag_of(sep) != MRBBC_NIL) {
    if (tag_of(sep) != MRBBC_STR) {
      char msg[160];
      snprintf(msg, sizeof msg, "%s cannot be converted to String", type_text(sep));
      mrbbc_raise("TypeError", msg);
    }
    s = str_of(sep);
  }
  join_into(&buffer, recv, NULL, s);
  if (!mrbbc_unwinding()) *dst = new_str_value(buffer.p ? buffer.p : "", (long)buffer.n);
  buf_release(&buffer);
}

/* ---- optional hosted operations ---- */
void mrbbc_set_args(int argc, char **argv) {
  host_argc = argc;
  host_argv = argv;
  host_args_ready = 0;
  host_args = nil_value();
}

static MClass *host_class(const char *name) {
  MClass *c = find_class(name);
  if (c == NULL) {
    MClass *root = object_cls();
    char *own = alloc(strlen(name) + 1);
    strcpy(own, name);
    c = gc_alloc(GC_CLS, sizeof *c);
    /* the name is the class's own: an Errno class's comes from a caller's buffer (host_error) */
    c->key = c->name = c->owned_name = own;
    /* Errno::X (the host's errors) is a SystemCallError */
    c->super = strncmp(name, "Errno::", 7) == 0 ? builtin_cls(BC_SYSTEM_CALL_ERROR) : root;
    meth_epoch++;
    c->next = class_registry;
    class_registry = c;
  }
  return c;
}

/* The standard stream fd (0, 1 or 2) as an IO object: made once, and kept (a root, host_streams). STDIN, STDOUT and STDERR
 * are these, and $stdin, $stdout and $stderr until the program assigns another value to them (mrbbc_setglobal). */
static void host_stream(MV *dst, int fd) {
  if (tag_of(&host_streams[fd]) == MRBBC_NIL) {
    MClass *cls = host_class("IO");
    MObj *stream = gc_alloc(GC_OBJ, sizeof *stream);
    stream->cls = cls;
    stream->sdefs = NULL;
    set_obj(&host_streams[fd], MRBBC_OBJ, stream);
  }
  *dst = host_streams[fd];
}

/* The fd of a standard stream object (host_stream), or -1 for any other value. */
static int host_stream_fd(const MV *v) {
  int i;
  for (i = 0; i < 3; i++) {
    if (tag_of(&host_streams[i]) != MRBBC_NIL && same_value(v, &host_streams[i])) return i;
  }
  return -1;
}

static int host_constant(MV *dst, const char *name) {
  if (strcmp(name, "STDIN") == 0 || strcmp(name, "STDOUT") == 0 || strcmp(name, "STDERR") == 0) {
    host_stream(dst, strcmp(name, "STDIN") == 0 ? 0 : strcmp(name, "STDOUT") == 0 ? 1 : 2);
    return 1;
  }
  if (strcmp(name, "ARGV") == 0) {
    if (!host_args_ready) {
      MV item = nil_value();
      int mark = gc_protect(&item), i;
      host_args = new_ary_value(host_argc > 0 ? host_argc - 1 : 0);
      for (i = 1; i < host_argc; i++) {
        item = new_str_value(host_argv[i], (long)strlen(host_argv[i]));
        mrbbc_ary_push(&host_args, &item);
      }
      gc_unprotect(mark);
      host_args_ready = 1;
    }
    *dst = host_args;
    return 1;
  }
  if (strcmp(name, "Base64") == 0 || strcmp(name, "SecureRandom") == 0) {
    name = strcmp(name, "Base64") == 0 ? "Base64" : "SecureRandom";
    set_obj(dst, MRBBC_CLS, host_class(name));
    cls_of(dst)->is_module = 1;
    return 1;
  }
  if (strcmp(name, "File") != 0 && strcmp(name, "IO") != 0 && strcmp(name, "Dir") != 0 && strcmp(name, "FileUtils") != 0 &&
      strcmp(name, "Open3") != 0)
    return 0;
#if MRBBC_LIBUV
  /* Class registry names must outlive a call, even when a caller supplies a temporary C string. */
  name = strcmp(name, "File") == 0 ? "File" : strcmp(name, "Dir") == 0 ? "Dir" : strcmp(name, "FileUtils") == 0 ? "FileUtils" :
         strcmp(name, "Open3") == 0 ? "Open3" : "IO";
  set_obj(dst, MRBBC_CLS, host_class(name));
  if ((name[0] == 'F' && name[4] == 'U') || name[0] == 'O') cls_of(dst)->is_module = 1;  /* FileUtils and Open3 are modules */
#else
  /* File's path methods (extname, basename) need no host: the class is there, and its I/O raises in mrbbc_host_send */
  if (strcmp(name, "File") == 0) {
    set_obj(dst, MRBBC_CLS, host_class("File"));
    return 1;
  }
  mrbbc_raise("NotImplementedError", "host I/O requires the libuv runtime (MRBBC_LIBUV=1)");
#endif
  return 1;
}

/* A global: the program's ($name, nil until set), $0, or a standard stream. $stdin, $stdout and $stderr are the streams
 * (host_stream) until the program sets them (`$stderr = Tee.new($stderr)`): then the value it set, which is any value, as
 * mruby's are. */
void mrbbc_getglobal(MV *dst, const char *name) {
  int fd;
  MIvar *g;
  if (strcmp(name, "$0") == 0 || strcmp(name, "$PROGRAM_NAME") == 0) {
    *dst = new_str_value(mrbbc_progname, (long)strlen(mrbbc_progname));
    return;
  }
  fd = strcmp(name, "$stdin") == 0 ? 0 : strcmp(name, "$stdout") == 0 ? 1 : strcmp(name, "$stderr") == 0 ? 2 : -1;
  g = gvar_find(name);
  if (g != NULL) {
    *dst = g->val;
    return;
  }
  if (fd < 0) {
    *dst = nil_value();
    return;
  }
  host_stream(dst, fd);
}

#if MRBBC_LIBUV
/* The text of an error code, as CRuby's Errno messages give it (strerror: "No such file or directory"). */
static const char *host_errno_text(int code) {
  return code < 0 ? strerror(-code) : mrbbc_uv_error(code);
}

static void host_error(int code) {
  char cls[96];
  snprintf(cls, sizeof cls, "Errno::%s", mrbbc_uv_error_name(code));
  host_class(cls); /* registered, so that a rescue of SystemCallError (or of the Errno class) finds it */
  mrbbc_raise(cls, host_errno_text(code));
}

/* A failed open of a File: CRuby names the call and the path ("No such file or directory @ rb_sysopen - PATH"). */
static void host_open_error(int code, const char *path) {
  char cls[96], message[4096];
  snprintf(cls, sizeof cls, "Errno::%s", mrbbc_uv_error_name(code));
  snprintf(message, sizeof message, "%s @ rb_sysopen - %s", host_errno_text(code), path);
  host_class(cls);
  mrbbc_raise(cls, message);
}

static const char *host_string(const MV *v, int path) {
  if (tag_of(v) != MRBBC_STR)
    mrbbc_raise("NotImplementedError", "host I/O String coercion is not lowered yet");
  if (path && memchr(str_of(v)->p, '\0', (size_t)str_of(v)->len) != NULL)
    mrbbc_raise("ArgumentError", "path name contains null byte");
  return str_of(v)->p;
}

/* Bytes to a standard stream through libuv (stream_put). */
static void host_put_bytes(int fd, const char *p, long len) {
  long sent = 0;
  /* Kernel#puts writes through stdio (buffered): flush it first, so the output keeps the order of the calls */
  if (fd == 1) fflush(stdout);
  while (sent < len) {
    unsigned int chunk = (unsigned int)(len - sent > 1048576 ? 1048576 : len - sent);
    long n = mrbbc_uv_write(fd, p + sent, chunk);
    if (n <= 0) host_error(n < 0 ? (int)n : -1);
    sent += n;
  }
}
static void host_read(MV *dst, int fd, int owned) {
  Buf b = BUF_INIT;
  char chunk[16384];
  long n;
  int closed = 0;
  while ((n = mrbbc_uv_read(fd, chunk, sizeof chunk)) > 0) buf_put(&b, chunk, (size_t)n);
  if (owned) closed = mrbbc_uv_close(fd);
  if (n < 0 || closed < 0) {
    buf_release(&b);
    host_error(n < 0 ? (int)n : closed);
  }
  *dst = new_str_value(b.p ? b.p : "", (long)b.n);
  buf_release(&b);
}

static void host_write(MV *dst, int fd, const MV *data, int owned) {
  const MStr *s = str_of(data);
  long sent = 0, n = 1;
  if (fd == 1) fflush(stdout); /* puts' stdio buffer goes first */
  int closed = 0;
  while (sent < s->len) {
    unsigned int chunk = (unsigned int)(s->len - sent > 1048576 ? 1048576 : s->len - sent);
    n = mrbbc_uv_write(fd, s->p + sent, chunk);
    if (n <= 0) break;
    sent += n;
  }
  if (owned) closed = mrbbc_uv_close(fd);
  if (n < 0 || closed < 0) host_error(n < 0 ? (int)n : closed);
  if (sent != s->len) mrbbc_raise("IOError", "write made no progress");
  *dst = int_value(sent);
}
#endif

/* ---- Struct: the classes of Struct.new with literal member names (the lowering gives each accessor its method number) ---- */
void mrbbc_struct_new(MV *dst) {
  MClass *c = gc_alloc(GC_CLS, sizeof *c);
  c->key = c->name = "Struct";
  c->super = builtin_cls(BC_STRUCT);
  meth_epoch++;
  c->is_struct = 1;
  c->anon = 1;
  set_obj(dst, MRBBC_CLS, c);
}

/* One member: its reader and writer (defined as the lowered accessors of their ids), and its ivar key, which is the order
 * of the positional arguments of new */
void mrbbc_struct_member(const MV *cls, const char *name, const char *setter, const char *ivar, long get_id, long set_id) {
  MClass *c = cls_of(cls);
  const char **m;
  mrbbc_def_in(cls, name, (int)get_id, 0, 0, 2);
  mrbbc_def_in(cls, setter, (int)set_id, 1, 1, 2);
  m = realloc(c->smembers, (size_t)(c->nsmembers + 1) * sizeof *m);
  if (m == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  c->smembers = m;
  c->smembers[c->nsmembers++] = ivar;
}

#if MRBBC_LIBUV
/* ---- a File open on its descriptor: File.open with a writing mode ("w", "a", "r+", ... with "b" or "t"), open(2)'s flags
 * (File::CREAT | File::RDWR) or a third argument (the permission bits of a created file). Its ivars: file_fd (the
 * descriptor, closed when the block returns, whether it returns, breaks or raises), file_access (1 read, 2 write, 3 both),
 * file_closed and @path. write, print and puts go straight to the file; read reads from the descriptor's position; flock,
 * fsync, fileno and chmod act on it (fd_file_send). ---- */
static const MStr *host_path_arg(const MV *v);
static int64_t host_int_arg(const MV *v);
static void file_stat_of(MV *dst, const char *path, int follow, const char *fn, int which);
typedef struct FdYield { MV roots[5]; long status; MV *home; } FdYield; /* block, argv (self, file), value, pending exit */

static void fd_yield_body(void *data) {
  FdYield *y = data;
  mrbbc_yield(&y->roots[3], &y->roots[0], &y->roots[1], 1);
  if (mrbbc_unwinding()) mrbbc_unwind_hold(&y->status, &y->roots[4], &y->home);
}

static void fd_file_close(const MV *io) {
  MV v, closed = bool_value(1);
  mrbbc_getiv(&v, io, "file_closed");
  if (tag_of(&v) == MRBBC_TRUE) return;
  mrbbc_setiv(io, "file_closed", &closed);
  mrbbc_getiv(&v, io, "file_fd");
  mrbbc_uv_close((int)int_of(&v));
}

static void fd_file_open(MV *dst, const MV *args, long n, const MV *blk) {
  MV roots[2];
  MrbbcGCFrame frame;
  const char *path = host_string(&args[0], 1);
  int flags, perm = 0666, fd;
  MObj *o;
  MV v;
  if (tag_of(&args[1]) == MRBBC_INT) {
    flags = (int)int_of(&args[1]);
  } else {
    const MStr *m = host_path_arg(&args[1]);
    long i;
    int plus = 0;
    flags = m->len > 0 ? mrbbc_uv_mode_flags(m->p[0], 0) : -1;
    for (i = 1; i < m->len && m->p[i] != ':' && flags >= 0; i++) {
      if (m->p[i] == '+') plus = 1;
      else if (m->p[i] != 'b' && m->p[i] != 't') flags = -1;
    }
    if (flags < 0) {
      char msg[200];
      snprintf(msg, sizeof msg, "invalid access mode %.100s", m->p);
      mrbbc_raise("ArgumentError", msg);
    }
    flags = mrbbc_uv_mode_flags(m->p[0], plus);
  }
  if (n == 3 && tag_of(&args[2]) != MRBBC_NIL) perm = (int)host_int_arg(&args[2]);
  fd = mrbbc_uv_open_flags(path, flags, perm);
  if (fd < 0) host_open_error(fd, path);
  mrbbc_gc_enter(&frame, roots, 2);
  o = gc_alloc(GC_OBJ, sizeof *o);
  o->cls = host_class("File");
  o->ivars = NULL;
  o->sdefs = NULL;
  set_obj(&roots[0], MRBBC_OBJ, o);
  v = int_value(fd);
  mrbbc_setiv(&roots[0], "file_fd", &v);
  v = int_value(mrbbc_uv_flags_access(flags));
  mrbbc_setiv(&roots[0], "file_access", &v);
  v = bool_value(0);
  mrbbc_setiv(&roots[0], "file_closed", &v);
  roots[1] = new_str_enc(str_of(&args[0])->enc, str_of(&args[0])->p, str_of(&args[0])->len);
  mrbbc_setiv(&roots[0], "@path", &roots[1]);
  if (tag_of(blk) != MRBBC_BLK) {
    *dst = roots[0];
  } else {
    FdYield y;
    MrbbcGCFrame yframe;
    MrbbcCallError error;
    mrbbc_gc_enter(&yframe, y.roots, 5);
    mrbbc_error_roots(&yframe, &error, &error);
    y.roots[0] = *blk;
    y.roots[1] = nil_value();  /* argv[0], the block's self slot; the file is argv[1] */
    y.roots[2] = roots[0];
    y.status = 0;
    y.home = NULL;
    if (mrbbc_protect(fd_yield_body, &y, &error)) {
      fd_file_close(&roots[0]);
      if (y.status != 0) mrbbc_unwind_release(y.status, &y.roots[4], &y.home);
      *dst = y.roots[3];
    } else {
      fd_file_close(&roots[0]);
      mrbbc_reraise(&error);
    }
    mrbbc_gc_leave(&yframe);
  }
  mrbbc_gc_leave(&frame);
}

/* A method of a File open on its descriptor (fd_file_open's): argv[0] is the file. */
static void fd_file_send(MV *dst, MV *argv, long argc, const char *name) {
  MV v;
  int fd, access, r;
  long i;
  mrbbc_getiv(&v, &argv[0], "file_closed");
  if (strcmp(name, "closed?") == 0 && argc == 0) {
    *dst = v;
    return;
  }
  if (strcmp(name, "close") == 0 && argc == 0) {
    fd_file_close(&argv[0]);
    *dst = nil_value();
    return;
  }
  if (tag_of(&v) == MRBBC_TRUE) mrbbc_raise("IOError", "closed stream");
  mrbbc_getiv(&v, &argv[0], "file_fd");
  fd = (int)int_of(&v);
  mrbbc_getiv(&v, &argv[0], "file_access");
  access = (int)int_of(&v);
  if (strcmp(name, "write") == 0 || strcmp(name, "print") == 0 || strcmp(name, "puts") == 0) {
    long total = 0;
    if (!(access & 2)) mrbbc_raise("IOError", "not opened for writing");
    if (name[0] == 'p' && name[1] == 'u') {
      Buf b = BUF_INIT;
      MV data;
      for (i = 1; i <= argc; i++) {
        if (!puts_value(&b, &argv[i])) {
          buf_release(&b);
          mrbbc_raise("NotImplementedError", "puts of this value is not lowered yet");
        }
      }
      if (argc == 0) buf_char(&b, '\n');
      data = new_str_value(b.p, (long)b.n);
      buf_release(&b);
      host_write(&v, fd, &data, 0);
      *dst = nil_value();
      return;
    }
    for (i = 1; i <= argc; i++) host_string(&argv[i], 0);
    for (i = 1; i <= argc; i++) {
      host_write(&v, fd, &argv[i], 0);
      total += (long)int_of(&v);
    }
    *dst = name[0] == 'w' ? int_value(total) : nil_value();
  } else if (strcmp(name, "read") == 0 && argc <= 1) {
    if (!(access & 1)) mrbbc_raise("IOError", "not opened for reading");
    if (argc == 1 && tag_of(&argv[1]) != MRBBC_NIL) {
      int64_t want = host_int_arg(&argv[1]);
      Buf b = BUF_INIT;
      char chunk[16384];
      if (want < 0) {
        char msg[96];
        snprintf(msg, sizeof msg, "negative length %lld given", (long long)want);
        mrbbc_raise("ArgumentError", msg);
      }
      while ((int64_t)b.n < want) {
        int64_t left = want - (int64_t)b.n;
        long got = mrbbc_uv_read(fd, chunk, (unsigned int)(left < (int64_t)sizeof chunk ? left : (int64_t)sizeof chunk));
        if (got < 0) {
          buf_release(&b);
          host_error((int)got);
        }
        if (got == 0) break;
        buf_put(&b, chunk, (size_t)got);
      }
      if (want > 0 && b.n == 0) *dst = nil_value();
      else {
        *dst = new_str_value(b.p ? b.p : "", (long)b.n);
        str_of(dst)->enc = MRBBC_ENC_BINARY;
      }
      buf_release(&b);
    } else {
      host_read(dst, fd, 0);
    }
  } else if (strcmp(name, "flock") == 0 && argc == 1) {
    r = mrbbc_uv_flock(fd, (int)host_int_arg(&argv[1]));
    if (r < 0) host_error(r);
    *dst = r == 1 ? bool_value(0) : int_value(0);
  } else if (strcmp(name, "fsync") == 0 && argc == 0) {
    r = mrbbc_uv_fsync(fd);
    if (r < 0) host_error(r);
    *dst = int_value(0);
  } else if (strcmp(name, "fileno") == 0 && argc == 0) {
    *dst = int_value(fd);
  } else if (strcmp(name, "chmod") == 0 && argc == 1) {
    r = mrbbc_uv_fchmod(fd, (int)host_int_arg(&argv[1]));
    if (r < 0) host_error(r);
    *dst = int_value(0);
  } else if (strcmp(name, "flush") == 0 && argc == 0) {
    *dst = argv[0];  /* the writes are not buffered */
  } else if (strcmp(name, "binmode") == 0 && argc == 0) {
    *dst = argv[0];
  } else if (strcmp(name, "sync=") == 0 && argc == 1) {
    *dst = argv[1];
  } else if ((strcmp(name, "stat") == 0 || strcmp(name, "lstat") == 0) && argc == 0) {
    MV p;
    mrbbc_getiv(&p, &argv[0], "@path");
    if (tag_of(&p) != MRBBC_STR) mrbbc_raise("IOError", "no path for stream");
    file_stat_of(dst, str_of(&p)->p, strcmp(name, "stat") == 0, name, 0);
  } else {
    char msg[160];
    snprintf(msg, sizeof msg, "%s of a File open for writing is not lowered yet", name);
    mrbbc_raise("NotImplementedError", msg);
  }
}

/* File.open(path[, "r" | "rb"]) { |io| ... }: the file is read whole and closed, and the block gets an IO that reads that
 * content (io.read, once: a second read is ""). The block's value is the result. The IO is closed when the block returns, so a
 * read after it raises IOError, as CRuby does. */
void mrbbc_file_open(MV *dst, const MV *recv, const MV *args, long n, const MV *blk) {
  MV roots[6];
  MrbbcGCFrame frame;
  const char *path;
  MObj *o;
  MV closed;
  int fd;
  if (tag_of(recv) != MRBBC_CLS || strcmp(cls_of(recv)->name, "File") != 0) no_method("open", recv);
  if (n < 1 || n > 3) mrbbc_raise("NotImplementedError", "this File.open form is not lowered yet");
  if (n >= 2) {
    /* "r" and "rb" (with no permission bits) read the file whole; any other mode opens it on its descriptor */
    const MStr *m = tag_of(&args[1]) == MRBBC_STR ? str_of(&args[1]) : NULL;
    if (n == 3 || m == NULL || !((m->len == 1 && m->p[0] == 'r') || (m->len == 2 && m->p[0] == 'r' && m->p[1] == 'b'))) {
      fd_file_open(dst, args, n, blk);
      return;
    }
  }
  path = host_string(&args[0], 1);
  fd = mrbbc_uv_open(path, 0);
  if (fd < 0) host_open_error(fd, path);
  mrbbc_gc_enter(&frame, roots, 6);
  roots[0] = args[0];
  roots[1] = *blk;
  host_read(&roots[2], fd, 1);
  o = gc_alloc(GC_OBJ, sizeof *o);
  o->cls = host_class("File");   /* the block's File: its class is File (its reads are the ivar file_data's, see host_file_read) */
  o->ivars = NULL;
  o->sdefs = NULL;
  set_obj(&roots[3], MRBBC_OBJ, o);
  mrbbc_setiv(&roots[3], "file_data", &roots[2]);
  mrbbc_setiv(&roots[3], "file_whole", &roots[2]);  /* the whole content, which rewind reads again */
  mrbbc_setiv(&roots[3], "@path", &roots[0]);
  if (tag_of(blk) != MRBBC_BLK) {
    /* File.open(path[, "r" | "rb"]) without a block: the IO itself, open (the file is already read and closed) */
    *dst = roots[3];
    mrbbc_gc_leave(&frame);
    return;
  }
  /* the yield's argument vector: argv[0] is the block's self (mrbbc_blk_args), the argument is argv[1] */
  roots[4] = nil_value();
  roots[5] = roots[3];
  mrbbc_yield(dst, &roots[1], &roots[4], 1);
  closed = bool_value(1);
  mrbbc_setiv(&roots[3], "file_closed", &closed);
  mrbbc_gc_leave(&frame);
}

/* io.read of a File.open's IO: the content not read yet (the rest of it, once), or IOError once the block has returned */
static void host_file_read(MV *dst, const MV *io, const MV *arg, const char *name, long argc) {
  MV data, empty, closed;
  mrbbc_getiv(&closed, io, "file_closed");
  if (tag_of(&closed) == MRBBC_TRUE) mrbbc_raise("IOError", "closed stream");
  /* a File read whole is open for reading only */
  if ((strcmp(name, "write") == 0 || strcmp(name, "print") == 0 || strcmp(name, "puts") == 0)) mrbbc_raise("IOError", "not opened for writing");
  mrbbc_getiv(&data, io, "file_data");
  if ((strcmp(name, "stat") == 0 || strcmp(name, "lstat") == 0) && argc == 0) {
    MV p;
    mrbbc_getiv(&p, io, "@path");
    if (tag_of(&p) != MRBBC_STR) mrbbc_raise("IOError", "no path for stream");
    file_stat_of(dst, str_of(&p)->p, strcmp(name, "stat") == 0, name, 0);
    return;
  }
  if (strcmp(name, "readline") == 0 && argc == 0) {
    /* the next line (with its "\n"), the rest left to read; EOFError at the end */
    const MStr *s = str_of(&data);
    const char *nl = memchr(s->p, '\n', (size_t)s->len);
    long len = nl != NULL ? (long)(nl - s->p) + 1 : s->len;
    MV line;
    if (s->len == 0) mrbbc_raise("EOFError", "end of file reached");
    line = new_str_enc(s->enc, s->p, len);
    {
      int mark = gc_protect(&line);
      empty = new_str_enc(str_of(&data)->enc, str_of(&data)->p + len, str_of(&data)->len - len);
      gc_unprotect(mark);
    }
    mrbbc_setiv(io, "file_data", &empty);
    *dst = line;
    return;
  }
  if (strcmp(name, "read") != 0 || argc > 1) {
    char msg[160];
    snprintf(msg, sizeof msg, "%s of a File read whole is not lowered yet", name);
    mrbbc_raise("NotImplementedError", msg);
  }
  if (argc == 1 && tag_of(arg) != MRBBC_NIL) {
    /* io.read(length): at most length bytes (a binary String), "" for 0, and nil at the end of the content for a positive
     * length, as CRuby's and mruby-io's; the rest stays to read */
    int64_t want;
    long len = str_of(&data)->len;
    if (tag_of(arg) != MRBBC_INT) mrbbc_raise("TypeError", "no implicit conversion into Integer");
    want = int_of(arg);
    if (want < 0) {
      char msg[96];
      snprintf(msg, sizeof msg, "negative length %lld given", (long long)want);
      mrbbc_raise("ArgumentError", msg);
    }
    if (want > 0 && len == 0) {
      *dst = nil_value();
      return;
    }
    if (want > len) want = len;
    *dst = new_str_value(str_of(&data)->p, (long)want);
    str_of(dst)->enc = MRBBC_ENC_BINARY;
    empty = new_str_value(str_of(&data)->p + want, len - (long)want);
    str_of(&empty)->enc = str_of(&data)->enc;
    mrbbc_setiv(io, "file_data", &empty);
    return;
  }
  *dst = new_str_value(str_of(&data)->p, str_of(&data)->len);
  empty = new_str_value("", 0);
  mrbbc_setiv(io, "file_data", &empty);
}
#else
void mrbbc_file_open(MV *dst, const MV *recv, const MV *args, long n, const MV *blk) {
  (void)dst; (void)recv; (void)args; (void)n; (void)blk;
  mrbbc_raise("NotImplementedError", "host I/O requires the libuv runtime (MRBBC_LIBUV=1)");
}
#endif

static void file_path_fn(MV *dst, const MV *recv, const MV *path, int ext);

/* ---- File, Dir and FileUtils class methods (mrbbc_host_const_send) ----
 * The lowering calls mrbbc_host_const_send for a send of one of these names (mrb_lower.cpp, host_class_method) on the
 * constant File, Dir or FileUtils itself. File's path methods (dirname, basename with a suffix, join, split, absolute_path?,
 * and expand_path and absolute_path of an absolute path or directory) need no host; the rest (the file system, and the
 * working directory of a relative expand_path) need the libuv runtime (MRBBC_LIBUV=1) and raise NotImplementedError
 * without it. CRuby 4.0's results and errors: an Errno error's message names CRuby's C function and the path
 * ("No such file or directory @ rb_file_s_size - PATH"). */

/* A path argument: the String (no to_str or to_path conversion). */
static const MStr *host_path_arg(const MV *v) {
  char msg[160];
  if (tag_of(v) != MRBBC_STR) {
    snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(v));
    mrbbc_raise("TypeError", msg);
  }
  return str_of(v);
}

/* An Integer argument (a level, a mode, permission bits). */
static int64_t host_int_arg(const MV *v) {
  char msg[160];
  if (tag_of(v) != MRBBC_INT) {
    snprintf(msg, sizeof msg, "no implicit conversion of %s into Integer", type_text(v));
    mrbbc_raise("TypeError", msg);
  }
  return int_of(v);
}

/* File.dirname(path[, level]): the path without its last level components (trailing separators dropped first); "." when
 * none is left, "/" for the root. */
static void file_dirname(MV *dst, const MStr *s, int64_t level) {
  long end = s->len, i;
  char msg[96];
  if (level < 0) {
    snprintf(msg, sizeof msg, "negative level: %lld", (long long)level);
    mrbbc_raise("ArgumentError", msg);
  }
  for (i = 0; i < level; i++) {
    long e = end;
    if (e == 0) break;
    while (e > 1 && s->p[e - 1] == '/') e--;          /* trailing separators */
    if (e == 1 && s->p[0] == '/') {                   /* the root */
      end = 1;
      break;
    }
    while (e > 0 && s->p[e - 1] != '/') e--;          /* the last component */
    if (e == 0) {
      *dst = new_str_enc(s->enc, ".", 1);
      return;
    }
    while (e > 1 && s->p[e - 1] == '/') e--;          /* the separators before it, but the root's */
    end = e;
  }
  if (end == 0) *dst = new_str_enc(s->enc, ".", 1);
  else *dst = new_str_enc(s->enc, s->p, end);
}

/* File.basename(path, suffix): the last component, without suffix when it ends with it (and is longer), or without its
 * extension for ".*" (a dot at its start is no extension). */
static void file_basename2(MV *dst, const MStr *s, const MStr *suffix) {
  long end = s->len, start;
  while (end > 1 && s->p[end - 1] == '/') end--;
  start = end;
  while (start > 0 && s->p[start - 1] != '/') start--;
  if (start == end && end > 0) start = end - 1;       /* "/" */
  if (!(end - start == 1 && s->p[start] == '/')) {
    if (suffix->len == 2 && suffix->p[0] == '.' && suffix->p[1] == '*') {
      long i;
      for (i = end - 1; i > start && s->p[i] != '.'; i--) {}
      if (i > start) end = i;
    } else if (suffix->len > 0 && end - start > suffix->len &&
               memcmp(s->p + end - suffix->len, suffix->p, (size_t)suffix->len) == 0) {
      end -= suffix->len;
    }
  }
  *dst = new_str_enc(s->enc, s->p + start, end - start);
}

/* File.join's parts: each String, or an Array's elements (nested Arrays too; a recursive one is ArgumentError). Before a part
 * the separators the result ends with are dropped when the part starts with one, and one is added when neither has one. */
static void file_join_part(Buf *b, const MV *v, const MAry **seen, int depth, int *first) {
  if (tag_of(v) == MRBBC_ARY) {
    long i;
    int k;
    const MAry *a = ary_of(v);
    for (k = 0; k < depth; k++) {
      if (seen[k] == a) mrbbc_raise("ArgumentError", "recursive array");
    }
    if (depth >= 64) mrbbc_raise("NotImplementedError", "File.join of Arrays nested this deep is not lowered yet");
    seen[depth] = a;
    for (i = 0; i < a->len; i++) file_join_part(b, &a->items[i], seen, depth + 1, first);
    return;
  }
  {
    const MStr *s = host_path_arg(v);
    if (!*first) {
      size_t tail = b->n;
      while (tail > 0 && b->p[tail - 1] == '/') tail--;
      if (s->len > 0 && s->p[0] == '/') b->n = tail;
      else if (tail == b->n) buf_char(b, '/');
    }
    *first = 0;
    buf_put(b, s->p, (size_t)s->len);
  }
}

static void file_join(MV *dst, const MV *args, long argc) {
  Buf b = BUF_INIT;
  const MAry *seen[64];
  int first = 1;
  long i;
  for (i = 0; i < argc; i++) file_join_part(&b, &args[i], seen, 0, &first);
  *dst = new_str_value(b.p ? b.p : "", (long)b.n);
  buf_release(&b);
}

/* The working directory (a relative path's base): the host's, through libuv. */
static void host_cwd(Buf *b) {
#if MRBBC_LIBUV
  char cwd[4096];
  int r = mrbbc_uv_cwd(cwd, sizeof cwd);
  if (r < 0) host_error(r);
  buf_str(b, cwd);
#else
  (void)b;
  mrbbc_raise("NotImplementedError", "host I/O requires the libuv runtime (MRBBC_LIBUV=1)");
#endif
}

/* The absolute form of a path's text into out: dir (made absolute the same way) or the working directory before a relative
 * path, "~" and "~/" the home directory (expand_path; tilde 0 for absolute_path, where ~ is a name), then the "." and ".."
 * components and repeated separators resolved, and no trailing separator but the root's. A leading "//" stays (POSIX). */
static void file_absolute(Buf *out, const char *p, long len, const MV *dir, int tilde) {
  Buf base = BUF_INIT;
  long i, start, keep;
  int own_root = 0;   /* the path is absolute itself: its leading "//" stays */
  if (tilde && len > 0 && p[0] == '~' && (len == 1 || p[1] == '/')) {
    const char *home = getenv("HOME");
    if (home == NULL) mrbbc_raise("ArgumentError", "couldn't find login name -- expanding '~'");
    if (home[0] != '/') mrbbc_raise("ArgumentError", "non-absolute home");
    buf_str(&base, home);
    buf_char(&base, '/');
    p++;
    len--;
  } else if (tilde && len > 0 && p[0] == '~') {
    mrbbc_raise("NotImplementedError", "expand_path of another user's home is not lowered yet");
  } else if (len == 0 || p[0] != '/') {
    if (dir != NULL && tag_of(dir) != MRBBC_NIL) {
      const MStr *d = host_path_arg(dir);
      file_absolute(&base, d->p, d->len, NULL, tilde);
    } else {
      host_cwd(&base);
    }
    buf_char(&base, '/');
  } else {
    own_root = 1;
  }
  buf_put(&base, p, (size_t)len);
  /* the components of base (an absolute path's text) onto out */
  out->n = 0;
  i = 0;
  if (own_root && base.n >= 2 && base.p[0] == '/' && base.p[1] == '/' && (base.n == 2 || base.p[2] != '/')) {
    buf_str(out, "//");
    i = 2;
  } else {
    buf_char(out, '/');
  }
  keep = (long)out->n;
  while (i < (long)base.n) {
    while (i < (long)base.n && base.p[i] == '/') i++;
    start = i;
    while (i < (long)base.n && base.p[i] != '/') i++;
    if (i == start || (i - start == 1 && base.p[start] == '.')) continue;
    if (i - start == 2 && base.p[start] == '.' && base.p[start + 1] == '.') {
      long n = (long)out->n;
      if (n > keep) {
        while (n > keep && out->p[n - 1] != '/') n--;
        if (n > keep) n--;                  /* the separator before the dropped component */
        out->n = (size_t)n;
      }
      continue;
    }
    if ((long)out->n > keep) buf_char(out, '/');
    buf_put(out, base.p + start, (size_t)(i - start));
  }
  buf_release(&base);
}

static void file_expand(MV *dst, const MV *args, long argc, int tilde) {
  const MStr *s = host_path_arg(&args[0]);
  Buf out = BUF_INIT;
  unsigned char enc = s->enc;
  file_absolute(&out, s->p, s->len, argc > 1 ? &args[1] : NULL, tilde);
  *dst = new_str_enc(enc, out.p, (long)out.n);
  buf_release(&out);
}

#if MRBBC_LIBUV
/* A failed call on a path: CRuby's message names its C function ("No such file or directory @ apply2files - PATH"). */
static void host_error_at(int code, const char *func, const char *path) {
  char cls[96], message[4200];
  snprintf(cls, sizeof cls, "Errno::%s", mrbbc_uv_error_name(code));
  snprintf(message, sizeof message, "%s @ %s - %s", host_errno_text(code), func, path);
  host_class(cls);
  mrbbc_raise(cls, message);
}

/* The paths of a FileUtils call: a String, or an Array of Strings (the call's value is that list). */
static long host_path_list(const MV *v, const MV **items) {
  if (tag_of(v) == MRBBC_ARY) {
    long i;
    for (i = 0; i < ary_of(v)->len; i++) host_string(&ary_of(v)->items[i], 1);
    *items = ary_of(v)->items;
    return ary_of(v)->len;
  }
  host_string(v, 1);
  *items = v;
  return 1;
}

/* The list a FileUtils call returns: a String argument as a one-element Array, an Array as it is. */
static void host_list_value(MV *dst, const MV *v) {
  if (tag_of(v) == MRBBC_ARY) {
    *dst = *v;
    return;
  }
  {
    MV list = new_ary_value(1);
    int mark = gc_protect(&list);
    mrbbc_ary_push(&list, v);
    gc_unprotect(mark);
    *dst = list;
  }
}

/* The names of a directory (Dir.entries, children, glob): count, the NUL-separated names and their kinds, sorted byte-wise
 * when sort is set; a negative error code. */
typedef struct HostDir { long n; char *names; int *kinds; const char **sorted; int *sorted_kinds; } HostDir;
static int host_dir_cmp(const void *a, const void *b) {
  return strcmp(*(const char *const *)a, *(const char *const *)b);
}
static long host_dir_read(HostDir *d, const char *path, int sort, int dot) {
  long i;
  char *p;
  d->sorted = NULL;
  d->sorted_kinds = NULL;
  d->n = mrbbc_uv_scandir(path, &d->names, &d->kinds);
  if (d->n < 0) return d->n;
  if (dot) {
    /* "." too (a glob component that starts with a dot matches it, CRuby 3.1's ".*"; ".." it does not) */
    size_t used = 0;
    char *grown;
    int *kinds;
    for (i = 0, p = d->names; i < d->n; i++, p += strlen(p) + 1) {}
    used = (size_t)(p - d->names);
    grown = realloc(d->names, used + 2);
    kinds = grown != NULL ? realloc(d->kinds, (size_t)(d->n + 1) * sizeof *kinds) : NULL;
    if (grown == NULL || kinds == NULL) {
      free(grown != NULL ? grown : d->names);
      free(d->kinds);
      mrbbc_raise("NoMemoryError", "failed to allocate memory");
    }
    d->names = grown;
    d->kinds = kinds;
    memcpy(d->names + used, ".", 2);
    d->kinds[d->n++] = MRBBC_UV_DIR;
  }
  d->sorted = malloc((size_t)(d->n + 1) * sizeof *d->sorted);
  d->sorted_kinds = malloc((size_t)(d->n + 1) * sizeof *d->sorted_kinds);
  if (d->sorted == NULL || d->sorted_kinds == NULL) {
    free(d->names);
    free(d->kinds);
    free(d->sorted);
    free(d->sorted_kinds);
    mrbbc_raise("NoMemoryError", "failed to allocate memory");
  }
  for (i = 0, p = d->names; i < d->n; i++, p += strlen(p) + 1) d->sorted[i] = p;
  if (sort) {
    /* the kinds go with the names: sort pointers, then find each one's kind by its offset */
    const char **order = d->sorted;
    qsort(order, (size_t)d->n, sizeof *order, host_dir_cmp);
    for (i = 0; i < d->n; i++) {
      long k = 0;
      char *q = d->names;
      while (q != order[i]) {
        q += strlen(q) + 1;
        k++;
      }
      d->sorted_kinds[i] = d->kinds[k];
    }
  } else {
    for (i = 0; i < d->n; i++) d->sorted_kinds[i] = d->kinds[i];
  }
  return d->n;
}
static void host_dir_free(HostDir *d) {
  free(d->names);
  free(d->kinds);
  free(d->sorted);
  free(d->sorted_kinds);
}

/* Whether path (its kind from the directory listing, or unknown) is a directory: following a link (follow) or not. */
static int host_is_dir(const char *path, int kind, int follow) {
  long long size;
  int k;
  if (kind == MRBBC_UV_DIR) return 1;
  if (kind == MRBBC_UV_FILE || kind == MRBBC_UV_OTHER || (kind == MRBBC_UV_LINK && !follow)) return 0;
  if (mrbbc_uv_stat(path, follow, &size, &k) != 0) return 0;
  return k == MRBBC_UV_DIR;
}

/* ---- Dir.glob: the components of a pattern (braces expanded first, each alternative's matches in order) ----
 * A component with *, ? or [ matches the names of the directory so far (fnmatch, a leading dot only by a dot), sorted;
 * "**" (not the last component) is the directory and every directory under it, not following links or entering hidden ones,
 * each directory's names matched with the rest in turn as CRuby 3's sorted glob gives them; a last "**" is "*" (or, with a
 * trailing separator, every directory under the one so far). A literal component is the name itself (the last one must
 * exist). A trailing separator matches directories only, and stays in the result. Separators are kept as written. */
typedef struct GlobSeg { const char *p; long len; const char *sep; long sep_len; } GlobSeg;
typedef struct Glob { MV *out; GlobSeg *segs; long nsegs; int trailing; } Glob;

static int glob_magic(const GlobSeg *s) {
  long i;
  for (i = 0; i < s->len; i++) {
    if (s->p[i] == '*' || s->p[i] == '?' || s->p[i] == '[' || s->p[i] == '\\') return 1;
  }
  return 0;
}

static int glob_starstar(const GlobSeg *s) { return s->len == 2 && s->p[0] == '*' && s->p[1] == '*'; }

static void glob_emit(Glob *g, const Buf *prefix, const char *name, size_t len, int sep_after) {
  Buf b = BUF_INIT;
  MV s;
  buf_put(&b, prefix->p ? prefix->p : "", prefix->n);
  buf_put(&b, name, len);
  if (sep_after) buf_put(&b, g->segs[g->nsegs - 1].sep, (size_t)g->segs[g->nsegs - 1].sep_len);
  s = new_str_value(b.p, (long)b.n);
  buf_release(&b);
  mrbbc_ary_push(g->out, &s);
}

static void glob_walk(Glob *g, Buf *prefix, long i);

/* whether a name of a directory matches a component: fnmatch for one with magic ("**" is "*" there), else the same name */
static int glob_seg_matches(const GlobSeg *s, const char *name) {
  char pat[1024];
  if (glob_starstar(s)) return mrbbc_uv_fnmatch("*", name);
  if (!glob_magic(s)) return (long)strlen(name) == s->len && memcmp(name, s->p, (size_t)s->len) == 0;
  if (s->len >= (long)sizeof pat) mrbbc_raise("NotImplementedError", "a glob component this long is not lowered yet");
  memcpy(pat, s->p, (size_t)s->len);
  pat[s->len] = '\0';
  return mrbbc_uv_fnmatch(pat, name);
}

/* the name (its kind from the listing) at prefix matched component i: the result when i is the last, else the rest under it */
static void glob_matched(Glob *g, Buf *prefix, const char *name, int kind, long i) {
  size_t mark = prefix->n;
  int last = i == g->nsegs - 1;
  buf_str(prefix, name);
  buf_char(prefix, '\0');
  if (last) {
    if (!g->trailing || host_is_dir(prefix->p, kind, 1)) {
      prefix->n = mark;
      glob_emit(g, prefix, name, strlen(name), g->trailing);
    }
  } else if (host_is_dir(prefix->p, kind, 1)) {
    prefix->n--;
    buf_put(prefix, g->segs[i].sep, (size_t)g->segs[i].sep_len);
    glob_walk(g, prefix, i + 1);
  }
  prefix->n = mark;
}

static void glob_walk(Glob *g, Buf *prefix, long i) {
  const GlobSeg *s = &g->segs[i];
  int last = i == g->nsegs - 1;
  HostDir d;
  long k;
  size_t mark = prefix->n;
  char *seg;
  if (!glob_magic(s)) {
    seg = malloc((size_t)s->len + 1);
    if (seg == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    memcpy(seg, s->p, (size_t)s->len);
    seg[s->len] = '\0';
    if (last) {
      long long size;
      int kind;
      buf_put(prefix, s->p, (size_t)s->len);
      buf_char(prefix, '\0');
      if (mrbbc_uv_stat(prefix->p, 0, &size, &kind) == 0 && (!g->trailing || host_is_dir(prefix->p, kind, 1))) {
        prefix->n = mark;
        glob_emit(g, prefix, seg, (size_t)s->len, g->trailing);
      }
    } else {
      buf_put(prefix, s->p, (size_t)s->len);
      buf_put(prefix, s->sep, (size_t)s->sep_len);
      glob_walk(g, prefix, i + 1);
    }
    prefix->n = mark;
    free(seg);
    return;
  }
  buf_char(prefix, '\0');
  k = host_dir_read(&d, mark == 0 ? "." : prefix->p, 1, s->len > 0 && s->p[0] == '.' && !glob_starstar(s));
  prefix->n = mark;
  if (k < 0) return;
  seg = malloc((size_t)s->len + 1);
  if (seg == NULL) {
    host_dir_free(&d);
    mrbbc_raise("NoMemoryError", "failed to allocate memory");
  }
  memcpy(seg, s->p, (size_t)s->len);
  seg[s->len] = '\0';
  for (k = 0; k < d.n; k++) {
    const char *name = d.sorted[k];
    int kind = d.sorted_kinds[k];
    if (glob_starstar(s) && (!last || g->trailing)) {
      /* the rest matched in this directory, then every visible directory under it (no links) */
      int dir;
      if (!last && glob_seg_matches(&g->segs[i + 1], name)) glob_matched(g, prefix, name, kind, i + 1);
      buf_str(prefix, name);
      buf_char(prefix, '\0');
      dir = name[0] != '.' && host_is_dir(prefix->p, kind, 0);
      prefix->n--;
      if (dir) {
        if (last) {
          prefix->n = mark;
          glob_emit(g, prefix, name, strlen(name), 1);
          buf_str(prefix, name);
        }
        buf_put(prefix, s->sep, (size_t)s->sep_len);
        glob_walk(g, prefix, i);
      }
      prefix->n = mark;
    } else if (mrbbc_uv_fnmatch(glob_starstar(s) ? "*" : seg, name)) {
      glob_matched(g, prefix, name, kind, i);
    }
  }
  free(seg);
  host_dir_free(&d);
}

/* one pattern without braces */
static void glob_one(MV *out, const char *pat, size_t len) {
  GlobSeg segs[128];
  Glob g;
  Buf prefix = BUF_INIT;
  size_t i = 0;
  long n = 0;
  g.out = out;
  g.segs = segs;
  g.trailing = 0;
  while (i < len && pat[i] == '/') buf_char(&prefix, pat[i++]);   /* an absolute pattern's root */
  while (i < len) {
    size_t start = i;
    if (n == 128) mrbbc_raise("NotImplementedError", "a glob pattern of this many components is not lowered yet");
    while (i < len && pat[i] != '/') i++;
    segs[n].p = pat + start;
    segs[n].len = (long)(i - start);
    start = i;
    while (i < len && pat[i] == '/') i++;
    segs[n].sep = pat + start;
    segs[n].sep_len = (long)(i - start);
    n++;
  }
  if (n == 0) {
    /* "" matches nothing; "/" is the root */
    if (prefix.n > 0) {
      MV s = new_str_value(prefix.p, (long)prefix.n);
      mrbbc_ary_push(out, &s);
    }
    buf_release(&prefix);
    return;
  }
  g.trailing = segs[n - 1].sep_len > 0;
  g.nsegs = n;
  glob_walk(&g, &prefix, 0);
  buf_release(&prefix);
}

/* braces: each alternative of the first {a,b} (nested braces kept whole) in turn, expanded again */
static void glob_braces(MV *out, const char *pat, size_t len) {
  size_t i, open = 0, close = 0;
  int depth = 0, found = 0;
  for (i = 0; i < len; i++) {
    if (pat[i] == '\\' && i + 1 < len) {
      i++;
    } else if (pat[i] == '{') {
      if (depth++ == 0) open = i;
    } else if (pat[i] == '}' && depth > 0) {
      if (--depth == 0) {
        close = i;
        found = 1;
        break;
      }
    }
  }
  if (!found) {
    glob_one(out, pat, len);
    return;
  }
  {
    size_t start = open + 1;
    depth = 0;
    for (i = open + 1; i <= close; i++) {
      if (pat[i] == '\\' && i + 1 < close) {
        i++;
        continue;
      }
      if (pat[i] == '{') depth++;
      else if (pat[i] == '}' && i < close) depth--;
      if ((pat[i] == ',' && depth == 0) || i == close) {
        Buf b = BUF_INIT;
        buf_put(&b, pat, open);
        buf_put(&b, pat + start, i - start);
        buf_put(&b, pat + close + 1, len - close - 1);
        glob_braces(out, b.p ? b.p : "", b.n);
        buf_release(&b);
        start = i + 1;
      }
    }
  }
}

static void dir_glob(MV *out, const MV *pattern) {
  if (tag_of(pattern) == MRBBC_ARY) {
    long i;
    for (i = 0; i < ary_of(pattern)->len; i++) dir_glob(out, &ary_of(pattern)->items[i]);
    return;
  }
  {
    const MStr *s = host_path_arg(pattern);
    if (memchr(s->p, '\0', (size_t)s->len) != NULL) mrbbc_raise("ArgumentError", "nul-separated glob pattern is deprecated");
    glob_braces(out, s->p, (size_t)s->len);
  }
}

/* rm_r and rm_rf: a directory's entries first (not following a link), then the directory; force ignores every error */
static void host_remove_tree(const char *path, int force) {
  long long size;
  int kind, r = mrbbc_uv_stat(path, 0, &size, &kind);
  if (r < 0) {
    if (force) return;
    host_error_at(r, "rb_file_s_lstat", path);
  }
  if (kind == MRBBC_UV_DIR) {
    HostDir d;
    long k;
    if (host_dir_read(&d, path, 0, 0) >= 0) {
      for (k = 0; k < d.n; k++) {
        Buf child = BUF_INIT;
        buf_str(&child, path);
        if (child.n == 0 || child.p[child.n - 1] != '/') buf_char(&child, '/');
        buf_str(&child, d.sorted[k]);
        buf_char(&child, '\0');
        host_remove_tree(child.p, force);
        buf_release(&child);
      }
      host_dir_free(&d);
    }
    r = mrbbc_uv_rmdir(path);
    if (r < 0 && !force) host_error_at(r, "dir_s_rmdir", path);
  } else {
    r = mrbbc_uv_unlink(path);
    if (r < 0 && !force) host_error_at(r, "apply2files", path);
  }
}

/* FileUtils.mkdir_p of one path (its trailing separators dropped): the missing directories from the top down; an existing
 * one is fine, anything else in the way is the mkdir's error (EEXIST for a file) */
static void host_mkdir_p(const char *path) {
  Buf p = BUF_INIT;
  long long size;
  int kind, r;
  size_t n, ends[256];
  int depth = 0;
  buf_str(&p, path);
  while (p.n > 1 && p.p[p.n - 1] == '/') p.n--;
  buf_char(&p, '\0');
  n = p.n - 1;
  /* the ancestors that are not directories yet, from the path up */
  for (;;) {
    size_t e = n;
    if (mrbbc_uv_stat(p.p, 1, &size, &kind) == 0 && kind == MRBBC_UV_DIR) break;
    if (depth == 256) mrbbc_raise("NotImplementedError", "mkdir_p of a path this deep is not lowered yet");
    ends[depth++] = n;
    while (e > 0 && p.p[e - 1] != '/') e--;
    while (e > 1 && p.p[e - 1] == '/') e--;
    if (e == 0 || (e == 1 && p.p[0] == '/')) break;
    n = e;
    p.p[n] = '\0';
  }
  while (depth > 0) {
    size_t end = ends[--depth];
    size_t i;
    /* put the path back up to this ancestor */
    for (i = 0; i < end; i++) {
      if (p.p[i] == '\0') p.p[i] = '/';
    }
    p.p[end] = '\0';
    r = mrbbc_uv_mkdir(p.p, 0777);
    if (r < 0 && !(mrbbc_uv_stat(p.p, 1, &size, &kind) == 0 && kind == MRBBC_UV_DIR)) host_error_at(r, "dir_s_mkdir", p.p);
  }
  buf_release(&p);
}

/* a destination that is a directory takes the source's base name (FileUtils.mv and cp) */
static void host_dest(Buf *out, const char *src, const char *dst) {
  long long size;
  int kind;
  buf_str(out, dst);
  if (mrbbc_uv_stat(dst, 1, &size, &kind) == 0 && kind == MRBBC_UV_DIR) {
    const char *base = strrchr(src, '/');
    if (out->n == 0 || out->p[out->n - 1] != '/') buf_char(out, '/');
    buf_str(out, base != NULL ? base + 1 : src);
  }
  buf_char(out, '\0');
}

/* the lines of a String (each with its "\n"; the last without one when the content does not end with it) */
static void host_lines(MV *dst, const MV *content) {
  MV roots[2];
  MrbbcGCFrame frame;
  long i, start = 0, len;
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *content;
  *dst = new_ary_value(0);
  roots[1] = *dst;
  len = str_of(&roots[0])->len;
  for (i = 0; i < len; i++) {
    if (str_of(&roots[0])->p[i] == '\n' || i == len - 1) {
      MV line = new_str_enc(str_of(&roots[0])->enc, str_of(&roots[0])->p + start, i + 1 - start);
      mrbbc_ary_push(&roots[1], &line);
      start = i + 1;
    }
  }
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}
#endif

/* ---- File::Stat: File.stat and File.lstat's value (an object of the class File::Stat) keeps what the call read in ivars of
 * its own (stat_size, stat_kind, and the Times stat_atime, stat_mtime and stat_ctime); its mtime, atime, ctime, size, file?,
 * directory? and symlink? read them (mrbbc_stat_send, String#size's and Time#ctime's calls). File.mtime and File.atime are
 * the Times of a stat. The Times are local, with the file system's nanoseconds, as CRuby's. */
static int stat_obj_p(const MV *v) {
  return tag_of(v) == MRBBC_OBJ && obj_of(v)->cls != NULL && strcmp(obj_of(v)->cls->name, "File::Stat") == 0 &&
         ivar_defined(v, "stat_kind");
}
#if MRBBC_LIBUV
RT_SHARED MV time_from_ns(int64_t sec, int32_t nsec);
/* stat (follow 1) or lstat of path: a File::Stat in *dst (which 0), or its atime (1) or mtime (2); an Errno error names fn */
static void file_stat_of(MV *dst, const char *path, int follow, const char *fn, int which) {
  static const char *const keys[3] = {"stat_atime", "stat_mtime", "stat_ctime"};
  static const char *const mkeys[6] = {"stat_dev", "stat_ino", "stat_nlink", "stat_uid", "stat_gid", "stat_mode"};
  long long size = 0, t[6], meta[6];
  int kind = 0, r, i;
  MV roots[2];
  MrbbcGCFrame frame;
  MObj *o;
  r = mrbbc_uv_stat_times(path, follow, &size, &kind, t, meta);
  if (r < 0) host_error_at(r, fn, path);
  if (which != 0) {
    *dst = time_from_ns((int64_t)t[which == 1 ? 0 : 2], (int32_t)t[which == 1 ? 1 : 3]);
    return;
  }
  mrbbc_gc_enter(&frame, roots, 2);
  o = gc_alloc(GC_OBJ, sizeof *o);
  o->cls = host_class("File::Stat");
  o->ivars = NULL;
  o->sdefs = NULL;
  o->ext = NULL;
  set_obj(&roots[0], MRBBC_OBJ, o);
  roots[1] = int_value((int64_t)size);
  mrbbc_setiv(&roots[0], "stat_size", &roots[1]);
  roots[1] = int_value(kind);
  mrbbc_setiv(&roots[0], "stat_kind", &roots[1]);
  for (i = 0; i < 3; i++) {
    roots[1] = time_from_ns((int64_t)t[2 * i], (int32_t)t[2 * i + 1]);
    mrbbc_setiv(&roots[0], keys[i], &roots[1]);
  }
  for (i = 0; i < 6; i++) {
    roots[1] = int_value((int64_t)meta[i]);
    mrbbc_setiv(&roots[0], mkeys[i], &roots[1]);
  }
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

/* A time argument of File.utime in seconds: a Time, an Integer or a Float (Time.at's), nil the current time; anything else
 * is CRuby's TypeError. */
RT_SHARED double time_arg_seconds(const MV *v);
#endif

/* File::Stat's mtime, atime, ctime, file?, directory?, symlink? and size (recv a File::Stat): *dst gets the value; 0 for
 * another receiver or name. */
static int stat_read(MV *dst, const MV *recv, const char *name) {
  MV kind;
  if (!stat_obj_p(recv)) return 0;
  if (strcmp(name, "mtime") == 0 || strcmp(name, "atime") == 0 || strcmp(name, "ctime") == 0) {
    mrbbc_getiv(dst, recv, name[0] == 'm' ? "stat_mtime" : name[0] == 'a' ? "stat_atime" : "stat_ctime");
    return 1;
  }
  if (strcmp(name, "size") == 0) {
    mrbbc_getiv(dst, recv, "stat_size");
    return 1;
  }
  if (strcmp(name, "dev") == 0) { mrbbc_getiv(dst, recv, "stat_dev"); return 1; }
  if (strcmp(name, "ino") == 0) { mrbbc_getiv(dst, recv, "stat_ino"); return 1; }
  if (strcmp(name, "nlink") == 0) { mrbbc_getiv(dst, recv, "stat_nlink"); return 1; }
  if (strcmp(name, "uid") == 0) { mrbbc_getiv(dst, recv, "stat_uid"); return 1; }
  if (strcmp(name, "gid") == 0) { mrbbc_getiv(dst, recv, "stat_gid"); return 1; }
  if (strcmp(name, "mode") == 0) { mrbbc_getiv(dst, recv, "stat_mode"); return 1; }
  mrbbc_getiv(&kind, recv, "stat_kind");
  if (strcmp(name, "file?") == 0) *dst = bool_value(int_of(&kind) == 1);           /* MRBBC_UV_FILE */
  else if (strcmp(name, "directory?") == 0) *dst = bool_value(int_of(&kind) == 2); /* MRBBC_UV_DIR */
  else if (strcmp(name, "symlink?") == 0) *dst = bool_value(int_of(&kind) == 3);   /* MRBBC_UV_LINK */
  else return 0;
  return 1;
}

/* recv.mtime, atime, file?, directory? or symlink? of no argument, a name the program does not define: a File::Stat's
 * (stat_read); a File's (File#mtime, ...) is not lowered (NotImplementedError); anything else has no such method. */
void mrbbc_stat_send(MV *dst, const MV *recv, const char *name) {
  char msg[160];
  if (stat_read(dst, recv, name)) return;
  if (tag_of(recv) == MRBBC_OBJ && obj_of(recv)->cls != NULL && strcmp(obj_of(recv)->cls->name, "File") == 0) {
    snprintf(msg, sizeof msg, "File#%s is not lowered yet", name);
    mrbbc_raise("NotImplementedError", msg);
  }
  no_method(name, recv);
}

/* The class methods of File, Dir and FileUtils that the lowering sends here (mrb_lower.cpp, host_class_method): argv[0] is
 * the receiver, argv[1..argc] the arguments. The receiver is the constant itself (the lowering saw it), unless the
 * constant has been reassigned: any other receiver is NoMethodError. */
/* ---- Base64 and SecureRandom (CRuby stdlib) ---- */
static const MStr *b64_str_arg(const MV *v) {
  char msg[128];
  if (tag_of(v) == MRBBC_STR) return str_of(v);
  snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(v));
  mrbbc_raise("TypeError", msg);
}

static MV b64_encode(const char *p, long len, int urlsafe, int wrap60, int padding) {
  static const char std_tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  static const char url_tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  const char *tbl = urlsafe ? url_tbl : std_tbl;
  Buf b = BUF_INIT;
  long i = 0, col = 0;
  MV res;
  while (i < len) {
    long avail = len - i;
    uint32_t o0 = (unsigned char)p[i];
    uint32_t o1 = avail > 1 ? (unsigned char)p[i + 1] : 0;
    uint32_t o2 = avail > 2 ? (unsigned char)p[i + 2] : 0;
    uint32_t tri = (o0 << 16) | (o1 << 8) | o2;
    char out4[4];
    int nout = 4, j;
    out4[0] = tbl[(tri >> 18) & 0x3f];
    out4[1] = tbl[(tri >> 12) & 0x3f];
    out4[2] = avail > 1 ? tbl[(tri >> 6) & 0x3f] : '=';
    out4[3] = avail > 2 ? tbl[tri & 0x3f] : '=';
    if (!padding) {
      if (avail == 1) nout = 2;
      else if (avail == 2) nout = 3;
    }
    for (j = 0; j < nout; j++) {
      buf_char(&b, out4[j]);
      if (wrap60 && ++col == 60) {
        buf_char(&b, '\n');
        col = 0;
      }
    }
    i += 3;
  }
  if (wrap60 && len > 0 && col > 0) buf_char(&b, '\n');
  res = new_str_enc(MRBBC_ENC_USASCII, b.p ? b.p : "", (long)b.n);
  buf_release(&b);
  return res;
}

static int b64_val(unsigned char c, int urlsafe) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || (urlsafe && c == '-')) return 62;
  if (c == '/' || (urlsafe && c == '_')) return 63;
  return -1;
}

static MV b64_decode(const char *p, long len, int mode) {
  /* mode 0: decode64 (lenient), mode 1: strict_decode64, mode 2: urlsafe_decode64 */
  Buf b = BUF_INIT;
  MV res;
  if (mode == 0) {
    uint32_t acc = 0;
    int bits = 0;
    long i;
    for (i = 0; i < len; i++) {
      unsigned char c = (unsigned char)p[i];
      int v;
      if (c == '=') break;
      v = b64_val(c, 0);
      if (v < 0) continue;
      acc = (acc << 6) | (uint32_t)v;
      bits += 6;
      if (bits >= 8) {
        bits -= 8;
        buf_char(&b, (char)((acc >> bits) & 0xff));
      }
    }
  } else {
    long i = 0, pad = 0;
    long effective_len = len;
    if (mode == 2 && (len % 4) != 0) {
      if ((len % 4) == 1) mrbbc_raise("ArgumentError", "invalid base64");
      /* check if any '=' already present when unpadded */
      for (i = 0; i < len; i++) {
        if (p[i] == '=') mrbbc_raise("ArgumentError", "invalid base64");
      }
      effective_len = len + (4 - (len % 4));
    } else if ((len % 4) != 0) {
      mrbbc_raise("ArgumentError", "invalid base64");
    }
    if (len > 0) {
      if (p[len - 1] == '=') pad++;
      if (len > 1 && p[len - 2] == '=') pad++;
    }
    for (i = 0; i < len - pad; i++) {
      if (b64_val((unsigned char)p[i], mode == 2) < 0) {
        buf_release(&b);
        mrbbc_raise("ArgumentError", "invalid base64");
      }
    }
    for (i = 0; i < effective_len; i += 4) {
      int v0 = b64_val((unsigned char)p[i], mode == 2);
      int v1 = b64_val((unsigned char)p[i + 1], mode == 2);
      int has2 = (i + 2 < len) && p[i + 2] != '=';
      int has3 = (i + 3 < len) && p[i + 3] != '=';
      int v2 = has2 ? b64_val((unsigned char)p[i + 2], mode == 2) : 0;
      int v3 = has3 ? b64_val((unsigned char)p[i + 3], mode == 2) : 0;
      uint32_t tri = ((uint32_t)v0 << 18) | ((uint32_t)v1 << 12) | ((uint32_t)v2 << 6) | (uint32_t)v3;
      buf_char(&b, (char)((tri >> 16) & 0xff));
      if (has2) buf_char(&b, (char)((tri >> 8) & 0xff));
      if (has3) buf_char(&b, (char)(tri & 0xff));
    }
  }
  res = new_str_enc(MRBBC_ENC_BINARY, b.p ? b.p : "", (long)b.n);
  buf_release(&b);
  return res;
}

static void sr_fill_bytes(unsigned char *buf, size_t n) {
  size_t got = 0;
#if defined(__unix__) || defined(__APPLE__)
  FILE *f = fopen("/dev/urandom", "rb");
  if (f != NULL) {
    got = fread(buf, 1, n, f);
    fclose(f);
  }
#endif
  while (got < n) {
    uint32_t r = (uint32_t)rand();
    buf[got++] = (unsigned char)(r ^ (r >> 8));
  }
}

static long sr_len_arg(const MV *args, long argc) {
  int64_t n;
  if (argc == 0 || tag_of(&args[0]) == MRBBC_NIL) return 16;
  if (tag_of(&args[0]) != MRBBC_INT) mrbbc_raise("TypeError", "no implicit conversion into Integer");
  n = int_of(&args[0]);
  if (n < 0) mrbbc_raise("ArgumentError", "negative string size (or size too big)");
  return (long)n;
}

static void sr_alphanumeric(MV *dst, long n, const MV *chars_arg) {
  static const char dflt[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
  const char *pool_bytes = dflt;
  long pool_len = 62, i;
  Buf out = BUF_INIT;
  MV *ary_items = NULL;
  if (chars_arg != NULL && tag_of(chars_arg) != MRBBC_NIL) {
    if (tag_of(chars_arg) == MRBBC_ARY) {
      ary_items = ary_of(chars_arg)->items;
      pool_len = ary_of(chars_arg)->len;
      if (pool_len == 0) mrbbc_raise("ArgumentError", "chars is empty");
    } else if (tag_of(chars_arg) == MRBBC_STR) {
      pool_bytes = str_of(chars_arg)->p;
      pool_len = str_of(chars_arg)->len;
      if (pool_len == 0) mrbbc_raise("ArgumentError", "chars is empty");
    } else {
      mrbbc_raise("TypeError", "no implicit conversion into Array");
    }
  }
  for (i = 0; i < n; i++) {
    uint64_t r = 0;
    sr_fill_bytes((unsigned char *)&r, sizeof r);
    long idx = (long)(r % (uint64_t)pool_len);
    if (ary_items != NULL) {
      const MStr *s = b64_str_arg(&ary_items[idx]);
      buf_put(&out, s->p, (size_t)s->len);
    } else {
      buf_char(&out, pool_bytes[idx]);
    }
  }
  *dst = new_str_enc(MRBBC_ENC_USASCII, out.p ? out.p : "", (long)out.n);
  buf_release(&out);
}

static void sr_random_number(MV *dst, const MV *args, long argc) {
  uint64_t r = 0;
  sr_fill_bytes((unsigned char *)&r, sizeof r);
  if (argc == 0 || tag_of(&args[0]) == MRBBC_NIL) {
    double f = (double)(r >> 11) * (1.0 / 9007199254740992.0);
    *dst = flt_value(f);
    return;
  }
  if (tag_of(&args[0]) == MRBBC_INT) {
    int64_t n = int_of(&args[0]);
    if (n <= 0) {
      double f = (double)(r >> 11) * (1.0 / 9007199254740992.0);
      *dst = flt_value(f);
    } else {
      *dst = int_value((int64_t)(r % (uint64_t)n));
    }
    return;
  }
  if (tag_of(&args[0]) == MRBBC_FLT) {
    double max = flt_of(&args[0]);
    double f = (double)(r >> 11) * (1.0 / 9007199254740992.0);
    *dst = flt_value(max > 0.0 ? f * max : f);
    return;
  }
  if (tag_of(&args[0]) == MRBBC_RANGE) {
    const MRange *rng = (const MRange *)ptr_of(&args[0]);
    if (tag_of(&rng->first) == MRBBC_INT && tag_of(&rng->last) == MRBBC_INT) {
      int64_t lo = int_of(&rng->first), hi = int_of(&rng->last) - (rng->exclude ? 1 : 0);
      if (hi < lo) mrbbc_raise("ArgumentError", "invalid argument");
      *dst = int_value(lo + (int64_t)(r % (uint64_t)(hi - lo + 1)));
      return;
    }
  }
  mrbbc_raise("NotImplementedError", "SecureRandom.random_number of this argument is not lowered yet");
}

static void sr_dispatch(MV *dst, const MV *recv, const MV *args, long argc, const MV *kw_key, const MV *kw_val, const char *name) {
  if (strcmp(name, "random_bytes") == 0) {
    long n = sr_len_arg(args, argc);
    unsigned char *buf = n > 0 ? (unsigned char *)malloc((size_t)n) : NULL;
    if (n > 0 && buf == NULL) mrbbc_raise("NoMemoryError", "out of memory");
    if (n > 0) sr_fill_bytes(buf, (size_t)n);
    *dst = new_str_enc(MRBBC_ENC_BINARY, buf ? (const char *)buf : "", n);
    free(buf);
  } else if (strcmp(name, "hex") == 0) {
    static const char hex[] = "0123456789abcdef";
    long n = sr_len_arg(args, argc), i;
    unsigned char *buf = n > 0 ? (unsigned char *)malloc((size_t)n) : NULL;
    char *out = n > 0 ? (char *)malloc((size_t)(2 * n)) : NULL;
    if (n > 0 && (buf == NULL || out == NULL)) { free(buf); free(out); mrbbc_raise("NoMemoryError", "out of memory"); }
    if (n > 0) sr_fill_bytes(buf, (size_t)n);
    for (i = 0; i < n; i++) {
      out[2 * i] = hex[buf[i] >> 4];
      out[2 * i + 1] = hex[buf[i] & 0xf];
    }
    *dst = new_str_enc(MRBBC_ENC_USASCII, out ? out : "", 2 * n);
    free(buf);
    free(out);
  } else if (strcmp(name, "base64") == 0) {
    long n = sr_len_arg(args, argc);
    unsigned char *buf = n > 0 ? (unsigned char *)malloc((size_t)n) : NULL;
    if (n > 0 && buf == NULL) mrbbc_raise("NoMemoryError", "out of memory");
    if (n > 0) sr_fill_bytes(buf, (size_t)n);
    *dst = b64_encode(buf ? (const char *)buf : "", n, 0, 0, 1);
    free(buf);
  } else if (strcmp(name, "urlsafe_base64") == 0) {
    long n = sr_len_arg(args, argc);
    int padding = argc > 1 && tag_of(&args[1]) != MRBBC_NIL && tag_of(&args[1]) != MRBBC_FALSE;
    unsigned char *buf = n > 0 ? (unsigned char *)malloc((size_t)n) : NULL;
    if (n > 0 && buf == NULL) mrbbc_raise("NoMemoryError", "out of memory");
    if (n > 0) sr_fill_bytes(buf, (size_t)n);
    *dst = b64_encode(buf ? (const char *)buf : "", n, 1, 0, padding);
    free(buf);
  } else if (strcmp(name, "alphanumeric") == 0) {
    long n = sr_len_arg(args, argc);
    const MV *chars_arg = NULL;
    if (kw_key != NULL) {
      if (tag_of(kw_key) != MRBBC_SYM || strcmp(sym_of(kw_key), "chars") != 0)
        mrbbc_raise("ArgumentError", "unknown keyword");
      chars_arg = kw_val;
    }
    sr_alphanumeric(dst, n, chars_arg);
  } else if (strcmp(name, "uuid") == 0) {
    static const char hex[] = "0123456789abcdef";
    unsigned char b[16];
    char out[36];
    int p = 0, i;
    sr_fill_bytes(b, 16);
    b[6] = (unsigned char)((b[6] & 0x0f) | 0x40);
    b[8] = (unsigned char)((b[8] & 0x3f) | 0x80);
    for (i = 0; i < 16; i++) {
      if (i == 4 || i == 6 || i == 8 || i == 10) out[p++] = '-';
      out[p++] = hex[b[i] >> 4];
      out[p++] = hex[b[i] & 0xf];
    }
    *dst = new_str_enc(MRBBC_ENC_USASCII, out, 36);
  } else if (strcmp(name, "random_number") == 0) {
    sr_random_number(dst, args, argc);
  } else {
    no_method(name, recv);
  }
}

void mrbbc_host_const_send_kw(MV *dst, MV *argv, long argc, const MV *kw_key, const MV *kw_val, const char *name) {
  const MV *recv = &argv[0], *args = &argv[1];
  const char *cls = tag_of(recv) == MRBBC_CLS ? cls_of(recv)->name : "";
  if (strcmp(cls, "Base64") == 0 && strcmp(name, "urlsafe_encode64") == 0) {
    const MStr *s = b64_str_arg(&args[0]);
    int padding = 1;
    if (tag_of(kw_key) != MRBBC_SYM || strcmp(sym_of(kw_key), "padding") != 0)
      mrbbc_raise("ArgumentError", "unknown keyword");
    padding = tag_of(kw_val) != MRBBC_NIL && tag_of(kw_val) != MRBBC_FALSE;
    *dst = b64_encode(s->p, s->len, 1, 0, padding);
    return;
  }
  if (strcmp(cls, "SecureRandom") == 0) {
    sr_dispatch(dst, recv, args, argc, kw_key, kw_val, name);
    return;
  }
  no_method(name, recv);
}

void mrbbc_host_const_send(MV *dst, MV *argv, long argc, const char *name) {
  const MV *recv = &argv[0], *args = &argv[1];
  const char *cls = tag_of(recv) == MRBBC_CLS ? cls_of(recv)->name : "";
  MV roots[3];
  MrbbcGCFrame frame;
  if (strcmp(cls, "Base64") == 0) {
    const MStr *s = b64_str_arg(&args[0]);
    if (strcmp(name, "encode64") == 0) *dst = b64_encode(s->p, s->len, 0, 1, 1);
    else if (strcmp(name, "strict_encode64") == 0) *dst = b64_encode(s->p, s->len, 0, 0, 1);
    else if (strcmp(name, "urlsafe_encode64") == 0) *dst = b64_encode(s->p, s->len, 1, 0, 1);
    else if (strcmp(name, "decode64") == 0) *dst = b64_decode(s->p, s->len, 0);
    else if (strcmp(name, "strict_decode64") == 0) *dst = b64_decode(s->p, s->len, 1);
    else if (strcmp(name, "urlsafe_decode64") == 0) *dst = b64_decode(s->p, s->len, 2);
    else no_method(name, recv);
    return;
  }
  if (strcmp(cls, "SecureRandom") == 0) {
    sr_dispatch(dst, recv, args, argc, NULL, NULL, name);
    return;
  }
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  if (strcmp(cls, "File") == 0) {
    if (strcmp(name, "dirname") == 0) {
      file_dirname(dst, host_path_arg(&args[0]), argc > 1 ? host_int_arg(&args[1]) : 1);
    } else if (strcmp(name, "basename") == 0) {
      const MStr *s = host_path_arg(&args[0]);
      file_basename2(dst, s, host_path_arg(&args[1]));
    } else if (strcmp(name, "join") == 0) {
      file_join(dst, args, argc);
    } else if (strcmp(name, "split") == 0) {
      const MStr *s = host_path_arg(&args[0]);
      roots[1] = new_ary_value(2);
      file_dirname(&roots[2], s, 1);
      mrbbc_ary_push(&roots[1], &roots[2]);
      file_path_fn(&roots[2], recv, &args[0], 0);
      mrbbc_ary_push(&roots[1], &roots[2]);
      *dst = roots[1];
    } else if (strcmp(name, "expand_path") == 0 || strcmp(name, "absolute_path") == 0) {
      file_expand(dst, args, argc, name[0] == 'e');
    } else if (strcmp(name, "absolute_path?") == 0) {
      const MStr *s = host_path_arg(&args[0]);
      *dst = bool_value(s->len > 0 && s->p[0] == '/');
    } else {
#if MRBBC_LIBUV
      long long size = 0;
      int kind = 0, r;
      long i;
      if (strcmp(name, "size") == 0 || strcmp(name, "size?") == 0 || strcmp(name, "zero?") == 0 ||
          strcmp(name, "empty?") == 0 || strcmp(name, "symlink?") == 0) {
        const char *path = host_string(&args[0], 1);
        r = mrbbc_uv_stat(path, name[1] != 'y', &size, &kind);
        if (name[0] == 's' && name[1] == 'i' && name[4] == '\0') {
          if (r < 0) host_error_at(r, "rb_file_s_size", path);
          *dst = int_value(size);
        } else if (name[1] == 'i') {
          *dst = r < 0 || size == 0 ? nil_value() : int_value(size);     /* size? */
        } else if (name[1] == 'y') {
          *dst = bool_value(r == 0 && kind == MRBBC_UV_LINK);              /* symlink? */
        } else {
          *dst = bool_value(r == 0 && size == 0);                          /* zero?, empty? */
        }
      } else if (strcmp(name, "stat") == 0 || strcmp(name, "lstat") == 0 || strcmp(name, "mtime") == 0 ||
                 strcmp(name, "atime") == 0) {
        const char *path;
        host_path_arg(&args[0]); /* TypeError for a value that is not a String, as CRuby's */
        path = host_string(&args[0], 1);
        const int which = name[0] == 'm' ? 2 : name[0] == 'a' ? 1 : 0;
        file_stat_of(dst, path, name[0] != 'l', which == 2 ? "rb_file_s_mtime" : which == 1 ? "rb_file_s_atime" :
                     name[0] == 'l' ? "rb_file_s_lstat" : "rb_file_s_stat", which);
      } else if (strcmp(name, "utime") == 0) {
        /* File.utime(atime, mtime, *paths): the count of paths */
        double at = time_arg_seconds(&args[0]), mt = time_arg_seconds(&args[1]);
        for (i = 2; i < argc; i++) host_path_arg(&args[i]);
        for (i = 2; i < argc; i++) host_string(&args[i], 1);
        for (i = 2; i < argc; i++) {
          r = mrbbc_uv_utime(str_of(&args[i])->p, at, mt);
          if (r < 0) host_error_at(r, "apply2files", str_of(&args[i])->p);
        }
        *dst = int_value(argc - 2);
      } else if (strcmp(name, "delete") == 0 || strcmp(name, "unlink") == 0) {
        for (i = 0; i < argc; i++) host_string(&args[i], 1);
        for (i = 0; i < argc; i++) {
          r = mrbbc_uv_unlink(str_of(&args[i])->p);
          if (r < 0) host_error_at(r, "apply2files", str_of(&args[i])->p);
        }
        *dst = int_value(argc);
      } else if (strcmp(name, "rename") == 0) {
        const char *from = host_string(&args[0], 1), *to = host_string(&args[1], 1);
        r = mrbbc_uv_rename(from, to);
        if (r < 0) {
          Buf b = BUF_INIT;
          buf_char(&b, '(');
          buf_str(&b, from);
          buf_str(&b, ", ");
          buf_str(&b, to);
          buf_char(&b, ')');
          buf_char(&b, '\0');
          host_error_at(r, "rb_file_s_rename", b.p);
        }
        *dst = int_value(0);
      } else if (strcmp(name, "chmod") == 0) {
        int64_t mode = host_int_arg(&args[0]);
        for (i = 1; i < argc; i++) host_string(&args[i], 1);
        for (i = 1; i < argc; i++) {
          r = mrbbc_uv_chmod(str_of(&args[i])->p, (int)mode);
          if (r < 0) host_error_at(r, "apply2files", str_of(&args[i])->p);
        }
        *dst = int_value(argc - 1);
      } else if (strcmp(name, "readlines") == 0) {
        const char *path = host_string(&args[0], 1);
        int fd = mrbbc_uv_open(path, 0);
        if (fd < 0) host_open_error(fd, path);
        host_read(&roots[1], fd, 1);
        host_lines(dst, &roots[1]);
      } else {
        no_method(name, recv);
      }
#else
      mrbbc_raise("NotImplementedError", "host I/O requires the libuv runtime (MRBBC_LIBUV=1)");
#endif
    }
#if MRBBC_LIBUV
  } else if (strcmp(cls, "Dir") == 0) {
    int r;
    if (strcmp(name, "pwd") == 0 || strcmp(name, "getwd") == 0) {
      Buf b = BUF_INIT;
      host_cwd(&b);
      *dst = new_str_value(b.p, (long)b.n);
      buf_release(&b);
    } else if (strcmp(name, "entries") == 0 || strcmp(name, "children") == 0 || strcmp(name, "empty?") == 0) {
      const char *path = host_string(&args[0], 1);
      HostDir d;
      long k;
      long long size;
      int kind;
      if (name[0] == 'e' && name[1] == 'm' && mrbbc_uv_stat(path, 1, &size, &kind) == 0 && kind != MRBBC_UV_DIR) {
        *dst = bool_value(0);    /* Dir.empty? of a file */
        mrbbc_gc_leave(&frame);
        return;
      }
      if (host_dir_read(&d, path, 0, 0) < 0) host_error_at((int)d.n, name[1] == 'm' ? "rb_dir_s_empty_p" : "dir_initialize", path);
      if (name[1] == 'm') {
        *dst = bool_value(d.n == 0);
      } else {
        roots[1] = new_ary_value(d.n + 2);
        if (name[0] == 'e') {
          roots[2] = new_str_value(".", 1);
          mrbbc_ary_push(&roots[1], &roots[2]);
          roots[2] = new_str_value("..", 2);
          mrbbc_ary_push(&roots[1], &roots[2]);
        }
        for (k = 0; k < d.n; k++) {
          roots[2] = new_str_value(d.sorted[k], (long)strlen(d.sorted[k]));
          mrbbc_ary_push(&roots[1], &roots[2]);
        }
        *dst = roots[1];
      }
      host_dir_free(&d);
    } else if (strcmp(name, "mkdir") == 0) {
      const char *path = host_string(&args[0], 1);
      int64_t mode = argc > 1 ? host_int_arg(&args[1]) : 0777;
      r = mrbbc_uv_mkdir(path, (int)mode);
      if (r < 0) host_error_at(r, "dir_s_mkdir", path);
      *dst = int_value(0);
    } else if (strcmp(name, "rmdir") == 0 || strcmp(name, "delete") == 0 || strcmp(name, "unlink") == 0) {
      const char *path = host_string(&args[0], 1);
      r = mrbbc_uv_rmdir(path);
      if (r < 0) host_error_at(r, "dir_s_rmdir", path);
      *dst = int_value(0);
    } else if (strcmp(name, "glob") == 0 || strcmp(name, "[]") == 0) {
      long i;
      roots[1] = new_ary_value(0);
      for (i = 0; i < argc; i++) dir_glob(&roots[1], &args[i]);
      *dst = roots[1];
    } else {
      no_method(name, recv);
    }
  } else if (strcmp(cls, "FileUtils") == 0) {
    const MV *items;
    long n, i;
    int r;
    if (strcmp(name, "pwd") == 0 || strcmp(name, "getwd") == 0) {
      Buf b = BUF_INIT;
      host_cwd(&b);
      *dst = new_str_value(b.p, (long)b.n);
      buf_release(&b);
    } else if (strcmp(name, "mv") == 0 || strcmp(name, "move") == 0 || strcmp(name, "cp") == 0 || strcmp(name, "copy") == 0) {
      Buf to = BUF_INIT;
      const char *from;
      if (tag_of(&args[0]) == MRBBC_ARY) mrbbc_raise("NotImplementedError", "FileUtils.mv and cp of a list are not lowered yet");
      from = host_string(&args[0], 1);
      host_dest(&to, from, host_string(&args[1], 1));
      if (name[0] == 'm') {
        r = mrbbc_uv_rename(from, to.p);
        if (r < 0) {
          Buf b = BUF_INIT;
          if (strcmp(mrbbc_uv_error_name(r), "EXDEV") == 0)
            mrbbc_raise("NotImplementedError", "FileUtils.mv across file systems is not lowered yet");
          buf_char(&b, '(');
          buf_str(&b, from);
          buf_str(&b, ", ");
          buf_str(&b, to.p);
          buf_char(&b, ')');
          buf_char(&b, '\0');
          host_error_at(r, "rb_file_s_rename", b.p);
        }
        *dst = int_value(0);
      } else {
        long long size;
        int kind;
        r = mrbbc_uv_stat(from, 1, &size, &kind);
        if (r == 0 && kind == MRBBC_UV_DIR) mrbbc_raise("NotImplementedError", "FileUtils.cp of a directory is not lowered yet");
        if (r < 0) host_error_at(r, "rb_sysopen", from);
        r = mrbbc_uv_copyfile(from, to.p);
        if (r < 0) host_error_at(r, "rb_sysopen", to.p);
        *dst = nil_value();
      }
      buf_release(&to);
    } else {
      n = host_path_list(&args[0], &items);
      for (i = 0; i < n; i++) {
        const char *path = str_of(&items[i])->p;
        if (strcmp(name, "mkdir_p") == 0 || strcmp(name, "makedirs") == 0 || strcmp(name, "mkpath") == 0) {
          host_mkdir_p(path);
        } else if (strcmp(name, "rm_rf") == 0 || strcmp(name, "rmtree") == 0 || strcmp(name, "rm_r") == 0) {
          host_remove_tree(path, strcmp(name, "rm_r") != 0);
        } else if (strcmp(name, "rm_f") == 0 || strcmp(name, "rm") == 0 || strcmp(name, "remove") == 0) {
          r = mrbbc_uv_unlink(path);
          if (r < 0 && strcmp(name, "rm_f") != 0) host_error_at(r, "apply2files", path);
        } else if (strcmp(name, "mkdir") == 0) {
          r = mrbbc_uv_mkdir(path, 0777);
          if (r < 0) host_error_at(r, "dir_s_mkdir", path);
        } else if (strcmp(name, "touch") == 0) {
          int fd = mrbbc_uv_open_flags(path, mrbbc_uv_mode_flags('a', 0), 0666);
          if (fd < 0) host_error_at(fd, "rb_sysopen", path);
          mrbbc_uv_close(fd);
          r = mrbbc_uv_touch_now(path);
          if (r < 0) host_error_at(r, "rb_file_s_utime", path);
        } else {
          no_method(name, recv);
        }
      }
      host_list_value(dst, &args[0]);
    }
#else
  } else if (strcmp(cls, "Dir") == 0 || strcmp(cls, "FileUtils") == 0) {
    mrbbc_raise("NotImplementedError", "host I/O requires the libuv runtime (MRBBC_LIBUV=1)");
#endif
  } else {
    no_method(name, recv);
  }
  mrbbc_gc_leave(&frame);
}

/* Bytes to the standard stream fd (1 or 2). Kernel#puts and print write through stdio (stdout, buffered); a write of
 * $stdout goes after what they left in the buffer, so the output keeps the order of the calls. With libuv the bytes go
 * through it (host_put_bytes); without, through stdio. */
static void stream_put(int fd, const char *p, long len) {
#if MRBBC_LIBUV
  host_put_bytes(fd, p, len);
#else
  if (fd == 2) fflush(stdout);
  fwrite(p, 1, (size_t)len, fd == 1 ? stdout : stderr);
  if (fd == 2) fflush(stderr);
#endif
}

/* A method of a standard stream (fd 1 or 2; $stdin's read needs libuv): IO's write (each argument's to_s; the count of
 * bytes), print (the same; nil), puts (Kernel#puts's lines: puts_value; nil), << (one argument's to_s; the stream) and flush
 * (the stream). An argument whose to_s is the program's may unwind (an exception), and then nothing more is written. */
static void stream_send(MV *dst, int fd, MV *argv, long argc, const char *name) {
  long i, total = 0;
  if (fd == 0) {
    if (strcmp(name, "write") == 0 || strcmp(name, "print") == 0 || strcmp(name, "puts") == 0 || strcmp(name, "<<") == 0)
      mrbbc_raise("IOError", "not opened for writing");
  }
  if (strcmp(name, "flush") == 0 && argc == 0) {
    if (fd == 1) fflush(stdout);
    *dst = argv[0];
  } else if (strcmp(name, "binmode") == 0 && argc == 0) {
    *dst = argv[0];
  } else if (strcmp(name, "sync=") == 0 && argc == 1) {
    if (fd == 1) fflush(stdout);
    else if (fd == 2) fflush(stderr);
    *dst = argv[1];
  } else if (strcmp(name, "fileno") == 0 && argc == 0) {
    *dst = int_value(fd);
  } else if (strcmp(name, "flock") == 0 || strcmp(name, "fsync") == 0 || strcmp(name, "chmod") == 0 ||
             strcmp(name, "readline") == 0) {
    char msg[96];
    snprintf(msg, sizeof msg, "%s of a standard stream is not lowered yet", name);
    mrbbc_raise("NotImplementedError", msg);
  } else if (strcmp(name, "puts") == 0) {
    Buf b = BUF_INIT;
    for (i = 1; i <= argc; i++) {
      if (!puts_value(&b, &argv[i])) {
        buf_release(&b);
        mrbbc_raise("NotImplementedError", "puts of this value is not lowered yet");
      }
    }
    if (argc == 0) buf_char(&b, '\n');
    stream_put(fd, b.p, (long)b.n);
    buf_release(&b);
    *dst = nil_value();
  } else if (strcmp(name, "write") == 0 || strcmp(name, "print") == 0 || (strcmp(name, "<<") == 0 && argc == 1)) {
    MV roots[2];
    MrbbcGCFrame frame;
    mrbbc_gc_enter(&frame, roots, 2);
    roots[0] = argv[0];
    for (i = 1; i <= argc; i++) {
      roots[1] = to_s_string(&argv[i]);
      if (mrbbc_unwinding()) {
        mrbbc_gc_leave(&frame);
        return;
      }
      stream_put(fd, str_of(&roots[1])->p, str_of(&roots[1])->len);
      total += str_of(&roots[1])->len;
    }
    *dst = name[0] == 'w' ? int_value(total) : name[0] == 'p' ? nil_value() : roots[0];
    mrbbc_gc_leave(&frame);
  } else {
    no_method(name, &argv[0]);
  }
}

/* IO#<< of a standard stream (mrbbc_append's receiver that is no String, Array or Integer): 1 when it wrote. */
static int stream_append(MV *dst, const MV *recv, const MV *value) {
  MV argv[2];
  int fd = host_stream_fd(recv);
  if (fd < 0) return 0;
  argv[0] = *recv;
  argv[1] = *value;
  stream_send(dst, fd, argv, 1, "<<");
  return 1;
}

/* IO#close, IO#closed? and IO#rewind (no argument): a File.open's IO is closed (a read or a write after it is IOError; close
 * again is nil, as CRuby's), or a reading one's content is all there to read again (rewind gives 0; a writing one's is not
 * lowered); a standard stream is never closed (closing or rewinding one is not lowered), and any other receiver has none
 * of them. */
static void host_close(MV *dst, const MV *io, const char *name) {
  int closing = strcmp(name, "close") == 0;
  if (host_stream_fd(io) >= 0) {
    if (strcmp(name, "closed?") != 0) {
      char msg[96];
      snprintf(msg, sizeof msg, "%s of a standard stream is not lowered yet", name);
      mrbbc_raise("NotImplementedError", msg);
    }
    *dst = bool_value(0);
    return;
  }
  if (tag_of(io) != MRBBC_OBJ || !ivar_defined(io, "file_data")) no_method(name, io);
  if (strcmp(name, "rewind") == 0) {
    MV state;
    mrbbc_getiv(&state, io, "file_closed");
    if (tag_of(&state) == MRBBC_TRUE) mrbbc_raise("IOError", "closed stream");
    if (!ivar_defined(io, "file_whole")) mrbbc_raise("NotImplementedError", "rewind of a writing File is not lowered yet");
    mrbbc_getiv(&state, io, "file_whole");
    mrbbc_setiv(io, "file_data", &state);
    *dst = int_value(0);
  } else if (closing) {
    MV closed = bool_value(1);
    mrbbc_setiv(io, "file_closed", &closed);
    *dst = nil_value();
  } else {
    MV closed;
    mrbbc_getiv(&closed, io, "file_closed");
    *dst = bool_value(tag_of(&closed) == MRBBC_TRUE);
  }
}

void mrbbc_host_send(MV *dst, MV *argv, long argc, const char *name) {
  int fd = host_stream_fd(&argv[0]);
#if MRBBC_LIBUV
  if (tag_of(&argv[0]) == MRBBC_OBJ && ivar_defined(&argv[0], "file_fd")) {
    fd_file_send(dst, argv, argc, name);
    return;
  }
#endif
  if (argc == 0 && (strcmp(name, "close") == 0 || strcmp(name, "closed?") == 0 || strcmp(name, "rewind") == 0)) {
    host_close(dst, &argv[0], name);
    return;
  }
  if (fd >= 0 && strcmp(name, "read") != 0) {
    stream_send(dst, fd, argv, argc, name);
    return;
  }
  {
#if MRBBC_LIBUV
  MV roots[3];
  MrbbcGCFrame frame;
  int i;
  const MV *recv = &argv[0], *args = &argv[1];
  const char *cls = tag_of(recv) == MRBBC_CLS ? cls_of(recv)->name : "";
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  for (i = 0; i < argc && i < 2; i++) roots[i + 1] = args[i];
  if (strcmp(cls, "File") == 0 || strcmp(cls, "Dir") == 0 || strcmp(cls, "IO") == 0) {
    const char *path;
    /* read, binread, write and binwrite are IO's class methods, which File inherits: IO.read(path) is File.read(path) */
    int is_file = strcmp(cls, "Dir") != 0;
    int bin = strcmp(name, "binread") == 0 || strcmp(name, "binwrite") == 0;
    if (strcmp(cls, "IO") == 0 && strcmp(name, "read") != 0 && strcmp(name, "write") != 0 && !bin) no_method(name, &roots[0]);
    if (argc < 1) mrbbc_raise("NotImplementedError", "this host call form is not lowered yet");
    path = host_string(&roots[1], 1);
    if (is_file && (strcmp(name, "read") == 0 || strcmp(name, "binread") == 0) && argc == 1) {
      fd = mrbbc_uv_open(path, 0);
      if (fd < 0) host_open_error(fd, path);
      host_read(dst, fd, 1);
      if (bin) str_of(dst)->enc = MRBBC_ENC_BINARY; /* binread's String is ASCII-8BIT */
    } else if (is_file && (strcmp(name, "write") == 0 || strcmp(name, "binwrite") == 0) && argc == 2) {
      host_string(&roots[2], 0); /* validate before opening/truncating the destination */
      fd = mrbbc_uv_open(path, 1);
      if (fd < 0) host_open_error(fd, path);
      host_write(dst, fd, &roots[2], 1);
    } else if (argc == 1 && strcmp(cls, "IO") != 0 && (strcmp(name, "exist?") == 0 ||
               (is_file && (strcmp(name, "file?") == 0 || strcmp(name, "directory?") == 0 || strcmp(name, "executable?") == 0 ||
                            strcmp(name, "readable?") == 0)))) {
      *dst = bool_value(mrbbc_uv_test(path, is_file ? name : "directory?"));
    } else no_method(name, &roots[0]);
  } else if (tag_of(&roots[0]) == MRBBC_OBJ && ivar_defined(&roots[0], "file_data")) {
    host_file_read(dst, &roots[0], &roots[1], name, argc);
  } else {
    int fd = host_stream_fd(&roots[0]);
    if (fd < 0) no_method(name, &roots[0]);
    if (argc != 0) mrbbc_raise("NotImplementedError", "this IO call form is not lowered yet");
    if (fd != 0) mrbbc_raise("IOError", "not opened for reading");
    host_read(dst, fd, 0);
  }
  mrbbc_gc_leave(&frame);
#else
  /* the standard streams' methods are above; anything else (File, IO.read, $stdin.read) needs the host */
  if (fd < 0 && !(tag_of(&argv[0]) == MRBBC_CLS || (tag_of(&argv[0]) == MRBBC_OBJ && ivar_defined(&argv[0], "file_data"))))
    no_method(name, &argv[0]);
  (void)dst; (void)argc;
  mrbbc_raise("NotImplementedError", "host I/O requires the libuv runtime (MRBBC_LIBUV=1)");
#endif
  }
}

/* ---- Child processes ----
 * Kernel#` (backticks and %x()), Kernel#system and Kernel#spawn, Process.wait/wait2/waitpid/last_status/pid and
 * Open3.capture2/capture2e/capture3 run on the libuv runtime (mrbbc_uv_child_*: uv_spawn, its pipes read on libuv's default
 * loop until the child exits). A Process::Status is an instance of Process::Status with the child's pid and its wait status
 * (ivars status_pid and status_raw: the exit code in bits 8..15, or the signal in bits 0..6). $? (mrbbc_child_status) is
 * the status of the last child that backticks, system or a wait took, as CRuby's (Open3 does not set it: CRuby's waits in
 * a thread of its own); it is nil before the first one, and always without the host. */
static int status_obj(const MV *v) {
  return tag_of(v) == MRBBC_OBJ && strcmp(obj_of(v)->cls->name, "Process::Status") == 0 && ivar_defined(v, "status_raw");
}

static int64_t status_raw(const MV *v) {
  MV r = nil_value();
  mrbbc_getiv(&r, v, "status_raw");
  return int_of(&r);
}

static int64_t status_pid(const MV *v) {
  MV r = nil_value();
  mrbbc_getiv(&r, v, "status_pid");
  return int_of(&r);
}

/* CRuby's pst_message ("pid 12 exit 3", "pid 12 SIGKILL (signal 9)"), inside "#<Process::Status: ...>" for inspect */
static void status_text(Buf *b, const MV *v, int inspect) {
  char h[96];
  int64_t raw = status_raw(v);
  const char *sig = NULL;
  if (inspect) buf_str(b, "#<Process::Status: ");
  snprintf(h, sizeof h, "pid %lld", (long long)status_pid(v));
  buf_str(b, h);
  if ((raw & 0x7f) == 0) {
    snprintf(h, sizeof h, " exit %d", (int)((raw >> 8) & 0xff));
  } else {
#if MRBBC_LIBUV
    sig = mrbbc_uv_signal_name((int)(raw & 0x7f));
#endif
    if (sig != NULL) snprintf(h, sizeof h, " SIG%s (signal %d)", sig, (int)(raw & 0x7f));
    else snprintf(h, sizeof h, " signal %d", (int)(raw & 0x7f));
  }
  buf_str(b, h);
  if (raw & 0x80) buf_str(b, " (core dumped)");
  if (inspect) buf_char(b, '>');
}

/* $? and Process.last_status */
void mrbbc_child_status(MV *dst) { *dst = child_status_v; }

#if MRBBC_LIBUV
static void status_new(MV *dst, int pid, int raw) {
  MV roots[1], v;
  MrbbcGCFrame frame;
  MObj *o;
  mrbbc_gc_enter(&frame, roots, 1);
  o = gc_alloc(GC_OBJ, sizeof *o);
  o->cls = host_class("Process::Status");
  o->ivars = NULL;
  o->sdefs = NULL;
  set_obj(&roots[0], MRBBC_OBJ, o);
  v = int_value(pid);
  mrbbc_setiv(&roots[0], "status_pid", &v);
  v = int_value(raw);
  mrbbc_setiv(&roots[0], "status_raw", &v);
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

static int child_truthy(const MV *v);

/* A command of system, spawn, backticks or Open3: the program, its argv and environment, and the options (keywords) */
typedef struct {
  MrbbcUvChildOpts o;
  char *shell[4];      /* sh -c CMD */
  char **words;        /* the malloc'd words of a command line run without the shell */
  char **env;          /* mrbbc_uv_env_merge's */
  const char *name;    /* the program's name in an Errno message */
  int exception;       /* system's exception: true */
  int binmode;         /* Open3's binmode: true */
  int has_stdin;       /* Open3's stdin_data: */
  const MV *stdin_data;
} ChildCmd;

static void child_free(ChildCmd *cc) {
  mrbbc_uv_env_free(cc->env);
  if (cc->words != NULL) {
    long i;
    for (i = 0; cc->words[i] != NULL; i++) free(cc->words[i]);
    free(cc->words);
  }
  if (cc->o.args != NULL && cc->o.args != cc->shell && cc->o.args != cc->words) free(cc->o.args);
}

static const char *child_string(const MV *v) {
  char msg[200];
  if (tag_of(v) != MRBBC_STR) {
    snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(v));
    mrbbc_raise("TypeError", msg);
  }
  if (memchr(str_of(v)->p, '\0', (size_t)str_of(v)->len) != NULL) mrbbc_raise("ArgumentError", "string contains null byte");
  return str_of(v)->p;
}

/* Errno of a child that could not be started: "No such file or directory - nosuchcmd" */
static void child_error(int code, const char *name) {
  char cls[96], message[4096];
  snprintf(cls, sizeof cls, "Errno::%s", mrbbc_uv_error_name(code));
  snprintf(message, sizeof message, "%s - %s", host_errno_text(code), name);
  host_class(cls);
  mrbbc_raise(cls, message);
}

/* The command of args[0..n): an environment Hash first, then one command line (through /bin/sh -c when it has the shell's
 * metacharacters: mrbbc_uv_needs_shell), or a program (a String, or [program, argv0]) and its arguments. The keywords
 * (kwh, or NULL) are chdir: and unsetenv_others:, system's exception: (open3 1: Open3's stdin_data: and binmode:); any
 * other is NotImplementedError. Everything that can raise runs before the first malloc; on return cc owns what child_free
 * frees. Returns 0, or -ENOENT (UV_ENOENT) for a command line with no word (CRuby's exec of nothing). */
static int child_cmd(ChildCmd *cc, const MV *args, long n, const MV *kwh, int open3, const char *who) {
  long i, first = 0, k, nenv = 0;
  char msg[200];
  int unsetenv = 0;
  memset(cc, 0, sizeof *cc);
  cc->o.in_mode = cc->o.out_mode = cc->o.err_mode = MRBBC_UV_INHERIT;
  if (kwh != NULL && tag_of(kwh) == MRBBC_HASH) {
    const MHash *h = hash_of(kwh);
    for (i = 0; i < h->len; i++) {
      const MV *key = &h->keys[i], *val = &h->vals[i];
      const char *kn = tag_of(key) == MRBBC_SYM ? sym_of(key) : "";
      if (strcmp(kn, "chdir") == 0) cc->o.cwd = child_string(val);
      else if (strcmp(kn, "unsetenv_others") == 0) unsetenv = child_truthy(val);
      else if (!open3 && strcmp(kn, "exception") == 0 && strcmp(who, "system") == 0) cc->exception = child_truthy(val);
      else if (open3 && strcmp(kn, "stdin_data") == 0) {
        cc->has_stdin = 1;
        cc->stdin_data = val;
        if (tag_of(val) != MRBBC_NIL) child_string(val);
      } else if (open3 && strcmp(kn, "binmode") == 0) cc->binmode = child_truthy(val);
      else {
        Buf b = BUF_INIT;
        inspect_value(&b, key);
        snprintf(msg, sizeof msg, "%s option %.*s is not lowered yet", who, (int)(b.n < 120 ? b.n : 120), b.p ? b.p : "");
        buf_release(&b);
        mrbbc_raise("NotImplementedError", msg);
      }
    }
  }
  if (n > 0 && tag_of(&args[0]) == MRBBC_HASH) {
    const MHash *h = hash_of(&args[0]);
    for (i = 0; i < h->len; i++) {
      child_string(&h->keys[i]);
      if (tag_of(&h->vals[i]) != MRBBC_NIL) child_string(&h->vals[i]);
    }
    nenv = h->len;
    first = 1;
  }
  if (n - first < 1) {
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1+)", n - first);
    mrbbc_raise("ArgumentError", msg);
  }
  if (tag_of(&args[first]) == MRBBC_ARY) {
    const MAry *a = ary_of(&args[first]);
    if (a->len != 2) mrbbc_raise("ArgumentError", "wrong first argument");
    child_string(&a->items[0]);
    child_string(&a->items[1]);
  } else child_string(&args[first]);
  for (i = first + 1; i < n; i++) child_string(&args[i]);
  /* nothing raises below */
  if (nenv > 0 || unsetenv) {
    const MHash *h = nenv > 0 ? hash_of(&args[0]) : NULL;
    char **names = calloc((size_t)nenv + 1, sizeof *names), **values = calloc((size_t)nenv + 1, sizeof *values);
    for (k = 0; names != NULL && values != NULL && k < nenv; k++) {
      names[k] = str_of(&h->keys[k])->p;
      values[k] = tag_of(&h->vals[k]) == MRBBC_NIL ? NULL : str_of(&h->vals[k])->p;
    }
    if (names != NULL && values != NULL) cc->env = mrbbc_uv_env_merge(names, values, nenv, unsetenv);
    free(names);
    free(values);
    cc->o.env = cc->env;
  }
  if (n - first == 1 && tag_of(&args[first]) == MRBBC_STR) {
    const char *line = str_of(&args[first])->p;
    if (mrbbc_uv_needs_shell(line)) {
      cc->shell[0] = (char *)"sh";
      cc->shell[1] = (char *)"-c";
      cc->shell[2] = (char *)line;
      cc->shell[3] = NULL;
      cc->o.file = "/bin/sh";
      cc->o.args = cc->shell;
      cc->name = line;
      return 0;
    } else {
      /* the words at spaces and tabs */
      long count = 0, w = 0;
      const char *p = line;
      while (*p != '\0') {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0') break;
        count++;
        while (*p != '\0' && *p != ' ' && *p != '\t') p++;
      }
      cc->name = line;
      if (count == 0) return -ENOENT; /* libuv's UV_ENOENT on a POSIX host */
      cc->words = calloc((size_t)count + 1, sizeof *cc->words);
      if (cc->words == NULL) return -ENOMEM;
      for (p = line; w < count;) {
        const char *start;
        while (*p == ' ' || *p == '\t') p++;
        start = p;
        while (*p != '\0' && *p != ' ' && *p != '\t') p++;
        cc->words[w] = malloc((size_t)(p - start) + 1);
        if (cc->words[w] == NULL) return -ENOMEM;
        memcpy(cc->words[w], start, (size_t)(p - start));
        cc->words[w][p - start] = '\0';
        w++;
      }
      cc->o.file = cc->words[0];
      cc->o.args = cc->words;
      cc->name = cc->words[0];
      return 0;
    }
  }
  cc->o.args = calloc((size_t)(n - first) + 1, sizeof *cc->o.args);
  if (cc->o.args == NULL) return -ENOMEM;
  if (tag_of(&args[first]) == MRBBC_ARY) {
    cc->o.file = str_of(&ary_of(&args[first])->items[0])->p;
    cc->o.args[0] = str_of(&ary_of(&args[first])->items[1])->p;
  } else {
    cc->o.file = str_of(&args[first])->p;
    cc->o.args[0] = str_of(&args[first])->p;
  }
  for (i = first + 1; i < n; i++) cc->o.args[i - first] = str_of(&args[i])->p;
  cc->name = cc->o.file;
  return 0;
}

/* system's RuntimeError of exception: true ("Command failed with exit 1: false"); cc is freed first */
static void child_failed(const MV *status, ChildCmd *cc) {
  Buf b = BUF_INIT, t = BUF_INIT;
  char msg[4096];
  const char *mid;
  long i;
  status_text(&t, status, 0);
  mid = t.p != NULL ? strchr(t.p + 4, ' ') : NULL; /* past "pid N" */
  buf_str(&b, "Command failed with");
  if (mid != NULL) buf_str(&b, mid);
  buf_str(&b, ": ");
  if (cc->o.args == cc->shell) buf_str(&b, cc->shell[2]);
  else {
    for (i = 0; cc->o.args[i] != NULL; i++) {
      if (i > 0) buf_char(&b, ' ');
      buf_str(&b, cc->o.args[i]);
    }
  }
  snprintf(msg, sizeof msg, "%.*s", (int)b.n, b.p ? b.p : "");
  buf_release(&b);
  buf_release(&t);
  child_free(cc);
  mrbbc_raise("RuntimeError", msg);
}

static int child_truthy(const MV *v) { return tag_of(v) != MRBBC_NIL && tag_of(v) != MRBBC_FALSE; }

static int child_flush(void) {
  fflush(stdout);
  fflush(stderr);
  return 0;
}

static void kernel_child(MV *dst, const MV *args, long n, const MV *kwh, const char *name) {
  ChildCmd cc;
  MrbbcUvCapture cap;
  int pid = 0, raw = 0, err, which = name[0] == '`' ? 0 : name[1] == 'y' ? 1 : 2; /* `, system, spawn */
  MV roots[2];
  MrbbcGCFrame frame;
  if (which == 0 && n != 1) {
    char msg[96];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1)", n);
    mrbbc_raise("ArgumentError", msg);
  }
  if (which == 0) child_string(&args[0]);
  err = child_cmd(&cc, args, n, kwh, 0, which == 2 ? "spawn" : "system");
  if (which == 0) cc.o.out_mode = MRBBC_UV_CAPTURE;
  child_flush();
  if (err == 0) {
    if (which == 2) err = mrbbc_uv_child_spawn(&cc.o, &pid);
    else err = mrbbc_uv_child_run(&cc.o, &cap, &pid, &raw);
  }
  mrbbc_gc_enter(&frame, roots, 2);
  if (err != 0) {
    char name_copy[2048];
    int raise_it = which != 1 || cc.exception;
    snprintf(name_copy, sizeof name_copy, "%s", cc.name != NULL ? cc.name : "");
    child_free(&cc);
    /* CRuby's child exits 127 when its exec fails; libuv reaps that child itself, without telling its pid */
    status_new(&child_status_v, 0, 127 << 8);
    mrbbc_gc_leave(&frame);
    if (raise_it) child_error(err, name_copy);
    *dst = nil_value();
    return;
  }
  if (which == 2) {
    child_free(&cc);
    mrbbc_gc_leave(&frame);
    *dst = int_value(pid);
    return;
  }
  if (which == 0) {
    roots[0] = new_str_value(cap.out != NULL ? cap.out : "", (long)cap.out_len);
    free(cap.out);
    free(cap.err);
  }
  status_new(&roots[1], pid, raw);
  child_status_v = roots[1];
  if (which == 0) *dst = roots[0];
  else if ((raw & 0x7f) == 0 && (raw >> 8) == 0) *dst = bool_value(1);
  else if (cc.exception) child_failed(&roots[1], &cc);
  else *dst = bool_value(0);
  child_free(&cc);
  mrbbc_gc_leave(&frame);
}

/* Open3.capture2 ([stdout, status]), capture2e ([stdout and stderr, status]) and capture3 ([stdout, stderr, status]): the
 * child's input is stdin_data (or nothing), and $? is not set */
static void open3_capture(MV *dst, const MV *args, long n, const MV *kwh, const char *name) {
  ChildCmd cc;
  MrbbcUvCapture cap;
  int pid = 0, raw = 0, err, three = strcmp(name, "capture3") == 0, merged = strcmp(name, "capture2e") == 0;
  MV roots[4];
  MrbbcGCFrame frame;
  unsigned char enc;
  err = child_cmd(&cc, args, n, kwh, 1, name);
  cc.o.in_mode = MRBBC_UV_FEED;
  if (cc.has_stdin && tag_of(cc.stdin_data) == MRBBC_STR) {
    cc.o.in_data = str_of(cc.stdin_data)->p;
    cc.o.in_len = (size_t)str_of(cc.stdin_data)->len;
  }
  cc.o.out_mode = MRBBC_UV_CAPTURE;
  cc.o.err_mode = three ? MRBBC_UV_CAPTURE : merged ? MRBBC_UV_TO_OUT : MRBBC_UV_INHERIT;
  enc = cc.binmode ? MRBBC_ENC_BINARY : MRBBC_ENC_UTF8;
  child_flush();
  if (err == 0) err = mrbbc_uv_child_run(&cc.o, &cap, &pid, &raw);
  if (err != 0) {
    char name_copy[2048];
    snprintf(name_copy, sizeof name_copy, "%s", cc.name != NULL ? cc.name : "");
    child_free(&cc);
    child_error(err, name_copy);
  }
  child_free(&cc);
  mrbbc_gc_enter(&frame, roots, 4);
  roots[0] = new_str_enc(enc, cap.out != NULL ? cap.out : "", (long)cap.out_len);
  free(cap.out);
  if (three) roots[1] = new_str_enc(enc, cap.err != NULL ? cap.err : "", (long)cap.err_len);
  free(cap.err);
  status_new(&roots[2], pid, raw);
  roots[3] = new_ary_value(3);
  mrbbc_ary_push(&roots[3], &roots[0]);
  if (three) mrbbc_ary_push(&roots[3], &roots[1]);
  mrbbc_ary_push(&roots[3], &roots[2]);
  *dst = roots[3];
  mrbbc_gc_leave(&frame);
}

/* Process.wait, waitpid and wait2 ([pid, status]) of a child that spawn started: pid -1 (or none) is any; the flags are 0
 * or Process::WNOHANG (nil while the child runs). No such child is Errno::ECHILD. */
static void process_wait(MV *dst, const MV *args, long n, int pair) {
  int64_t pid = -1, flags = 0;
  int done = 0, raw = 0, r;
  MV roots[2];
  MrbbcGCFrame frame;
  if (n > 2) {
    char msg[96];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0..2)", n);
    mrbbc_raise("ArgumentError", msg);
  }
  if (n >= 1) pid = mrbbc_int_require(&args[0]);
  if (n >= 2 && tag_of(&args[1]) != MRBBC_NIL) flags = mrbbc_int_require(&args[1]);
  if (pid == 0 || pid < -1) mrbbc_raise("NotImplementedError", "Process.wait of a process group is not lowered yet");
  if ((flags & ~(int64_t)1) != 0) mrbbc_raise("NotImplementedError", "Process.wait flags other than WNOHANG are not lowered yet");
  r = mrbbc_uv_child_wait((int)pid, (int)flags, &done, &raw);
  if (r != 0) {
    host_class("Errno::ECHILD");
    mrbbc_raise("Errno::ECHILD", "No child processes");
  }
  if (done == 0) {
    child_status_v = nil_value();
    *dst = nil_value();
    return;
  }
  mrbbc_gc_enter(&frame, roots, 2);
  status_new(&roots[0], done, raw);
  child_status_v = roots[0];
  if (pair) {
    MV p = int_value(done);
    roots[1] = new_ary_value(2);
    mrbbc_ary_push(&roots[1], &p);
    mrbbc_ary_push(&roots[1], &roots[0]);
    *dst = roots[1];
  } else *dst = int_value(done);
  mrbbc_gc_leave(&frame);
}
#endif

/* The child process calls by name (the lowering's mrbbc_process_send): argv is the receiver then argc arguments, and the
 * keyword hash after them when kw is 1. Kernel's ` (one String), system and spawn (self calls: the receiver is not looked
 * at), Process's pid, last_status, wait, waitpid, wait2 and spawn, Open3's capture2, capture2e and capture3, and a
 * Process::Status's success?, exitstatus, exited?, signaled?, termsig, stopped?, stopsig, coredump? and pid. Without the
 * host a Process::Status is never made, and the rest is NotImplementedError. */
void mrbbc_process_send(MV *dst, const MV *argv, long argc, long kw, const char *name) {
  const MV *recv = &argv[0], *kwh = kw ? &argv[argc + 1] : NULL;
  char msg[160];
  int kernel = strcmp(name, "`") == 0 || strcmp(name, "system") == 0 || strcmp(name, "spawn") == 0; /* Process.spawn too */
  if (status_obj(recv) && argc == 0 && kw == 0) {
    int64_t raw = status_raw(recv);
    int exited = (raw & 0x7f) == 0, signaled = !exited && (raw & 0x7f) != 0x7f;
    if (strcmp(name, "success?") == 0) *dst = exited ? bool_value(((raw >> 8) & 0xff) == 0) : nil_value();
    else if (strcmp(name, "exitstatus") == 0) *dst = exited ? int_value((raw >> 8) & 0xff) : nil_value();
    else if (strcmp(name, "exited?") == 0) *dst = bool_value(exited);
    else if (strcmp(name, "signaled?") == 0) *dst = bool_value(signaled);
    else if (strcmp(name, "termsig") == 0) *dst = signaled ? int_value(raw & 0x7f) : nil_value();
    else if (strcmp(name, "stopped?") == 0) *dst = bool_value(0);
    else if (strcmp(name, "stopsig") == 0) *dst = nil_value();
    else if (strcmp(name, "coredump?") == 0) *dst = bool_value((raw & 0x80) != 0);
    else if (strcmp(name, "pid") == 0) *dst = int_value(status_pid(recv));
    else no_method(name, recv);
    return;
  }
  if (!kernel) {
    int process = tag_of(recv) == MRBBC_CLS && sys_is(recv, "Process");
    int open3 = tag_of(recv) == MRBBC_CLS && strcmp(cls_of(recv)->name, "Open3") == 0;
    if (!process && !open3) no_method(name, recv);
    if (process && strcmp(name, "last_status") == 0 && argc == 0 && kw == 0) {
      *dst = child_status_v;
      return;
    }
    if (process && strcmp(name, "pid") != 0 && strcmp(name, "wait") != 0 && strcmp(name, "waitpid") != 0 &&
        strcmp(name, "wait2") != 0)
      no_method(name, recv);
    if (open3 && strcmp(name, "capture2") != 0 && strcmp(name, "capture2e") != 0 && strcmp(name, "capture3") != 0)
      no_method(name, recv);
    if (kw != 0 && !open3) {
      snprintf(msg, sizeof msg, "%s with keyword arguments is not lowered yet", name);
      mrbbc_raise("NotImplementedError", msg);
    }
  }
#if MRBBC_LIBUV
  if (kernel) {
    kernel_child(dst, &argv[1], argc, kwh, name);
    return;
  }
  if (strcmp(name, "pid") == 0) {
    if (argc != 0) {
      snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0)", argc);
      mrbbc_raise("ArgumentError", msg);
    }
    *dst = int_value(mrbbc_uv_getpid());
    return;
  }
  if (strncmp(name, "capture", 7) == 0) {
    open3_capture(dst, &argv[1], argc, kwh, name);
    return;
  }
  process_wait(dst, &argv[1], argc, strcmp(name, "wait2") == 0);
#else
  (void)dst;
  (void)kwh;
  (void)msg;
  mrbbc_raise("NotImplementedError", "host I/O requires the libuv runtime (MRBBC_LIBUV=1)");
#endif
}

/* ---- the collector: mark and sweep (the design of lua54rt.c's collector) ----
 * Every heap object is allocated by gc_alloc (strings, arrays, hashes, argument vectors, instances, classes, method and
 * instance-variable records, boxed integers, closures) with a GCHdr, linked into one list. A collection marks from the
 * roots and then frees the unmarked objects together with the buffers they own (an array's items, a hash's keys and values,
 * a class's full name). The roots are:
 *   - precise (the default): the frames the lowered functions registered (mrbbc_gc_enter: every register and slot of the
 *     function), with each frame's pinned splat vector, and the values the helpers protect (gc_protect) while they hold a
 *     new value in a local across an allocation;
 *   - or, under MRBBC_GC_CONSERVATIVE, the C stack, from the collector's frame up to stack_base (the frame of mrbbc_run,
 *     under which the program runs), with the callee-saved registers spilled first. A stack word counts only when it is the
 *     address of an object in a set of the objects' addresses (a stale word can only keep an object one cycle longer);
 *   - class_registry: every class the program defines (a class is never garbage: the class table holds it), with its
 *     methods, instance variables and superclass;
 *   - Object (object_cls): Object's methods and its class instance variables;
 *   - owners: the class of each method number (its classes are in the registry; marked again for the record);
 *   - unwind_value: a pending return or break value, held until its home takes it;
 *   - inspecting: the arrays being inspected;
 *   - host_args and host_streams: the shared ARGV array and borrowed standard-stream objects;
 *   - entry_ret: the result slot of the entry, which the program writes when it returns.
 * The traversal follows each kind's fields: an array's items, a hash's keys and values, an argument vector's items, an
 * object's class and instance variables, an instance variable's value and next, a method's next, a class's methods,
 * instance variables, superclass and next; a closure's self. Symbols are interned names and immediates hold no pointer.
 * The threshold: a collection runs before an allocation once the bytes allocated since the last one would pass it. By default
 * it is max(2 * live, GC_MIN_THRESHOLD) with GC_MIN_THRESHOLD 4 MiB on a hosted Unix or Windows target, and max(live / 2,
 * 32 KiB) elsewhere (a microcontroller such as the Wio Terminal's, with 192 KiB of SRAM; -DMRBBC_GC_MIN_THRESHOLD=bytes and
 * -DMRBBC_GC_GROWTH_PERCENT=n set them). An object allocation that finds no memory collects and tries once more, and a
 * fiber's stack counts towards the threshold. MRBBC_GC_THRESHOLD=N in the environment forces it to N bytes, so 1 collects
 * before every allocation (the tests use it); mrbbc_gc_set_threshold does the same from the program. The collector is off until mrbbc_run
 * starts the entry, and again after it returns (the result is printed then, and nothing there can move or free it). */
#ifdef MRBBC_GC_MIN_THRESHOLD
#define GC_MIN_THRESHOLD ((size_t)(MRBBC_GC_MIN_THRESHOLD))
#elif defined(__unix__) || defined(__APPLE__) || defined(_WIN32)
#define GC_MIN_THRESHOLD ((size_t)16 << 20)
#else
#define GC_MIN_THRESHOLD ((size_t)32 << 10)
#endif
/* the threshold's growth with the live bytes: 3 * live on a hosted target, live / 2 elsewhere, where the heap is not much
 * more than the live data (-DMRBBC_GC_GROWTH_PERCENT=n sets it) */
#ifdef MRBBC_GC_GROWTH_PERCENT
#define GC_GROWTH_PERCENT ((size_t)(MRBBC_GC_GROWTH_PERCENT))
#elif defined(__unix__) || defined(__APPLE__) || defined(_WIN32)
#define GC_GROWTH_PERCENT ((size_t)300)
#else
#define GC_GROWTH_PERCENT ((size_t)50)
#endif
#define GC_TOMB ((void *)1)

static GCHdr *all_objects = NULL;
static long gc_count = 0;             /* the objects allocated and not yet swept */
static size_t gc_allocated = 0;       /* bytes allocated since the last collection */
static size_t gc_live = 0;            /* bytes that survived the last collection */
static size_t gc_peak = 0;            /* the most bytes of objects at once (MRBBC_GC_STATS) */
static size_t gc_total = 0;           /* every byte allocated (MRBBC_GC_STATS) */
static long gc_runs = 0;              /* the collections (MRBBC_GC_STATS) */
static size_t gc_threshold = GC_MIN_THRESHOLD;
static int gc_forced = 0;             /* the threshold is forced (MRBBC_GC_THRESHOLD, mrbbc_gc_set_threshold) */
static int gc_busy = 0;               /* a collection is running */
static void *stack_base = NULL;       /* the frame of mrbbc_run: the top of the C stack that the collector scans */
static MV *entry_ret = NULL;          /* the result slot of the entry, while the entry runs */

void mrbbc_gc_enter(MrbbcGCFrame *f, MV *frame, long n) {
  long k;
  for (k = 0; k < n; k++) frame[k] = nil_value();
  f->prev = gc_top;
  f->base = frame;
  f->n = n;
  f->pin = NULL;
  f->alias_owner = NULL;
  f->own = NULL;
  f->clo = NULL;
  f->error = f->saved_error = NULL;
  gc_top = f;
}

void mrbbc_method_enter(MrbbcGCFrame *f, MV *frame, long n, const MV *argv) {
  mrbbc_gc_enter(f, frame, n);
  mrbbc_method_frame(f);
  frame[0] = argv[0];
}

long mrbbc_method_enter_bind(MrbbcGCFrame *f, MV *frame, const MV *argv, long argc, long kw, long desc) {
  unsigned long ud = (unsigned long)desc;
  mrbbc_method_enter(f, frame, (long)(ud >> 22), argv);
  return mrbbc_bind(frame + 1, argv, argc, kw, (long)(ud & 0x3fffffUL));
}

void mrbbc_error_roots(MrbbcGCFrame *f, MrbbcCallError *error, MrbbcCallError *saved_error) {
  error->exception = saved_error->exception = nil_value();
  error->kind[0] = error->message[0] = '\0';
  saved_error->kind[0] = saved_error->message[0] = '\0';
  f->error = error;
  f->saved_error = saved_error;
}

MV *mrbbc_gc_enter_heap(MrbbcGCFrame *f, long n) {
  MV *fr = (MV *)mrbbc_frame_alloc(n);
  mrbbc_gc_enter(f, fr, n);
  f->own = fr;
  return fr;
}

void mrbbc_clo_own_top(const MV *blk) {
  Clo *c;
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("LocalJumpError", "unexpected yield");
  if (gc_top == NULL || gc_top->own == NULL) return;
  c = clo_of(blk);
  if (c->frame != gc_top->base) return;
  c->frame_o = gc_top->own;
  c->home_o = gc_top->own;
}

void mrbbc_blk_enter(const MV *blk) {
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("LocalJumpError", "unexpected yield");
  entering_clo = clo_of(blk);
}

MV *mrbbc_gc_enter_block(MrbbcGCFrame *f, long n) {
  MV *fr = mrbbc_gc_enter_heap(f, n);
  f->clo = entering_clo;
  entering_clo = NULL;
  return fr;
}

void mrbbc_clo_own_nested(const MV *blk, long nd) {
  MrbbcGCFrame *f = gc_top;
  Clo *run, *c;
  long k;
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("LocalJumpError", "unexpected yield");
  if (nd < 0 || nd + 1 > MRBBC_MAX_DEPTH) mrbbc_raise("ArgumentError", "a block's disp is out of range");
  if (f == NULL || f->own == NULL || f->clo == NULL) return;
  c = clo_of(blk);
  if (c->frame != f->base) return;
  run = (Clo *)f->clo;
  c->frame_o = f->own;
  c->home_o = run->home_o;
  c->disp_o[0] = run->frame_o;
  for (k = 0; k < nd; k++) c->disp_o[k + 1] = run->disp_o[k];
}

void mrbbc_gc_leave(MrbbcGCFrame *f) { gc_top = f->prev; }
void mrbbc_method_frame(MrbbcGCFrame *f) {
  if (f != NULL) f->alias_owner = pending_alias_owner;
  pending_alias_owner = NULL;
}

/* The method-level rescue of the lowering (mrbrt.h). The class of a recorded error is looked up by its name: a nested name
 * (A::B) by its full name, any other by the constant (a core class, or a class of the program). */
void mrbbc_rescue_class(MV *dst, MrbbcCallError *error) {
  if (tag_of(&error->exception) != MRBBC_NIL) {
    *dst = error->exception;
    return;
  }
  /* A kind with no class object (NameError, for one) gives nil, which no RESCUE matches: mruby's `@@x ||= v` is a
   * handler that takes every error, and must not fail on an error class the runtime does not have. */
  MV klass, msg;
  MObj *o;
  MClass *c = strstr(error->kind, "::") != NULL ? find_full(error->kind) : find_class(error->kind);
  if (c == NULL) c = core_class(error->kind);
  if (c == NULL) {
    *dst = nil_value();
    return;
  }
  set_obj(&klass, MRBBC_CLS, c);
  /* the exception is an object of its class; dst (a register, a root) holds it while the message is made */
  o = gc_alloc(GC_OBJ, sizeof *o);
  o->cls = cls_of(&klass);
  o->ivars = NULL;
  o->sdefs = NULL;
  set_obj(dst, MRBBC_OBJ, o);
  error->exception = *dst;
  /* The ivar exists before the message is made: setting a new ivar allocates, and the message must not be held
   * unrooted across that allocation. Storing into the existing ivar does not allocate. */
  msg = nil_value();
  mrbbc_setiv(dst, "mesg", &msg);
  mrbbc_str_new(&msg, error->message, (long)strlen(error->message));
  mrbbc_setiv(dst, "mesg", &msg);
}

void mrbbc_rescue_match(MV *dst, const MV *exc_class, const MV *klass) {
  int hit = 0;
  MClass *from = NULL;
  if (tag_of(exc_class) == MRBBC_OBJ) from = obj_of(exc_class)->cls;
  else if (tag_of(exc_class) == MRBBC_CLS) from = cls_of(exc_class);
  if (from != NULL && tag_of(klass) == MRBBC_CLS) {
    MClass *want = cls_of(klass), *c;
    for (c = from; c != NULL && !hit; c = c->super) hit = c == want;
    if (!hit && want->is_module) hit = has_ancestor(from, want);
  }
  mrbbc_set_bool(dst, hit);
}

/* The error is copied first: a raise writes the record it is given, which may be the record (the one of the enclosing protected
 * region, when a nested region's handler re-raises its error), and the copy must not overlap the write. */
void mrbbc_reraise(const MrbbcCallError *error) {
  MrbbcCallError copy;
  memcpy(&copy, error, sizeof copy);
  raise_record(copy.kind, copy.message, &copy.exception);
}

/* The ensure clause of the lowering (mrb_lower.cpp): EXCEPT loads true when the protected body raised (its error is in
 * rerr, which mrbbc_protect sets only then) and nil when the body completed; RAISEIF re-raises that error when it is set. */
void mrbbc_ensure_flag(MV *dst, const MrbbcCallError *error) {
  if (error->kind[0] != '\0') mrbbc_set_bool(dst, 1);
  else mrbbc_set_nil(dst);
}

void mrbbc_ensure_reraise(const MV *pending, const MrbbcCallError *error) {
  if (mrbbc_truthy_ptr(pending)) mrbbc_reraise(error);
}

void mrbbc_ensure_save(MV *flag, MV *root, MrbbcCallError *dst, const MrbbcCallError *src) {
  MrbbcCallError copy;
  memcpy(&copy, src, sizeof copy);
  *dst = copy;
  *root = copy.exception;
  mrbbc_set_bool(flag, 1);
}

/* The start of an ensure alone (the lowering pops the push on each edge that leaves the clause, as a rescue clause does): $! is the
 * pending error's exception while the clause runs with one (CRuby's $! in an ensure during an exception), and the $! the clause
 * started with otherwise. flag gets the same EXCEPT value as mrbbc_ensure_flag. */
void mrbbc_ensure_enter(MV *flag, MrbbcCallError *error) {
  errinfo_setup();
  if (error->kind[0] == '\0') {
    mrbbc_set_nil(flag);
    mrbbc_errinfo_push(&errinfo_cur);
    return;
  }
  mrbbc_rescue_class(flag, error);  /* flag is a register, so the exception is rooted while it is made */
  mrbbc_errinfo_push(flag);
  mrbbc_set_bool(flag, 1);
}

/* A rescue inside an ensure (mrb_lower.cpp): the rescue clause's region clears rerr when it starts, so the body's error is
 * copied aside first (EXCEPT) and copied back when no clause matched (RAISEIF). */
void mrbbc_copy_error(MrbbcCallError *dst, const MrbbcCallError *src) { *dst = *src; }

#if MRBBC_GC_CONSERVATIVE
/* The set of object addresses (the payloads): linear probing; a removed slot holds GC_TOMB. obj_used counts the slots that
 * are not NULL, removed ones included, and a rehash to a size for the live objects clears the removed ones. */
static void **obj_set = NULL;
static size_t obj_cap = 0, obj_used = 0;

static size_t set_hash(const void *p) { return (size_t)((uintptr_t)p >> 4) * (size_t)2654435761u; }

static int set_has(const void *p) {
  size_t mask, i;
  if (obj_cap == 0) return 0;
  mask = obj_cap - 1;
  for (i = set_hash(p) & mask;; i = (i + 1) & mask) {
    void *q = obj_set[i];
    if (q == NULL) return 0;
    if (q == p && q != GC_TOMB) return 1;  /* a removed slot is not a member, even for a word equal to its marker */
  }
}

static void set_insert_raw(void *p) {
  size_t mask = obj_cap - 1, i = set_hash(p) & mask;
  while (obj_set[i] != NULL && obj_set[i] != GC_TOMB) i = (i + 1) & mask;
  if (obj_set[i] == NULL) obj_used++;
  obj_set[i] = p;
}

static void set_rehash(size_t cap) {
  void **old = obj_set;
  size_t oldcap = obj_cap, i;
  obj_set = calloc(cap, sizeof(void *));
  if (obj_set == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  obj_cap = cap;
  obj_used = 0;
  for (i = 0; i < oldcap; i++) {
    if (old[i] != NULL && old[i] != GC_TOMB) set_insert_raw(old[i]);
  }
  free(old);
}

static void set_insert(void *p) {
  if ((obj_used + 1) * 2 > obj_cap) {
    size_t want = 256;
    while (want < (size_t)(gc_count + 1) * 4) want *= 2;
    set_rehash(want);
  }
  set_insert_raw(p);
}

static void set_remove(const void *p) {
  size_t mask, i;
  if (obj_cap == 0) return;
  mask = obj_cap - 1;
  for (i = set_hash(p) & mask;; i = (i + 1) & mask) {
    void *q = obj_set[i];
    if (q == NULL) return;
    if (q == p) {
      obj_set[i] = GC_TOMB;
      return;
    }
  }
}

#endif

/* Allocates an object of kind with size bytes, zeroed. A collection runs first when the threshold is passed. The object
 * is in the set before the caller fills it: the caller fills it before any other allocation. */
/* The collector's counts per kind: objects alive now, and objects ever allocated (mrbbc_gc_type_counts). */
#define GC_KIND_LIMIT 18
static size_t kind_live[GC_KIND_LIMIT], kind_allocs[GC_KIND_LIMIT];

RT_SHARED void *gc_alloc(uint8_t kind, size_t size) {
  size_t need = sizeof(GCHdr) + size;
  unsigned block;
  GCHdr *h;
  if (stack_base != NULL && !gc_busy && gc_allocated + need > gc_threshold) gc_collect();
  if (need > UINT32_MAX) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  h = raw_alloc(need, &block);
  if (h == NULL && stack_base != NULL && !gc_busy) {
    /* out of memory before the threshold (a small heap): collect here, where the threshold's collection would run */
    gc_collect();
    h = raw_alloc(need, &block);
  }
  if (h == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  memset(h, 0, need);
  h->block = (uint16_t)block;
  h->kind = kind;
  h->size = (uint32_t)size;
  h->next = all_objects;
  all_objects = h;
#if MRBBC_GC_CONSERVATIVE
  set_insert(h + 1);
#endif
  gc_count++;
  if (kind < GC_KIND_LIMIT) {
    kind_live[kind]++;
    kind_allocs[kind]++;
  }
  gc_allocated += need;
  gc_total += need;
  if (gc_live + gc_allocated > gc_peak) gc_peak = gc_live + gc_allocated;
  return h + 1;
}

/* A buffer that an object owns grew by n bytes: the object counts for them (and they count for the threshold). */
static void gc_grow(const void *p, size_t n) {
  HDR(p)->size += (uint32_t)n;
  gc_allocated += n;
  gc_total += n;
  if (gc_live + gc_allocated > gc_peak) gc_peak = gc_live + gc_allocated;
}

static void **gray = NULL;     /* the marked objects not yet traversed */
static size_t gray_n = 0, gray_cap = 0;

static void mark_obj(const void *p) {
#if MRBBC_GC_CONSERVATIVE
  if (p == NULL || !set_has(p) || HDR(p)->marked) return;
#else
  if (p == NULL || HDR(p)->marked) return;
#endif
  HDR(p)->marked = 1;
  if (gray_n == gray_cap) {
    gray_cap = gray_cap == 0 ? 256 : gray_cap * 2;
    gray = realloc(gray, gray_cap * sizeof(void *));
    if (gray == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  }
  gray[gray_n++] = (void *)p;
}

static void mark_value(const MV *v) {
#if MRBBC_VALUE != 16
  MRBBC_WORD w = v->w;
  if ((w & 3) != 0 || w <= MRBBC_W_TRUE) return;
  mark_obj((const void *)(uintptr_t)w);
#else
  switch (tag_of(v)) {
    case MRBBC_STR:
    case MRBBC_ARY:
    case MRBBC_HASH:
    case MRBBC_OBJ:
    case MRBBC_CLS:
    case MRBBC_BLK:
    case MRBBC_REGEXP:
    case MRBBC_MATCH:
    case MRBBC_FOREIGN:
    case MRBBC_RANGE:
    case MRBBC_CPX:
    case MRBBC_TIME:
    case MRBBC_BIG: mark_obj(ptr_of(v)); break;
    default: break;  /* nil, booleans, small integers, and symbols (their names are static) */
  }
#endif
}

/* The fields of one object, by its kind. */
static void traverse(const void *p) {
  switch (HDR(p)->kind) {
    case GC_RANGE: {
      const MRange *range = p;
      mark_value(&range->first);
      mark_value(&range->last);
      break;
    }
    case GC_CPX:
      mark_value(&((const MCpx *)p)->re);
      mark_value(&((const MCpx *)p)->im);
      break;
    case GC_ARY: {
      const MAry *a = p;
      long k;
      for (k = 0; k < a->len; k++) mark_value(&a->items[k]);
      break;
    }
    case GC_HASH: {
      const MHash *h = p;
      long k;
      mark_value(&h->dflt);
      mark_value(&h->dflt_val);
      for (k = 0; k < h->len; k++) {
        mark_value(&h->keys[k]);
        mark_value(&h->vals[k]);
      }
      break;
    }
    case GC_VEC: {
      const MV *items = p;
      size_t k, n = HDR(p)->size / sizeof(MV);
      for (k = 0; k < n; k++) mark_value(&items[k]);
      break;
    }
    case GC_OBJ: {
      const MObj *o = p;
      mark_obj(o->cls);
      mark_obj(o->ivars);
      mark_obj(o->sdefs);
      mark_obj(o->ext);
      break;
    }
    case GC_IVAR: {
      const MIvar *v = p;
      mark_value(&v->val);
      mark_obj(v->next);
      break;
    }
    case GC_DEF:
      if (((const MDef *)p)->has_proc) mark_value(&((const MDef *)p)->proc);
      mark_obj(((const MDef *)p)->dm_owner);
      mark_obj(((const MDef *)p)->next);
      break;
    case GC_CLS: {
      const MClass *c = p;
      const MConst *e;
      long k;
      mark_obj(c->defs);
      mark_obj(c->sdefs);
      mark_obj(c->ivars);
      mark_obj(c->super);
      mark_obj(c->next);
      for (e = c->consts; e != NULL; e = e->next) mark_value(&e->val);
      for (e = c->sconsts; e != NULL; e = e->next) mark_value(&e->val);
      for (k = 0; k < c->ninc; k++) mark_obj(c->incs[k]);
      for (k = 0; k < c->npre; k++) mark_obj(c->pres[k]);
      for (k = 0; k < c->next_; k++) mark_obj(c->exts[k]);
      break;
    }
    case GC_CLO: {
      const Clo *c = p;
      long k;
      mark_value(&c->self);
      mark_obj(c->frame_o);
      mark_obj(c->home_o);
      for (k = 0; k < MRBBC_MAX_DEPTH; k++) mark_obj(c->disp_o[k]);
      mark_obj(c->malias);
      mark_obj(c->mowner);
      if (c->mhas_proc) mark_value(&c->mproc);
      mark_obj(c->mdm_owner);
      break;
    }
    case GC_FOREIGN: {
      const MForeign *f = p;
      if (f->mark != NULL) f->mark(f->data);
      break;
    }
    case GC_MATCH: mark_value(&((const MMatch *)p)->str); break;
    default: break;  /* a string, a Regexp or a boxed integer: its bytes are all of it */
  }
}

static void propagate(void) {
  while (gray_n > 0) traverse(gray[--gray_n]);
}

#if MRBBC_GC_CONSERVATIVE
/* The scan reads every word of the stack, the padding between locals included: AddressSanitizer would flag those reads, so
 * the scan is not instrumented. Run under ASan with detect_stack_use_after_return=0: that mode moves the address-taken locals
 * of a frame off the C stack, where this scan cannot see them. */
#if defined(__has_attribute)
#if __has_attribute(no_sanitize_address)
#define MRBBC_NO_ASAN __attribute__((no_sanitize_address))
#endif
#endif
#ifndef MRBBC_NO_ASAN
#define MRBBC_NO_ASAN
#endif

/* A value of the 4-byte layout is a 4-byte word of the frame, so the scan reads every 4 bytes (the low half of a pointer in a
 * helper's local, under the arena below 2 GB, is its address too). */
#define SCAN_STEP (MRBBC_VALUE == 4 ? 4 : sizeof(uintptr_t))

/* The words of a stack range that are object addresses: the running stack, or a switched-out fiber's (see "Fiber"). */
MRBBC_NO_ASAN static void scan_range(uintptr_t lo, uintptr_t hi) {
  uintptr_t p;
  for (p = lo & ~(uintptr_t)(SCAN_STEP - 1); p + SCAN_STEP <= hi; p += SCAN_STEP) {
    uintptr_t w = SCAN_STEP == 4 ? *(volatile uint32_t *)p : *(volatile uintptr_t *)p;
    if (w != 0 && set_has((const void *)w)) mark_obj((const void *)w);
  }
}

/* The C stack, from here up to fiber_stack_hi (stack_base, or the top of the running fiber's stack): the callee-saved
 * registers are spilled to the stack first (__builtin_unwind_init and setjmp), so a pointer that lives only in a register
 * is found too. */
static void *fiber_stack_hi(void);
MRBBC_NO_ASAN static void scan_c_stack(void) {
  jmp_buf regs;
  volatile int here = 0;
  uintptr_t lo;
  __builtin_unwind_init();
  setjmp(regs);
  lo = (uintptr_t)&here;
  if ((uintptr_t)&regs < lo) lo = (uintptr_t)&regs;
  scan_range(lo, (uintptr_t)fiber_stack_hi());
  (void)here;
}

#else
/* The frames the lowered functions registered (mrbbc_gc_enter), each with the argument vector of its last splat call, and
 * the values the helpers protect while they allocate (gc_protect). */
static void scan_frames(const MrbbcGCFrame *top, const MV *const *prot, int prot_n) {
  const MrbbcGCFrame *f;
  int i;
  for (f = top; f != NULL; f = f->prev) {
    long k;
    for (k = 0; k < f->n; k++) mark_value(&f->base[k]);
    if (f->pin != NULL) mark_obj(f->pin);
    if (f->own != NULL) mark_obj(f->own);
    if (f->clo != NULL) mark_obj(f->clo);
  }
  for (i = 0; i < prot_n; i++) mark_value(prot[i]);
}
#endif

/* The contexts that are switched out (the resumers of the running fiber, see "Fiber"): their frames and saved values. */
static void fiber_mark_contexts(void);

void mrbbc_gc_mark(const MV *v) { mark_value(v); }

static void mark_error_roots(const MrbbcGCFrame *top) {
  const MrbbcGCFrame *f;
  for (f = top; f != NULL; f = f->prev) {
    if (f->error != NULL) mark_value(&f->error->exception);
    if (f->saved_error != NULL) mark_value(&f->saved_error->exception);
  }
}

static MV *gc_registered = NULL;
static size_t gc_registered_n = 0, gc_registered_cap = 0;

static void mark_roots(void) {
  size_t i;
  mark_obj(object_cls());
  mark_obj(basic_cls);
  for (i = 0; i < (size_t)BC_COUNT; i++) mark_obj(bcls[i]);
  mark_obj(class_registry);
  mark_obj(object_cls()->defs);
  mark_obj(object_cls()->ivars);
  mark_obj(gvar_head);
  mark_value(&main_value);
  for (i = 0; i < (size_t)owners_n; i++) mark_obj(owners[i]);
  for (i = 0; i < (size_t)native_owners_n; i++) mark_obj(native_owners[i]);
  mark_value(&unwind_value);
  if (last_match_ready) mark_value(&last_match_v);
  if (errinfo_ready) mark_value(&errinfo_cur);
  for (i = 0; i < (size_t)errinfo_n; i++) mark_value(&errinfo_stack[i]);
  if (throw_ready) mark_value(&throw_value);
  if (explicit_cause_set) mark_value(&explicit_cause);
  mark_value(&host_args);
  for (i = 0; i < 3; i++) mark_value(&host_streams[i]);
  mark_value(&thread_current_v);
  mark_value(&thread_locals_v);
  mark_value(&child_status_v);
  for (i = 0; i < (size_t)inspect_depth; i++) mark_obj(inspecting[i]);
  for (i = 0; i < gc_registered_n; i++) mark_value(&gc_registered[i]);
  if (entry_ret != NULL) mark_value(entry_ret);
  mark_error_roots(gc_top);
#if MRBBC_GC_CONSERVATIVE
  scan_c_stack();
#else
  scan_frames(gc_top, protected, protect_n);
#endif
  fiber_mark_contexts();
  propagate();
}

/* Frees an unmarked object and the buffers it owns. */
static void free_object(GCHdr *h) {
  void *p = h + 1;
#if MRBBC_GC_CONSERVATIVE
  set_remove(p);
#endif
  switch (h->kind) {
    case GC_FOREIGN: {
      MForeign *foreign = p;
      if (foreign->release) foreign->release(foreign->data);
      break;
    }
    case GC_STR: if (((MStr *)p)->p != ((MStr *)p)->inline_buf) free(((MStr *)p)->p); break;
    case GC_ARY: free(((MAry *)p)->items); break;
    case GC_HASH:
      free(((MHash *)p)->keys);
      free(((MHash *)p)->vals);
      free(((MHash *)p)->idx);
      break;
    case GC_BIG: free(((MBig *)p)->d); break;
    case GC_CLS:
      free((void *)((MClass *)p)->smembers);
      free(((MClass *)p)->owned_name);
      free(((MClass *)p)->incs);
      free(((MClass *)p)->pres);
      free(((MClass *)p)->exts);
      break;
    case GC_REGEX:
#if !MRBBC_NO_REGEXP
      if (((MRegex *)p)->re != NULL) onig_free(((MRegex *)p)->re);
#endif
      free(((MRegex *)p)->src);
      break;
    case GC_MATCH: free(((MMatch *)p)->pos); break;
    default: break;
  }
  gc_count--;
  raw_free(h, h->block);
}

static void sweep(void) {
  GCHdr **pp = &all_objects;
  size_t live = 0;
  while (*pp != NULL) {
    GCHdr *h = *pp;
    if (h->marked) {
      h->marked = 0;
      live += sizeof(GCHdr) + h->size;
      pp = &h->next;
    } else {
      *pp = h->next;
      if (h->kind < GC_KIND_LIMIT) kind_live[h->kind]--;
      free_object(h);
    }
  }
  gc_live = live;
}

/* The live and ever-allocated counts per mrb_vtype (mruby's order: false, true, symbol, integer, string, array, hash, object,
 * class, module, proc, data, float). Kinds with no mruby type (ivar records, method records, the Regexp and Range internals)
 * are not counted. */
void mrbbc_gc_type_counts(size_t *live, size_t *allocs) {
  size_t i;
  for (i = 0; i < 13; i++) live[i] = allocs[i] = 0;
  live[3] = kind_live[GC_INT]; allocs[3] = kind_allocs[GC_INT];
  live[4] = kind_live[GC_STR]; allocs[4] = kind_allocs[GC_STR];
  live[5] = kind_live[GC_ARY]; allocs[5] = kind_allocs[GC_ARY];
  live[6] = kind_live[GC_HASH]; allocs[6] = kind_allocs[GC_HASH];
  live[7] = kind_live[GC_OBJ]; allocs[7] = kind_allocs[GC_OBJ];
  live[8] = kind_live[GC_CLS]; allocs[8] = kind_allocs[GC_CLS];
  live[10] = kind_live[GC_CLO]; allocs[10] = kind_allocs[GC_CLO];
  live[11] = kind_live[GC_FOREIGN]; allocs[11] = kind_allocs[GC_FOREIGN];
  live[12] = kind_live[GC_FLT]; allocs[12] = kind_allocs[GC_FLT];
}

static size_t auto_threshold(void) {
  size_t grow = GC_GROWTH_PERCENT % 100 == 0 ? gc_live * (GC_GROWTH_PERCENT / 100) : gc_live / 100 * GC_GROWTH_PERCENT;
  return grow > GC_MIN_THRESHOLD ? grow : GC_MIN_THRESHOLD;
}

static void gc_collect(void) {
  if (stack_base == NULL || gc_busy) return;
  gc_busy = 1;
  gc_runs++;
  ivar_epoch++; /* the collection may free objects, ivar nodes and classes the lookup caches point to */
  meth_epoch++;
  gray_n = 0;
  mark_roots();
  sweep();
  if (!gc_forced) gc_threshold = auto_threshold();
  gc_allocated = 0;
  gc_busy = 0;
}

void mrbbc_gc_register(const MV *v) {
  if (gc_registered_n == gc_registered_cap) {
    size_t cap = gc_registered_cap ? gc_registered_cap * 2 : 16;
    MV *p = realloc(gc_registered, cap * sizeof *p);
    if (p == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    gc_registered = p;
    gc_registered_cap = cap;
  }
  gc_registered[gc_registered_n++] = *v;
}

void mrbbc_gc_unregister(const MV *v) {
  size_t i;
  for (i = gc_registered_n; i > 0; i--) {
    if (same_value(v, &gc_registered[i - 1])) {
      gc_registered[i - 1] = gc_registered[--gc_registered_n];
      return;
    }
  }
}

void mrbbc_gc_collect(void) { gc_collect(); }

long mrbbc_gc_count(void) { return gc_count; }

void mrbbc_gc_set_threshold(long bytes) {
  gc_forced = bytes > 0;
  gc_threshold = gc_forced ? (size_t)bytes : auto_threshold();
}

/* The program's entry, under the collector. MRBBC_GC_THRESHOLD forces the threshold (see above). The result slot is a root
 * while the entry runs; the collector is off once it returns. */
/* MRBBC_GC_STATS=1: at exit, the heap's numbers on stderr (tests/mrbbc/lower/measure.sh reads them):
 *   mrbbc-gc: total BYTES peak BYTES collections N
 * total is every byte the objects took, peak the most at once (headers and owned buffers included). */
static void gc_report(void) {
  fprintf(stderr, "mrbbc-gc: total %lu peak %lu collections %ld\n", (unsigned long)gc_total, (unsigned long)gc_peak, gc_runs);
}

void mrbbc_run(void (*entry)(MV *ret), MV *ret) {
  const char *env = getenv("MRBBC_GC_THRESHOLD");
  const char *stats = getenv("MRBBC_GC_STATS");
  long n;
  if (env != NULL && (n = strtol(env, NULL, 10)) > 0) mrbbc_gc_set_threshold(n);
  if (stats != NULL && *stats != '\0' && *stats != '0') atexit(gc_report);
  stack_base = __builtin_frame_address(0);
  entry_ret = ret;
  entry(ret);
  entry_ret = NULL;
  stack_base = NULL;
}

/* mrbbc_run for a target where the program must not end the process (a microcontroller sketch): an uncaught error returns
 * MRBBC_RUN_ERROR (0) with its class name and message in *error instead of printing them and calling exit(1), Kernel#exit
 * and exit! return MRBBC_RUN_EXIT (2) with "SystemExit" in *error and the status in mrbbc_run_exit_status() (mrbbc_exit),
 * and MRBBC_RUN_OK (1) is the entry's return. */
typedef struct RunEntry { void (*entry)(MV *ret); MV *ret; } RunEntry;
static void run_entry(void *data) {
  RunEntry *r = data;
  r->entry(r->ret);
}

int mrbbc_run_status(void (*entry)(MV *ret), MV *ret, MrbbcCallError *error) {
  static int stats_on = 0;
  const char *env = getenv("MRBBC_GC_THRESHOLD");
  const char *stats = getenv("MRBBC_GC_STATS");
  MrbbcCallError local, *err = error != NULL ? error : &local;
  RuntimeGuard *previous_run_guard = run_status_guard;
  RunEntry r;
  long n;
  int ok, exited;
  if (env != NULL && (n = strtol(env, NULL, 10)) > 0) mrbbc_gc_set_threshold(n);
  if (!stats_on && stats != NULL && *stats != '\0' && *stats != '0') {
    stats_on = 1;
    atexit(gc_report);
  }
  r.entry = entry;
  r.ret = ret;
  stack_base = __builtin_frame_address(0);
  entry_ret = ret;
  if (run_status_depth++ == 0) run_status_guard = runtime_guard;
  exit_pending = exit_bang = 0;
  ok = mrbbc_protect(run_entry, &r, err);
  run_status_guard = previous_run_guard;
  run_status_depth--;
  entry_ret = NULL;
  stack_base = NULL;
  /* a SystemExit that exit or exit! raised (a rescue in C, mrbbc_protect, may have taken one and the run gone on) */
  exited = !ok && exit_pending && strcmp(err->kind, "SystemExit") == 0;
  exit_pending = exit_bang = 0;
  if (ok) return MRBBC_RUN_OK;
  *ret = nil_value();
  return exited ? MRBBC_RUN_EXIT : MRBBC_RUN_ERROR;
}

int mrbbc_protect(void (*body)(void *), void *data, MrbbcCallError *error) {
  RuntimeGuard guard;
  RuntimeGuard *previous = runtime_guard;
  MrbbcGCFrame saved_frame, *previous_gc = gc_top;
  MV saved_value[2];
  MClass *previous_alias_owner = pending_alias_owner;
  int previous_protect = protect_n, previous_inspect = inspect_depth, previous_eq = eq_depth;
  int previous_pending = unwind_pending, previous_break = unwind_break;
  MV *previous_home = unwind_home;
  long previous_errinfo_n;
  int failed;
  if (!body || !error) return 0;
  error->kind[0] = error->message[0] = '\0';
  error->exception = nil_value();
  errinfo_setup();
  mrbbc_gc_enter(&saved_frame, saved_value, 2);
  saved_value[0] = unwind_value;
  saved_value[1] = errinfo_cur;
  previous_errinfo_n = errinfo_n;
  guard.error = error;
  guard.buffers = NULL;
  runtime_guard = &guard;
  failed = setjmp(guard.jump);
  if (!failed) {
    body(data);
    while (guard.buffers) buf_release(guard.buffers);
  }
  runtime_guard = previous;
  /* Frames/protections in abandoned generated functions must never be scanned again. */
  gc_top = previous_gc;
  pending_alias_owner = previous_alias_owner;
  protect_n = previous_protect;
  inspect_depth = previous_inspect;
  eq_depth = previous_eq;
  unwind_pending = previous_pending;
  unwind_break = previous_break;
  unwind_home = previous_home;
  unwind_value = saved_value[0];
  /* a raise out of a rescue clause leaves it without its pops: $! is the value the region started with. A region that
   * completes (a return or a jump out of it) keeps what its body left: a body inside an enclosing clause pops that clause's
   * $! on its own exit edges (mrb_lower.cpp's pops), and restoring the start value here would undo those pops. */
  if (failed) {
    errinfo_n = previous_errinfo_n;
    errinfo_cur = saved_value[1];
    /* exit! in a run of mrbbc_run_status: each region inside the run passes it on at once, before its rescue or ensure code
     * runs (a fiber's outermost region, whose previous is NULL, hands it to the resume, which raises it on in the resumer) */
    if (exit_bang && run_status_depth > 0 && previous != NULL && previous != run_status_guard &&
        strcmp(error->kind, "SystemExit") == 0)
      mrbbc_reraise(error);
  }
  return !failed;
}

/* ---- Fiber ----
 * Fiber.new { }, Fiber#resume, Fiber.yield (from any depth of calls), Fiber#transfer, Fiber.current and Fiber#alive?, as
 * stackful coroutines: each fiber
 * runs on its own C stack, so a Fiber.yield in a method the fiber's block calls (or in a block an iterator of the runtime
 * yields to) suspends every C frame between it and the fiber's start, and the next resume continues them.
 *   - The stack: MRBBC_FIBER_STACK bytes (1 MiB by default on a hosted Unix or Windows target, 16 KiB elsewhere, as on a
 *     microcontroller such as the Wio Terminal's Cortex-M4F) allocated with malloc when the fiber is first resumed, so no
 *     MMU, mmap or page size is needed. Its lowest words are a canary: each switch away from a fiber checks them and aborts
 *     with "fiber stack overflow" when they changed (the check finds an overflow after the fact; size the stack with
 *     -DMRBBC_FIBER_STACK=bytes). On a POSIX host -DMRBBC_FIBER_GUARD_PAGE=1 maps the stack with mmap instead, with a guard
 *     page (PROT_NONE) below it, so an overflow faults at once. The stack is freed when the fiber's block returns or raises,
 *     or when the collector frees a suspended fiber that nothing references.
 *   - The switch: a few instructions (mrbbc_ctx_swap) on x86-64 ELF (the callee-saved registers, MXCSR and the x87 control
 *     word are pushed on the stack that is left, and popped from the one entered) and on 32-bit Arm in Thumb-2 (Armv7-M,
 *     Armv7E-M, Armv8-M mainline and Armv7-A/R: r4-r11 and lr, and s16-s31 with a hardware FPU); elsewhere, or with
 *     -DMRBBC_FIBER_UCONTEXT=1, swapcontext. A target with neither (no <ucontext.h>) builds without fibers: Fiber.new raises
 *     NotImplementedError.
 *   - The state of the runtime that belongs to one stack is saved at each switch and loaded from the context entered
 *     (ExecCtx): the collector's frame chain (gc_top) and the helpers' protected values (each fiber has its own array), the
 *     innermost protected region (runtime_guard: a raise longjmps on its own stack only), the pending return or break, $!
 *     and its stack, and the alias owner of the call being made.
 *   - Switches (mruby-fiber's): each context has mruby's status and a resumer (mruby's prev). A resume makes the running
 *     context the fiber's resumer; a transfer leaves the fiber entered without one and the running context TRANSFERRED.
 *     A yield returns to the resumer (none: FiberError); the end of the block to the resumer, or else to the root. The
 *     value passed is the entered context's xfer, which the call it waits in returns (fiber_arrive).
 *   - Exceptions: the block runs in mrbbc_protect on the fiber's stack. An error that leaves it ends the fiber (alive? is
 *     false) and is raised again in the context its end switches to (fiber_arrive). A break or a return out of the block
 *     is mruby's LocalJumpError.
 *   - The collector: the running context's roots are the globals, as without fibers. The contexts switched out on the way
 *     to the running one (its resumer, the resumer's resumer, ...) and the root are always roots: their frame chains and
 *     saved values, or under MRBBC_GC_CONSERVATIVE their stacks from the saved stack pointer to the top (the switch spills
 *     the callee-saved registers to the stack first). Any other fiber that is switched out (it yielded, transferred, or
 *     resumed another) is traced through its Fiber object: the object's mark (fiber_mark) traces the fiber's saved
 *     context and its resumer's object, so a switched-out fiber nothing references is freed, stack and all.
 * A Fiber is an instance of the builtin class Fiber whose hidden "fiber" ivar holds the record (a foreign value). The
 * messages are the pinned mruby's. Not done: Fiber#inspect, fiber-local Thread.current[] (the one thread's table is
 * shared), and the Enumerator; a fiber's stack does not grow past MRBBC_FIBER_STACK. */
#ifndef MRBBC_FIBER_STACK
#if defined(__unix__) || defined(__APPLE__) || defined(_WIN32)
#define MRBBC_FIBER_STACK ((size_t)1 << 20)
#else
#define MRBBC_FIBER_STACK ((size_t)16 << 10)
#endif
#endif
#ifndef MRBBC_FIBER_GUARD_PAGE
#define MRBBC_FIBER_GUARD_PAGE 0
#endif
/* MRBBC_FIBER_ASM: 1 the x86-64 switch, 2 the Thumb-2 one, 0 swapcontext (MRBBC_FIBER_UCONTEXT) or no fibers (NONE) */
#if defined(MRBBC_FIBER_UCONTEXT) && MRBBC_FIBER_UCONTEXT
#define MRBBC_FIBER_ASM 0
#elif defined(__x86_64__) && defined(__ELF__)
#define MRBBC_FIBER_ASM 1
#elif defined(__arm__) && defined(__thumb2__) && defined(__ELF__)
#define MRBBC_FIBER_ASM 2
#else
#define MRBBC_FIBER_ASM 0
#endif
#undef MRBBC_FIBER_UCONTEXT
#define MRBBC_FIBER_NONE 0
#if !MRBBC_FIBER_ASM && defined(__has_include)
#if !__has_include(<ucontext.h>)
#undef MRBBC_FIBER_NONE
#define MRBBC_FIBER_NONE 1
#endif
#endif
#define MRBBC_FIBER_UCONTEXT (!MRBBC_FIBER_ASM && !MRBBC_FIBER_NONE)
#if MRBBC_FIBER_UCONTEXT
#include <ucontext.h>
#endif
/* the Thumb-2 switch saves s16-s31 when the FPU holds floating-point values (hard or softfp float ABI) */
#if MRBBC_FIBER_ASM == 2 && defined(__ARM_FP) && !defined(__SOFTFP__)
#define MRBBC_FIBER_ARM_VFP 1
#else
#define MRBBC_FIBER_ARM_VFP 0
#endif
#if MRBBC_FIBER_GUARD_PAGE
#include <sys/mman.h>
#include <unistd.h>
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif
#endif
/* the words at the low end of a heap stack that a switch checks (not with a guard page) */
#define FIBER_CANARY_WORDS 8
#define FIBER_CANARY ((uintptr_t)0x5AFEC0DEu)
#if defined(__SANITIZE_ADDRESS__)
#define MRBBC_FIBER_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define MRBBC_FIBER_ASAN 1
#endif
#endif
#ifndef MRBBC_FIBER_ASAN
#define MRBBC_FIBER_ASAN 0
#endif
#if MRBBC_FIBER_ASAN
#include <sanitizer/common_interface_defs.h>
#endif

/* The state of one stack: the root (the program's own stack, under mrbbc_run) or a fiber's. */
typedef struct ExecCtx {
  void *sp;               /* while switched out: the lowest address of its stack that holds its state */
  char *stack_lo;         /* a fiber's stack (above the guard page), stack_size bytes; NULL for the root */
  size_t stack_size;
#if MRBBC_FIBER_UCONTEXT
  ucontext_t uc;
#endif
  MrbbcGCFrame *gc_top;
  RuntimeGuard *guard;
  const MV **protected;
  int protect_n;
  MClass *alias_owner;
  MV errinfo_cur;
  int errinfo_ready;
  MV *errinfo_stack;
  long errinfo_n, errinfo_cap;
  int unwind_pending, unwind_break;
  MV *unwind_home;
  MV unwind_value;
  void *catch_top;         /* the innermost catch of the context (CatchRec) */
  struct ExecCtx *resumer; /* while it runs or resumes another: the context that resumed it (NULL for the root, and for a
                            * fiber entered by a transfer) */
  struct Fiber *fiber;     /* the Fiber record; for the root, the one Fiber.current made (NULL before) */
  int state;               /* FIBER_RUNNING, ... (mruby's statuses) */
  MV xfer;                 /* the value the switch that enters this context passes it */
#if MRBBC_FIBER_ASAN
  const void *asan_bottom;
  size_t asan_size;
#endif
} ExecCtx;

/* mruby's statuses: RUNNING the context that runs (the root's at the start), RESUMED one that resumed another and waits
 * for it, SUSPENDED a fiber that yielded, TRANSFERRED one that transferred to another */
enum { FIBER_RUNNING, FIBER_CREATED, FIBER_RESUMED, FIBER_SUSPENDED, FIBER_TRANSFERRED, FIBER_TERMINATED };
typedef struct Fiber {
  ExecCtx ctx;    /* unused for the root's record (its context is root_ctx) */
  int is_root;    /* the root fiber's record (Fiber.current on the root) */
  MV block;       /* the body */
  MV xfer;        /* the first switch: an Array of the block's arguments; at the end, the block's value */
  MV obj;         /* the Fiber object */
  long xfer_argc; /* the first resume: the count of the block's arguments */
  char *mem;      /* the stack's memory, the guard page or the canary included (NULL until the first resume, and once it
                   * ended) */
  size_t mem_size;
  int failed;     /* the block raised: err is the error, raised again by the resume */
  MrbbcCallError err;
  const MV *protected[PROTECT_MAX];
} Fiber;

static ExecCtx root_ctx;
static ExecCtx *cur_ctx = &root_ctx;

/* Whether home is the frame of a function that is running: on this stack's frame chain, or on the chain of a context that
 * resumed this fiber (and waits for it). */
static int frame_live(const MV *home) {
  const ExecCtx *c;
  const MrbbcGCFrame *f;
  for (f = gc_top; f != NULL; f = f->prev) {
    if (f->base == home) return 1;
  }
  for (c = cur_ctx->resumer; c != NULL; c = c->resumer) {
    for (f = c->gc_top; f != NULL; f = f->prev) {
      if (f->base == home) return 1;
    }
  }
  return 0;
}
static ExecCtx *switch_from; /* the context the last switch left (ASan's fiber annotations) */
static const char fiber_domain = 'F';

static void ctx_save(ExecCtx *c) {
  c->gc_top = gc_top;
  c->guard = runtime_guard;
  c->protected = protected;
  c->protect_n = protect_n;
  c->alias_owner = pending_alias_owner;
  c->errinfo_cur = errinfo_cur;
  c->errinfo_ready = errinfo_ready;
  c->errinfo_stack = errinfo_stack;
  c->errinfo_n = errinfo_n;
  c->errinfo_cap = errinfo_cap;
  c->unwind_pending = unwind_pending;
  c->unwind_break = unwind_break;
  c->unwind_home = unwind_home;
  c->unwind_value = unwind_value;
  c->catch_top = catch_top;
}

static void ctx_load(const ExecCtx *c) {
  gc_top = c->gc_top;
  runtime_guard = c->guard;
  protected = c->protected;
  protect_n = c->protect_n;
  pending_alias_owner = c->alias_owner;
  errinfo_cur = c->errinfo_cur;
  errinfo_ready = c->errinfo_ready;
  errinfo_stack = c->errinfo_stack;
  errinfo_n = c->errinfo_n;
  errinfo_cap = c->errinfo_cap;
  unwind_pending = c->unwind_pending;
  unwind_break = c->unwind_break;
  unwind_home = c->unwind_home;
  unwind_value = c->unwind_value;
  catch_top = c->catch_top;
}

#if MRBBC_FIBER_ASM == 1
/* mrbbc_ctx_swap(save, to): the callee-saved registers, MXCSR and the x87 control word are pushed, the stack pointer is
 * stored at *save, and the same are popped from the stack at to, whose return address continues it. A new stack starts in
 * mrbbc_ctx_start with the entry function in r12 (fiber_ctx_init lays out its first frame). */
void mrbbc_ctx_swap(void **save, void *to);
void mrbbc_ctx_start(void);
__asm__(".text\n"
        ".p2align 4\n"
        ".globl mrbbc_ctx_swap\n"
        ".hidden mrbbc_ctx_swap\n"
        ".type mrbbc_ctx_swap, @function\n"
        "mrbbc_ctx_swap:\n"
        "  pushq %rbp\n"
        "  pushq %rbx\n"
        "  pushq %r12\n"
        "  pushq %r13\n"
        "  pushq %r14\n"
        "  pushq %r15\n"
        "  subq $8, %rsp\n"
        "  stmxcsr (%rsp)\n"
        "  fnstcw 4(%rsp)\n"
        "  movq %rsp, (%rdi)\n"
        "  movq %rsi, %rsp\n"
        "  ldmxcsr (%rsp)\n"
        "  fldcw 4(%rsp)\n"
        "  addq $8, %rsp\n"
        "  popq %r15\n"
        "  popq %r14\n"
        "  popq %r13\n"
        "  popq %r12\n"
        "  popq %rbx\n"
        "  popq %rbp\n"
        "  ret\n"
        ".size mrbbc_ctx_swap, .-mrbbc_ctx_swap\n"
        ".p2align 4\n"
        ".globl mrbbc_ctx_start\n"
        ".hidden mrbbc_ctx_start\n"
        ".type mrbbc_ctx_start, @function\n"
        "mrbbc_ctx_start:\n"
        "  callq *%r12\n"
        "  ud2\n"
        ".size mrbbc_ctx_start, .-mrbbc_ctx_start\n");
#elif MRBBC_FIBER_ASM == 2
/* mrbbc_ctx_swap(save, to) in Thumb-2: r3 (a pad word that keeps the frame 8-aligned), r4-r11 and lr are pushed, then
 * s16-s31 under MRBBC_FIBER_ARM_VFP; the stack pointer is stored at *save, and the same are popped from the stack at to, the
 * saved lr into pc. A new stack starts in mrbbc_ctx_start with the entry function in r4 (fiber_ctx_init lays out its first
 * frame). */
void mrbbc_ctx_swap(void **save, void *to);
void mrbbc_ctx_start(void);
__asm__(".text\n"
        ".syntax unified\n"
        ".thumb\n"
        ".p2align 2\n"
        ".globl mrbbc_ctx_swap\n"
        ".hidden mrbbc_ctx_swap\n"
        ".type mrbbc_ctx_swap, %function\n"
        ".thumb_func\n"
        "mrbbc_ctx_swap:\n"
        "  push {r3-r11, lr}\n"
#if MRBBC_FIBER_ARM_VFP
        "  vpush {s16-s31}\n"
#endif
        "  mov r2, sp\n"
        "  str r2, [r0]\n"
        "  mov sp, r1\n"
#if MRBBC_FIBER_ARM_VFP
        "  vpop {s16-s31}\n"
#endif
        "  pop {r3-r11, pc}\n"
        ".size mrbbc_ctx_swap, .-mrbbc_ctx_swap\n"
        ".p2align 2\n"
        ".globl mrbbc_ctx_start\n"
        ".hidden mrbbc_ctx_start\n"
        ".type mrbbc_ctx_start, %function\n"
        ".thumb_func\n"
        "mrbbc_ctx_start:\n"
        "  blx r4\n"
        "  udf #0\n"
        ".size mrbbc_ctx_start, .-mrbbc_ctx_start\n");
#endif

/* The canary of the running fiber's heap stack (NULL on the root, or with a guard page), kept outside the heap, since an
 * overflow that passes the canary writes over whatever the heap has below the stack (the Fiber record among them). Checked
 * by every switch and at the start of Fiber.yield and resume: an overflow found aborts, since memory that is not the stack's
 * was already written. */
static const uintptr_t *cur_canary = NULL;
static void fiber_stack_check(void) {
  int i;
  if (cur_canary == NULL) return;
  for (i = 0; i < FIBER_CANARY_WORDS; i++) {
    if (cur_canary[i] != FIBER_CANARY) {
      fprintf(stderr, "mrbbc: fiber stack overflow (the stack is %lu bytes; build with a larger -DMRBBC_FIBER_STACK)\n",
              (unsigned long)MRBBC_FIBER_STACK);
      abort();
    }
  }
}

/* Switches from the running context to another: the runtime's state of the stack is saved in from and loaded from to. When
 * from is a fiber that ended (dies), the switch never comes back. */
static void ctx_switch(ExecCtx *from, ExecCtx *to, int dies) {
#if MRBBC_FIBER_ASAN
  void *fake = NULL;
#endif
  fiber_stack_check();
  ctx_save(from);
  ctx_load(to);
  cur_ctx = to;
#if !MRBBC_FIBER_GUARD_PAGE
  cur_canary = to->stack_lo != NULL ? (const uintptr_t *)(const void *)(to->stack_lo - FIBER_CANARY_WORDS * sizeof(uintptr_t))
                                    : NULL;
#endif
  switch_from = from;
#if MRBBC_FIBER_ASAN
  __sanitizer_start_switch_fiber(dies ? NULL : &fake, to->asan_bottom, to->asan_size);
#endif
#if MRBBC_FIBER_UCONTEXT
  {
    /* the callee-saved registers are spilled here, so the scan from sp sees a pointer that lives only in a register */
    jmp_buf regs;
    volatile char here = 0;
    __builtin_unwind_init();
    setjmp(regs);
    from->sp = (void *)&here < (void *)&regs ? (void *)&here : (void *)&regs;
    swapcontext(&from->uc, &to->uc);
    (void)here;
  }
#elif MRBBC_FIBER_ASM
  mrbbc_ctx_swap(&from->sp, to->sp);
#else
  abort(); /* no fiber is made without a switch */
#endif
#if MRBBC_FIBER_ASAN
  __sanitizer_finish_switch_fiber(fake, &switch_from->asan_bottom, &switch_from->asan_size);
#endif
  (void)dies;
}

#if MRBBC_GC_CONSERVATIVE
/* The top of the stack the program runs on now (the conservative scan's end). */
static void *fiber_stack_hi(void) {
  return cur_ctx->stack_lo != NULL ? (void *)(cur_ctx->stack_lo + cur_ctx->stack_size) : stack_base;
}
#endif

/* The roots of a context that is switched out. */
static void ctx_mark(const ExecCtx *c) {
  long i;
  mark_error_roots(c->gc_top);
  mark_value(&c->unwind_value);
  mark_value(&c->xfer);
  /* the context a yield or the end of the block returns to */
  if (c->resumer != NULL && c->resumer->fiber != NULL) mark_value(&c->resumer->fiber->obj);
  if (c->errinfo_ready) mark_value(&c->errinfo_cur);
  for (i = 0; i < c->errinfo_n; i++) mark_value(&c->errinfo_stack[i]);
#if MRBBC_GC_CONSERVATIVE
  scan_range((uintptr_t)c->sp, c->stack_lo != NULL ? (uintptr_t)(c->stack_lo + c->stack_size) : (uintptr_t)stack_base);
#if MRBBC_FIBER_UCONTEXT
  scan_range((uintptr_t)&c->uc, (uintptr_t)(&c->uc + 1));
#endif
#else
  scan_frames(c->gc_top, c->protected, c->protect_n);
#endif
}

static void fiber_mark_contexts(void) {
  const ExecCtx *c;
  if (cur_ctx->fiber != NULL) mark_value(&cur_ctx->fiber->obj);
  for (c = cur_ctx->resumer; c != NULL; c = c->resumer) {
    ctx_mark(c);
    if (c->fiber != NULL) mark_value(&c->fiber->obj);
  }
  /* the root waits in a transfer (or in a resume of a fiber that transferred): the end of a fiber that has no resumer
   * returns to it */
  if (cur_ctx != &root_ctx) ctx_mark(&root_ctx);
  if (root_ctx.fiber != NULL) mark_value(&root_ctx.fiber->obj);
}

static void fiber_stack_free(Fiber *f) {
#if MRBBC_FIBER_GUARD_PAGE
  if (f->mem != NULL) munmap(f->mem, f->mem_size);
#else
  free(f->mem);
#endif
  f->mem = NULL;
  f->ctx.stack_lo = NULL;
}

/* the collector traces a Fiber object's record: its block and the value in transit, and the context of a fiber that is
 * switched out (suspended by a yield, a transfer, or a resume of another) */
static void fiber_mark(void *data) {
  Fiber *f = data;
  mark_value(&f->block);
  mark_value(&f->xfer);
  mark_value(&f->obj);
  if (f->failed) mark_value(&f->err.exception);
  if (!f->is_root && &f->ctx != cur_ctx &&
      (f->ctx.state == FIBER_SUSPENDED || f->ctx.state == FIBER_TRANSFERRED || f->ctx.state == FIBER_RESUMED))
    ctx_mark(&f->ctx);
}

static void fiber_release(void *data) {
  Fiber *f = data;
  fiber_stack_free(f);
  free(f->ctx.errinfo_stack);
  free(f);
}

/* A Fiber object and its record: a new fiber whose body is blk, or (blk NULL) the root's */
static void fiber_make(MV *dst, const MV *blk) {
  MV roots[3];
  MrbbcGCFrame frame;
  Fiber *f;
  MObj *o;
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = blk != NULL ? *blk : nil_value();
  f = calloc(1, sizeof *f);
  if (f == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
  f->ctx.state = FIBER_CREATED;
  f->is_root = blk == NULL;
  f->block = roots[0];
  f->xfer = nil_value();
  f->obj = nil_value();
  f->ctx.fiber = f;
  f->ctx.xfer = nil_value();
  mrbbc_foreign_new_marked(&roots[1], &fiber_domain, f, fiber_release, fiber_mark);
  o = gc_alloc(GC_OBJ, sizeof *o);
  o->cls = builtin_cls(BC_FIBER);
  o->ivars = NULL;
  o->sdefs = NULL;
  set_obj(&roots[2], MRBBC_OBJ, o);
  mrbbc_setiv(&roots[2], "fiber", &roots[1]);
  f->obj = roots[2];
  if (f->is_root) root_ctx.fiber = f;
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

static void fiber_new(MV *dst, const MV *blk) {
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("ArgumentError", "no block given");
#if MRBBC_FIBER_NONE
  mrbbc_raise("NotImplementedError", "Fiber is not supported on this target (no context switch)");
#endif
  fiber_make(dst, blk);
}

/* the context of a fiber's record */
static ExecCtx *fiber_ctx(Fiber *f) { return f->is_root ? &root_ctx : &f->ctx; }

static Fiber *fiber_of(const MV *v, const char *name) {
  if (tag_of(v) == MRBBC_OBJ && obj_of(v)->cls == builtin_cls(BC_FIBER)) {
    MV rec;
    Fiber *f;
    mrbbc_getiv(&rec, v, "fiber");
    f = mrbbc_foreign_data(&rec, &fiber_domain);
    if (f != NULL) return f;
  }
  no_method(name, v);
}

/* The body of a fiber, on its stack: the block with the first resume's arguments; its value is the last resume's. */
static void fiber_body(void *data) {
  Fiber *f = data;
  MV roots[17]; /* the block, its value, and the argument vector (self and up to 14 arguments) */
  MrbbcGCFrame frame;
  long argc = f->xfer_argc, i;
  mrbbc_gc_enter(&frame, roots, 17);
  roots[0] = f->block;
  for (i = 0; i < argc; i++) roots[3 + i] = ary_of(&f->xfer)->items[i];
  f->xfer = nil_value();
  mrbbc_yield(&roots[1], &roots[0], &roots[2], argc);
  if (unwind_pending) {
    int brk = unwind_break;
    unwind_pending = unwind_break = 0;
    unwind_value = nil_value();
    mrbbc_raise("LocalJumpError", brk ? "break from proc-closure" : "unexpected return");
  }
  f->xfer = roots[1];
  mrbbc_gc_leave(&frame);
}

/* A switch of the fibers' API: to runs (its xfer set by the caller), from waits in the status the caller gave it. */
static void fiber_switch_to(ExecCtx *from, ExecCtx *to, int dies) {
  to->state = FIBER_RUNNING;
  ctx_switch(from, to, dies);
}

/* Back in the running context after a switch: dst is the value passed to it. When the context that switched here was a
 * fiber whose block ended, its stack is freed (this runs on another), and an error that ended it is raised here. */
static void fiber_arrive(MV *dst) {
  ExecCtx *from = switch_from;
  MV v = cur_ctx->xfer;
  cur_ctx->xfer = nil_value();
  if (from->state == FIBER_TERMINATED && from->fiber != NULL) {
    Fiber *g = from->fiber;
    fiber_stack_free(g);
    if (g->failed) {
      MV roots[1];
      MrbbcGCFrame frame;
      mrbbc_gc_enter(&frame, roots, 1);
      roots[0] = g->obj; /* keeps the record, and its error, while the error is raised */
      mrbbc_reraise(&g->err);
    }
  }
  *dst = v;
}

/* A fiber's first frame (mrbbc_ctx_start or makecontext): the body, then the last switch back to the resumer. */
static void fiber_main(void) {
  ExecCtx *self = cur_ctx, *to;
  Fiber *f = self->fiber;
#if MRBBC_FIBER_ASAN
  __sanitizer_finish_switch_fiber(NULL, &switch_from->asan_bottom, &switch_from->asan_size);
#endif
  f->failed = !mrbbc_protect(fiber_body, f, &f->err);
  self->state = FIBER_TERMINATED;
  /* mruby's end of a fiber: back to its resumer, or to the root when a transfer entered it */
  to = self->resumer != NULL ? self->resumer : &root_ctx;
  self->resumer = NULL;
  to->xfer = f->failed ? nil_value() : f->xfer;
  f->xfer = nil_value();
  fiber_switch_to(self, to, 1);
  abort(); /* an ended fiber is never switched to */
}

/* The stack of a fiber and its first frame, before its first resume. */
static void fiber_ctx_init(Fiber *f) {
#if MRBBC_FIBER_GUARD_PAGE
  size_t page = (size_t)sysconf(_SC_PAGESIZE);
  size_t size = (MRBBC_FIBER_STACK + page - 1) / page * page + page;
  char *m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (m == MAP_FAILED) mrbbc_raise("NoMemoryError", "failed to allocate a fiber stack");
  if (mprotect(m, page, PROT_NONE) != 0) {
    munmap(m, size);
    mrbbc_raise("NoMemoryError", "failed to allocate a fiber stack");
  }
  f->mem = m;
  f->mem_size = size;
  f->ctx.stack_lo = m + page;
  f->ctx.stack_size = size - page;
#else
  /* the canary words, then the stack (its size a multiple of 16, so its top keeps malloc's alignment) */
  size_t canary = FIBER_CANARY_WORDS * sizeof(uintptr_t);
  size_t usable = (MRBBC_FIBER_STACK + 15) / 16 * 16;
  char *m = malloc(canary + usable);
  int i;
  if (m == NULL) mrbbc_raise("NoMemoryError", "failed to allocate a fiber stack");
  gc_allocated += canary + usable; /* the stack is freed with its Fiber: it counts towards the next collection */
  for (i = 0; i < FIBER_CANARY_WORDS; i++) ((uintptr_t *)(void *)m)[i] = FIBER_CANARY;
  f->mem = m;
  f->mem_size = canary + usable;
  f->ctx.stack_lo = m + canary;
  f->ctx.stack_size = usable;
#endif
  f->ctx.gc_top = NULL;
  f->ctx.guard = NULL;
  f->ctx.protected = f->protected;
  f->ctx.protect_n = 0;
  f->ctx.alias_owner = NULL;
  f->ctx.errinfo_cur = nil_value();
  f->ctx.errinfo_ready = 1;
  f->ctx.errinfo_stack = NULL;
  f->ctx.errinfo_n = f->ctx.errinfo_cap = 0;
  f->ctx.unwind_pending = f->ctx.unwind_break = 0;
  f->ctx.unwind_home = NULL;
  f->ctx.unwind_value = nil_value();
  f->ctx.catch_top = NULL;
#if MRBBC_FIBER_ASAN
  f->ctx.asan_bottom = f->ctx.stack_lo;
  f->ctx.asan_size = f->ctx.stack_size;
#endif
#if MRBBC_FIBER_UCONTEXT
  if (getcontext(&f->ctx.uc) != 0) mrbbc_raise("NoMemoryError", "failed to make a fiber context");
  f->ctx.uc.uc_stack.ss_sp = f->ctx.stack_lo;
  f->ctx.uc.uc_stack.ss_size = f->ctx.stack_size;
  f->ctx.uc.uc_link = NULL;
  makecontext(&f->ctx.uc, fiber_main, 0);
#elif MRBBC_FIBER_ASM == 1
  {
    /* the frame mrbbc_ctx_swap pops: MXCSR and the x87 control word (their defaults), r15, r14, r13, r12 (the entry),
     * rbx, rbp, and the return address. It ends 16 bytes below the 16-aligned top, so the entry's call is aligned. */
    uintptr_t top = (uintptr_t)(f->ctx.stack_lo + f->ctx.stack_size) & ~(uintptr_t)15;
    void **sp = (void **)(top - 80);
    uint32_t csr[2] = {0x1F80u, 0x037Fu};
    memcpy(&sp[0], csr, sizeof csr);
    sp[1] = sp[2] = sp[3] = NULL;
    sp[4] = (void *)(uintptr_t)fiber_main;
    sp[5] = sp[6] = NULL;
    sp[7] = (void *)(uintptr_t)mrbbc_ctx_start;
    f->ctx.sp = sp;
  }
#elif MRBBC_FIBER_ASM == 2
  {
    /* the frame mrbbc_ctx_swap pops: s16-s31 (zero) under MRBBC_FIBER_ARM_VFP, r3, r4 (the entry), r5-r11, and pc (the
     * start, its Thumb bit set). It ends at the 8-aligned top, so the entry's call is aligned. */
    enum { VFP_WORDS = MRBBC_FIBER_ARM_VFP ? 16 : 0, WORDS = VFP_WORDS + 10 };
    uintptr_t top = (uintptr_t)(f->ctx.stack_lo + f->ctx.stack_size) & ~(uintptr_t)7;
    uint32_t *sp = (uint32_t *)(top - WORDS * 4);
    int i;
    for (i = 0; i < WORDS; i++) sp[i] = 0;
    sp[VFP_WORDS + 1] = (uint32_t)(uintptr_t)fiber_main;
    sp[VFP_WORDS + 9] = (uint32_t)(uintptr_t)mrbbc_ctx_start;
    f->ctx.sp = sp;
  }
#else
  (void)fiber_main; /* fiber_new raised before a fiber is made (MRBBC_FIBER_NONE) */
#endif
}

/* The value a switch passes: none is nil, one is itself, more are an Array of them (argv[1..argc]). */
static void fiber_pack(MV *dst, MV *argv, long argc) {
  long i;
  if (argc == 0) { *dst = nil_value(); return; }
  if (argc == 1) { *dst = argv[1]; return; }
  mrbbc_ary_new(dst, argc);
  for (i = 0; i < argc; i++) mrbbc_ary_push(dst, &argv[1 + i]);
}

/* The first switch to a fiber (resume or transfer of a created one): its block's arguments, and its stack. */
static void fiber_start(Fiber *f, MV *argv, long argc) {
  long i;
  /* f->xfer is traced through the Fiber object, which argv[0] holds */
  mrbbc_ary_new(&f->xfer, argc);
  for (i = 0; i < argc; i++) mrbbc_ary_push(&f->xfer, &argv[1 + i]);
  f->xfer_argc = argc;
  fiber_ctx_init(f);
}

/* recv.resume(args): mruby's checks, in its order */
void mrbbc_fiber_resume(MV *dst, MV *argv, long argc) {
  Fiber *f;
  ExecCtx *c;
  fiber_stack_check();
  f = fiber_of(&argv[0], "resume");
  c = fiber_ctx(f);
  if (c == cur_ctx) mrbbc_raise("FiberError", "attempt to resume the current fiber");
  if (c->state == FIBER_TRANSFERRED) mrbbc_raise("FiberError", "resuming transferred fiber");
  if (c->state == FIBER_RUNNING || c->state == FIBER_RESUMED) mrbbc_raise("FiberError", "double resume");
  if (c->state == FIBER_TERMINATED) mrbbc_raise("FiberError", "resuming dead fiber");
  if (c->state == FIBER_CREATED) fiber_start(f, argv, argc);
  else fiber_pack(&c->xfer, argv, argc);
  cur_ctx->state = FIBER_RESUMED;
  c->resumer = cur_ctx;
  fiber_switch_to(cur_ctx, c, 0);
  fiber_arrive(dst);
}

/* recv.transfer(args): a switch that does not make the running context the fiber's resumer. The fiber entered has none,
 * so its yield raises and the end of its block returns to the root; the context left is TRANSFERRED, which only a
 * transfer enters again. A transfer to the root passes the arguments to the call it waits in. */
void mrbbc_fiber_transfer(MV *dst, MV *argv, long argc) {
  Fiber *f;
  ExecCtx *c, *self = cur_ctx;
  fiber_stack_check();
  f = fiber_of(&argv[0], "transfer");
  c = fiber_ctx(f);
  if (c->state == FIBER_RESUMED) mrbbc_raise("FiberError", "attempt to transfer to a resuming fiber");
  if (c == self) {
    fiber_pack(dst, argv, argc);
    return;
  }
  if (c->state == FIBER_RUNNING) mrbbc_raise("FiberError", "double resume");
  if (c->state == FIBER_TERMINATED) mrbbc_raise("FiberError", "resuming dead fiber");
  if (c->state == FIBER_CREATED) fiber_start(f, argv, argc);
  else fiber_pack(&c->xfer, argv, argc);
  self->state = FIBER_TRANSFERRED;
  if (c != &root_ctx) c->resumer = NULL;
  fiber_switch_to(self, c, 0);
  fiber_arrive(dst);
}

void mrbbc_fiber_yield(MV *dst, MV *argv, long argc) {
  ExecCtx *self, *to;
  fiber_stack_check();
  self = cur_ctx;
  if (tag_of(&argv[0]) != MRBBC_CLS || cls_of(&argv[0]) != builtin_cls(BC_FIBER)) no_method("yield", &argv[0]);
  to = self->resumer;
  if (to == NULL || to->state == FIBER_TRANSFERRED) mrbbc_raise("FiberError", "attempt to yield on a not resumed fiber");
  fiber_pack(&to->xfer, argv, argc);
  self->state = FIBER_SUSPENDED;
  self->resumer = NULL;
  fiber_switch_to(self, to, 0);
  fiber_arrive(dst);
}

void mrbbc_fiber_alive(MV *dst, const MV *recv) {
  mrbbc_set_bool(dst, fiber_ctx(fiber_of(recv, "alive?"))->state != FIBER_TERMINATED);
}

/* Fiber.current: the running fiber's object; on the root, the root fiber's (made by the first call, and kept) */
static void fiber_current(MV *dst) {
  if (cur_ctx->fiber != NULL) *dst = cur_ctx->fiber->obj;
  else fiber_make(dst, NULL);
}

/* ---- accessors for the mruby compatibility header (mruby_compat/mruby.h) ---- */
long mrbbc_sym_index(const MV *v) { return sym_index(v); }
const char *mrbbc_sym_name(long index) { return sym_names[index]; }
void mrbbc_sym_from_index(MV *dst, long index) { *dst = sym_value(index); }
void mrbbc_ary_items(const MV *ary, const MV **items, long *len) {
  const MAry *a = ary_of(ary);
  *items = a->items;
  *len = a->len;
}
long mrbbc_hash_size(const MV *hash) { return hash_of(hash)->len; }
void mrbbc_hash_key(MV *dst, const MV *hash, long i) { *dst = hash_of(hash)->keys[i]; }
void mrbbc_hash_val(MV *dst, const MV *hash, long i) { *dst = hash_of(hash)->vals[i]; }

/* the class of a program object (its MClass as a class value), a class value's own class is Class: nil for other values */
void mrbbc_obj_class(MV *dst, const MV *v) {
  MClass *c = NULL;
  if (tag_of(v) == MRBBC_OBJ) c = obj_of(v)->cls;
  if (c == NULL) { *dst = nil_value(); return; }
  set_obj(dst, MRBBC_CLS, c);
}
const char *mrbbc_class_name(const MV *cls) { return cls_of(cls)->name; }
const char *mrbbc_type_name(const MV *v) { return type_text(v); }

/* a value's identity word: equal for the same object (and for the same immediate value) */
uintptr_t mrbbc_obj_identity(const MV *v) {
#if MRBBC_VALUE == 16
  /* the int64 of nil, false and true is never written (a tag-only store), so only the tag identifies them, as the
   * word layout's words do */
  if (tag_of(v) == MRBBC_NIL) return 0;
  if (tag_of(v) == MRBBC_FALSE) return 4;
  if (tag_of(v) == MRBBC_TRUE) return 12;
  return (uintptr_t)((uint64_t)v->i ^ ((uint64_t)v->tag << 56));
#else
  return (uintptr_t)v->w;
#endif
}

/* ---- accessors for the compatibility layer, milestone 2: instance variables and respond_to ---- */
static MIvar *ivar_at(const MV *self, long i) {
  MIvar **head = ivars_of(self), *v;
  long k = 0;
  if (head == NULL) return NULL;
  for (v = *head; v != NULL; v = v->next, k++) if (k == i) return v;
  return NULL;
}
long mrbbc_ivar_count(const MV *self) {
  MIvar **head = ivars_of(self), *v;
  long n = 0;
  if (head == NULL) return 0;
  for (v = *head; v != NULL; v = v->next) n++;
  return n;
}
const char *mrbbc_ivar_name(const MV *self, long i) {
  MIvar *v = ivar_at(self, i);
  return v ? v->name : "";
}
void mrbbc_ivar_value(MV *dst, const MV *self, long i) {
  MIvar *v = ivar_at(self, i);
  *dst = v ? v->val : nil_value();
}
/* whether a program object's class (or an ancestor) defines name; no raise (the dispatch checks the arity when it calls) */
int mrbbc_responds(const MV *recv, const char *name) {
  MClass *where = NULL;
  if (tag_of(recv) != MRBBC_OBJ) return 0;
  if (find_obj_sdef(recv, name) != NULL) return 1;
  return find_chain(obj_of(recv)->cls, name, &where) != NULL;
}
/* an array's element i, set in place (the sort! of the compatibility layer writes its result back) */
void mrbbc_ary_set(MV *ary, long i, const MV *v) {
  MAry *a = ary_of(ary);
  check_mutable(ary);
  if (i < 0 || i >= a->len) mrbbc_raise("IndexError", "array index out of range");
  a->items[i] = *v;
}
/* whether a constant of this name is defined (a program class or a host constant), without raising */
int mrbbc_const_defined(const char *name) {
  MV probe;
  if (find_class(name) != NULL || core_class(name) != NULL) return 1;
  return host_constant(&probe, name);
}

/* a string's length set to n (the bytes past the old length are zero), and the bytes p..p+n appended to it: the storage grows
 * in place (realloc; the collector frees the buffer it holds when the string is swept) */
void mrbbc_str_resize(MV *s, long n) {
  MStr *st;
  check_mutable(s);
  st = str_of(s);
  if (n < 0 || (uint64_t)n > UINT32_MAX - sizeof(MStr) - 1) mrbbc_raise("ArgumentError", "argument too big");
  str_reserve(st, (size_t)n + 1); /* doubles the capacity, and counts only the bytes added (appends are amortized) */
  if (n > st->len) memset(st->p + st->len, 0, (size_t)(n - st->len));
  st->len = n;
  st->p[n] = '\0';
}
void mrbbc_str_append(MV *s, const char *p, long n) {
  long old = str_of(s)->len;
  mrbbc_str_resize(s, old + n);
  if (n > 0) memmove(str_of(s)->p + old, p, (size_t)n);
}

/* ---- SEND0 builtins past MRBBC_M_ODD_P (mrbbc_send0 hands codes from MRBBC_M_CHR on to send0_more) ---- */

/* Array#flatten into out: each element that is an Array is flattened in turn. stack holds the Arrays being flattened, so an
 * Array that contains itself is the ArgumentError CRuby raises. No program code runs, so only out needs a root. */
static void flatten_into(MV *out, const MV *ary, const MAry **stack, int depth) {
  long i;
  int d;
  if (depth == 64) mrbbc_raise("NotImplementedError", "Array#flatten deeper than 64 levels is not lowered yet");
  for (d = 0; d < depth; d++)
    if (stack[d] == ary_of(ary)) mrbbc_raise("ArgumentError", "tried to flatten recursive array");
  stack[depth] = ary_of(ary);
  for (i = 0; i < ary_of(ary)->len; i++) {
    MV item = ary_of(ary)->items[i];
    if (tag_of(&item) == MRBBC_ARY) flatten_into(out, &ary_of(ary)->items[i], stack, depth + 1);
    else mrbbc_ary_push(out, &item);
  }
}

static void send0_more(MV *dst, const MV *recv, int m) {
  MV roots[3];
  MrbbcGCFrame frame;
  long i;
  if (m >= MRBBC_M_REAL && m <= MRBBC_M_REAL_P) {
    num_complex_send0(dst, recv, m);
    return;
  }
  switch (m) {
    case MRBBC_M_TO_INT:
      if (tag_of(recv) == MRBBC_BIG) mrbbc_raise("RangeError", "integer out of range");
      *dst = int_value(int_arg(recv));
      return;
    case MRBBC_M_SVALUE:
      if (tag_of(recv) != MRBBC_ARY) no_method("__svalue", recv);
      *dst = ary_of(recv)->len == 0 ? nil_value() : ary_of(recv)->len == 1 ? ary_of(recv)->items[0] : *recv;
      return;
    case MRBBC_M_PATH:
      /* File#path, a Location's path, and a URI's path (its @path too) */
      if ((tag_of(recv) != MRBBC_OBJ ||
           (strcmp(obj_of(recv)->cls->name, "File") != 0 && obj_of(recv)->cls != builtin_cls(BC_LOCATION))) &&
          !is_uri_object(recv))
        no_method("path", recv);
      mrbbc_getiv(dst, recv, "@path");
      return;
    case MRBBC_M_HASH: {
      /* Match mruby's byte hash independently of the host word size. */
      uint32_t hash = UINT32_C(0x811c9dc5);
      const MStr *str;
      if (tag_of(recv) == MRBBC_OBJ && member_class(recv) != NULL) {
        *dst = int_value(data_hash(recv, 0));
        return;
      }
      if (tag_of(recv) != MRBBC_STR) {
        /* Object#hash of the other values (Kernel#hash): consistent with eql? (value_hash) */
        hash_of_value(dst, recv);
        return;
      }
      str = str_of(recv);
      for (i = 0; i < str->len; i++) {
        hash *= UINT32_C(0x01000193);
        hash ^= (unsigned char)str->p[i];
      }
      *dst = int_value((int64_t)hash);
      return;
    }
    case MRBBC_M_HASH_INVERT:
      hash_invert(dst, recv);
      return;
    case MRBBC_M_UNIQ_BANG:
      ary_uniq_by(dst, recv, NULL, 1);
      return;
    case MRBBC_M_CURRENT:
    case MRBBC_M_STAT:
      if (tag_of(recv) == MRBBC_OBJ && (ivar_defined(recv, "file_fd") || ivar_defined(recv, "file_data"))) {
        MV argv[1];
        argv[0] = *recv;
        mrbbc_host_send(dst, argv, 0, "stat");
        return;
      }
      sys_send0(dst, recv, m);
      return;
    case MRBBC_M_EACH_INDEX: {
      /* each_index without a block: the Array of the indices (the approximation of the Enumerator, as each_char's is) */
      MV out;
      if (tag_of(recv) != MRBBC_ARY) no_method("each_index", recv);
      out = new_ary_value(ary_of(recv)->len);
      for (i = 0; i < ary_of(recv)->len; i++) ary_of(&out)->items[ary_of(&out)->len++] = int_value(i);
      *dst = out;
      return;
    }
    case MRBBC_M_BIT_LENGTH: {
      /* Integer#bit_length: the bits of the magnitude (of ~x for a negative x), not counting the sign */
      int64_t v;
      int bits = 0;
      if (tag_of(recv) == MRBBC_BIG) mrbbc_raise("NotImplementedError", "bit_length of a Bignum is not lowered yet");
      if (tag_of(recv) != MRBBC_INT) no_method("bit_length", recv);
      v = int_of(recv);
      if (v < 0) v = ~v;
      while (v != 0) { bits++; v >>= 1; }
      *dst = int_value(bits);
      return;
    }
    case MRBBC_M_COMPARE_BY_IDENTITY:
      /* Hash#compare_by_identity: the receiver, whose keys are compared by identity from now on (its existing keys stay) */
      if (tag_of(recv) != MRBBC_HASH) no_method("compare_by_identity", recv);
      check_mutable(recv);
      hash_of(recv)->ident = 1;
      hash_dirty(hash_of(recv));
      *dst = *recv;
      return;
    case MRBBC_M_SUM:
      /* String#sum (no argument): the bytes' sum modulo 2**16; Array#sum (no argument, no block) of Integers */
      if (tag_of(recv) == MRBBC_STR) {
        const MStr *s = str_of(recv);
        uint64_t total = 0;
        for (i = 0; i < s->len; i++) total += (unsigned char)s->p[i];
        *dst = int_value((int64_t)(total & 0xffff));
        return;
      }
      if (tag_of(recv) == MRBBC_ARY) {
        int64_t total = 0;
        for (i = 0; i < ary_of(recv)->len; i++) {
          const MV *x = &ary_of(recv)->items[i];
          if (tag_of(x) != MRBBC_INT || __builtin_add_overflow(total, int_of(x), &total))
            mrbbc_raise("NotImplementedError", "Array#sum of these elements is not lowered yet");
        }
        *dst = int_value(total);
        return;
      }
      no_method("sum", recv);
    case MRBBC_M_SPLIT:
      /* String#split with no argument: awk-style fields on ASCII whitespace, as split(" ") */
      if (tag_of(recv) != MRBBC_STR) no_method("split", recv);
      str_split_awk(dst, recv, 0);
      return;
    case MRBBC_M_ANCESTORS:
      *dst = ancestors_of(recv);
      return;
    case MRBBC_M_CHR: {
      /* Integer#chr: one byte, US-ASCII below 128 and ASCII-8BIT up to 255, as CRuby's (no encoding argument) */
      char ch;
      if (tag_of(recv) != MRBBC_INT) no_method("chr", recv);
      if (int_of(recv) < 0 || int_of(recv) > 255) {
        char msg[96];
        snprintf(msg, sizeof msg, "%lld out of char range", (long long)int_of(recv));
        mrbbc_raise("RangeError", msg);
      }
      ch = (char)int_of(recv);
      *dst = new_str_enc(int_of(recv) < 128 ? MRBBC_ENC_USASCII : MRBBC_ENC_BINARY, &ch, 1);
      return;
    }
    case MRBBC_M_MIN: {
      /* Array#min with no block: the comparisons of Array#max, reversed (the first of equal elements is kept) */
      MV r;
      if (tag_of(recv) != MRBBC_ARY) no_method("min", recv);
      r = ary_of(recv)->len ? ary_of(recv)->items[0] : nil_value();
      for (i = 1; i < ary_of(recv)->len; i++) {
        const MV *item = &ary_of(recv)->items[i];
        int less;
        if (tag_of(item) == MRBBC_INT && tag_of(&r) == MRBBC_INT) less = int_of(item) < int_of(&r);
        else if (is_num(item) && is_num(&r)) {
          double x = num_double(item), y = num_double(&r);
          if (isnan(x) || isnan(y)) mrbbc_raise("ArgumentError", "comparison of Float with Float failed");
          less = x < y;
        } else if (tag_of(item) == MRBBC_STR && tag_of(&r) == MRBBC_STR) less = str_order(item, &r) < 0;
        else if (tag_of(item) == MRBBC_SYM && tag_of(&r) == MRBBC_SYM) less = strcmp(sym_of(item), sym_of(&r)) < 0;
        else if (tag_of(item) == MRBBC_TIME && tag_of(&r) == MRBBC_TIME) less = time_key_cmp(item, &r) < 0;
        else mrbbc_raise("NotImplementedError", "Array#min comparison of these values is not lowered yet");
        if (less) r = *item;
      }
      *dst = r;
      return;
    }
    case MRBBC_M_MINMAX:
      /* Array#minmax with no block: [min, max], each by the comparisons of the blockless min and max (the first of equal
       * elements is kept, as CRuby's rb_ary_minmax and mruby's Enumerable#minmax do); an empty Array gives [nil, nil] */
      if (tag_of(recv) != MRBBC_ARY) no_method("minmax", recv);
      mrbbc_gc_enter(&frame, roots, 3);
      roots[0] = *recv;
      mrbbc_send0(&roots[1], &roots[0], MRBBC_M_MIN);
      mrbbc_send0(&roots[2], &roots[0], MRBBC_M_MAX);
      roots[0] = new_ary_value(2);
      mrbbc_ary_push(&roots[0], &roots[1]);
      mrbbc_ary_push(&roots[0], &roots[2]);
      *dst = roots[0];
      mrbbc_gc_leave(&frame);
      return;
    case MRBBC_M_FLATTEN:
    case MRBBC_M_COMPACT: {
      /* Array#flatten (every level) and Array#compact (the elements other than nil): new, unfrozen Arrays */
      const MAry *stack[64];
      if (tag_of(recv) != MRBBC_ARY) no_method(m == MRBBC_M_FLATTEN ? "flatten" : "compact", recv);
      mrbbc_gc_enter(&frame, roots, 3);
      roots[0] = *recv;
      roots[1] = new_ary_value(ary_of(&roots[0])->len);
      if (m == MRBBC_M_FLATTEN) {
        flatten_into(&roots[1], &roots[0], stack, 0);
      } else {
        for (i = 0; i < ary_of(&roots[0])->len; i++) {
          roots[2] = ary_of(&roots[0])->items[i];
          if (tag_of(&roots[2]) != MRBBC_NIL) mrbbc_ary_push(&roots[1], &roots[2]);
        }
      }
      *dst = roots[1];
      mrbbc_gc_leave(&frame);
      return;
    }
    case MRBBC_M_CHARS:
    case MRBBC_M_BYTES: {
      /* String#chars (a UTF-8 String by its characters, an invalid byte alone; US-ASCII and ASCII-8BIT by bytes; each piece
       * keeps the receiver's encoding) and String#bytes (the Integers of the bytes) */
      if (tag_of(recv) != MRBBC_STR) no_method(m == MRBBC_M_CHARS ? "chars" : "bytes", recv);
      mrbbc_gc_enter(&frame, roots, 3);
      roots[0] = *recv;
      roots[1] = new_ary_value(0);
      for (i = 0; i < str_of(&roots[0])->len;) {
        long span = 1;
        if (m == MRBBC_M_BYTES) {
          roots[2] = int_value((unsigned char)str_of(&roots[0])->p[i]);
        } else {
          if (str_of(&roots[0])->enc == MRBBC_ENC_UTF8) {
            span = utf8_span(str_of(&roots[0])->p + i, str_of(&roots[0])->len - i);
            if (span < 1) span = 1;
          }
          roots[2] = new_str_enc(str_of(&roots[0])->enc, str_of(&roots[0])->p + i, span);
        }
        mrbbc_ary_push(&roots[1], &roots[2]);
        i += span;
      }
      *dst = roots[1];
      mrbbc_gc_leave(&frame);
      return;
    }
    case MRBBC_M_UPLUS:
      /* +@ of a number is the number itself; of a String, the String when it is not frozen, else an unfrozen copy */
      if (tag_of(recv) == MRBBC_STR) {
        *dst = value_frozen(recv) ? new_str_enc(str_of(recv)->enc, str_of(recv)->p, str_of(recv)->len) : *recv;
        return;
      }
      if (tag_of(recv) != MRBBC_INT && tag_of(recv) != MRBBC_FLT && tag_of(recv) != MRBBC_BIG) no_method("+@", recv);
      *dst = *recv;
      return;
    case MRBBC_M_COUNT:
      /* count with no argument and no block: the size of an Array or a Hash; String#count needs its character set */
      if (tag_of(recv) == MRBBC_ARY) *dst = int_value(ary_of(recv)->len);
      else if (tag_of(recv) == MRBBC_HASH) *dst = int_value(hash_of(recv)->len);
      else if (tag_of(recv) == MRBBC_STR) mrbbc_raise("ArgumentError", "wrong number of arguments (given 0, expected 1+)");
      else no_method("count", recv);
      return;
    case MRBBC_M_ASCII_ONLY_P: {
      /* String#ascii_only?: every byte below 128, whatever the tag (an ASCII-8BIT string of such bytes is too) */
      long i, n;
      int ok = 1;
      if (tag_of(recv) != MRBBC_STR) no_method("ascii_only?", recv);
      n = str_of(recv)->len;
      for (i = 0; i < n && ok; i++) ok = (unsigned char)str_of(recv)->p[i] < 0x80;
      *dst = bool_value(ok);
      return;
    }
    default:
      mrbbc_raise("NotImplementedError", "this method is not lowered yet");
  }
}

/* String#to_i(base): leading whitespace, a sign, the base's own prefix (0b, 0o or 0, 0d, 0x) when the base is 2, 8, 10 or
 * 16, then the digits of the base with single underscores between them, as CRuby's; nothing valid is 0. */
static void str_to_i_base(MV *dst, const MStr *s, int64_t base) {
  long i = 0, end = s->len, digits = 0;
  int neg = 0;
  MBig acc;
  if (base < 2 || base > 36) {
    char msg[64];
    snprintf(msg, sizeof msg, "invalid radix %lld", (long long)base);
    mrbbc_raise("ArgumentError", msg);
  }
  while (i < end && awk_space(s->p[i])) i++;
  if (i < end && (s->p[i] == '+' || s->p[i] == '-')) { neg = s->p[i] == '-'; i++; }
  if (i + 1 < end && s->p[i] == '0') {
    char p = (char)(s->p[i + 1] | 0x20);
    if ((base == 16 && p == 'x') || (base == 2 && p == 'b') || (base == 8 && p == 'o') || (base == 10 && p == 'd')) i += 2;
  }
  bn_zero(&acc, 0);
  for (; i < end; i++) {
    char c = (char)s->p[i];
    int v = c >= '0' && c <= '9' ? c - '0' : (c | 0x20) >= 'a' && (c | 0x20) <= 'z' ? (c | 0x20) - 'a' + 10 : 99;
    if (c == '_' && digits > 0 && i + 1 < end) {
      char nx = (char)(s->p[i + 1] | 0x20);
      int nv = s->p[i + 1] >= '0' && s->p[i + 1] <= '9' ? s->p[i + 1] - '0' : nx >= 'a' && nx <= 'z' ? nx - 'a' + 10 : 99;
      if (nv < base) continue;
    }
    if (v >= base) break;
    bn_muladd(&acc, (uint32_t)base, (uint32_t)v);
    digits++;
  }
  acc.neg = neg;
  bn_trim(&acc);
  bn_to_mv(dst, &acc);
  bn_free(&acc);
}

/* String#count's character set: a table of the bytes it names (ranges a-z, a leading ^ negates when more follows). An
 * ASCII set only. */
static void count_set(unsigned char table[256], const MStr *set) {
  long i = 0;
  int neg = 0, b;
  memset(table, 0, 256);
  for (b = 0; b < set->len; b++)
    if ((unsigned char)set->p[b] >= 0x80) mrbbc_raise("NotImplementedError", "String#count with a non-ASCII set is not lowered yet");
  if (set->len > 1 && set->p[0] == '^') { neg = 1; i = 1; }
  for (; i < set->len; i++) {
    unsigned char lo = (unsigned char)set->p[i], hi = lo;
    if (i + 2 < set->len && set->p[i + 1] == '-') { hi = (unsigned char)set->p[i + 2]; i += 2; }
    if (lo > hi) {
      char msg[96];
      snprintf(msg, sizeof msg, "invalid range \"%c-%c\" in string transliteration", lo, hi);
      mrbbc_raise("ArgumentError", msg);
    }
    for (b = lo; b <= hi; b++) table[b] = 1;
  }
  if (neg)
    for (b = 0; b < 256; b++) table[b] = !table[b];
}

/* The one-argument builtins (mrbbc_send1_more, by code): String#to_i(base), count(obj) of an Array (==) or a String (its
 * character set), Array#take(n), Array#delete_at(index), and replace(other) of an Array or a String. */
void mrbbc_send1_more(MV *dst, const MV *recv, const MV *arg, int which) {
#ifdef MRBBC_USED_SEND1_MORE
  BUILTIN_USED(MRBBC_USED_SEND1_MORE, "mrbbc_send1_more", which);
#endif
  char msg[160];
  long i, n;
  if (is_set(recv) && (which == MRBBC_S1_COUNT || which == MRBBC_S1_TAKE || which == MRBBC_S1_EACH_SLICE)) {
    /* Enumerable's count(x), take(n) and each_slice(n) */
    SET_AS_ARRAY(recv, 0, mrbbc_send1_more(dst, set_ary_, arg, which));
    return;
  }
  switch (which) {
    case MRBBC_S1_TO_I:
      if (tag_of(recv) != MRBBC_STR) mrbbc_raise("ArgumentError", "wrong number of arguments (given 1, expected 0)");
      if (tag_of(arg) != MRBBC_INT) mrbbc_raise("NotImplementedError", "to_i with a base of this kind is not lowered yet");
      str_to_i_base(dst, str_of(recv), int_of(arg));
      return;
    case MRBBC_S1_COUNT:
      if (tag_of(recv) == MRBBC_STR) {
        unsigned char table[256];
        const MStr *s;
        if (tag_of(arg) != MRBBC_STR) {
          snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(arg));
          mrbbc_raise("TypeError", msg);
        }
        count_set(table, str_of(arg));
        s = str_of(recv);
        n = 0;
        for (i = 0; i < s->len;) {
          long span = s->enc == MRBBC_ENC_UTF8 ? utf8_span(s->p + i, s->len - i) : 1;
          if (span < 1) span = 1;
          /* a multi-byte character is in a negated set only (the set is ASCII) */
          if (span == 1 ? table[(unsigned char)s->p[i]] : table[0x80]) n++;
          i += span;
        }
        *dst = int_value(n);
        return;
      }
      if (tag_of(recv) == MRBBC_ARY) {
        MV roots[3];
        MrbbcGCFrame frame;
        mrbbc_gc_enter(&frame, roots, 3);
        roots[0] = *recv;
        roots[1] = *arg;
        n = 0;
        for (i = 0; i < ary_of(&roots[0])->len; i++) {
          MV eq = nil_value();
          roots[2] = ary_of(&roots[0])->items[i];
          mrbbc_binop(MRBBC_OP_EQ, &eq, &roots[2], &roots[1]);
          if (mrbbc_unwinding()) break;
          if (mrbbc_truthy_ptr(&eq)) n++;
        }
        *dst = int_value(n);
        mrbbc_gc_leave(&frame);
        return;
      }
      no_method("count", recv);
    case MRBBC_S1_TAKE:
      if (lazy_value(recv)) {
        if (tag_of(arg) != MRBBC_INT) mrbbc_raise("TypeError", "no implicit conversion into Integer");
        if (int_of(arg) < 0) mrbbc_raise("ArgumentError", "attempt to take negative size");
        lazy_add(dst, recv, LZ_TAKE, arg);
        return;
      }
      /* fall through */
    case MRBBC_S1_DELETE_AT: {
      int64_t k;
      if (tag_of(recv) != MRBBC_ARY) no_method(which == MRBBC_S1_TAKE ? "take" : "delete_at", recv);
      if (tag_of(arg) != MRBBC_INT) {
        snprintf(msg, sizeof msg, "no implicit conversion of %s into Integer", type_text(arg));
        mrbbc_raise("TypeError", msg);
      }
      k = int_of(arg);
      if (which == MRBBC_S1_TAKE) {
        MV out;
        if (k < 0) mrbbc_raise("ArgumentError", "attempt to take negative size");
        n = k < ary_of(recv)->len ? (long)k : ary_of(recv)->len;
        out = new_ary_value(n);
        for (i = 0; i < n; i++) ary_of(&out)->items[ary_of(&out)->len++] = ary_of(recv)->items[i];
        *dst = out;
        return;
      }
      check_mutable(recv);
      n = ary_of(recv)->len;
      if (k < 0) k += n;
      if (k < 0 || k >= n) { *dst = nil_value(); return; }
      {
        /* dst may be the receiver's register: the removed element is set last */
        MAry *items = ary_of(recv);
        MV removed = items->items[k];
        for (i = (long)k; i + 1 < n; i++) items->items[i] = items->items[i + 1];
        items->len = n - 1;
        *dst = removed;
      }
      return;
    }
    case MRBBC_S1_CLOCK_GETTIME:
      sys_clock_gettime(dst, recv, arg);
      return;
    case MRBBC_S1_SLICE_BANG:
      slice_bang1(dst, recv, arg);
      return;
    case MRBBC_S1_EACH_SLICE:
      if (lazy_value(recv)) {
        if (tag_of(arg) != MRBBC_INT) mrbbc_raise("TypeError", "no implicit conversion into Integer");
        if (int_of(arg) <= 0) mrbbc_raise("ArgumentError", "invalid slice size");
        lazy_add(dst, recv, LZ_EACH_SLICE, arg);
        return;
      }
      {
      /* Array#each_slice(k) without a block: the Array of the slices, runs of k elements as new Arrays (the last may be
       * shorter). That is the Enumerator's to_a: the lowering takes an Array for the Enumerator, as each_char's. */
      MV out, slice;
      int mark;
      int64_t k;
      if (tag_of(recv) != MRBBC_ARY) mrbbc_raise("NotImplementedError", "each_slice of this receiver is not lowered yet");
      if (tag_of(arg) != MRBBC_INT) mrbbc_raise("NotImplementedError", "each_slice of a size of this kind is not lowered yet");
      k = int_of(arg);
      if (k <= 0) mrbbc_raise("ArgumentError", "invalid slice size");
      n = ary_of(recv)->len;
      out = new_ary_value(n == 0 ? 0 : (long)((n - 1) / k + 1));
      slice = nil_value();
      mark = gc_protect(&out);
      gc_protect(&slice);
      for (i = 0; i < ary_of(recv)->len; i += (long)k) {
        long j, m = ary_of(recv)->len - i < k ? ary_of(recv)->len - i : (long)k;
        slice = new_ary_value(m);
        for (j = 0; j < m; j++) ary_of(&slice)->items[ary_of(&slice)->len++] = ary_of(recv)->items[i + j];
        mrbbc_ary_push(&out, &slice);
      }
      gc_unprotect(mark);
      *dst = out;
      return;
    }
    case MRBBC_S1_EACH_CONS: {
      /* Array#each_cons(k) without a block: the Array of runs of k consecutive elements as new Arrays. */
      MV out, slice;
      int mark;
      int64_t k;
      if (tag_of(recv) != MRBBC_ARY) mrbbc_raise("NotImplementedError", "each_cons of this receiver is not lowered yet");
      if (tag_of(arg) != MRBBC_INT) mrbbc_raise("NotImplementedError", "each_cons of a size of this kind is not lowered yet");
      k = int_of(arg);
      if (k <= 0) mrbbc_raise("ArgumentError", "invalid size");
      n = ary_of(recv)->len;
      out = new_ary_value(k > n ? 0 : (long)(n - k + 1));
      slice = nil_value();
      mark = gc_protect(&out);
      gc_protect(&slice);
      for (i = 0; i + k <= ary_of(recv)->len; i++) {
        long j;
        slice = new_ary_value((long)k);
        for (j = 0; j < k; j++) ary_of(&slice)->items[ary_of(&slice)->len++] = ary_of(recv)->items[i + j];
        mrbbc_ary_push(&out, &slice);
      }
      gc_unprotect(mark);
      *dst = out;
      return;
    }
    case MRBBC_S1_HASH_DEFAULT_EQ: {
      if (tag_of(recv) != MRBBC_HASH) no_method("default=", recv);
      check_mutable(recv);
      hash_of(recv)->dflt = nil_value();
      hash_of(recv)->dflt_val = *arg;
      hash_of(recv)->has_dflt = 1;
      *dst = *arg;
      return;
    }
    case MRBBC_S1_MATCH_BEGIN:
    case MRBBC_S1_MATCH_END:
    case MRBBC_S1_MATCH_OFFSET: {
      const MMatch *m;
      const MStr *s;
      long idx;
      if (tag_of(recv) != MRBBC_MATCH)
        no_method(which == MRBBC_S1_MATCH_BEGIN ? "begin" : which == MRBBC_S1_MATCH_END ? "end" : "offset", recv);
      if (tag_of(arg) != MRBBC_INT)
        mrbbc_raise("NotImplementedError", "MatchData#begin/end/offset with a non-Integer index is not lowered yet");
      m = match_of(recv);
      idx = (long)int_of(arg);
      if (idx < 0 || idx >= m->n) {
        snprintf(msg, sizeof msg, "index %ld out of matches", idx);
        mrbbc_raise("IndexError", msg);
      }
      if (m->pos[2 * idx] < 0) {
        if (which == MRBBC_S1_MATCH_OFFSET) {
          MV a = new_ary_value(2), nil = nil_value();
          int mark = gc_protect(&a);
          mrbbc_ary_push(&a, &nil);
          mrbbc_ary_push(&a, &nil);
          gc_unprotect(mark);
          *dst = a;
        } else {
          *dst = nil_value();
        }
        return;
      }
      s = str_of(&m->str);
      if (which == MRBBC_S1_MATCH_BEGIN) {
        *dst = int_value(match_char_offset(s, m->pos[2 * idx]));
      } else if (which == MRBBC_S1_MATCH_END) {
        *dst = int_value(match_char_offset(s, m->pos[2 * idx + 1]));
      } else {
        MV a = new_ary_value(2);
        MV b = int_value(match_char_offset(s, m->pos[2 * idx]));
        MV e = int_value(match_char_offset(s, m->pos[2 * idx + 1]));
        int mark = gc_protect(&a);
        mrbbc_ary_push(&a, &b);
        mrbbc_ary_push(&a, &e);
        gc_unprotect(mark);
        *dst = a;
      }
      return;
    }
    case MRBBC_S1_COVER:
      /* Range#cover? of an Integer: the bounds check of Range#=== */
      if (tag_of(recv) != MRBBC_RANGE) no_method("cover?", recv);
      mrbbc_regex_send(dst, recv, arg, MRBBC_RX_EQQ);
      return;
    case MRBBC_S1_REPLACE:
      if (tag_of(recv) == MRBBC_ARY) {
        MV copy;
        if (tag_of(arg) != MRBBC_ARY) {
          snprintf(msg, sizeof msg, "no implicit conversion of %s into Array", type_text(arg));
          mrbbc_raise("TypeError", msg);
        }
        check_mutable(recv);
        if (ary_of(arg) == ary_of(recv)) { *dst = *recv; return; }
        /* the other Array's elements, copied first (it may alias the receiver's storage only when it is the receiver) */
        n = ary_of(arg)->len;
        copy = new_ary_value(n);
        for (i = 0; i < n; i++) ary_of(&copy)->items[ary_of(&copy)->len++] = ary_of(arg)->items[i];
        {
          int mark = gc_protect(&copy);
          ary_of(recv)->len = 0;
          for (i = 0; i < n; i++) mrbbc_ary_push((MV *)recv, &ary_of(&copy)->items[i]);
          gc_unprotect(mark);
        }
        *dst = *recv;
        return;
      }
      if (tag_of(recv) == MRBBC_STR) {
        if (tag_of(arg) != MRBBC_STR) {
          snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(arg));
          mrbbc_raise("TypeError", msg);
        }
        check_mutable(recv);
        if (str_of(arg) != str_of(recv)) {
          MV keep = *arg;
          int mark = gc_protect(&keep);
          mrbbc_str_resize((MV *)recv, 0);
          mrbbc_str_append((MV *)recv, str_of(&keep)->p, str_of(&keep)->len);
          str_of(recv)->enc = str_of(&keep)->enc;
          gc_unprotect(mark);
        }
        *dst = *recv;
        return;
      }
      no_method("replace", recv);
    default:
      mrbbc_raise("NotImplementedError", "this method is not lowered yet");
  }
}

/* ---- the last match ($~, $1..$9, $&, $`, $', $+) ---- */
void mrbbc_match_global(MV *dst, int which) {
  const MMatch *m;
  long k;
  if (!last_match_ready || tag_of(&last_match_v) != MRBBC_MATCH) {
    *dst = nil_value();
    return;
  }
  if (which == MRBBC_MG_MATCH) {
    *dst = last_match_v;
    return;
  }
  m = match_of(&last_match_v);
  if (which >= 0) {
    *dst = which < m->n ? match_group(&last_match_v, which) : nil_value();
    return;
  }
  if (which == MRBBC_MG_PRE) {
    *dst = new_str_enc(str_of(&m->str)->enc, str_of(&m->str)->p, m->pos[0]);
    return;
  }
  if (which == MRBBC_MG_POST) {
    *dst = new_str_enc(str_of(&m->str)->enc, str_of(&m->str)->p + m->pos[1], str_of(&m->str)->len - m->pos[1]);
    return;
  }
  /* $+: the last group that matched (CRuby's rb_reg_last_paren_match), nil without one */
  for (k = m->n - 1; k > 0 && m->pos[2 * k] < 0; k--) {}
  *dst = k > 0 ? match_group(&last_match_v, k) : nil_value();
}

/* sub, gsub, sub! and gsub! of the String recv with pat and a block (blk), or (blk NULL) sub! and gsub! with the String repl.
 * The block gets each matched String, with $~ set to its match; its value's to_s replaces the match. The bang forms change
 * recv in place and give nil when nothing matched. The subject is a copy of recv, so a block that changes recv does not move
 * the search. A block that unwinds (break, a nonlocal return, an exception) stops the method; dst is not written then. */
static void str_sub_core(MV *dst, const MV *recv, const MV *pat, const MV *repl, const MV *blk, int global, int bang) {
  MV roots[9];
  MrbbcGCFrame frame;
  const MV *rxv;
  OnigRegion *region;
  Buf b = BUF_INIT;
  long last = 0, len;
  int matched = 0, stop = 0;
  unsigned char enc = str_of(recv)->enc;
  if (blk == NULL && tag_of(repl) != MRBBC_STR)
    mrbbc_raise("NotImplementedError", "a sub! or gsub! replacement that is not a String is not lowered yet");
  if (blk != NULL && tag_of(blk) != MRBBC_BLK) mrbbc_raise("NotImplementedError", "sub or gsub with a block of this kind is not lowered yet");
  mrbbc_gc_enter(&frame, roots, 9);
  roots[0] = *recv;
  roots[1] = new_str_enc(enc, str_of(recv)->p, str_of(recv)->len);  /* the subject */
  roots[2] = nil_value();
  rxv = pattern_regexp(pat, &roots[2]);
  if (rxv == pat) roots[2] = *pat;
  rxv = &roots[2];
  roots[3] = blk ? *blk : nil_value();
  roots[4] = nil_value();  /* argv[0] of a yield: the receiver slot; argv[1]: roots[5] */
  roots[7] = blk ? nil_value() : *repl;
  len = str_of(&roots[1])->len;
  region = rx_region_new();
  while (regex_search(rx_of(rxv), &roots[1], last, region) >= 0) {
    long beg = region->beg[0], end = region->end[0];
    matched = 1;
    buf_put(&b, str_of(&roots[1])->p + last, (size_t)(beg - last));
    if (blk) {
      roots[8] = new_match_shared(&roots[1], region);
      set_last_match(&roots[8]);
      roots[5] = new_str_enc(enc, str_of(&roots[1])->p + beg, end - beg);
      mrbbc_yield(&roots[6], &roots[3], &roots[4], 1);
      if (mrbbc_unwinding()) { stop = 1; break; }
      roots[6] = to_s_string(&roots[6]);
      if (mrbbc_unwinding()) { stop = 1; break; }
      buf_put(&b, str_of(&roots[6])->p, (size_t)str_of(&roots[6])->len);
    } else {
      expand_replacement(&b, str_of(&roots[7]), str_of(&roots[1])->p, region);
    }
    last = end;
    if (!global) break;
    if (beg == end) {
      long step;
      if (end >= len) break;
      step = utf8_step(str_of(&roots[1])->p + end, str_of(&roots[1])->p + len);
      buf_put(&b, str_of(&roots[1])->p + end, (size_t)step);
      last = end + step;
    }
  }
  rx_region_free(region);
  if (stop) {
    buf_release(&b);
    mrbbc_gc_leave(&frame);
    return;
  }
  if (!matched && blk) {
    MV none = nil_value();
    set_last_match(&none);
  }
  if (!matched) {
    buf_release(&b);
    /* sub gives the receiver itself (as mrbbc_str_sub does), gsub a copy, and the bang forms nil */
    roots[6] = bang ? nil_value() : global ? new_str_enc(enc, str_of(&roots[1])->p, len) : roots[0];
  } else {
    buf_put(&b, str_of(&roots[1])->p + last, (size_t)(len - last));
    if (bang) {
      check_mutable(&roots[0]);
      mrbbc_str_resize(&roots[0], 0);
      mrbbc_str_append(&roots[0], b.p ? b.p : "", (long)b.n);
      roots[6] = roots[0];
    } else {
      roots[6] = new_str_enc(enc, b.p ? b.p : "", (long)b.n);
    }
    buf_release(&b);
  }
  *dst = roots[6];
  mrbbc_gc_leave(&frame);
}

/* scan(pat) { |m| }: each match yields the matched String, or the Array of its groups when the pattern has any, with $~ set
 * to the match; the receiver. */
static void str_scan_blk(MV *dst, const MV *recv, const MV *pat, const MV *blk) {
  MV roots[9];
  MrbbcGCFrame frame;
  const MV *rxv;
  OnigRegion *region;
  long last = 0, len, k;
  int stop = 0, matched = 0;
  unsigned char enc = str_of(recv)->enc;
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("NotImplementedError", "scan with a block of this kind is not lowered yet");
  mrbbc_gc_enter(&frame, roots, 9);
  roots[0] = *recv;
  roots[1] = new_str_enc(enc, str_of(recv)->p, str_of(recv)->len);
  roots[2] = nil_value();
  rxv = pattern_regexp(pat, &roots[2]);
  if (rxv == pat) roots[2] = *pat;
  rxv = &roots[2];
  roots[3] = *blk;
  roots[4] = nil_value();
  len = str_of(&roots[1])->len;
  region = rx_region_new();
  for (;;) {
    long from = last, beg, end;
    if (regex_search(rx_of(rxv), &roots[1], from, region) < 0) break;
    matched = 1;
    beg = region->beg[0];
    end = region->end[0];
    roots[8] = new_match_shared(&roots[1], region);
    set_last_match(&roots[8]);
    if (region->num_regs == 1) {
      roots[5] = new_str_enc(enc, str_of(&roots[1])->p + beg, end - beg);
    } else {
      roots[5] = new_ary_value(region->num_regs - 1);
      for (k = 1; k < region->num_regs; k++) {
        roots[7] = group_str(&roots[1], region, k);
        mrbbc_ary_push(&roots[5], &roots[7]);
      }
    }
    mrbbc_yield(&roots[6], &roots[3], &roots[4], 1);
    if (mrbbc_unwinding()) { stop = 1; break; }
    if (beg == end) last = len > end ? end + utf8_step(str_of(&roots[1])->p + from, str_of(&roots[1])->p + len) : end + 1;
    else last = end;
  }
  rx_region_free(region);
  if (!stop) {
    if (!matched) {
      MV none = nil_value();
      set_last_match(&none);
    }
    *dst = roots[0];
  }
  mrbbc_gc_leave(&frame);
}

static void str_sub_blk(MV *dst, const MV *recv, const MV *blk, const MV *args, long nargs, int which) {
  char msg[96];
  if (nargs != 1) {
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1)", nargs);
    mrbbc_raise("ArgumentError", msg);
  }
  if (which == MRBBC_B_SCAN) {
    str_scan_blk(dst, recv, &args[0], blk);
    return;
  }
  if (which == MRBBC_B_SUB_BANG || which == MRBBC_B_GSUB_BANG) check_mutable(recv);
  str_sub_core(dst, recv, &args[0], NULL, blk, which == MRBBC_B_GSUB || which == MRBBC_B_GSUB_BANG,
               which == MRBBC_B_SUB_BANG || which == MRBBC_B_GSUB_BANG);
}

/* Array#zip(*others): the Array of [self[i], other1[i], ...] for each index of self (nil past an other's end); with a block
 * (blk not NULL), each such Array is yielded and the result is nil. The others must be Arrays. */
static void ary_zip(MV *dst, const MV *recv, const MV *args, long nargs, const MV *blk) {
  MV roots[7];
  MrbbcGCFrame frame;
  long i, j, n;
  char msg[160];
  if (tag_of(recv) != MRBBC_ARY) no_method("zip", recv);
  for (j = 0; j < nargs; j++) {
    if (tag_of(&args[j]) != MRBBC_ARY) {
      snprintf(msg, sizeof msg, "zip of %s (not an Array) is not lowered yet", type_text(&args[j]));
      mrbbc_raise("NotImplementedError", msg);
    }
  }
  if (blk != NULL && tag_of(blk) != MRBBC_BLK) mrbbc_raise("NotImplementedError", "zip with a block of this kind is not lowered yet");
  mrbbc_gc_enter(&frame, roots, 7);
  roots[0] = *recv;
  roots[1] = blk ? *blk : nil_value();
  roots[4] = nil_value();
  n = ary_of(&roots[0])->len;
  roots[2] = blk ? nil_value() : new_ary_value(n);
  for (i = 0; i < ary_of(&roots[0])->len; i++) {
    roots[5] = new_ary_value(nargs + 1);
    ary_of(&roots[5])->items[ary_of(&roots[5])->len++] = ary_of(&roots[0])->items[i];
    for (j = 0; j < nargs; j++) {
      const MAry *o = ary_of(&args[j]);
      ary_of(&roots[5])->items[ary_of(&roots[5])->len++] = i < o->len ? o->items[i] : nil_value();
    }
    if (blk) {
      mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
      if (mrbbc_unwinding()) break;
    } else {
      mrbbc_ary_push(&roots[2], &roots[5]);
    }
  }
  if (!mrbbc_unwinding()) *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* The start and count of a Range of Integers within len items (as range_slice resolves it): 0 when the start is outside. */
static int range_span(const MV *rv, long len, long *start, long *count) {
  const MRange *r = (const MRange *)ptr_of(rv);
  int64_t first, end;
  if ((tag_of(&r->first) != MRBBC_INT && tag_of(&r->first) != MRBBC_NIL) ||
      (tag_of(&r->last) != MRBBC_INT && tag_of(&r->last) != MRBBC_NIL))
    mrbbc_raise("NotImplementedError", "a Range of this kind as an index is not lowered yet");
  first = tag_of(&r->first) == MRBBC_NIL ? 0 : int_of(&r->first);
  if (first < 0) first += len;
  if (first < 0 || first > len) return 0;
  if (tag_of(&r->last) == MRBBC_NIL) end = len;
  else {
    end = int_of(&r->last);
    if (end < 0) end += len;
    if (end >= len) end = len;
    else if (!r->exclude) end++;
  }
  if (end < first) end = first;
  *start = (long)first;
  *count = (long)(end - first);
  return 1;
}

/* slice!(index), slice!(start, length) and slice!(range) of a String (its bytes: a UTF-8 String with a non-ASCII byte is not
 * lowered) or an Array: the part [] gives, removed from the receiver; nil (and nothing removed) when [] gives nil. */
static void slice_bang(MV *dst, const MV *recv, const MV *args, long nargs) {
  int is_str = tag_of(recv) == MRBBC_STR;
  long len, start = 0, count = 0, i;
  char msg[96];
  MV out;
  if (!is_str && tag_of(recv) != MRBBC_ARY) no_method("slice!", recv);
  if (nargs < 1 || nargs > 2) {
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1..2)", nargs);
    mrbbc_raise("ArgumentError", msg);
  }
  check_mutable(recv);
  if (is_str) {
    const MStr *t = str_of(recv);
    if (t->enc == MRBBC_ENC_UTF8) {
      for (i = 0; i < t->len; i++)
        if ((unsigned char)t->p[i] >= 0x80) mrbbc_raise("NotImplementedError", "String#slice! of a non-ASCII String is not lowered yet");
    }
    len = t->len;
  } else {
    len = ary_of(recv)->len;
  }
  if (nargs == 1 && tag_of(&args[0]) == MRBBC_RANGE) {
    if (!range_span(&args[0], len, &start, &count)) { *dst = nil_value(); return; }
  } else if (nargs == 1) {
    if (is_str && tag_of(&args[0]) != MRBBC_INT && tag_of(&args[0]) != MRBBC_FLT)
      mrbbc_raise("NotImplementedError", "String#slice! of a String or Regexp is not lowered yet");
    start = (long)int_arg(&args[0]);
    if (start < 0) start += len;
    if (start < 0 || start >= len) { *dst = nil_value(); return; }
    count = 1;
    if (!is_str) {
      /* Array#slice!(index) gives the element itself */
      MAry *a = ary_of(recv);
      MV removed = a->items[start];
      memmove(a->items + start, a->items + start + 1, sizeof(MV) * (size_t)(len - start - 1));
      a->len = len - 1;
      *dst = removed;
      return;
    }
  } else {
    start = (long)int_arg(&args[0]);
    count = (long)int_arg(&args[1]);
    if (start < 0) start += len;
    if (start < 0 || start > len || count < 0) { *dst = nil_value(); return; }
    if (count > len - start) count = len - start;
  }
  if (is_str) {
    MStr *t = str_of(recv);
    out = new_str_enc(t->enc, t->p + start, count);
    t = str_of(recv);
    memmove(t->p + start, t->p + start + count, (size_t)(len - start - count));
    t->len = len - count;
    t->p[t->len] = '\0';
  } else {
    MAry *a;
    out = new_ary_value(count);
    a = ary_of(recv);
    for (i = 0; i < count; i++) ary_of(&out)->items[ary_of(&out)->len++] = a->items[start + i];
    memmove(a->items + start, a->items + start + count, sizeof(MV) * (size_t)(len - start - count));
    a->len = len - count;
  }
  *dst = out;
}

static void ary_reverse_range(MV *items, long lo, long hi) {
  while (lo < hi) {
    MV t = items[lo];
    items[lo++] = items[--hi];
    items[hi] = t;
  }
}

/* tr's character list of a set: its bytes in order with the ranges (a-z) expanded and a backslash taking the next byte as
 * it is; *neg when it starts with ^ and has more (a negated set, from only). An ASCII set only. The list is out (cap bytes). */
static long tr_list(const MStr *set, unsigned char *out, long cap, int *neg, int from) {
  long i = 0, n = 0;
  *neg = 0;
  for (i = 0; i < set->len; i++)
    if ((unsigned char)set->p[i] >= 0x80) mrbbc_raise("NotImplementedError", "String#tr with a non-ASCII set is not lowered yet");
  i = 0;
  if (from && set->len > 1 && set->p[0] == '^') { *neg = 1; i = 1; }
  while (i < set->len) {
    unsigned char lo = (unsigned char)set->p[i], hi;
    int c;
    if (lo == '\\' && i + 1 < set->len) lo = (unsigned char)set->p[++i];
    hi = lo;
    if (i + 2 < set->len && set->p[i + 1] == '-') {
      hi = (unsigned char)set->p[i + 2];
      if (lo > hi) {
        char msg[96];
        snprintf(msg, sizeof msg, "invalid range \"%c-%c\" in string transliteration", lo, hi);
        mrbbc_raise("ArgumentError", msg);
      }
      i += 3;
    } else {
      i++;
    }
    for (c = lo; c <= hi; c++) {
      if (n == cap) mrbbc_raise("NotImplementedError", "String#tr with a set this long is not lowered yet");
      out[n++] = (unsigned char)c;
    }
  }
  return n;
}

/* tr (squeeze 0) and tr_s (squeeze 1) of the String recv from the set from to the list to (the last of to stands for the
 * positions past its end; an empty to deletes). A multi-byte character is in a negated set only. The bang forms change recv
 * and give nil when nothing changed. */
static void str_tr(MV *dst, const MV *recv, const MV *from, const MV *to, int squeeze, int bang) {
  enum { TR_KEEP = -1, TR_DELETE = -2 };
  unsigned char fl[4096], tl[4096];
  int map[256], neg, tneg, prev = -3;
  long nf, nt, i;
  const MStr *s;
  Buf b = BUF_INIT;
  char msg[160];
  int changed = 0, multi;
  const MV *bad = tag_of(from) != MRBBC_STR ? from : tag_of(to) != MRBBC_STR ? to : NULL;
  if (tag_of(recv) != MRBBC_STR) no_method(squeeze ? (bang ? "tr_s!" : "tr_s") : (bang ? "tr!" : "tr"), recv);
  if (bad) {
    snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(bad));
    mrbbc_raise("TypeError", msg);
  }
  nf = tr_list(str_of(from), fl, (long)sizeof fl, &neg, 1);
  nt = tr_list(str_of(to), tl, (long)sizeof tl, &tneg, 0);
  for (i = 0; i < 256; i++) map[i] = TR_KEEP;
  if (neg) {
    int in[256] = {0};
    for (i = 0; i < nf; i++) in[fl[i]] = 1;
    for (i = 0; i < 256; i++)
      if (!in[i]) map[i] = nt ? tl[nt - 1] : TR_DELETE;
  } else {
    for (i = 0; i < nf; i++)
      if (map[fl[i]] == TR_KEEP) map[fl[i]] = nt ? tl[i < nt ? i : nt - 1] : TR_DELETE;
  }
  /* a multi-byte character (UTF-8): what a byte outside the ASCII set maps to, which only a negated set changes */
  multi = neg ? (nt ? tl[nt - 1] : TR_DELETE) : TR_KEEP;
  s = str_of(recv);
  for (i = 0; i < s->len;) {
    long span = str_char_span(s, i);
    int m = span == 1 ? map[(unsigned char)s->p[i]] : multi;
    if (m == TR_KEEP) {
      buf_put(&b, s->p + i, (size_t)span);
      prev = -3;
    } else {
      changed = 1;
      if (m != TR_DELETE && !(squeeze && prev == m)) buf_char(&b, (char)m);
      prev = m == TR_DELETE ? prev : m;
    }
    i += span;
  }
  if (bang) {
    if (!changed) {
      buf_release(&b);
      *dst = nil_value();
      return;
    }
    check_mutable(recv);
    mrbbc_str_resize((MV *)recv, 0);
    mrbbc_str_append((MV *)recv, b.p ? b.p : "", (long)b.n);
    buf_release(&b);
    *dst = *recv;
    return;
  }
  {
    MV out = new_str_enc(s->enc, b.p ? b.p : "", (long)b.n);
    buf_release(&b);
    *dst = out;
  }
}

/* File.extname and File.basename of a path (Strings; / separates). */
static void file_path_fn(MV *dst, const MV *recv, const MV *path, int ext) {
  const MStr *s;
  long end, start, i;
  char msg[160];
  if (tag_of(recv) != MRBBC_CLS || strcmp(cls_of(recv)->name, "File") != 0) no_method(ext ? "extname" : "basename", recv);
  if (tag_of(path) != MRBBC_STR) {
    snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(path));
    mrbbc_raise("TypeError", msg);
  }
  s = str_of(path);
  end = s->len;
  while (end > 1 && s->p[end - 1] == '/') end--;  /* trailing separators (a path of only / keeps one) */
  start = end;
  while (start > 0 && s->p[start - 1] != '/') start--;
  if (start == end && end > 0) start = end - 1;    /* "/" */
  if (!ext) {
    *dst = new_str_enc(s->enc, s->p + start, end - start);
    return;
  }
  /* the extension: from the last dot of the base name, its leading dots skipped ("" when there is none) */
  while (start < end && s->p[start] == '.') start++;
  for (i = end - 1; i >= start && s->p[i] != '.'; i--) {}
  if (i < start) *dst = new_str_enc(s->enc, "", 0);
  else *dst = new_str_enc(s->enc, s->p + i, end - i);
}

void mrbbc_send_more(MV *dst, const MV *recv, const MV *args, long nargs, int which) {
#ifdef MRBBC_USED_SEND_MORE
  BUILTIN_USED(MRBBC_USED_SEND_MORE, "mrbbc_send_more", which);
#endif
  char msg[160];
  long i, n;
  MV spread[16];
  if (nargs < 0) {
    /* a splat (dig, except, slice and values_at): the arguments are the Array's elements, copied (a default proc that runs
     * may change the Array) */
    const MV *splat = &args[0];
    if (tag_of(splat) != MRBBC_ARY) mrbbc_raise("NotImplementedError", "a splat of this kind is not lowered yet");
    nargs = ary_of(splat)->len;
    if (nargs > 16) mrbbc_raise("NotImplementedError", "a splat of more than 16 arguments is not lowered yet");
    for (i = 0; i < nargs; i++) spread[i] = ary_of(splat)->items[i];
    args = spread;
  }
  if (is_set(recv)) {
    if (which == MRBBC_X_MEMBER) {
      if (nargs != 1) {
        snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1)", nargs);
        mrbbc_raise("ArgumentError", msg);
      }
      *dst = bool_value(set_member(recv, &args[0]));
      return;
    }
    if (which == MRBBC_X_INTERSECT_P) {
      MV argv[2];
      argv[0] = *recv;
      argv[1] = nargs >= 1 ? args[0] : nil_value();
      mrbbc_set_send(dst, argv, nargs, &argv[0], "intersect?");
      return;
    }
    if (which == MRBBC_X_ONE_P || which == MRBBC_X_ALL_P || which == MRBBC_X_GREP || which == MRBBC_X_GREP_V ||
        which == MRBBC_X_ZIP || which == MRBBC_X_INJECT || which == MRBBC_X_REDUCE) {
      /* Enumerable's: the elements' Array answers */
      MV r[2];
      MrbbcGCFrame frame;
      mrbbc_gc_enter(&frame, r, 2);
      r[0] = *recv;
      set_elements(&r[1], &r[0]);
      mrbbc_send_more(dst, &r[1], args, nargs, which);
      mrbbc_gc_leave(&frame);
      return;
    }
  }
  switch (which) {
    case MRBBC_X_INTERSECT_P: {
      /* Array#intersect?(other): whether an element of the receiver is eql? to one of other's (CRuby's hash and eql?: 1.0
       * is not 1) */
      int hit = 0;
      long j;
      if (tag_of(recv) != MRBBC_ARY) no_method("intersect?", recv);
      if (tag_of(&args[0]) != MRBBC_ARY) {
        snprintf(msg, sizeof msg, "%s cannot be converted to Array", type_text(&args[0]));
        mrbbc_raise("TypeError", msg);
      }
      for (i = 0; i < ary_of(recv)->len && !hit; i++) {
        for (j = 0; j < ary_of(&args[0])->len && !hit; j++) hit = key_eql(&ary_of(recv)->items[i], &ary_of(&args[0])->items[j]);
      }
      *dst = bool_value(hit);
      return;
    }
    case MRBBC_X_ONE_P:
    case MRBBC_X_ALL_P: {
      /* one? and all? without a block or a pattern: of an Array's elements by truth; a Hash's pairs are all truthy */
      long truthy = 0;
      if (tag_of(recv) == MRBBC_HASH) {
        n = hash_of(recv)->len;
        *dst = bool_value(which == MRBBC_X_ONE_P ? n == 1 : 1);
        return;
      }
      if (tag_of(recv) != MRBBC_ARY) no_method(which == MRBBC_X_ONE_P ? "one?" : "all?", recv);
      n = ary_of(recv)->len;
      for (i = 0; i < n; i++) truthy += mrbbc_truthy_ptr(&ary_of(recv)->items[i]) ? 1 : 0;
      *dst = bool_value(which == MRBBC_X_ONE_P ? truthy == 1 : truthy == n);
      return;
    }
    case MRBBC_X_TO_HASH:
      /* Hash#to_hash: the Hash itself */
      if (tag_of(recv) != MRBBC_HASH) no_method("to_hash", recv);
      *dst = *recv;
      return;
    case MRBBC_X_LINES: {
      /* String#lines: the pieces that each end at a newline (included), the last one without when the String does not end
       * in one; the receiver's encoding */
      MV out = nil_value(), piece;
      const MStr *t;
      long start = 0;
      int mark;
      if (tag_of(recv) != MRBBC_STR) no_method("lines", recv);
      mark = gc_protect(&out);
      out = new_ary_value(0);
      n = str_of(recv)->len;
      for (i = 0; i <= n; i++) {
        t = str_of(recv);
        if (i == n ? i > start : t->p[i] == '\n') {
          long end = i == n ? n : i + 1;
          piece = new_str_enc(str_of(recv)->enc, str_of(recv)->p + start, end - start);
          mrbbc_ary_push(&out, &piece);
          start = end;
        }
      }
      gc_unprotect(mark);
      *dst = out;
      return;
    }
    case MRBBC_X_CEIL: {
      /* Integer#ceil and Float#ceil without digits: the least Integer not below the receiver (Time#ceil: Time's) */
      double f;
      if (tag_of(recv) == MRBBC_TIME) {
        time_floor_ceil(dst, recv, 2);
        return;
      }
      if (tag_of(recv) == MRBBC_INT) {
        *dst = *recv;
        return;
      }
      if (tag_of(recv) != MRBBC_FLT) no_method("ceil", recv);
      f = ceil(flt_of(recv));
      if (f != f || f >= 9223372036854775808.0 || f < -9223372036854775808.0)
        mrbbc_raise("FloatDomainError", "float out of range of integer");
      *dst = int_value((int64_t)f);
      return;
    }
    case MRBBC_X_DIG: {
      /* Hash#dig and Array#dig: each key indexes the value so far ([], a Hash's default included); nil ends the walk, and a
       * value that is neither a Hash nor an Array has no dig (mruby's NoMethodError) */
      MV cur = *recv, next = nil_value();
      int mark;
      if (tag_of(recv) != MRBBC_HASH && tag_of(recv) != MRBBC_ARY) no_method("dig", recv);
      if (nargs < 1) mrbbc_raise("ArgumentError", "wrong number of arguments (given 0, expected 1+)");
      mark = gc_protect(&cur);
      (void)gc_protect(&next);
      for (i = 0; i < nargs; i++) {
        if (i > 0 && tag_of(&cur) == MRBBC_NIL) break;
        if (tag_of(&cur) == MRBBC_OBJ && user_method(&cur, "dig", nargs - i) >= 0)
          mrbbc_raise("NotImplementedError", "dig into an object with a dig of its own is not lowered yet");
        if (tag_of(&cur) != MRBBC_HASH && tag_of(&cur) != MRBBC_ARY) no_method("dig", &cur);
        if (tag_of(&cur) == MRBBC_ARY) (void)int_arg(&args[i]);
        mrbbc_getidx(&next, &cur, &args[i]);
        if (mrbbc_unwinding()) break;
        cur = next;
      }
      gc_unprotect(mark);
      *dst = cur;
      return;
    }
    case MRBBC_X_AT: {
      /* Array#at(index): the element, nil past either end (Time.at(x): Time's) */
      MV idx;
      if (time_class_p(recv) && nargs == 1) {
        MV v[2];
        v[0] = *recv;
        v[1] = args[0];
        mrbbc_time_send(dst, v, 1, 0, "at");
        return;
      }
      if (tag_of(recv) != MRBBC_ARY) no_method("at", recv);
      if (nargs != 1) {
        snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1)", nargs);
        mrbbc_raise("ArgumentError", msg);
      }
      idx = int_value(int_arg(&args[0]));
      mrbbc_getidx(dst, recv, &idx);
      return;
    }
    case MRBBC_X_HAS_KEY:
    case MRBBC_X_MEMBER:
      /* Hash#has_key? and member?, key?'s other names */
      if (tag_of(recv) != MRBBC_HASH) no_method(which == MRBBC_X_HAS_KEY ? "has_key?" : "member?", recv);
      if (nargs != 1) {
        snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1)", nargs);
        mrbbc_raise("ArgumentError", msg);
      }
      *dst = bool_value(hash_index(hash_of(recv), &args[0]) >= 0);
      return;
    case MRBBC_X_NOT_MATCH: {
      /* obj !~ pattern: the negation of =~ (a String, a Regexp or nil receiver: mrbbc_regex_send's =~); Kernel#=~ of any
       * other value is nil, so the result is true */
      MV hit = nil_value();
      if (nargs != 1) {
        snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1)", nargs);
        mrbbc_raise("ArgumentError", msg);
      }
      if (tag_of(recv) == MRBBC_OBJ && (user_method(recv, "=~", 1) >= 0 || user_method(recv, "!~", 1) >= 0))
        mrbbc_raise("NotImplementedError", "!~ of an object with a =~ of its own is not lowered yet");
      if (tag_of(recv) == MRBBC_STR || tag_of(recv) == MRBBC_REGEXP || tag_of(recv) == MRBBC_NIL)
        mrbbc_regex_send(&hit, recv, &args[0], MRBBC_RX_MATCH_OP);
      *dst = bool_value(tag_of(&hit) == MRBBC_NIL || tag_of(&hit) == MRBBC_FALSE);
      return;
    }
    case MRBBC_X_PRODUCT: {
      MV roots[2];
      MrbbcGCFrame frame;
      long total = 1, k, j;
      if (tag_of(recv) != MRBBC_ARY) no_method("product", recv);
      for (i = 0; i < nargs; i++) {
        if (tag_of(&args[i]) != MRBBC_ARY) {
          snprintf(msg, sizeof msg, "no implicit conversion of %s into Array", type_text(&args[i]));
          mrbbc_raise("TypeError", msg);
        }
      }
      total = ary_of(recv)->len;
      for (i = 0; i < nargs; i++) {
        long alen = ary_of(&args[i])->len;
        if (alen == 0) { total = 0; break; }
        if (total > 0 && alen > LONG_MAX / total) mrbbc_raise("RangeError", "too big to product");
        total *= alen;
      }
      mrbbc_gc_enter(&frame, roots, 2);
      roots[0] = new_ary_value(total);
      if (total > 0) {
        long *idx = (long *)calloc((size_t)(nargs + 1), sizeof *idx);
        if (idx == NULL) {
          mrbbc_gc_leave(&frame);
          mrbbc_raise("NoMemoryError", "out of memory");
        }
        for (k = 0; k < total; k++) {
          roots[1] = new_ary_value(nargs + 1);
          ary_of(&roots[1])->items[ary_of(&roots[1])->len++] = ary_of(recv)->items[idx[0]];
          for (j = 0; j < nargs; j++) {
            ary_of(&roots[1])->items[ary_of(&roots[1])->len++] = ary_of(&args[j])->items[idx[j + 1]];
          }
          mrbbc_ary_push(&roots[0], &roots[1]);
          for (j = nargs; j >= 0; j--) {
            long lim = j == 0 ? ary_of(recv)->len : ary_of(&args[j - 1])->len;
            if (++idx[j] < lim) break;
            idx[j] = 0;
          }
        }
        free(idx);
      }
      *dst = roots[0];
      mrbbc_gc_leave(&frame);
      return;
    }
    case MRBBC_X_INSERT: {
      MV roots[2];
      MrbbcGCFrame frame;
      int64_t idx, len, add;
      if (nargs == 0) mrbbc_raise("ArgumentError", "wrong number of arguments (given 0, expected 1+)");
      if (tag_of(recv) != MRBBC_ARY) {
        if (nargs == 2) {
          mrbbc_ary_insert(dst, recv, &args[0], &args[1]);
          return;
        }
        mrbbc_no_method(recv, "insert");
      }
      if (tag_of(&args[0]) != MRBBC_INT)
        mrbbc_raise("NotImplementedError", "Array#insert with an index of this kind is not lowered yet");
      check_mutable(recv);
      mrbbc_gc_enter(&frame, roots, 2);
      roots[0] = *recv;
      len = ary_of(&roots[0])->len;
      idx = int_of(&args[0]);
      if (idx < 0) {
        idx = len + idx + 1;
        if (idx < 0) {
          mrbbc_gc_leave(&frame);
          mrbbc_raise("IndexError", "index is out of array");
        }
      }
      add = nargs - 1;
      if (add > 0) {
        long old_len;
        while (ary_of(&roots[0])->len < idx) {
          roots[1] = nil_value();
          mrbbc_ary_push(&roots[0], &roots[1]);
        }
        old_len = ary_of(&roots[0])->len;
        for (i = 0; i < add; i++) {
          roots[1] = nil_value();
          mrbbc_ary_push(&roots[0], &roots[1]);
        }
        {
          MAry *a = ary_of(&roots[0]);
          for (i = old_len - 1; i >= idx; i--) a->items[i + add] = a->items[i];
          for (i = 0; i < add; i++) a->items[idx + i] = args[1 + i];
        }
      }
      *dst = roots[0];
      mrbbc_gc_leave(&frame);
      return;
    }
    case MRBBC_X_CONCAT: {
      MV roots[2];
      MrbbcGCFrame frame;
      if (tag_of(recv) == MRBBC_STR) {
        Buf b = BUF_INIT;
        MV tmp;
        mrbbc_gc_enter(&frame, roots, 1);
        roots[0] = *recv;
        for (i = 0; i < nargs; i++) {
          if (tag_of(&args[i]) != MRBBC_STR) {
            buf_release(&b);
            mrbbc_gc_leave(&frame);
            mrbbc_raise("NotImplementedError", "concat of a non-String argument is not lowered yet");
          }
          buf_put(&b, str_of(&args[i])->p, (size_t)str_of(&args[i])->len);
        }
        tmp = new_str_enc(str_of(&roots[0])->enc, b.p ? b.p : "", (long)b.n);
        buf_release(&b);
        mrbbc_append(dst, &roots[0], &tmp);
        mrbbc_gc_leave(&frame);
        return;
      }
      if (tag_of(recv) == MRBBC_ARY) {
        long j, orig_len;
        mrbbc_gc_enter(&frame, roots, 2);
        roots[0] = *recv;
        check_mutable(&roots[0]);
        orig_len = ary_of(&roots[0])->len;
        for (i = 0; i < nargs; i++) {
          long alen;
          if (tag_of(&args[i]) != MRBBC_ARY) {
            mrbbc_gc_leave(&frame);
            mrbbc_raise("NotImplementedError", "concat of a non-Array argument is not lowered yet");
          }
          alen = ary_of(&args[i])->items == ary_of(&roots[0])->items ? orig_len : ary_of(&args[i])->len;
          for (j = 0; j < alen; j++) {
            roots[1] = ary_of(&args[i])->items[j];
            mrbbc_ary_push(&roots[0], &roots[1]);
          }
        }
        *dst = roots[0];
        mrbbc_gc_leave(&frame);
        return;
      }
      mrbbc_raise("NotImplementedError", "concat of this receiver is not lowered yet");
    }
    case MRBBC_X_EXCEPT:
    case MRBBC_X_SLICE:
    case MRBBC_X_VALUES_AT: {
      /* Hash#except(*keys): a new Hash of the other pairs; Hash#slice(*keys): a new Hash of the pairs of those keys, in
       * their order; values_at(*keys): each key's [] (a Hash's default included) or each index's element. An Array's or a
       * String's slice of one or two arguments is its []. */
      const char *name = which == MRBBC_X_EXCEPT ? "except" : which == MRBBC_X_SLICE ? "slice" : "values_at";
      MV roots[3];
      MrbbcGCFrame frame;
      if (which == MRBBC_X_SLICE && (tag_of(recv) == MRBBC_ARY || tag_of(recv) == MRBBC_STR)) {
        if (nargs < 1 || nargs > 2) {
          snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1..2)", nargs);
          mrbbc_raise("ArgumentError", msg);
        }
        mrbbc_acc_fn(dst, recv, args, nargs, MRBBC_A_SLICE);
        return;
      }
      if (tag_of(recv) != MRBBC_HASH && !(which == MRBBC_X_VALUES_AT && tag_of(recv) == MRBBC_ARY)) no_method(name, recv);
      mrbbc_gc_enter(&frame, roots, 3);
      roots[0] = *recv;
      if (which == MRBBC_X_VALUES_AT) {
        roots[1] = new_ary_value(nargs);
        for (i = 0; i < nargs; i++) {
          if (tag_of(&roots[0]) == MRBBC_ARY) {
            if (tag_of(&args[i]) == MRBBC_RANGE)
              mrbbc_raise("NotImplementedError", "Array#values_at of a Range is not lowered yet");
            roots[2] = int_value(int_arg(&args[i]));
            mrbbc_getidx(&roots[2], &roots[0], &roots[2]);
          } else {
            mrbbc_getidx(&roots[2], &roots[0], &args[i]);
            if (mrbbc_unwinding()) break;
          }
          mrbbc_ary_push(&roots[1], &roots[2]);
        }
      } else if (which == MRBBC_X_SLICE) {
        mrbbc_hash_new(&roots[1], 0);
        for (i = 0; i < nargs; i++) {
          long at = hash_index(hash_of(&roots[0]), &args[i]);
          if (at >= 0) {
            roots[2] = hash_of(&roots[0])->vals[at];
            mrbbc_hash_set(&roots[1], &args[i], &roots[2]);
          }
        }
      } else {
        /* a copy of the pairs, then each key deleted from it */
        mrbbc_hash_new(&roots[1], 0);
        n = hash_of(&roots[0])->len;
        for (i = 0; i < n; i++) mrbbc_hash_set(&roots[1], &hash_of(&roots[0])->keys[i], &hash_of(&roots[0])->vals[i]);
        for (i = 0; i < nargs; i++) mrbbc_acc_fn(&roots[2], &roots[1], &args[i], 1, MRBBC_A_DELETE);
      }
      *dst = roots[1];
      mrbbc_gc_leave(&frame);
      return;
    }
    case MRBBC_X_FLATTEN_BANG:
    case MRBBC_X_COMPACT_BANG: {
      /* Array#flatten! and compact!: the receiver gets flatten's or compact's elements; nil when nothing changed */
      MV out = nil_value();
      int mark, changed = 0;
      long len;
      if (tag_of(recv) != MRBBC_ARY) no_method(which == MRBBC_X_FLATTEN_BANG ? "flatten!" : "compact!", recv);
      if (nargs != 0) mrbbc_raise("NotImplementedError", "flatten! and compact! of an argument are not lowered yet");
      check_mutable(recv);
      len = ary_of(recv)->len;
      for (i = 0; i < len && !changed; i++)
        changed = tag_of(&ary_of(recv)->items[i]) == (which == MRBBC_X_FLATTEN_BANG ? MRBBC_ARY : MRBBC_NIL);
      if (!changed) {
        *dst = nil_value();
        return;
      }
      mark = gc_protect(&out);
      mrbbc_send0(&out, recv, which == MRBBC_X_FLATTEN_BANG ? MRBBC_M_FLATTEN : MRBBC_M_COMPACT);
      n = ary_of(&out)->len;
      ary_reserve(ary_of(recv), n);
      for (i = 0; i < n; i++) ary_of(recv)->items[i] = ary_of(&out)->items[i];
      ary_of(recv)->len = n;
      gc_unprotect(mark);
      *dst = *recv;
      return;
    }
    case MRBBC_X_INJECT:
    case MRBBC_X_REDUCE: {
      /* inject(:sym) and inject(init, :sym) (reduce too): the method sym names combines the accumulator with each element */
      const char *name = which == MRBBC_X_INJECT ? "inject" : "reduce";
      if (nargs < 1 || nargs > 2) {
        snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0..2)", nargs);
        mrbbc_raise("ArgumentError", msg);
      }
      enum_inject(dst, recv, NULL, nargs == 2 ? &args[0] : NULL, &args[nargs - 1], name);
      return;
    }
    case MRBBC_X_STEP: {
      /* Integer#step(limit, step = 1) without a block: the Array of the integers the block form yields (the Enumerator's
       * to_a: the lowering takes an Array for the Enumerator, as each_slice's) */
      int64_t from, to, by = 1, v;
      MV out;
      int mark;
      if (tag_of(recv) != MRBBC_INT) no_method("step", recv);
      if (nargs < 1 || nargs > 2 || tag_of(&args[0]) != MRBBC_INT || (nargs == 2 && tag_of(&args[1]) != MRBBC_INT))
        mrbbc_raise("NotImplementedError", "Integer#step of a limit or a step of this kind is not lowered yet");
      from = int_of(recv);
      to = int_of(&args[0]);
      if (nargs == 2) by = int_of(&args[1]);
      if (by == 0) mrbbc_raise("ArgumentError", "step can't be 0");
      out = new_ary_value(0);
      mark = gc_protect(&out);
      for (v = from; by > 0 ? v <= to : v >= to; v += by) {
        MV item = int_value(v);
        mrbbc_ary_push(&out, &item);
        if (by > 0 ? v > INT64_MAX - by : v < INT64_MIN - by) break;
      }
      gc_unprotect(mark);
      *dst = out;
      return;
    }
    case MRBBC_X_SLICE_BANG:
      slice_bang(dst, recv, args, nargs);
      return;
    case MRBBC_X_ROTATE:
    case MRBBC_X_ROTATE_BANG: {
      int64_t by = 1, k;
      MAry *a;
      if (tag_of(recv) != MRBBC_ARY) no_method(which == MRBBC_X_ROTATE ? "rotate" : "rotate!", recv);
      if (nargs > 1) {
        snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0..1)", nargs);
        mrbbc_raise("ArgumentError", msg);
      }
      if (nargs == 1) by = int_arg(&args[0]);
      if (which == MRBBC_X_ROTATE_BANG) check_mutable(recv);
      n = ary_of(recv)->len;
      k = n > 0 ? ((by % n) + n) % n : 0;
      if (which == MRBBC_X_ROTATE_BANG) {
        /* in place, by three reversals: no allocation */
        a = ary_of(recv);
        if (k != 0) {
          ary_reverse_range(a->items, 0, (long)k);
          ary_reverse_range(a->items, (long)k, n);
          ary_reverse_range(a->items, 0, n);
        }
        *dst = *recv;
        return;
      }
      {
        MV out = new_ary_value(n);
        a = ary_of(recv);
        for (i = 0; i < n; i++) ary_of(&out)->items[i] = a->items[(i + k) % n];
        ary_of(&out)->len = n;
        *dst = out;
      }
      return;
    }
    case MRBBC_X_UNSHIFT:
    case MRBBC_X_UNSHIFT_SPLAT: {
      MV copy = nil_value();
      const MV *src = args;
      MAry *a;
      int mark;
      if (tag_of(recv) != MRBBC_ARY) no_method("unshift", recv);
      check_mutable(recv);
      if (which == MRBBC_X_UNSHIFT_SPLAT) {
        /* the splat's elements, copied first (they may be the receiver's own, which the move below shifts) */
        if (tag_of(&args[0]) != MRBBC_ARY) mrbbc_raise("NotImplementedError", "unshift of a splat of this kind is not lowered yet");
        n = ary_of(&args[0])->len;
        copy = new_ary_value(n);
        for (i = 0; i < n; i++) ary_of(&copy)->items[i] = ary_of(&args[0])->items[i];
        ary_of(&copy)->len = n;
      } else {
        n = nargs;
      }
      mark = gc_protect(&copy);
      a = ary_of(recv);
      if (n > 0) {
        ary_reserve(a, a->len + n);
        if (which == MRBBC_X_UNSHIFT_SPLAT) src = ary_of(&copy)->items;
        memmove(a->items + n, a->items, sizeof(MV) * (size_t)a->len);
        for (i = 0; i < n; i++) a->items[i] = src[i];
        a->len += n;
      }
      gc_unprotect(mark);
      *dst = *recv;
      return;
    }
    case MRBBC_X_TR:
    case MRBBC_X_TR_BANG:
    case MRBBC_X_TR_S:
    case MRBBC_X_TR_S_BANG:
      if (nargs != 2) {
        snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 2)", nargs);
        mrbbc_raise("ArgumentError", msg);
      }
      str_tr(dst, recv, &args[0], &args[1], which == MRBBC_X_TR_S || which == MRBBC_X_TR_S_BANG,
             which == MRBBC_X_TR_BANG || which == MRBBC_X_TR_S_BANG);
      return;
    case MRBBC_X_ZIP:
      ary_zip(dst, recv, args, nargs, NULL);
      return;
    case MRBBC_X_TRANSPOSE: {
      MV roots[3];
      MrbbcGCFrame frame;
      long rows, cols = 0, r;
      if (tag_of(recv) != MRBBC_ARY) no_method("transpose", recv);
      rows = ary_of(recv)->len;
      for (r = 0; r < rows; r++) {
        const MV *row = &ary_of(recv)->items[r];
        if (tag_of(row) != MRBBC_ARY) {
          snprintf(msg, sizeof msg, "no implicit conversion of %s into Array", type_text(row));
          mrbbc_raise("TypeError", msg);
        }
        if (r == 0) cols = ary_of(row)->len;
        else if (ary_of(row)->len != cols) {
          snprintf(msg, sizeof msg, "element size differs (%ld should be %ld)", ary_of(row)->len, cols);
          mrbbc_raise("IndexError", msg);
        }
      }
      mrbbc_gc_enter(&frame, roots, 3);
      roots[0] = *recv;
      roots[1] = new_ary_value(cols);
      for (i = 0; i < cols; i++) {
        roots[2] = new_ary_value(rows);
        for (r = 0; r < rows; r++) ary_of(&roots[2])->items[r] = ary_of(&ary_of(&roots[0])->items[r])->items[i];
        ary_of(&roots[2])->len = rows;
        ary_of(&roots[1])->items[ary_of(&roots[1])->len++] = roots[2];
      }
      *dst = roots[1];
      mrbbc_gc_leave(&frame);
      return;
    }
    case MRBBC_X_EXTNAME:
    case MRBBC_X_BASENAME:
      if (nargs != 1) mrbbc_raise("NotImplementedError", "this File path call form is not lowered yet");
      file_path_fn(dst, recv, &args[0], which == MRBBC_X_EXTNAME);
      return;
    case MRBBC_X_SUB_BANG:
    case MRBBC_X_GSUB_BANG:
      if (tag_of(recv) != MRBBC_STR) no_method(which == MRBBC_X_SUB_BANG ? "sub!" : "gsub!", recv);
      if (nargs != 2) {
        snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 2)", nargs);
        mrbbc_raise("ArgumentError", msg);
      }
      check_mutable(recv);
      str_sub_core(dst, recv, &args[0], &args[1], NULL, which == MRBBC_X_GSUB_BANG, 1);
      return;
    case MRBBC_X_GREP:
    case MRBBC_X_GREP_V:
      enum_grep(dst, recv, &args[0], NULL, which == MRBBC_X_GREP_V);
      return;
    case MRBBC_X_FILL:
      ary_fill(dst, recv, args, nargs, NULL);
      return;
    case MRBBC_X_CPX_POLAR:
    case MRBBC_X_CPX_RECT:
      cpx_class_new(dst, recv, args, nargs, which == MRBBC_X_CPX_POLAR);
      return;
    default:
      mrbbc_raise("NotImplementedError", "this method is not lowered yet");
  }
}

/* ---- the builtins of mrbbc_core_more (the Discourse census's mruby core names) ---- */

/* What CRuby's failed comparison names for an operand (rb_cmperr): nil, true, false, an Integer, a Symbol or a Float by its
 * inspect, anything else by its class. */
RT_SHARED void cmp_fail(const MV *a, const MV *b) __attribute__((noreturn));
RT_SHARED void cmp_fail(const MV *a, const MV *b) {
  char msg[200];
  Buf o = BUF_INIT;
  if (tag_of(b) == MRBBC_NIL || tag_of(b) == MRBBC_TRUE || tag_of(b) == MRBBC_FALSE || tag_of(b) == MRBBC_INT ||
      tag_of(b) == MRBBC_SYM || tag_of(b) == MRBBC_FLT)
    inspect_value(&o, b);
  else
    buf_str(&o, class_name(b));
  snprintf(msg, sizeof msg, "comparison of %s with %.*s failed", class_name(a), (int)(o.n < 120 ? o.n : 120), o.p ? o.p : "");
  buf_release(&o);
  mrbbc_raise("ArgumentError", msg);
}

/* a <=> b for clamp's operands: Integers and Floats with each other, Strings with Strings (bytewise); any other pair, or a
 * NaN, is CRuby's failed comparison. */
static int clamp_cmp(const MV *a, const MV *b) {
  if ((tag_of(a) == MRBBC_INT || tag_of(a) == MRBBC_FLT) && (tag_of(b) == MRBBC_INT || tag_of(b) == MRBBC_FLT)) {
    if (tag_of(a) == MRBBC_INT && tag_of(b) == MRBBC_INT) return int_of(a) < int_of(b) ? -1 : int_of(a) > int_of(b);
    {
      double x = tag_of(a) == MRBBC_INT ? (double)int_of(a) : flt_of(a);
      double y = tag_of(b) == MRBBC_INT ? (double)int_of(b) : flt_of(b);
      if (isnan(x) || isnan(y)) cmp_fail(a, b);
      return x < y ? -1 : x > y;
    }
  }
  if (tag_of(a) == MRBBC_STR && tag_of(b) == MRBBC_STR) {
    const MStr *x = str_of(a), *y = str_of(b);
    long n = x->len < y->len ? x->len : y->len;
    int c = n > 0 ? memcmp(x->p, y->p, (size_t)n) : 0;
    if (c != 0) return c < 0 ? -1 : 1;
    return x->len < y->len ? -1 : x->len > y->len;
  }
  cmp_fail(a, b);
}

/* Comparable#clamp(min, max) and clamp(range) of an Integer, a Float or a String (cmp_clamp in CRuby's compar.c): nil is
 * no bound; an exclusive Range with an end is an ArgumentError. */
static void core_clamp(MV *dst, const MV *recv, const MV *args, long nargs) {
  MV lo, hi;
  int c;
  if (tag_of(recv) == MRBBC_OBJ) mrbbc_raise("NotImplementedError", "clamp of an object is not lowered yet");
  if (tag_of(recv) != MRBBC_INT && tag_of(recv) != MRBBC_FLT && tag_of(recv) != MRBBC_STR) no_method("clamp", recv);
  if (nargs == 1) {
    const MRange *r;
    if (tag_of(&args[0]) != MRBBC_RANGE) {
      char msg[160];
      const char *name = tag_of(&args[0]) == MRBBC_NIL ? "nil" : tag_of(&args[0]) == MRBBC_TRUE ? "true"
                       : tag_of(&args[0]) == MRBBC_FALSE ? "false" : class_name(&args[0]);
      snprintf(msg, sizeof msg, "wrong argument type %s (expected Range)", name);
      mrbbc_raise("TypeError", msg);
    }
    r = (const MRange *)ptr_of(&args[0]);
    lo = r->first;
    hi = r->last;
    if (tag_of(&hi) != MRBBC_NIL && r->exclude) mrbbc_raise("ArgumentError", "cannot clamp with an exclusive range");
  } else if (nargs == 2) {
    lo = args[0];
    hi = args[1];
  } else {
    char msg[96];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1..2)", nargs);
    mrbbc_raise("ArgumentError", msg);
  }
  if (tag_of(&lo) != MRBBC_NIL && tag_of(&hi) != MRBBC_NIL && clamp_cmp(&lo, &hi) > 0)
    mrbbc_raise("ArgumentError", "min argument must be less than or equal to max argument");
  if (tag_of(&lo) != MRBBC_NIL) {
    c = clamp_cmp(recv, &lo);
    if (c == 0) {
      *dst = *recv;
      return;
    }
    if (c < 0) {
      *dst = lo;
      return;
    }
  }
  if (tag_of(&hi) != MRBBC_NIL && clamp_cmp(recv, &hi) > 0) {
    *dst = hi;
    return;
  }
  *dst = *recv;
}

/* the digits argument of truncate (NUM2INT: an Integer, or a Float truncated), bounded so that no power overflows */
static long digits_arg(const MV *v) {
  int64_t d;
  if (tag_of(v) == MRBBC_NIL) mrbbc_raise("TypeError", "no implicit conversion from nil to integer");
  if (tag_of(v) != MRBBC_INT && tag_of(v) != MRBBC_FLT) {
    char msg[160];
    snprintf(msg, sizeof msg, "no implicit conversion of %s into Integer",
             tag_of(v) == MRBBC_TRUE ? "true" : tag_of(v) == MRBBC_FALSE ? "false" : class_name(v));
    mrbbc_raise("TypeError", msg);
  }
  d = int_arg(v);
  return d > 4000 ? 4000 : d < -4000 ? -4000 : (long)d;
}

/* An Integer truncated to nd (< 0) digits: toward zero to a multiple of 10 ** -nd, 0 past 18 digits (rb_int_truncate) */
static MV int_truncate_digits(int64_t x, long nd) {
  uint64_t ux, y = 1;
  int neg = x < 0, i;
  if (-nd >= 19) return int_value(0);
  for (i = 0; i < -nd; i++) y *= 10;
  ux = neg ? (uint64_t)0 - (uint64_t)x : (uint64_t)x;
  ux = ux / y * y;
  return int_value(neg ? (int64_t)((uint64_t)0 - ux) : (int64_t)ux);
}

/* Integer#truncate(ndigits) and Float#truncate(ndigits) (CRuby's int_truncate and flo_truncate: a Float's is its floor when
 * positive and its ceil when negative, to ndigits decimal places, with rb_float_floor's and rb_float_ceil's correction of
 * the scaled product and their checks of a precision the Float already has or cannot reach) */
static void core_truncate(MV *dst, const MV *recv, const MV *digits) {
  long nd = digits_arg(digits);
  double number, f, mul, res;
  int binexp, neg;
  if (tag_of(recv) == MRBBC_INT) {
    *dst = nd >= 0 ? *recv : int_truncate_digits(int_of(recv), nd);
    return;
  }
  if (tag_of(recv) == MRBBC_BIG) {
    if (nd >= 0) {
      *dst = *recv;
      return;
    }
    mrbbc_raise("NotImplementedError", "truncate of a Bignum to negative digits is not lowered yet");
  }
  if (tag_of(recv) != MRBBC_FLT) no_method("truncate", recv);
  number = flt_of(recv);
  neg = signbit(number) != 0;
  if (nd <= 0) {
    MV i = flo_to_int(number);
    *dst = nd == 0 ? i : int_truncate_digits(int_of(&i), nd);
    return;
  }
  if (number == 0.0 || !isfinite(number)) {
    *dst = *recv;
    return;
  }
  frexp(number, &binexp);
  /* float_round_overflow: the Float has no more digits than ndigits; float_round_underflow: all of them are cut */
  if (nd >= (DBL_DIG + 2) - (binexp > 0 ? binexp / 4 : binexp / 3 - 1)) {
    *dst = *recv;
    return;
  }
  if (nd < -(binexp > 0 ? binexp / 3 + 1 : binexp / 4)) {
    *dst = flt_value(neg ? -0.0 : 0.0);
    return;
  }
  f = pow(10, (double)nd);
  if (!neg) {
    mul = floor(number * f);
    res = (mul + 1) / f;
    if (res > number) res = mul / f;
  } else {
    mul = ceil(number * f);
    res = (mul - 1) / f;
    if (res < number) res = mul / f;
  }
  *dst = flt_value(res);
}

/* Array#select!, keep_if and filter!, and Hash#select!, keep_if and filter! with a block: the entries the block is falsy
 * for are removed in place; select! and filter! give nil when none was, keep_if the receiver. A break keeps the entries
 * not visited yet. */
static void core_keep(MV *dst, const MV *recv, const MV *blk, int which) {
  MV roots[8];
  MrbbcGCFrame frame;
  long i, w = 0;
  int stop = 0, hash = tag_of(recv) == MRBBC_HASH;
  const char *name = which == MRBBC_CM_KEEP_IF ? "keep_if" : which == MRBBC_CM_FILTER_BANG ? "filter!" : "select!";
  if (!hash && tag_of(recv) != MRBBC_ARY) no_method(name, recv);
  iter_block_check(blk);
  check_mutable(recv);
  mrbbc_gc_enter(&frame, roots, 8);
  roots[0] = *recv;
  roots[1] = *blk;
  roots[4] = nil_value(); /* argv[0] of a yield: the receiver slot; argv[1], argv[2]: roots[5], roots[6] */
  for (i = 0; i < (hash ? hash_of(&roots[0])->len : ary_of(&roots[0])->len); i++) {
    if (hash) {
      MHash *h;
      roots[5] = hash_of(&roots[0])->keys[i];
      roots[6] = hash_of(&roots[0])->vals[i];
      mrbbc_yield(&roots[3], &roots[1], &roots[4], 2);
      if (mrbbc_unwinding()) {
        stop = 1;
        break;
      }
      h = hash_of(&roots[0]);
      if (mrbbc_truthy_ptr(&roots[3])) {
        if (w != i) {
          hash_dirty(h);
          h->keys[w] = h->keys[i];
          h->vals[w] = h->vals[i];
        }
        w++;
      }
    } else {
      roots[5] = ary_of(&roots[0])->items[i];
      mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
      if (mrbbc_unwinding()) {
        stop = 1;
        break;
      }
      if (mrbbc_truthy_ptr(&roots[3])) ary_of(&roots[0])->items[w++] = roots[5];
    }
  }
  if (hash) {
    MHash *h = hash_of(&roots[0]);
    long removed = i - w;
    if (removed != 0) {
      hash_dirty(h);
      for (; i < h->len; i++, w++) {
        h->keys[w] = h->keys[i];
        h->vals[w] = h->vals[i];
      }
      h->len = w;
    }
    *dst = removed == 0 && which != MRBBC_CM_KEEP_IF && !stop ? nil_value() : roots[0];
  } else {
    MAry *a = ary_of(&roots[0]);
    long removed = i - w;
    if (removed != 0) {
      for (; i < a->len; i++, w++) a->items[w] = a->items[i];
      a->len = w;
    }
    *dst = removed == 0 && which != MRBBC_CM_KEEP_IF && !stop ? nil_value() : roots[0];
  }
  mrbbc_gc_leave(&frame);
}

/* The census's builtins of mruby core, by code (enum mrbbc_core_more; args are R[a+1] on, nargs their count, blk the block
 * or nil): Exception#backtrace and exception, reverse_each without a block, Comparable#clamp, Integer#truncate and
 * Float#truncate with digits, and select!, keep_if and filter! of an Array or a Hash with a block. */
void mrbbc_core_more(MV *dst, const MV *recv, const MV *blk, const MV *args, long nargs, int which) {
#ifdef MRBBC_USED_CORE_MORE
  BUILTIN_USED(MRBBC_USED_CORE_MORE, "mrbbc_core_more", which);
#endif
  if (which == MRBBC_CM_REVERSE_EACH && is_set(recv)) {
    SET_AS_ARRAY(recv, 0, mrbbc_core_more(dst, set_ary_, blk, args, nargs, which));
    return;
  }
  switch (which) {
    case MRBBC_CM_BACKTRACE: {
      /* Exception#backtrace: every exception object the runtime makes is a raised one (mrbbc_rescue_class; Exception.new
       * is not lowered), and the runtime keeps no locations, so the backtrace is one String, the program's name: the
       * stand-in for "file:line" that an uncaught error prints too */
      MV line;
      int mark;
      if (tag_of(recv) != MRBBC_OBJ || !exception_class(obj_of(recv)->cls)) no_method("backtrace", recv);
      if (ivar_defined(recv, "bt")) {  /* set_backtrace's */
        mrbbc_getiv(dst, recv, "bt");
        return;
      }
      line = new_str_value(mrbbc_progname, (long)strlen(mrbbc_progname));
      mark = gc_protect(&line);
      *dst = new_ary_value(1);
      mrbbc_ary_push(dst, &line);
      gc_unprotect(mark);
      return;
    }
    case MRBBC_CM_EXCEPTION: {
      /* Exception#exception: itself without an argument (or with itself); with a message, a clone whose message it is
       * (exc_exception) */
      if (tag_of(recv) == MRBBC_CLS && exception_class(cls_of(recv)))
        mrbbc_raise("NotImplementedError", "exception object construction is not lowered yet");
      if (tag_of(recv) != MRBBC_OBJ || !exception_class(obj_of(recv)->cls)) no_method("exception", recv);
      if (nargs > 1) {
        char msg[96];
        snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0..1)", nargs);
        mrbbc_raise("ArgumentError", msg);
      }
      if (nargs == 0 || same_value(&args[0], recv)) {
        *dst = *recv;
        return;
      }
      if (tag_of(&args[0]) != MRBBC_STR) mrbbc_raise("NotImplementedError", "non-String exception messages are not lowered yet");
      {
        MV roots[2];
        MrbbcGCFrame frame;
        mrbbc_gc_enter(&frame, roots, 2);
        roots[0] = args[0];
        mrbbc_send0(&roots[1], recv, MRBBC_M_CLONE);
        if (!mrbbc_unwinding()) mrbbc_setiv(&roots[1], "mesg", &roots[0]);
        *dst = roots[1];
        mrbbc_gc_leave(&frame);
      }
      return;
    }
    case MRBBC_CM_REVERSE_EACH: {
      /* reverse_each without a block: the elements of an Array (a Hash's [key, value] pairs) from the last to the first, as
       * an Array (the Enumerator's to_a, as the other blockless iterators here are) */
      MV roots[2];
      MrbbcGCFrame frame;
      long i, n;
      if (tag_of(recv) == MRBBC_RANGE) mrbbc_raise("NotImplementedError", "reverse_each of a Range without a block is not lowered yet");
      if (tag_of(recv) != MRBBC_ARY && tag_of(recv) != MRBBC_HASH) no_method("reverse_each", recv);
      mrbbc_gc_enter(&frame, roots, 2);
      roots[0] = *recv;
      n = tag_of(recv) == MRBBC_ARY ? ary_of(recv)->len : hash_of(recv)->len;
      *dst = new_ary_value(n);
      roots[1] = *dst;
      for (i = n - 1; i >= 0; i--) {
        if (tag_of(&roots[0]) == MRBBC_ARY) {
          mrbbc_ary_push(&roots[1], &ary_of(&roots[0])->items[i]);
        } else {
          MV pair = new_ary_value(2);
          int mark = gc_protect(&pair);
          mrbbc_ary_push(&pair, &hash_of(&roots[0])->keys[i]);
          mrbbc_ary_push(&pair, &hash_of(&roots[0])->vals[i]);
          mrbbc_ary_push(&roots[1], &pair);
          gc_unprotect(mark);
        }
      }
      *dst = roots[1];
      mrbbc_gc_leave(&frame);
      return;
    }
    case MRBBC_CM_CLAMP:
      core_clamp(dst, recv, args, nargs);
      return;
    case MRBBC_CM_TRUNCATE:
      core_truncate(dst, recv, &args[0]);
      return;
    case MRBBC_CM_SELECT_BANG:
    case MRBBC_CM_KEEP_IF:
    case MRBBC_CM_FILTER_BANG:
      if (is_set(recv)) {
        set_mutate(dst, recv, blk, 2, which != MRBBC_CM_KEEP_IF);
        return;
      }
      core_keep(dst, recv, blk, which);
      return;
    default:
      mrbbc_raise("NotImplementedError", "this method is not lowered yet");
  }
}

/* ---- the CRuby core builtins of mrbbc_core_extra (the Discourse census's CRuby core names) ---- */

/* A Thread::Backtrace::Location stand-in: the runtime keeps no source locations or call frames, so the one location there is
 * names the program (path and absolute_path, as Exception#backtrace's one String does), line 0 and the label "<main>". */
static void location_new(MV *dst) {
  MV roots[2];
  MrbbcGCFrame frame;
  MObj *o;
  MClass *cls = builtin_cls(BC_LOCATION);  /* made (allocated) before the object, which nothing roots yet */
  mrbbc_gc_enter(&frame, roots, 2);
  o = gc_alloc(GC_OBJ, sizeof *o);
  o->cls = cls;
  set_obj(&roots[0], MRBBC_OBJ, o);
  roots[1] = new_str_value(mrbbc_progname, (long)strlen(mrbbc_progname));
  mrbbc_setiv(&roots[0], "@path", &roots[1]);
  roots[1] = new_str_value("<main>", 6);
  mrbbc_setiv(&roots[0], "@label", &roots[1]);
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

/* caller and caller_locations (start, length): the one stand-in frame (a String of the program's name, or a Location), as
 * Exception#backtrace has; an empty Array for a length of 0. Arguments are checked as CRuby's: Integers, a negative start is
 * ArgumentError, a negative length too. */
static void caller_list(MV *dst, const MV *args, long nargs, int locations) {
  MV roots[2];
  MrbbcGCFrame frame;
  long len = 1;
  if (nargs > 2) {
    char msg[96];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0..2)", nargs);
    mrbbc_raise("ArgumentError", msg);
  }
  if (nargs >= 1 && tag_of(&args[0]) == MRBBC_RANGE)
    mrbbc_raise("NotImplementedError", "caller with a Range is not lowered yet");
  if (nargs >= 1 && tag_of(&args[0]) != MRBBC_INT) mrbbc_raise("TypeError", "no implicit conversion into Integer");
  if (nargs >= 1 && int_of(&args[0]) < 0) {
    char msg[96];
    snprintf(msg, sizeof msg, "negative level (%ld)", (long)int_of(&args[0]));
    mrbbc_raise("ArgumentError", msg);
  }
  if (nargs == 2 && tag_of(&args[1]) != MRBBC_NIL) {
    if (tag_of(&args[1]) != MRBBC_INT) mrbbc_raise("TypeError", "no implicit conversion into Integer");
    if (int_of(&args[1]) < 0) {
      char msg[96];
      snprintf(msg, sizeof msg, "negative size (%ld)", (long)int_of(&args[1]));
      mrbbc_raise("ArgumentError", msg);
    }
    if (int_of(&args[1]) == 0) len = 0;
  }
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = new_ary_value(1);
  if (len > 0) {
    if (locations) location_new(&roots[1]);
    else roots[1] = new_str_value(mrbbc_progname, (long)strlen(mrbbc_progname));
    mrbbc_ary_push(&roots[0], &roots[1]);
  }
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

static int exception_value(const MV *v) { return tag_of(v) == MRBBC_OBJ && exception_class(obj_of(v)->cls); }

/* A name of a class variable (@@ and an identifier): its C string, else CRuby's NameError (TypeError for neither a Symbol
 * nor a String). */
static const char *cvar_name(const MV *name, char *buf, size_t size) {
  const char *key;
  size_t i;
  int ok;
  if (tag_of(name) != MRBBC_SYM && tag_of(name) != MRBBC_STR) {
    char msg[300];
    Buf b = BUF_INIT;
    inspect_value(&b, name);
    snprintf(msg, sizeof msg, "%.*s is not a symbol nor a string", (int)(b.n < 200 ? b.n : 200), b.p ? b.p : "");
    buf_release(&b);
    mrbbc_raise("TypeError", msg);
  }
  key = name_cstr(name, buf, size);
  ok = key[0] == '@' && key[1] == '@' && key[2] != '\0' && !(key[2] >= '0' && key[2] <= '9');
  for (i = 2; ok && key[i] != '\0'; i++) {
    unsigned char ch = (unsigned char)key[i];
    ok = ch == '_' || ch >= 0x80 || (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
  }
  if (!ok) {
    char msg[300];
    snprintf(msg, sizeof msg, "'%s' is not allowed as a class variable name", key);
    mrbbc_raise("NameError", msg);
  }
  return key;
}

/* class_variables: the names (Symbols) of c's class variables, then (inherit) its superclasses', each once, in the order they
 * were set (the ivar lists hold the newest first) */
static void cvar_names(MV *dst, MClass *c, int inherit) {
  MV roots[2];
  MrbbcGCFrame frame;
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = new_ary_value(4);
  for (; c != NULL; c = inherit ? c->super : NULL) {
    MIvar *v;
    long start = ary_of(&roots[0])->len, i, j;
    for (v = c->ivars; v != NULL; v = v->next) {
      int seen = 0;
      if (v->name[0] != '@' || v->name[1] != '@') continue;
      for (i = 0; i < start && !seen; i++) seen = strcmp(sym_of(&ary_of(&roots[0])->items[i]), v->name) == 0;
      if (seen) continue;
      roots[1] = sym_value(intern(v->name));
      mrbbc_ary_push(&roots[0], &roots[1]);
    }
    for (i = start, j = ary_of(&roots[0])->len - 1; i < j; i++, j--) {
      MV t = ary_of(&roots[0])->items[i];
      ary_of(&roots[0])->items[i] = ary_of(&roots[0])->items[j];
      ary_of(&roots[0])->items[j] = t;
    }
  }
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

/* instance_methods (mode 0: public+protected), public_instance_methods (mode 1: public only), and
 * private_instance_methods (mode 2: private only), inherit true by default. */
static void instance_method_names(MV *dst, MClass *c, int inherit, int mode) {
  MV roots[2];
  MrbbcGCFrame frame;
  MClass **mro;
  long n = 0, i, k;
  mro = mro_of(c, &n);
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = new_ary_value(8);
  roots[1] = new_ary_value(8); /* every name met, private ones included */
  for (i = 0; i < (inherit ? n : 1); i++) {
    MDef *d, **order;
    long nd = 0, j;
    if (mro[i] == object_cls() && c != object_cls()) break;
    for (d = mro[i]->defs; d != NULL; d = d->next) nd++;
    order = alloc((size_t)(nd + 1) * sizeof *order);
    for (d = mro[i]->defs, j = nd; d != NULL; d = d->next) order[--j] = d;  /* the list holds the newest first */
    for (j = 0; j < nd; j++) {
      d = order[j];
      MV sym = sym_value(intern(d->name));
      int seen = 0;
      for (k = 0; k < ary_of(&roots[1])->len && !seen; k++) seen = same_value(&ary_of(&roots[1])->items[k], &sym);
      if (seen) continue;
      mrbbc_ary_push(&roots[1], &sym);
      if (mode == 2) {
        if (d->visibility != 1) continue;
      } else {
        if (d->visibility == 1 || (mode == 1 && d->visibility == 2)) continue;
      }
      mrbbc_ary_push(&roots[0], &sym);
    }
    free(order);
  }
  free(mro);
  *dst = roots[0];
  mrbbc_gc_leave(&frame);
}

static void arity_range(long nargs, long lo, long hi) {
  if (nargs < lo || nargs > hi) {
    char msg[96];
    if (lo == hi) snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld)", nargs, lo);
    else snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld..%ld)", nargs, lo, hi);
    mrbbc_raise("ArgumentError", msg);
  }
}

void mrbbc_core_extra(MV *dst, const MV *recv, const MV *blk, const MV *args, long nargs, int which) {
  char buf[256];
  (void)blk;
  switch (which) {
    case MRBBC_CX_CAUSE:
      if (!exception_value(recv)) no_method("cause", recv);
      arity_range(nargs, 0, 0);
      mrbbc_getiv(dst, recv, "cause");
      return;
    case MRBBC_CX_SET_BACKTRACE: {
      /* an Array of Strings, a String (an Array of it) or nil; backtrace gives it (and backtrace_locations is unchanged) */
      MV bt = args[0];
      int mark;
      if (!exception_value(recv)) no_method("set_backtrace", recv);
      arity_range(nargs, 1, 1);
      if (tag_of(&bt) == MRBBC_ARY) {
        long i;
        for (i = 0; i < ary_of(&bt)->len; i++) {
          if (tag_of(&ary_of(&bt)->items[i]) != MRBBC_STR) bt = nil_value(), i = -2;
          if (i == -2) break;
        }
        if (i == -2) mrbbc_raise("TypeError", "backtrace must be an Array of String or an Array of Thread::Backtrace::Location");
      } else if (tag_of(&bt) != MRBBC_STR && tag_of(&bt) != MRBBC_NIL) {
        mrbbc_raise("TypeError", "backtrace must be an Array of String or an Array of Thread::Backtrace::Location");
      }
      mark = gc_protect(&bt);
      if (tag_of(&bt) == MRBBC_STR) {
        MV one = new_ary_value(1);
        int m2 = gc_protect(&one);
        mrbbc_ary_push(&one, &bt);
        bt = one;
        gc_unprotect(m2);
      }
      mrbbc_setiv(recv, "bt", &bt);
      *dst = bt;
      gc_unprotect(mark);
      return;
    }
    case MRBBC_CX_BACKTRACE_LOCATIONS:
      /* the stand-in of the raise's location (see location_new), as backtrace's one String */
      if (!exception_value(recv)) no_method("backtrace_locations", recv);
      arity_range(nargs, 0, 0);
      caller_list(dst, args, 0, 1);
      return;
    case MRBBC_CX_FULL_MESSAGE: {
      /* CRuby's full_message without highlighting: "LOCATION: MESSAGE (CLASS)" (the first line of the message, then the
       * class, then the other lines), "unhandled exception" for an empty message, and a "\tfrom LINE" line for each further
       * backtrace entry; LOCATION is the first backtrace entry (the program's name) */
      MV roots[2];
      MrbbcGCFrame frame;
      Buf o = BUF_INIT;
      const MStr *m;
      if (!exception_value(recv)) no_method("full_message", recv);
      arity_range(nargs, 0, 0);
      mrbbc_gc_enter(&frame, roots, 2);
      mrbbc_core_more(&roots[0], recv, blk, args, 0, MRBBC_CM_BACKTRACE);
      mrbbc_getiv(&roots[1], recv, "mesg");
      if (tag_of(&roots[0]) == MRBBC_ARY && ary_of(&roots[0])->len > 0 && tag_of(&ary_of(&roots[0])->items[0]) == MRBBC_STR) {
        const MStr *l = str_of(&ary_of(&roots[0])->items[0]);
        buf_put(&o, l->p, (size_t)l->len);
      } else {
        buf_str(&o, mrbbc_progname);
      }
      buf_str(&o, ": ");
      m = tag_of(&roots[1]) == MRBBC_STR ? str_of(&roots[1]) : NULL;
      if (m == NULL || m->len == 0) {
        buf_str(&o, "unhandled exception");
      } else {
        const char *nl = memchr(m->p, '\n', (size_t)m->len);
        size_t first = nl != NULL ? (size_t)(nl - m->p) : (size_t)m->len;
        buf_put(&o, m->p, first);
        buf_str(&o, " (");
        buf_str(&o, obj_of(recv)->cls->name);
        buf_str(&o, ")");
        if (nl != NULL) buf_put(&o, nl, (size_t)m->len - first);
      }
      buf_char(&o, '\n');
      if (tag_of(&roots[0]) == MRBBC_ARY) {
        long i;
        for (i = 1; i < ary_of(&roots[0])->len; i++) {
          const MV *l = &ary_of(&roots[0])->items[i];
          if (tag_of(l) != MRBBC_STR) continue;
          buf_str(&o, "\tfrom ");
          buf_put(&o, str_of(l)->p, (size_t)str_of(l)->len);
          buf_char(&o, '\n');
        }
      }
      roots[0] = new_str_value(o.p, (long)o.n);
      buf_release(&o);
      *dst = roots[0];
      mrbbc_gc_leave(&frame);
      return;
    }
    case MRBBC_CX_LINENO:
    case MRBBC_CX_LABEL:
    case MRBBC_CX_BASE_LABEL:
    case MRBBC_CX_ABSOLUTE_PATH: {
      static const char *const names[] = {"lineno", "label", "base_label", "absolute_path"};
      if (tag_of(recv) != MRBBC_OBJ || obj_of(recv)->cls != builtin_cls(BC_LOCATION))
        no_method(names[which - MRBBC_CX_LINENO], recv);
      arity_range(nargs, 0, 0);
      if (which == MRBBC_CX_LINENO) *dst = int_value(0);
      else mrbbc_getiv(dst, recv, which == MRBBC_CX_ABSOLUTE_PATH ? "@path" : "@label");
      return;
    }
    case MRBBC_CX_CALLER:
    case MRBBC_CX_CALLER_LOCATIONS:
      caller_list(dst, args, nargs, which == MRBBC_CX_CALLER_LOCATIONS);
      return;
    case MRBBC_CX_CVAR_GET:
    case MRBBC_CX_CVAR_SET:
    case MRBBC_CX_CVAR_DEFINED: {
      static const char *const names[] = {"class_variable_get", "class_variable_set", "class_variable_defined?"};
      const char *key;
      MIvar *v;
      if (tag_of(recv) != MRBBC_CLS) no_method(names[which - MRBBC_CX_CVAR_GET], recv);
      arity_range(nargs, which == MRBBC_CX_CVAR_SET ? 2 : 1, which == MRBBC_CX_CVAR_SET ? 2 : 1);
      key = cvar_name(&args[0], buf, sizeof buf);
      v = cvar_node(cls_of(recv), key);
      if (which == MRBBC_CX_CVAR_DEFINED) {
        *dst = bool_value(v != NULL);
      } else if (which == MRBBC_CX_CVAR_GET) {
        if (v == NULL) {
          char msg[400];
          snprintf(msg, sizeof msg, "uninitialized class variable %s in %s", key, cls_of(recv)->name);
          mrbbc_raise("NameError", msg);
        }
        *dst = v->val;
      } else {
        MV val = args[1];
        int mark = gc_protect(&val);
        check_mutable(recv);
        mrbbc_setcv(recv, persist_name(key), &val);
        *dst = val;
        gc_unprotect(mark);
      }
      return;
    }
    case MRBBC_CX_CVARS:
      if (tag_of(recv) != MRBBC_CLS) no_method("class_variables", recv);
      arity_range(nargs, 0, 1);
      cvar_names(dst, cls_of(recv), nargs == 0 || mrbbc_truthy_ptr(&args[0]));
      return;
    case MRBBC_CX_CONST_SET: {
      /* const_set(name, value) of a class or module: a constant name (an upper-case letter first, then an identifier),
       * set as a SETCONST of the class's body would (a class value is named by it at the top level) */
      const char *key;
      size_t i;
      int ok;
      MV val;
      int mark;
      if (tag_of(recv) != MRBBC_CLS) no_method("const_set", recv);
      arity_range(nargs, 2, 2);
      if (tag_of(&args[0]) != MRBBC_SYM && tag_of(&args[0]) != MRBBC_STR) {
        char msg[300];
        Buf b = BUF_INIT;
        inspect_value(&b, &args[0]);
        snprintf(msg, sizeof msg, "%.*s is not a symbol nor a string", (int)(b.n < 200 ? b.n : 200), b.p ? b.p : "");
        buf_release(&b);
        mrbbc_raise("TypeError", msg);
      }
      key = name_cstr(&args[0], buf, sizeof buf);
      ok = key[0] >= 'A' && key[0] <= 'Z';
      for (i = 1; ok && key[i] != '\0'; i++) {
        unsigned char ch = (unsigned char)key[i];
        ok = ch == '_' || ch >= 0x80 || (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
      }
      if (!ok) {
        char msg[300];
        snprintf(msg, sizeof msg, "wrong constant name %s", key);
        mrbbc_raise("NameError", msg);
      }
      val = args[1];
      mark = gc_protect(&val);
      mrbbc_setconst(recv, persist_name(key), &val);
      *dst = val;
      gc_unprotect(mark);
      return;
    }
    case MRBBC_CX_REMOVE_IVAR: {
      /* remove_instance_variable(name): the value of the removed variable; NameError when it is not set */
      MIvar **head, **pp;
      char check[300];
      const char *key;
      MV ignored;
      arity_range(nargs, 1, 1);
      mrbbc_ivar_dyn(&ignored, recv, &args[0], &args[0], MRBBC_IVAR_DEFINED); /* checks the name */
      key = name_cstr(&args[0], buf, sizeof buf);
      head = ivars_of(recv);
      for (pp = head; pp != NULL && *pp != NULL; pp = &(*pp)->next) {
        if (strcmp((*pp)->name, key) == 0) {
          check_mutable(recv);
          *dst = (*pp)->val;
          *pp = (*pp)->next;
          ivar_epoch++; /* the instance variable caches may hold the node */
          return;
        }
      }
      snprintf(check, sizeof check, "instance variable %s not defined", key);
      mrbbc_raise("NameError", check);
    }
    case MRBBC_CX_INSTANCE_METHODS:
    case MRBBC_CX_PUBLIC_INSTANCE_METHODS:
    case MRBBC_CX_PRIVATE_INSTANCE_METHODS:
      if (tag_of(recv) != MRBBC_CLS)
        no_method(which == MRBBC_CX_INSTANCE_METHODS ? "instance_methods" :
                  which == MRBBC_CX_PUBLIC_INSTANCE_METHODS ? "public_instance_methods" : "private_instance_methods", recv);
      arity_range(nargs, 0, 1);
      if (cls_of(recv) == object_cls() || cls_of(recv)->key == NULL || core_class(cls_of(recv)->name) == cls_of(recv))
        mrbbc_raise("NotImplementedError", "the instance methods of a core class are not lowered yet");
      instance_method_names(dst, cls_of(recv), nargs == 0 || mrbbc_truthy_ptr(&args[0]),
                            which == MRBBC_CX_INSTANCE_METHODS ? 0 : which == MRBBC_CX_PUBLIC_INSTANCE_METHODS ? 1 : 2);
      return;
    case MRBBC_CX_LAZY:
      arity_range(nargs, 0, 0);
      lazy_of(dst, recv);
      return;
    case MRBBC_CX_FORCE:
      if (!lazy_value(recv)) no_method("force", recv);
      arity_range(nargs, 0, 0);
      lazy_force(dst, recv, -1, NULL, 0);
      return;
    case MRBBC_CX_DECONSTRUCT:
      /* Array#deconstruct is self; Struct#deconstruct (and a Data's, as mruby 4.1 has it) the member values */
      if (tag_of(recv) == MRBBC_ARY) {
        *dst = *recv;
        return;
      }
      if (tag_of(recv) == MRBBC_OBJ && (obj_of(recv)->cls->is_struct || obj_of(recv)->cls->is_data)) {
        const MClass *cls = obj_of(recv)->cls;
        MV out = nil_value(), v;
        long i;
        mrbbc_ary_new(&out, cls->nsmembers);
        for (i = 0; i < cls->nsmembers; i++) {
          v = nil_value();
          mrbbc_getiv(&v, recv, cls->smembers[i]);
          mrbbc_ary_push(&out, &v);
        }
        *dst = out;
        return;
      }
      no_method("deconstruct", recv);
      return;
    case MRBBC_CX_DECONSTRUCT_KEYS:
      /* Hash#deconstruct_keys is self; a Struct's or Data's the Hash of its members (to_h; the keys asked for are a hint) */
      if (tag_of(recv) == MRBBC_HASH) {
        *dst = *recv;
        return;
      }
      if (tag_of(recv) == MRBBC_OBJ && (obj_of(recv)->cls->is_struct || obj_of(recv)->cls->is_data)) {
        if (tag_of(&args[0]) != MRBBC_ARY && tag_of(&args[0]) != MRBBC_NIL) {
          snprintf(buf, sizeof buf, "wrong argument type %s (expected Array or nil)", class_name(&args[0]));
          mrbbc_raise("TypeError", buf);
        }
        data_to_h(dst, recv);
        return;
      }
      no_method("deconstruct_keys", recv);
      return;
    case MRBBC_CX_PAT_VALUES:
    case MRBBC_CX_EXCEPT: {
      /* the Hash's values of the keys (an Array), or false when one is missing; or a new Hash without the keys */
      const MV *keys = &args[0];
      MV out = nil_value();
      long i;
      if (tag_of(recv) != MRBBC_HASH) no_method(which == MRBBC_CX_PAT_VALUES ? "__pat_values" : "__except", recv);
      if (tag_of(keys) != MRBBC_ARY) mrbbc_raise("TypeError", "expected Array");
      if (which == MRBBC_CX_PAT_VALUES) {
        mrbbc_ary_new(&out, ary_of(keys)->len);
        for (i = 0; i < ary_of(keys)->len; i++) {
          long j = hash_index(hash_of(recv), &ary_of(keys)->items[i]);
          if (j < 0) {
            *dst = bool_value(0);
            return;
          }
          mrbbc_ary_push(&out, &hash_of(recv)->vals[j]);
        }
      } else {
        mrbbc_hash_new(&out, hash_of(recv)->len);
        for (i = 0; i < hash_of(recv)->len; i++) {
          long k;
          int found = 0;
          for (k = 0; k < ary_of(keys)->len && !found; k++) found = key_eql(&hash_of(recv)->keys[i], &ary_of(keys)->items[k]);
          if (!found) mrbbc_hash_set(&out, &hash_of(recv)->keys[i], &hash_of(recv)->vals[i]);
        }
      }
      *dst = out;
      return;
    }
    default:
      mrbbc_raise("NotImplementedError", "this method is not lowered yet");
  }
}

#if !MRBBC_SEPARATE_GEMS
#include "mrbrt_gem_random.c"
#endif

#if !MRBBC_SEPARATE_GEMS
#include "mrbrt_gem_enum_lazy.c"
#endif

/* The block's comparison of two elements (sort { |a, b| ... }): the sign of its Integer or Float result. nil (or any other
 * value) is the ArgumentError of CRuby's failed comparison. *stop is set when the block unwinds. */
static int blk_compare(MV *roots, const MV *x, const MV *y, int *stop) {
  char msg[160];
  roots[4] = nil_value();
  roots[5] = *x;
  roots[6] = *y;
  mrbbc_yield(&roots[3], &roots[1], &roots[4], 2);
  if (mrbbc_unwinding()) { *stop = 1; return 0; }
  if (tag_of(&roots[3]) == MRBBC_INT) return int_of(&roots[3]) < 0 ? -1 : int_of(&roots[3]) > 0;
  if (tag_of(&roots[3]) == MRBBC_FLT) return flt_of(&roots[3]) < 0 ? -1 : flt_of(&roots[3]) > 0;
  if (tag_of(&roots[3]) == MRBBC_BIG) return num_double(&roots[3]) < 0 ? -1 : 1;
  snprintf(msg, sizeof msg, "comparison of %s with %s failed", class_name(x), class_name(y));
  mrbbc_raise("ArgumentError", msg);
  return 0;
}

/* The block methods of mrbbc_blk_misc (by code): count, none?, delete_if, sort, sort!, inject, each_cons and Integer#step.
 * args are the call's arguments (R[a+1] on), nargs their count. The receiver, the block and the values a yield gives are
 * rooted in roots[]; a yield that unwinds (break, a nonlocal return, an exception) stops the method, and the lowered code's
 * block site takes over. */
/* partition, sort_by!, max_by and min_by of an Array (a Hash's pairs for partition, max_by and min_by), and Hash#each_pair,
 * each with a block (mrbbc_blk_misc) */
static void blk_misc_more(MV *dst, const MV *recv, const MV *blk, int which, const char *name) {
  MV roots[8];
  MrbbcGCFrame frame;
  long i, n;
  if (which == MRBBC_B_EACH_PAIR) {
    if (tag_of(recv) != MRBBC_HASH) no_method(name, recv);
    mrbbc_iter(dst, recv, blk, MRBBC_I_EACH);
    return;
  }
  if (tag_of(recv) != MRBBC_ARY && !(tag_of(recv) == MRBBC_HASH && which != MRBBC_B_SORT_BY_BANG)) no_method(name, recv);
  if (tag_of(blk) != MRBBC_BLK && tag_of(blk) != MRBBC_SYM) {
    char msg[128];
    snprintf(msg, sizeof msg, "%s without a block is not lowered yet", name);
    mrbbc_raise("NotImplementedError", msg);
  }
  mrbbc_gc_enter(&frame, roots, 8);
  roots[0] = *recv;
  roots[1] = *blk;
  if (which == MRBBC_B_SORT_BY_BANG) {
    check_mutable(&roots[0]);
    mrbbc_ary_sort_by_blk(&roots[2], &roots[0], &roots[1]);
    if (!mrbbc_unwinding()) {
      MAry *a = ary_of(&roots[0]);
      n = ary_of(&roots[2])->len;
      ary_reserve(a, n);
      for (i = 0; i < n; i++) a->items[i] = ary_of(&roots[2])->items[i];
      a->len = n;
    }
    *dst = roots[0];
    mrbbc_gc_leave(&frame);
    return;
  }
  if (tag_of(&roots[0]) == MRBBC_HASH) mrbbc_send0(&roots[0], &roots[0], MRBBC_M_TO_A);
  roots[4] = nil_value();  /* argv[0] of the yield: the receiver slot; argv[1] is roots[5] */
  if (which == MRBBC_B_PARTITION) {
    roots[2] = new_ary_value(0);
    roots[3] = new_ary_value(0);
    for (i = 0; i < ary_of(&roots[0])->len; i++) {
      roots[5] = ary_of(&roots[0])->items[i];
      mrbbc_yield(&roots[6], &roots[1], &roots[4], 1);
      if (mrbbc_unwinding()) break;
      roots[5] = ary_of(&roots[0])->items[i];
      mrbbc_ary_push(mrbbc_truthy_ptr(&roots[6]) ? &roots[2] : &roots[3], &roots[5]);
    }
    roots[7] = new_ary_value(2);
    mrbbc_ary_push(&roots[7], &roots[2]);
    mrbbc_ary_push(&roots[7], &roots[3]);
    *dst = roots[7];
    mrbbc_gc_leave(&frame);
    return;
  }
  /* max_by and min_by: the first element whose block value is > (<) every earlier one's (mruby's operators, so an Array
   * value has none); nil when empty */
  roots[2] = nil_value();  /* the best element */
  roots[3] = nil_value();  /* its block value */
  for (i = 0; i < ary_of(&roots[0])->len; i++) {
    MV better;
    roots[5] = ary_of(&roots[0])->items[i];
    mrbbc_yield(&roots[6], &roots[1], &roots[4], 1);
    if (mrbbc_unwinding()) break;
    if (i == 0) {
      better = bool_value(1);
    } else {
      mrbbc_binop(which == MRBBC_B_MAX_BY ? MRBBC_OP_GT : MRBBC_OP_LT, &better, &roots[6], &roots[3]);
      if (mrbbc_unwinding()) break;
    }
    if (mrbbc_truthy_ptr(&better)) {
      roots[2] = ary_of(&roots[0])->items[i];
      roots[3] = roots[6];
    }
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

void mrbbc_blk_misc(MV *dst, const MV *recv, const MV *blk, const MV *args, long nargs, int which) {
#ifdef MRBBC_USED_BLK_MISC
  BUILTIN_USED(MRBBC_USED_BLK_MISC, "mrbbc_blk_misc", which);
#endif
  static const char *const names[] = {"count", "none?", "delete_if", "sort", "sort!", "inject", "each_cons", "step",
                                      "each_slice", "sub", "gsub", "sub!", "gsub!", "scan", "zip", "grep", "grep_v", "fill",
                                      "uniq", "uniq!", "reduce", "partition", "sort_by!", "max_by", "min_by", "each_pair"};
  MV roots[10];
  MrbbcGCFrame frame;
  long i, n;
  int stop = 0;
  if (is_set(recv)) {
    if (which == MRBBC_B_DELETE_IF) {
      set_mutate(dst, recv, blk, 3, 0);
      return;
    }
    if (which == MRBBC_B_SORT_BANG || which == MRBBC_B_STEP || (which >= MRBBC_B_SUB && which <= MRBBC_B_SCAN) ||
        which == MRBBC_B_FILL || which == MRBBC_B_UNIQ_BANG || which == MRBBC_B_SORT_BY_BANG || which == MRBBC_B_EACH_PAIR)
      no_method(names[which], recv);
    SET_AS_ARRAY(recv, 0, mrbbc_blk_misc(dst, set_ary_, blk, args, nargs, which));
    return;
  }
  if (which == MRBBC_B_COUNT || which == MRBBC_B_NONE || which == MRBBC_B_UNIQ) {
    /* an Enumerator's several values per element: the block gets them as several (enum_multi_block) */
    MV sp[2];
    MrbbcGCFrame sframe;
    mrbbc_gc_enter(&sframe, sp, 2);
    if (enum_multi_block(&sp[1], recv, blk)) {
      sp[0] = *recv;
      mrbbc_blk_misc(dst, &sp[0], &sp[1], args, nargs, which);
      mrbbc_gc_leave(&sframe);
      return;
    }
    mrbbc_gc_leave(&sframe);
  }
  if (which >= MRBBC_B_PARTITION) {
    blk_misc_more(dst, recv, blk, which, names[which]);
    return;
  }
  if (which >= MRBBC_B_SUB && which <= MRBBC_B_SCAN) {
    if (tag_of(recv) != MRBBC_STR) no_method(names[which], recv);
    str_sub_blk(dst, recv, blk, args, nargs, which);
    return;
  }
  if (which == MRBBC_B_ZIP) {
    ary_zip(dst, recv, args, nargs, blk);
    return;
  }
  if (which == MRBBC_B_INJECT || which == MRBBC_B_REDUCE) {
    /* inject(init) { |acc, x| } and inject { |acc, x| } (reduce too) of an Array, a Hash or a Range */
    enum_inject(dst, recv, blk, nargs == 1 ? &args[0] : NULL, NULL, names[which]);
    return;
  }
  if (which >= MRBBC_B_GREP) {
    /* grep and grep_v with a block, fill with a block, uniq and uniq! with a block */
    iter_block_check(blk);
    if (which == MRBBC_B_GREP || which == MRBBC_B_GREP_V) enum_grep(dst, recv, &args[0], blk, which == MRBBC_B_GREP_V);
    else if (which == MRBBC_B_FILL) ary_fill(dst, recv, args, nargs, blk);
    else ary_uniq_by(dst, recv, blk, which == MRBBC_B_UNIQ_BANG);
    return;
  }
  if (tag_of(blk) != MRBBC_BLK) {
    char msg[128];
    snprintf(msg, sizeof msg, "%s with a block of this kind is not lowered yet", names[which]);
    mrbbc_raise("NotImplementedError", msg);
  }
  if (which == MRBBC_B_STEP ? tag_of(recv) != MRBBC_INT
                            : tag_of(recv) != MRBBC_ARY && !(which == MRBBC_B_DELETE_IF && tag_of(recv) == MRBBC_HASH))
    no_method(names[which], recv);
  mrbbc_gc_enter(&frame, roots, 10);
  roots[0] = *recv;
  roots[1] = *blk;
  roots[2] = nil_value();
  roots[4] = nil_value();  /* argv[0] of a yield: the receiver slot; argv[1], argv[2]: roots[5], roots[6] */
  switch (which) {
    case MRBBC_B_COUNT:
    case MRBBC_B_NONE: {
      long hits = 0;
      for (i = 0; i < ary_of(&roots[0])->len; i++) {
        roots[5] = ary_of(&roots[0])->items[i];
        mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
        if (mrbbc_unwinding()) break;
        if (mrbbc_truthy_ptr(&roots[3])) {
          hits++;
          if (which == MRBBC_B_NONE) break;
        }
      }
      roots[2] = which == MRBBC_B_COUNT ? int_value(hits) : bool_value(hits == 0);
      break;
    }
    case MRBBC_B_DELETE_IF:
      /* Array#delete_if and Hash#delete_if: the entries the block is truthy for are removed in place; the receiver */
      check_mutable(&roots[0]);
      if (tag_of(&roots[0]) == MRBBC_HASH) {
        MHash *h;
        long w = 0;
        for (i = 0; i < hash_of(&roots[0])->len; i++) {
          roots[5] = hash_of(&roots[0])->keys[i];
          roots[6] = hash_of(&roots[0])->vals[i];
          mrbbc_yield(&roots[3], &roots[1], &roots[4], 2);
          if (mrbbc_unwinding()) { stop = 1; break; }
          h = hash_of(&roots[0]);
          if (!mrbbc_truthy_ptr(&roots[3])) {
            if (w != i) hash_dirty(h);
            h->keys[w] = h->keys[i];
            h->vals[w] = h->vals[i];
            w++;
          }
        }
        hash_dirty(hash_of(&roots[0]));
        if (!stop) hash_of(&roots[0])->len = w;
        else {
          /* the entries not yet visited stay, after the kept ones */
          MHash *h2 = hash_of(&roots[0]);
          hash_dirty(h2);
          for (; i < h2->len; i++, w++) { h2->keys[w] = h2->keys[i]; h2->vals[w] = h2->vals[i]; }
          h2->len = w;
        }
      } else {
        long w = 0;
        for (i = 0; i < ary_of(&roots[0])->len; i++) {
          roots[5] = ary_of(&roots[0])->items[i];
          mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
          if (mrbbc_unwinding()) { stop = 1; break; }
          if (!mrbbc_truthy_ptr(&roots[3])) ary_of(&roots[0])->items[w++] = roots[5];
        }
        if (stop)
          for (; i < ary_of(&roots[0])->len; i++, w++) ary_of(&roots[0])->items[w] = ary_of(&roots[0])->items[i];
        ary_of(&roots[0])->len = w;
      }
      roots[2] = roots[0];
      break;
    case MRBBC_B_SORT:
    case MRBBC_B_SORT_BANG: {
      /* a stable merge sort of a copy by the block's comparison; sort! writes the result back. (CRuby's sort is not stable,
       * so elements the block calls equal may come out in another order there.) */
      long width;
      if (which == MRBBC_B_SORT_BANG) check_mutable(&roots[0]);
      n = ary_of(&roots[0])->len;
      roots[7] = new_ary_value(n);
      roots[8] = new_ary_value(n);
      for (i = 0; i < n; i++) {
        ary_of(&roots[7])->items[i] = ary_of(&roots[0])->items[i];
        ary_of(&roots[8])->items[i] = nil_value();
      }
      ary_of(&roots[7])->len = n;
      ary_of(&roots[8])->len = n;
      for (width = 1; width < n && !stop; width *= 2) {
        long lo;
        for (lo = 0; lo < n && !stop; lo += 2 * width) {
          long mid = lo + width < n ? lo + width : n, hi = lo + 2 * width < n ? lo + 2 * width : n;
          long l = lo, r = mid, k = lo;
          while (l < mid && r < hi) {
            MV x = ary_of(&roots[7])->items[r], y = ary_of(&roots[7])->items[l];
            int c = blk_compare(roots, &x, &y, &stop);  /* right < left: the right one first (else stable) */
            if (stop) break;
            ary_of(&roots[8])->items[k++] = c < 0 ? ary_of(&roots[7])->items[r++] : ary_of(&roots[7])->items[l++];
          }
          if (stop) break;
          while (l < mid) ary_of(&roots[8])->items[k++] = ary_of(&roots[7])->items[l++];
          while (r < hi) ary_of(&roots[8])->items[k++] = ary_of(&roots[7])->items[r++];
        }
        if (!stop) {
          MV t = roots[7];
          roots[7] = roots[8];
          roots[8] = t;
        }
      }
      if (!stop && which == MRBBC_B_SORT_BANG) {
        long len = ary_of(&roots[0])->len < n ? ary_of(&roots[0])->len : n;
        for (i = 0; i < len; i++) ary_of(&roots[0])->items[i] = ary_of(&roots[7])->items[i];
        roots[2] = roots[0];
      } else {
        roots[2] = roots[7];
      }
      break;
    }
    case MRBBC_B_EACH_CONS: {
      /* each_cons(k) { |slice| }: each run of k consecutive elements as a new Array; the receiver */
      int64_t k;
      if (tag_of(&args[0]) != MRBBC_INT) mrbbc_raise("NotImplementedError", "each_cons of a size of this kind is not lowered yet");
      k = int_of(&args[0]);
      if (k <= 0) mrbbc_raise("ArgumentError", "invalid size");
      for (i = 0; i + k <= ary_of(&roots[0])->len; i++) {
        long j;
        roots[5] = new_ary_value((long)k);
        for (j = 0; j < k; j++) ary_of(&roots[5])->items[ary_of(&roots[5])->len++] = ary_of(&roots[0])->items[i + j];
        mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
        if (mrbbc_unwinding()) break;
      }
      roots[2] = roots[0];
      break;
    }
    case MRBBC_B_EACH_SLICE: {
      /* each_slice(k) { |slice| }: the elements in runs of k as new Arrays (the last may be shorter); the receiver */
      int64_t k;
      if (tag_of(&args[0]) != MRBBC_INT) mrbbc_raise("NotImplementedError", "each_slice of a size of this kind is not lowered yet");
      k = int_of(&args[0]);
      if (k <= 0) mrbbc_raise("ArgumentError", "invalid slice size");
      for (i = 0; i < ary_of(&roots[0])->len; i += (long)k) {
        long j, m = ary_of(&roots[0])->len - i < k ? ary_of(&roots[0])->len - i : (long)k;
        roots[5] = new_ary_value(m);
        for (j = 0; j < m; j++) ary_of(&roots[5])->items[ary_of(&roots[5])->len++] = ary_of(&roots[0])->items[i + j];
        mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
        if (mrbbc_unwinding()) break;
      }
      roots[2] = roots[0];
      break;
    }
    case MRBBC_B_STEP: {
      /* Integer#step(limit, step = 1) { |i| } of Integers: up to the limit for a positive step, down to it for a negative
       * one; the receiver */
      int64_t from = int_of(&roots[0]), to, by = 1, v;
      if (tag_of(&args[0]) != MRBBC_INT || (nargs == 2 && tag_of(&args[1]) != MRBBC_INT))
        mrbbc_raise("NotImplementedError", "Integer#step of a limit or a step of this kind is not lowered yet");
      to = int_of(&args[0]);
      if (nargs == 2) by = int_of(&args[1]);
      if (by == 0) mrbbc_raise("ArgumentError", "step can't be 0");
      for (v = from; by > 0 ? v <= to : v >= to; v += by) {
        roots[5] = int_value(v);
        mrbbc_yield(&roots[3], &roots[1], &roots[4], 1);
        if (mrbbc_unwinding()) break;
        if (by > 0 ? v > INT64_MAX - by : v < INT64_MIN - by) break;
      }
      roots[2] = roots[0];
      break;
    }
    default:
      mrbbc_raise("NotImplementedError", "this method is not lowered yet");
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

/* mruby's byte-indexed String#[]=(start, length, replacement). Build the bytes before modifying an aliased receiver. */
static void str_splice(MV *dst, const MV *recv, const MV *start, const MV *length, const MV *value) {
  MV roots[3];
  MrbbcGCFrame frame;
  int64_t at, count, end, len, replen, total;
  MStr *out;
  char msg[160];
  if (tag_of(value) != MRBBC_STR) {
    snprintf(msg, sizeof msg, "%s cannot be converted to String", type_text(value));
    mrbbc_raise("TypeError", msg);
  }
  at = int_arg(start);
  count = int_arg(length);
  if (count < 0) {
    snprintf(msg, sizeof msg, "negative length %lld", (long long)count);
    mrbbc_raise("IndexError", msg);
  }
  len = str_of(recv)->len;
  if (at < 0) at += len;
  if (at < 0 || at > len) {
    snprintf(msg, sizeof msg, "index %lld out of string", (long long)int_arg(start));
    mrbbc_raise("IndexError", msg);
  }
  if (count > INT64_MAX - at) mrbbc_raise("RuntimeError", "string index too big");
  end = at + count;
  if (end > len) end = len;
  replen = str_of(value)->len;
  total = len - (end - at) + replen;
  if (total > LONG_MAX) mrbbc_raise("ArgumentError", "argument too big");
  check_mutable(recv);
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  roots[1] = *value;
  out = new_str_storage((long)total);
  set_obj(&roots[2], MRBBC_STR, out);
  memcpy(out->p, str_of(&roots[0])->p, (size_t)at);
  memcpy(out->p + at, str_of(&roots[1])->p, (size_t)replen);
  memcpy(out->p + at + replen, str_of(&roots[0])->p + end, (size_t)(len - end));
  mrbbc_str_resize(&roots[0], (long)total);
  memcpy(str_of(&roots[0])->p, out->p, (size_t)total);
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

/* Array#[]=(start, length, value): the length elements from start are replaced by the elements of value (an Array) or by
 * value itself; a start past the end pads with nil. CRuby's IndexError for a start before the first element and for a
 * negative length. dst is the value (the assignment's). */
void mrbbc_ary_splice(MV *dst, const MV *recv, const MV *start, const MV *length, const MV *value) {
  MV roots[4];
  MrbbcGCFrame frame;
  int64_t st, ln, len, i;
  char msg[128];
  if (tag_of(recv) == MRBBC_STR) {
    str_splice(dst, recv, start, length, value);
    return;
  }
  if (tag_of(recv) != MRBBC_ARY) mrbbc_no_method(recv, "[]=");
  if (tag_of(start) != MRBBC_INT || tag_of(length) != MRBBC_INT)
    mrbbc_raise("NotImplementedError", "Array#[]= with a start or length of this kind is not lowered yet");
  check_mutable(recv);
  len = ary_of(recv)->len;
  st = int_of(start);
  ln = int_of(length);
  if (st < 0) {
    if (st + len < 0) {
      snprintf(msg, sizeof msg, "index %lld too small for array; minimum: -%lld", (long long)st, (long long)len);
      mrbbc_raise("IndexError", msg);
    }
    st += len;
  }
  if (ln < 0) {
    snprintf(msg, sizeof msg, "negative length (%lld)", (long long)ln);
    mrbbc_raise("IndexError", msg);
  }
  if (st > (1L << 28)) mrbbc_raise("NotImplementedError", "Array#[]= this far past the end is not lowered yet");
  if (st <= len && tag_of(value) == MRBBC_ARY && !same_value(value, recv)) {
    /* in place (optcarrot's `@bg_pixels[@scroll_xfine, 8] = lut` per tile): the tail moves to its new place and the
     * value's elements are copied in; the receiver grows first (no collection moves the value's items) */
    MAry *a = ary_of(recv);
    const MAry *v = ary_of(value);
    int64_t cut = st + ln > len ? len - st : ln, vlen = v->len, tail = len - st - cut, nlen = st + vlen + tail;
    ary_reserve(a, (long)nlen);
    memmove(&a->items[st + vlen], &a->items[st + cut], (size_t)tail * sizeof(MV));
    memcpy(&a->items[st], v->items, (size_t)vlen * sizeof(MV));
    a->len = (long)nlen;
    *dst = *value;
    return;
  }
  mrbbc_gc_enter(&frame, roots, 4);
  roots[0] = *recv;
  roots[1] = *value;
  roots[2] = new_ary_value(0);
  for (i = 0; i < st; i++) {
    roots[3] = i < len ? ary_of(&roots[0])->items[i] : nil_value();
    mrbbc_ary_push(&roots[2], &roots[3]);
  }
  if (tag_of(&roots[1]) == MRBBC_ARY) {
    for (i = 0; i < ary_of(&roots[1])->len; i++) {
      roots[3] = ary_of(&roots[1])->items[i];
      mrbbc_ary_push(&roots[2], &roots[3]);
    }
  } else {
    mrbbc_ary_push(&roots[2], &roots[1]);
  }
  for (i = st + ln; i < ary_of(&roots[0])->len; i++) {
    roots[3] = ary_of(&roots[0])->items[i];
    mrbbc_ary_push(&roots[2], &roots[3]);
  }
  ary_of(&roots[0])->len = 0;
  for (i = 0; i < ary_of(&roots[2])->len; i++) {
    roots[3] = ary_of(&roots[2])->items[i];
    mrbbc_ary_push(&roots[0], &roots[3]);
  }
  *dst = roots[1];
  mrbbc_gc_leave(&frame);
}

/* sprintf, as CRuby's Kernel#format and String#%: the literal text of fmt, %% as %, and each conversion
 * %[flags][width][.precision]type of the next argument. Flags: - (left), + and space (a sign), 0 (zero padding), # (the
 * alternate form: 0x, 0b, 0 and a kept point). The width and precision are digits or * (the next argument). Types: d i u
 * (an Integer; a Float is truncated), x X o b B (an Integer's digits; a negative one only with a sign flag), f e E g G a A
 * (a Float), s (to_s) p (inspect) and c (an Integer's character or a String's first). A String's width counts characters
 * of a UTF-8 String. Named references (%<name>, %{name}), a Bignum and the two's complement digits of a negative number
 * without a sign flag are not lowered. */
static int64_t fmt_int_arg(const MV *v) {
  char msg[160];
  if (tag_of(v) == MRBBC_INT) return int_of(v);
  if (tag_of(v) == MRBBC_FLT) {
    double d = flt_of(v);
    if (d != d || d >= 9.2233720368547758e18 || d < -9.2233720368547758e18)
      mrbbc_raise("NotImplementedError", "format of a Float outside the Integer range is not lowered yet");
    return (int64_t)d;
  }
  if (tag_of(v) == MRBBC_BIG) mrbbc_raise("NotImplementedError", "format of a Bignum is not lowered yet");
  if (tag_of(v) == MRBBC_STR) mrbbc_raise("NotImplementedError", "format of a String as an Integer is not lowered yet");
  snprintf(msg, sizeof msg, "can't convert %s into Integer", type_text(v));
  mrbbc_raise("TypeError", msg);
  return 0;
}

static double fmt_flt_arg(const MV *v) {
  char msg[160];
  if (tag_of(v) == MRBBC_FLT) return flt_of(v);
  if (tag_of(v) == MRBBC_INT) return (double)int_of(v);
  if (tag_of(v) == MRBBC_BIG) return big_double_mv(v);
  if (tag_of(v) == MRBBC_STR) mrbbc_raise("NotImplementedError", "format of a String as a Float is not lowered yet");
  snprintf(msg, sizeof msg, "can't convert %s into Float", type_text(v));
  mrbbc_raise("TypeError", msg);
  return 0;
}

/* text (n bytes, chars characters) padded to width: left, or right with spaces or (zero) zeros after the sign/prefix of
 * length pre. */
static void fmt_pad(Buf *b, const char *text, long n, long chars, long width, int left, int zero, long pre) {
  long pad = width > chars ? width - chars : 0, i;
  if (left) {
    buf_put(b, text, (size_t)n);
    for (i = 0; i < pad; i++) buf_char(b, ' ');
  } else if (zero) {
    buf_put(b, text, (size_t)pre);
    for (i = 0; i < pad; i++) buf_char(b, '0');
    buf_put(b, text + pre, (size_t)(n - pre));
  } else {
    for (i = 0; i < pad; i++) buf_char(b, ' ');
    buf_put(b, text, (size_t)n);
  }
}

static long fmt_chars(const MStr *s, long n) {
  long i, c = 0;
  if (s->enc != MRBBC_ENC_UTF8) return n;
  for (i = 0; i < n; i++) if (((unsigned char)s->p[i] & 0xc0) != 0x80) c++;
  return c;
}

/* argv[0 .. argc-1] are the arguments (argv is an Array value's items, read again after each call that may allocate). */
static void format_into(MV *dst, const MV *fmt, const MV *args) {
  MV roots[2];
  MrbbcGCFrame frame;
  Buf b = BUF_INIT;
  long i = 0, next = 0;
  unsigned char enc;
  char msg[128];
  if (tag_of(fmt) != MRBBC_STR) {
    snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(fmt));
    mrbbc_raise("TypeError", msg);
  }
  enc = str_of(fmt)->enc;
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = *fmt;
  roots[1] = *args;
#define FMT_NEXT() (next < ary_of(&roots[1])->len ? ary_of(&roots[1])->items[next++] \
                                                   : (mrbbc_raise("ArgumentError", "too few arguments"), nil_value()))
  while (i < str_of(&roots[0])->len) {
    const MStr *f = str_of(&roots[0]);
    char c = f->p[i++];
    int left = 0, plus = 0, space = 0, zero = 0, alt = 0, has_prec = 0;
    long width = 0, prec = 0;
    char conv;
    MV arg;
    if (c != '%') { buf_char(&b, c); continue; }
    for (; i < f->len; i++) {
      char fl = f->p[i];
      if (fl == '-') left = 1;
      else if (fl == '+') plus = 1;
      else if (fl == ' ') space = 1;
      else if (fl == '0') zero = 1;
      else if (fl == '#') alt = 1;
      else break;
    }
    if (i < f->len && f->p[i] == '*') {
      MV w = FMT_NEXT();
      width = (long)fmt_int_arg(&w);
      if (width < 0) { left = 1; width = -width; }
      i++;
    } else {
      while (i < f->len && f->p[i] >= '0' && f->p[i] <= '9') {
        if (width > (1L << 24)) mrbbc_raise("ArgumentError", "width too big");
        width = width * 10 + (f->p[i++] - '0');
      }
    }
    if (i < f->len && f->p[i] == '.') {
      has_prec = 1;
      i++;
      if (i < f->len && f->p[i] == '*') {
        MV p = FMT_NEXT();
        prec = (long)fmt_int_arg(&p);
        if (prec < 0) has_prec = 0;
        i++;
      } else {
        while (i < f->len && f->p[i] >= '0' && f->p[i] <= '9') {
          if (prec > (1L << 24)) mrbbc_raise("ArgumentError", "precision too big");
          prec = prec * 10 + (f->p[i++] - '0');
        }
      }
    }
    f = str_of(&roots[0]);
    if (i >= f->len) {
      if (width == 0 && !has_prec && !left && !plus && !space && !zero && !alt) {
        buf_char(&b, '%');
        break;
      }
      mrbbc_raise("ArgumentError", "malformed format string - %*[0-9]");
    }
    conv = f->p[i++];
    if (conv == '%') {
      buf_char(&b, '%');
      continue;
    }
    if (conv == '<' || conv == '{') mrbbc_raise("NotImplementedError", "format of a named reference is not lowered yet");
    if (conv == '\n' || conv == '\0') {
      buf_char(&b, '%');
      buf_char(&b, conv);
      continue;
    }
    arg = FMT_NEXT();
    switch (conv) {
      case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'b': case 'B': {
        int64_t v = fmt_int_arg(&arg);
        int base = conv == 'x' || conv == 'X' ? 16 : conv == 'o' ? 8 : conv == 'b' || conv == 'B' ? 2 : 10;
        const char *digits = conv == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
        char num[80], text[200];
        long nd = 0, n = 0, pre, k;
        uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
        if (v < 0 && base != 10 && !plus && !space)
          mrbbc_raise("NotImplementedError", "format of a negative number's two's complement digits is not lowered yet");
        do { num[nd++] = digits[u % (uint64_t)base]; u /= (uint64_t)base; } while (u != 0);
        if (has_prec && prec == 0 && v == 0) nd = 0;
        if (v < 0) text[n++] = '-';
        else if (plus) text[n++] = '+';
        else if (space) text[n++] = ' ';
        if (alt && v != 0) {
          if (base == 16) { text[n++] = '0'; text[n++] = conv; }
          else if (base == 2) { text[n++] = '0'; text[n++] = conv; }
          else if (base == 8) text[n++] = '0';
        }
        pre = n;
        if (has_prec) {
          if (prec > 100) mrbbc_raise("NotImplementedError", "format of a precision this large is not lowered yet");
          for (k = nd; k < prec; k++) text[n++] = '0';
        }
        while (nd > 0) text[n++] = num[--nd];
        fmt_pad(&b, text, n, n, width, left, zero && !has_prec, pre);
        break;
      }
      case 'f': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
        double d = fmt_flt_arg(&arg);
        char spec[32], text[512], *big = NULL;
        const char *out;
        long n, pre = 0;
        if (d != d || d == HUGE_VAL || d == -HUGE_VAL) {
          const char *word = d != d ? "NaN" : "Inf";
          n = 0;
          if (d == -HUGE_VAL) text[n++] = '-';
          else if (plus) text[n++] = '+';
          else if (space) text[n++] = ' ';
          memcpy(text + n, word, 3);
          n += 3;
          fmt_pad(&b, text, n, n, width, left, 0, 0);
          break;
        }
        snprintf(spec, sizeof spec, "%%%s%s%s%s.%ld%c", plus ? "+" : "", space ? " " : "", alt ? "#" : "",
                 "", has_prec ? prec : (conv == 'a' || conv == 'A' ? -1L : 6L), conv);
        if (!has_prec && (conv == 'a' || conv == 'A')) snprintf(spec, sizeof spec, "%%%s%s%s%c", plus ? "+" : "", space ? " " : "", alt ? "#" : "", conv);
        n = snprintf(text, sizeof text, spec, d);
        out = text;
        if (n >= (long)sizeof text) {
          big = alloc((size_t)n + 1);
          snprintf(big, (size_t)n + 1, spec, d);
          out = big;
        }
        if (out[0] == '-' || out[0] == '+' || out[0] == ' ') pre = 1;
        if ((conv == 'a' || conv == 'A') && out[pre] == '0' && (out[pre + 1] == 'x' || out[pre + 1] == 'X')) pre += 2;
        fmt_pad(&b, out, n, n, width, left, zero, pre);
        free(big);
        break;
      }
      case 's': case 'p': {
        Buf t = BUF_INIT;
        MV s;
        long n, chars;
        if (conv == 's') {
          s = to_s_string(&arg);
        } else {
          inspect_value(&t, &arg);
          s = new_str_value(t.p ? t.p : "", (long)t.n);
          buf_release(&t);
        }
        n = str_of(&s)->len;
        if (has_prec && prec < n) {
          /* the first prec characters */
          const MStr *ss = str_of(&s);
          long k = 0, cnt = 0;
          if (ss->enc == MRBBC_ENC_UTF8) {
            while (k < ss->len && cnt < prec) {
              k++;
              while (k < ss->len && ((unsigned char)ss->p[k] & 0xc0) == 0x80) k++;
              cnt++;
            }
            n = k;
          } else {
            n = prec;
          }
        }
        chars = fmt_chars(str_of(&s), n);
        if (str_of(&s)->enc == MRBBC_ENC_UTF8 && enc == MRBBC_ENC_USASCII) enc = MRBBC_ENC_UTF8;
        fmt_pad(&b, str_of(&s)->p, n, chars, width, left, 0, 0);
        break;
      }
      case 'c': {
        unsigned char u[4];
        long n;
        if (tag_of(&arg) == MRBBC_STR) {
          const MStr *ss = str_of(&arg);
          n = ss->len == 0 ? 0 : 1;
          if (ss->enc == MRBBC_ENC_UTF8) while (n < ss->len && ((unsigned char)ss->p[n] & 0xc0) == 0x80) n++;
          fmt_pad(&b, ss->p, n, n ? 1 : 0, width, left, 0, 0);
        } else {
          int64_t cp = fmt_int_arg(&arg);
          if (cp < 0 || cp > 0x10ffff) mrbbc_raise("RangeError", "invalid character");
          if (cp < 0x80 || enc != MRBBC_ENC_UTF8) {
            if (cp > 0xff) mrbbc_raise("RangeError", "invalid character");
            u[0] = (unsigned char)cp;
            n = 1;
          } else {
            n = utf8_encode(u, cp);
          }
          fmt_pad(&b, (const char *)u, n, 1, width, left, 0, 0);
        }
        break;
      }
      default:
        snprintf(msg, sizeof msg, "malformed format string - %%%c", conv);
        mrbbc_raise("ArgumentError", msg);
    }
  }
#undef FMT_NEXT
  *dst = new_str_enc(enc, b.p ? b.p : "", b.p ? (long)b.n : 0);
  buf_release(&b);
  mrbbc_gc_leave(&frame);
}

/* Kernel#format(fmt, arg) of one argument (the lowering's earlier entry). */
void mrbbc_format(MV *dst, const MV *fmt, const MV *arg) {
  MV args = new_ary_value(1);
  int mark = gc_protect(&args);
  mrbbc_ary_push(&args, arg);
  format_into(dst, fmt, &args);
  gc_unprotect(mark);
}

/* Kernel#format(fmt, *args): argv[1] is the format and argv[2 .. argc] the arguments (argv[0], the receiver, is unused). */
void mrbbc_format_argv(MV *dst, const MV *argv, long argc) {
  MV roots[2];
  MrbbcGCFrame frame;
  long i;
  if (argc < 1) mrbbc_raise("ArgumentError", "too few arguments");
  mrbbc_gc_enter(&frame, roots, 2);
  roots[0] = argv[1];
  roots[1] = new_ary_value(argc);
  for (i = 2; i <= argc; i++) mrbbc_ary_push(&roots[1], &argv[i]);
  format_into(dst, &roots[0], &roots[1]);
  mrbbc_gc_leave(&frame);
}

/* String#%(arg): an Array's elements are the arguments, any other value is the one argument. */
static void str_format(MV *dst, const MV *fmt, const MV *arg) {
  if (tag_of(arg) == MRBBC_ARY) {
    MV copy = *arg;
    format_into(dst, fmt, &copy);
  } else {
    mrbbc_format(dst, fmt, arg);
  }
}

/* Kernel#require and require_relative: a closed program has every source it runs compiled in, so a load does nothing and
 * gives false (the feature is loaded already). The name must be a String, as CRuby's (TypeError). */
void mrbbc_require(MV *dst, const MV *feature) {
  char msg[200];
  if (tag_of(feature) != MRBBC_STR) {
    snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(feature));
    mrbbc_raise("TypeError", msg);
  }
  *dst = bool_value(0);
}

/* Kernel#eval, class_eval, module_eval and instance_eval of a String: a closed world compiles no code at run time, so the call raises
 * NotImplementedError (CRuby's TypeError for an argument that is not a String; class_eval and module_eval need a class). */
void mrbbc_eval_string(const MV *recv, const char *name, const MV *src) {
  char msg[200];
  if (strcmp(name, "instance_eval") != 0 && strcmp(name, "eval") != 0 && tag_of(recv) != MRBBC_CLS) no_method(name, recv);
  if (tag_of(src) != MRBBC_STR) {
    snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(src));
    mrbbc_raise("TypeError", msg);
  }
  snprintf(msg, sizeof msg, "%s of a String is not supported: a closed world has no eval", name);
  mrbbc_raise("NotImplementedError", msg);
}

/* ---- Thread, Process and GC of a closed world ----
 * The program runs on one thread: Thread.current is that thread, an instance of Thread whose [] and []= are its fiber-local
 * variables (Symbol keys; a String is interned, as CRuby's). Process.clock_gettime(id) is the clock's time in seconds as a
 * Float, for the ids of Process::CLOCK_REALTIME, CLOCK_MONOTONIC and CLOCK_PROCESS_CPUTIME_ID (Linux's 0, 1 and 2).
 * GC.stat is a Hash of the collector's count, heap_live_slots (the objects not swept) and total_allocated_objects. These
 * are the classes only when the program defines no class of the name. */
static const char *const sys_names[] = {"Thread", "Process", "GC", "Math"};

static int sys_name(const char *name) {
  size_t i;
  for (i = 0; i < sizeof sys_names / sizeof sys_names[0]; i++)
    if (strcmp(name, sys_names[i]) == 0) return 1;
  return 0;
}

static MClass *sys_class(const char *name) {
  MClass *c = find_class(name);
  if (c == NULL) {
    size_t i = 0;
    while (strcmp(name, sys_names[i]) != 0) i++;
    c = gc_alloc(GC_CLS, sizeof *c);
    c->key = c->name = sys_names[i];
    c->is_module = strcmp(name, "Math") == 0 || strcmp(name, "Process") == 0 || strcmp(name, "GC") == 0;
    c->super = object_cls();
    meth_epoch++;
    c->next = class_registry;
    class_registry = c;
  }
  return c;
}

static int sys_const(MV *dst, const MClass *c, const char *name) {
  static const struct { const char *name; int64_t id; } clocks[] = {
      {"CLOCK_REALTIME", 0}, {"CLOCK_MONOTONIC", 1}, {"CLOCK_PROCESS_CPUTIME_ID", 2}};
  size_t i;
  if (strcmp(c->name, "Math") == 0 && find_class("Math") == c) {
    /* Math::PI, Math::E and Math::DomainError */
    if (strcmp(name, "PI") == 0) { *dst = flt_value(3.14159265358979323846); return 1; }
    if (strcmp(name, "E") == 0) { *dst = flt_value(2.71828182845904523536); return 1; }
    if (strcmp(name, "DomainError") == 0) { set_obj(dst, MRBBC_CLS, builtin_cls(BC_MATH_DOMAIN_ERROR)); return 1; }
    return 0;
  }
  if (strcmp(c->name, "File") == 0 && find_class("File") == c) {
    /* File::SEPARATOR and PATH_SEPARATOR, ALT_SEPARATOR (nil on a POSIX host), and with libuv the host's open(2) and
     * flock(2) constants (File::CREAT, File::LOCK_EX, ...) */
    if (strcmp(name, "SEPARATOR") == 0 || strcmp(name, "Separator") == 0) { *dst = new_str_value("/", 1); return 1; }
    if (strcmp(name, "PATH_SEPARATOR") == 0) { *dst = new_str_value(":", 1); return 1; }
    if (strcmp(name, "ALT_SEPARATOR") == 0) { *dst = nil_value(); return 1; }
#if MRBBC_LIBUV
    {
      long value;
      if (mrbbc_uv_file_const(name, &value)) {
        *dst = int_value(value);
        return 1;
      }
    }
#endif
    return 0;
  }
  if (strcmp(c->name, "Process") != 0 || find_class("Process") != c) return 0;
  /* Process::WNOHANG (the host's waitpid flag, Linux's 1), and with libuv Process::Status */
  if (strcmp(name, "WNOHANG") == 0) {
    *dst = int_value(1);
    return 1;
  }
#if MRBBC_LIBUV
  if (strcmp(name, "Status") == 0) {
    set_obj(dst, MRBBC_CLS, host_class("Process::Status"));
    return 1;
  }
#endif
  for (i = 0; i < sizeof clocks / sizeof clocks[0]; i++) {
    if (strcmp(clocks[i].name, name) == 0) {
      *dst = int_value(clocks[i].id);
      return 1;
    }
  }
  return 0;
}

static int sys_is(const MV *recv, const char *name) {
  return tag_of(recv) == MRBBC_CLS && strcmp(cls_of(recv)->name, name) == 0 && cls_of(recv)->super == object_cls();
}

static int thread_obj(const MV *v) {
  return tag_of(v) == MRBBC_OBJ && tag_of(&thread_current_v) == MRBBC_OBJ && same_value(v, &thread_current_v);
}

static void thread_key(MV *dst, const MV *key) {
  char msg[200];
  if (tag_of(key) == MRBBC_SYM) { *dst = *key; return; }
  if (tag_of(key) == MRBBC_STR) { mrbbc_intern(dst, key); return; }
  {
    Buf b = BUF_INIT;
    inspect_value(&b, key);
    snprintf(msg, sizeof msg, "%.*s is not a symbol nor a string", (int)(b.n < 150 ? b.n : 150), b.p ? b.p : "");
    buf_release(&b);
  }
  mrbbc_raise("TypeError", msg);
}

static void thread_aref(MV *dst, const MV *key) {
  MV k;
  long i;
  thread_key(&k, key);
  if (tag_of(&thread_locals_v) != MRBBC_HASH) { *dst = nil_value(); return; }
  i = hash_index(hash_of(&thread_locals_v), &k);
  *dst = i >= 0 ? hash_of(&thread_locals_v)->vals[i] : nil_value();
}

static void thread_aset(const MV *key, const MV *v) {
  MV k;
  int mark;
  thread_key(&k, key);
  mark = gc_protect(&k);
  if (tag_of(&thread_locals_v) != MRBBC_HASH) mrbbc_hash_new(&thread_locals_v, 4);
  mrbbc_hash_set(&thread_locals_v, &k, v);
  gc_unprotect(mark);
}

/* Math's one-argument functions (Math.sqrt(x), log2, ...), by name: x is an Integer or a Float, as CRuby's Float(); a
 * value outside the function's domain is Math::DomainError. */
void mrbbc_math1(MV *dst, const MV *recv, const char *name, const MV *arg) {
  static const struct { const char *name; double (*fn)(double); double lo, hi; } fns[] = {
      {"sqrt", sqrt, 0, INFINITY},   {"cbrt", cbrt, -INFINITY, INFINITY}, {"exp", exp, -INFINITY, INFINITY},
      {"log", log, 0, INFINITY},     {"log2", log2, 0, INFINITY},         {"log10", log10, 0, INFINITY},
      {"sin", rt_sin, -INFINITY, INFINITY}, {"cos", rt_cos, -INFINITY, INFINITY}, {"tan", tan, -INFINITY, INFINITY},
      {"asin", asin, -1, 1},         {"acos", acos, -1, 1},               {"atan", atan, -INFINITY, INFINITY},
      {"sinh", sinh, -INFINITY, INFINITY}, {"cosh", cosh, -INFINITY, INFINITY}, {"tanh", tanh, -INFINITY, INFINITY}};
  size_t i;
  double x;
  char msg[160];
  if (!sys_is(recv, "Math")) {
    if (tag_of(recv) == MRBBC_OBJ) no_method(name, recv);
    snprintf(msg, sizeof msg, "%s of this receiver is not lowered yet", name);
    mrbbc_raise("NotImplementedError", msg);
  }
  if (tag_of(arg) == MRBBC_FLT) x = flt_of(arg);
  else if (tag_of(arg) == MRBBC_INT) x = (double)int_of(arg);
  else if (tag_of(arg) == MRBBC_BIG) x = big_double_mv(arg);
  else {
    snprintf(msg, sizeof msg, "can't convert %s into Float", tag_of(arg) == MRBBC_NIL ? "nil" : type_text(arg));
    mrbbc_raise("TypeError", msg);
  }
  for (i = 0; i < sizeof fns / sizeof fns[0]; i++) {
    if (strcmp(fns[i].name, name) != 0) continue;
    if (x < fns[i].lo || x > fns[i].hi) {
      snprintf(msg, sizeof msg, "Numerical argument is out of domain - %s", name);
      mrbbc_raise("Math::DomainError", msg);
    }
    {
      double r = fns[i].fn(x);
      /* glibc's cbrt is not correctly rounded: CRuby refines it with a Newton step there (math.c), as this does */
      if (fns[i].fn == cbrt && isfinite(r) && r != 0.0) r = (2.0 * r + (x / r / r)) / 3.0;
      *dst = flt_value(r);
    }
    return;
  }
  snprintf(msg, sizeof msg, "Math.%s is not lowered yet", name);
  mrbbc_raise("NotImplementedError", msg);
}

static void sys_send0(MV *dst, const MV *recv, int m) {
  if (m == MRBBC_M_CURRENT) {
    if (tag_of(recv) == MRBBC_CLS && cls_of(recv) == builtin_cls(BC_FIBER)) {
      fiber_current(dst);
      return;
    }
    if (!sys_is(recv, "Thread")) no_method("current", recv);
    if (tag_of(&thread_current_v) != MRBBC_OBJ) {
      MObj *t = gc_alloc(GC_OBJ, sizeof *t);
      t->cls = sys_class("Thread");
      t->sdefs = NULL;
      set_obj(&thread_current_v, MRBBC_OBJ, t);
    }
    *dst = thread_current_v;
    return;
  }
  /* GC.stat */
  if (!sys_is(recv, "GC")) no_method("stat", recv);
  {
    MV roots[3];
    MrbbcGCFrame frame;
    MV tmp;
    mrbbc_gc_enter(&frame, roots, 3);
    mrbbc_hash_new(&roots[0], 4);
    roots[1] = sym_value(intern("count"));
    roots[2] = int_value(gc_runs);
    mrbbc_hash_set(&roots[0], &roots[1], &roots[2]);
    roots[1] = sym_value(intern("heap_live_slots"));
    roots[2] = int_value(gc_count);
    mrbbc_hash_set(&roots[0], &roots[1], &roots[2]);
    roots[1] = sym_value(intern("total_allocated_objects"));
    roots[2] = int_value(gc_count);
    mrbbc_hash_set(&roots[0], &roots[1], &roots[2]);
    tmp = roots[0];
    mrbbc_gc_leave(&frame);
    *dst = tmp;
  }
}

static void sys_clock_gettime(MV *dst, const MV *recv, const MV *id) {
#if MRBBC_HAS_CLOCK_GETTIME
  struct timespec ts;
  clockid_t clk;
#endif
  char msg[160];
  if (!sys_is(recv, "Process")) no_method("clock_gettime", recv);
  if (tag_of(id) != MRBBC_INT) {
    if (tag_of(id) == MRBBC_SYM) mrbbc_raise("NotImplementedError", "clock_gettime of an emulated clock is not lowered yet");
    snprintf(msg, sizeof msg, "no implicit conversion of %s into Integer", type_text(id));
    mrbbc_raise("TypeError", msg);
  }
#if MRBBC_HAS_CLOCK_GETTIME
  switch (int_of(id)) {
    case 0: clk = CLOCK_REALTIME; break;
    case 1: clk = CLOCK_MONOTONIC; break;
    case 2: clk = CLOCK_PROCESS_CPUTIME_ID; break;
    default: mrbbc_raise("Errno::EINVAL", "Invalid argument - clock_gettime");
  }
  if (clock_gettime(clk, &ts) != 0) mrbbc_raise("Errno::EINVAL", "Invalid argument - clock_gettime");
  *dst = flt_value((double)ts.tv_sec + (double)ts.tv_nsec / 1e9);
#else
  (void)dst;
  if (int_of(id) < 0 || int_of(id) > 2) mrbbc_raise("Errno::EINVAL", "Invalid argument - clock_gettime");
  mrbbc_raise("NotImplementedError", "Process.clock_gettime is not available on this target");
#endif
}

/* Kernel#sleep(seconds): an Integer or a Float of seconds, slept at once (the run blocks, as mruby's does); the value is the
 * whole seconds it took, as mruby-sleep gives, measured on the monotonic clock and rounded down: time(NULL) of the start and
 * the end (mruby-sleep's and CRuby's) counts a second for a sleep(0) that straddles a second's boundary. A target without the
 * POSIX clocks has no sleep. */
void mrbbc_kernel_sleep(MV *dst, MV *argv, long argc) {
  const MV *v = &argv[1];
  double secs;
  char msg[160];
  (void)argc;
  if (tag_of(v) == MRBBC_INT) secs = (double)int_of(v);
  else if (tag_of(v) == MRBBC_FLT) secs = flt_of(v);
  else {
    snprintf(msg, sizeof msg, "%s cannot be converted to Float", type_text(v));
    mrbbc_raise("TypeError", msg);
  }
  if (secs < 0 || secs != secs) mrbbc_raise("ArgumentError", "time interval must be positive");
#if MRBBC_HAS_CLOCK_GETTIME
  {
    struct timespec ts, begin, end;
    clock_gettime(CLOCK_MONOTONIC, &begin);
    ts.tv_sec = (time_t)secs;
    ts.tv_nsec = (long)((secs - (double)ts.tv_sec) * 1e9);
    while (nanosleep(&ts, &ts) != 0) {}
    clock_gettime(CLOCK_MONOTONIC, &end);
    *dst = int_value((int64_t)(end.tv_sec - begin.tv_sec - (end.tv_nsec < begin.tv_nsec ? 1 : 0)));
  }
#else
  (void)dst;
  mrbbc_raise("NotImplementedError", "sleep is not available on this target");
#endif
}

/* Kernel#__dir__: canonicalized directory of the NUL-terminated source filename, falling back to File.dirname when
 * realpath is unavailable or fails. */
void mrbbc_kernel_dir(MV *dst, const char *file, long len) {
  MV s = new_str_enc(MRBBC_ENC_UTF8, file, len);
  file_dirname(dst, str_of(&s), 1);
#if MRBBC_HAS_CLOCK_GETTIME
  {
    const MStr *d = str_of(dst);
    char *tmp = (char *)malloc((size_t)d->len + 1);
    if (tmp != NULL) {
      char resolved[PATH_MAX];
      memcpy(tmp, d->p, (size_t)d->len);
      tmp[d->len] = '\0';
      if (realpath(tmp, resolved) != NULL) {
        *dst = new_str_enc(MRBBC_ENC_UTF8, resolved, (long)strlen(resolved));
      }
      free(tmp);
    }
  }
#endif
}

/* A send whose receiver is a constant the program never defines: its GETCONST raised NameError before it in a closed world,
 * unless the runtime has the constant (a core or host class), whose method of the name the lowering did not lower. */
/* The singleton methods of CRuby 4.0's File, Dir, IO and FileUtils (and Object's, which a class answers), space-separated
 * with a space at each end: a name a host class does not have is NoMethodError, as CRuby's (File.exists?, removed in 3.2). */
static const char host_file_methods[] =
    " absolute_path absolute_path? atime basename binread binwrite birthtime blockdev? chardev? chmod chown copy_stream ctime"
    " delete directory? dirname empty? executable? executable_real? exist? expand_path extname file? fnmatch fnmatch? for_fd"
    " foreach ftype grpowned? identical? join lchmod lchown link lstat lutime mkfifo mtime new open owned? path pipe pipe?"
    " popen read readable? readable_real? readlines readlink realdirpath realpath rename select setgid? setuid? size size?"
    " socket? split stat sticky? symlink symlink? sysopen truncate try_convert umask unlink utime world_readable?"
    " world_writable? writable? writable_real? write zero? ";
static const char host_dir_methods[] =
    " [] chdir children chroot delete each_child empty? entries exist? fchdir for_fd foreach getwd glob home mkdir new open"
    " pwd rmdir unlink mktmpdir tmpdir ";
static const char host_io_methods[] =
    " binread binwrite copy_stream for_fd foreach new open pipe popen read readlines select sysopen try_convert write console ";
static const char host_fileutils_methods[] =
    " cd chdir chmod chmod_R chown chown_R cmp collect_method commands compare_file compare_stream copy copy_entry copy_file"
    " copy_stream cp cp_lr cp_r getwd have_option? identical? install link link_entry ln ln_s ln_sf ln_sr makedirs mkdir"
    " mkdir_p mkpath move mv options options_of private_module_function pwd remove remove_dir remove_entry"
    " remove_entry_secure remove_file rm rm_f rm_r rm_rf rmdir rmtree safe_unlink symlink touch uptodate? ";

void mrbbc_send_unknown_const(const MV *recv, const char *name) {
  char msg[200];
  if (tag_of(recv) == MRBBC_CLS && strlen(name) < 64) {
    const char *cls = cls_of(recv)->name, *list = strcmp(cls, "File") == 0 ? host_file_methods :
                      strcmp(cls, "Dir") == 0 ? host_dir_methods : strcmp(cls, "IO") == 0 ? host_io_methods :
                      strcmp(cls, "FileUtils") == 0 ? host_fileutils_methods : NULL;
    char key[68];
    snprintf(key, sizeof key, " %s ", name);
    if (list != NULL && strstr(list, key) == NULL && user_method(recv, name, 0) < 0) {
      /* CRuby's wording (the pinned mruby has no File, Dir, IO or FileUtils to give its own) */
      snprintf(msg, sizeof msg, "undefined method '%s' for %s %s", name, cls_of(recv)->is_module ? "module" : "class", cls);
      mrbbc_raise("NoMethodError", msg);
    }
  }
  snprintf(msg, sizeof msg, "%s of a core constant is not lowered yet", name);
  mrbbc_raise("NotImplementedError", msg);
}

/* Array#slice!(index) and slice!(range): the element (delete_at) or the elements of the range (range_slice's, a new Array,
 * nil when the start is outside), removed from the receiver. A String's slice! of a range removes those bytes (byte based,
 * as String#[] of a range). Another index goes to slice_bang, the form of any argument count. */
static void slice_bang1(MV *dst, const MV *recv, const MV *arg) {
  MV roots[3];
  MrbbcGCFrame frame;
  int64_t first, end, n;
  long i;
  if (tag_of(recv) != MRBBC_ARY && tag_of(recv) != MRBBC_STR) no_method("slice!", recv);
  check_mutable(recv);
  if (tag_of(recv) == MRBBC_ARY && tag_of(arg) == MRBBC_INT) {
    mrbbc_send1_more(dst, recv, arg, MRBBC_S1_DELETE_AT);
    return;
  }
  if (tag_of(arg) != MRBBC_RANGE) {
    slice_bang(dst, recv, arg, 1); /* a String index: the general form */
    return;
  }
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  roots[1] = *arg;
  range_slice(&roots[2], &roots[0], &roots[1]);
  if (tag_of(&roots[2]) != MRBBC_NIL) {
    const MRange *range = (const MRange *)ptr_of(&roots[1]);
    n = tag_of(&roots[0]) == MRBBC_STR ? str_of(&roots[0])->len : ary_of(&roots[0])->len;
    first = tag_of(&range->first) == MRBBC_NIL ? 0 : int_of(&range->first);
    if (first < 0) first += n;
    end = first + (tag_of(&roots[2]) == MRBBC_STR ? str_of(&roots[2])->len : ary_of(&roots[2])->len);
    if (tag_of(&roots[0]) == MRBBC_STR) {
      MStr *s = str_of(&roots[0]);
      memmove(s->p + first, s->p + end, (size_t)(n - end));
      s->len = (long)(n - (end - first));
    } else {
      MAry *a = ary_of(&roots[0]);
      for (i = (long)first; i + (end - first) < n; i++) a->items[i] = a->items[i + (end - first)];
      a->len = (long)(n - (end - first));
    }
  }
  *dst = roots[2];
  mrbbc_gc_leave(&frame);
}

#if !MRBBC_SEPARATE_GEMS
#include "mrbrt_gem_complex.c"
#endif

/* ---- grep, fill, uniq with a block, uniq!, Hash#invert and the fused with_index ---- */

/* The elements an Enumerable method of these iterates: an Array itself, a Hash's [key, value] pairs (new Arrays), a
 * Range's Integers (bounded, as mrbbc_iter's). Any other receiver has no such method. */
static MV enum_elements(const MV *recv, const char *name) {
  MV roots[3];
  MrbbcGCFrame frame;
  long i;
  if (tag_of(recv) == MRBBC_ARY) return *recv;
  if (is_set(recv)) {
    MV out;
    set_elements(&out, recv);
    return out;
  }
  if (tag_of(recv) != MRBBC_HASH && tag_of(recv) != MRBBC_RANGE) no_method(name, recv);
  mrbbc_gc_enter(&frame, roots, 3);
  roots[0] = *recv;
  if (tag_of(recv) == MRBBC_HASH) {
    roots[1] = new_ary_value(hash_of(&roots[0])->len);
    for (i = 0; i < hash_of(&roots[0])->len; i++) {
      roots[2] = new_ary_value(2);
      mrbbc_ary_push(&roots[2], &hash_of(&roots[0])->keys[i]);
      mrbbc_ary_push(&roots[2], &hash_of(&roots[0])->vals[i]);
      mrbbc_ary_push(&roots[1], &roots[2]);
    }
  } else {
    const MRange *range = (const MRange *)ptr_of(&roots[0]);
    int64_t from, to, k;
    if (tag_of(&range->first) != MRBBC_INT || tag_of(&range->last) != MRBBC_INT)
      mrbbc_raise("NotImplementedError", "iterating a Range of non-Integer bounds is not lowered yet");
    from = int_of(&range->first);
    to = int_of(&range->last) - (range->exclude ? 1 : 0);
    if (to >= from && to - from >= (1LL << 20))
      mrbbc_raise("NotImplementedError", "iterating a Range of more than 2**20 values is not lowered yet");
    roots[1] = new_ary_value(to >= from ? (long)(to - from + 1) : 0);
    for (k = from; k <= to; k++) {
      roots[2] = int_value(k);
      mrbbc_ary_push(&roots[1], &roots[2]);
    }
  }
  {
    MV out = roots[1];
    mrbbc_gc_leave(&frame);
    return out;
  }
}

/* pattern === x for grep: a program's === of an instance, else the builtin one (Regexp, Class, Range, ==) */
static void pattern_eqq(MV *dst, const MV *pat, const MV *x) {
  int id;
  if (tag_of(pat) == MRBBC_OBJ && (id = user_method(pat, "===", 1)) >= 0) {
    call_user(dst, id, pat, x);
    return;
  }
  mrbbc_regex_send(dst, pat, x, MRBBC_RX_EQQ);
}

/* Enumerable#grep(pattern) and grep_v (invert): the elements pattern === matches (does not match), or the block's values
 * of them when blk is not NULL */
static void enum_grep(MV *dst, const MV *recv, const MV *pat, const MV *blk, int invert) {
  MV r[8];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, r, 8);
  r[0] = enum_elements(recv, invert ? "grep_v" : "grep");
  r[1] = *pat;
  r[2] = blk != NULL ? *blk : nil_value();
  r[3] = new_ary_value(0);
  r[4] = nil_value(); /* argv[0] of a yield; the element is r[5] */
  for (i = 0; i < ary_of(&r[0])->len; i++) {
    r[5] = ary_of(&r[0])->items[i];
    pattern_eqq(&r[6], &r[1], &r[5]);
    if (mrbbc_unwinding()) break;
    if (mrbbc_truthy_ptr(&r[6]) == !invert) {
      if (blk != NULL) {
        mrbbc_yield(&r[7], &r[2], &r[4], 1);
        if (mrbbc_unwinding()) break;
        mrbbc_ary_push(&r[3], &r[7]);
      } else {
        mrbbc_ary_push(&r[3], &r[5]);
      }
    }
  }
  *dst = r[3];
  mrbbc_gc_leave(&frame);
}

/* Array#fill(obj[, start[, length]]), fill(obj, range) and the block forms fill { |i| }, fill(start[, length]) { |i| } and
 * fill(range) { |i| } (blk not NULL), as CRuby's rb_ary_fill: a negative start counts from the end (before the first
 * element is 0), a nil start is 0 and a nil length runs to the end, a span past the end grows the Array (nil first), a
 * negative length fills nothing. The block gets each index and its value is stored. The receiver. */
static void ary_fill(MV *dst, const MV *recv, const MV *args, long nargs, const MV *blk) {
  MV r[6];
  MrbbcGCFrame frame;
  const MV *rest = blk != NULL ? args : args + 1;
  long nrest = blk != NULL ? nargs : nargs - 1, len, i;
  int64_t beg, n, end;
  char msg[200];
  if (tag_of(recv) != MRBBC_ARY) no_method("fill", recv);
  if (blk != NULL ? nargs > 2 : (nargs < 1 || nargs > 3)) {
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %s)", nargs, blk != NULL ? "0..2" : "1..3");
    mrbbc_raise("ArgumentError", msg);
  }
  len = ary_of(recv)->len;
  if (nrest == 0) {
    beg = 0;
    n = len;
  } else if (nrest == 1 && tag_of(&rest[0]) == MRBBC_RANGE) {
    /* rb_range_beg_len with err 1: a start before the first element is RangeError; the end is not clamped */
    const MRange *range = (const MRange *)ptr_of(&rest[0]);
    int64_t e;
    beg = tag_of(&range->first) == MRBBC_NIL ? 0 : int_of(&range->first);
    e = tag_of(&range->last) == MRBBC_NIL ? -1 : int_of(&range->last);
    if (beg < 0) {
      beg += len;
      if (beg < 0) {
        Buf b = BUF_INIT;
        inspect_value(&b, &rest[0]);
        snprintf(msg, sizeof msg, "%.*s out of range", (int)(b.n < 150 ? b.n : 150), b.p ? b.p : "");
        buf_release(&b);
        mrbbc_raise("RangeError", msg);
      }
    }
    if (e < 0) e += len;
    if (!range->exclude || tag_of(&range->last) == MRBBC_NIL) e++;
    n = e - beg;
    if (n < 0) n = 0;
  } else {
    beg = tag_of(&rest[0]) == MRBBC_NIL ? 0 : int_arg(&rest[0]);
    if (beg < 0) {
      beg += len;
      if (beg < 0) beg = 0;
    }
    n = (nrest == 2 && tag_of(&rest[1]) != MRBBC_NIL) ? int_arg(&rest[1]) : len - beg;
  }
  check_mutable(recv);
  if (n < 0) {
    *dst = *recv;
    return;
  }
  if (beg >= (1LL << 28) || n > (1LL << 28) - beg) mrbbc_raise("ArgumentError", "argument too big");
  end = beg + n;
  mrbbc_gc_enter(&frame, r, 6);
  r[0] = *recv;
  r[1] = blk != NULL ? *blk : args[0];
  if (ary_of(&r[0])->len < end) {
    MAry *a = ary_of(&r[0]);
    ary_reserve(a, (long)end);
    for (i = a->len; i < end; i++) a->items[i] = nil_value();
    a->len = (long)end;
  }
  if (blk == NULL) {
    for (i = (long)beg; i < end; i++) ary_of(&r[0])->items[i] = r[1];
  } else {
    r[2] = nil_value(); /* argv[0] of a yield; the index is r[3] */
    for (i = (long)beg; i < end; i++) {
      r[3] = int_value(i);
      mrbbc_yield(&r[4], &r[1], &r[2], 1);
      if (mrbbc_unwinding()) break;
      if (i >= ary_of(&r[0])->len) break;
      ary_of(&r[0])->items[i] = r[4];
    }
  }
  *dst = r[0];
  mrbbc_gc_leave(&frame);
}

/* Array#uniq { |x| }, uniq! and uniq! { |x| }: the elements whose key (the block's value, or the element) is the first eql?
 * one (a Hash's key comparison, as CRuby's); uniq! keeps them in the receiver and is nil when nothing was removed */
static void ary_uniq_by(MV *dst, const MV *recv, const MV *blk, int bang) {
  MV r[8];
  MrbbcGCFrame frame;
  long i, n;
  if (tag_of(recv) != MRBBC_ARY) no_method(bang ? "uniq!" : "uniq", recv);
  if (bang) check_mutable(recv);
  mrbbc_gc_enter(&frame, r, 8);
  r[0] = *recv;
  r[1] = blk != NULL ? *blk : nil_value();
  mrbbc_hash_new(&r[2], 0); /* the keys kept */
  r[3] = new_ary_value(0); /* the elements kept */
  r[4] = nil_value();      /* argv[0] of a yield; the element is r[5] */
  n = ary_of(&r[0])->len;
  for (i = 0; i < n && i < ary_of(&r[0])->len; i++) {
    int dup = 0;
    r[5] = ary_of(&r[0])->items[i];
    if (blk != NULL) {
      mrbbc_yield(&r[6], &r[1], &r[4], 1);
      if (mrbbc_unwinding()) break;
    } else {
      r[6] = r[5];
    }
    dup = hash_index(hash_of(&r[2]), &r[6]) >= 0;
    if (!dup) {
      MV t = bool_value(1);
      mrbbc_hash_set(&r[2], &r[6], &t);
      mrbbc_ary_push(&r[3], &r[5]);
    }
  }
  if (!bang || mrbbc_unwinding()) {
    *dst = r[3];
  } else if (ary_of(&r[3])->len == ary_of(&r[0])->len) {
    *dst = nil_value();
  } else {
    MAry *a = ary_of(&r[0]);
    for (i = 0; i < ary_of(&r[3])->len; i++) a->items[i] = ary_of(&r[3])->items[i];
    a->len = ary_of(&r[3])->len;
    *dst = r[0];
  }
  mrbbc_gc_leave(&frame);
}

/* Hash#invert: a new Hash of each value to its key (a later pair's key wins for a repeated value) */
static void hash_invert(MV *dst, const MV *recv) {
  MV r[2];
  MrbbcGCFrame frame;
  long i;
  if (tag_of(recv) != MRBBC_HASH) no_method("invert", recv);
  mrbbc_gc_enter(&frame, r, 2);
  r[0] = *recv;
  mrbbc_hash_new(&r[1], hash_of(&r[0])->len);
  for (i = 0; i < hash_of(&r[0])->len; i++) {
    MV k = hash_of(&r[0])->vals[i], v = hash_of(&r[0])->keys[i];
    mrbbc_hash_set(&r[1], &k, &v);
  }
  *dst = r[1];
  mrbbc_gc_leave(&frame);
}

void mrbbc_with_index(MV *dst, const MV *recv, const MV *blk, const MV *offset, int kind) {
  static const char *const names[] = {"map", "each", "select", "reject", "filter_map", "flat_map"};
  MV r[9];
  MrbbcGCFrame frame;
  int64_t off = 0;
  long i;
  int hash_out = tag_of(recv) == MRBBC_HASH && (kind == MRBBC_WI_SELECT || kind == MRBBC_WI_REJECT);
  if (tag_of(offset) != MRBBC_NIL) {
    if (tag_of(offset) != MRBBC_INT) {
      char msg[160];
      snprintf(msg, sizeof msg, "no implicit conversion of %s into Integer", type_text(offset));
      mrbbc_raise("TypeError", msg);
    }
    off = int_of(offset);
  }
  iter_block_check(blk);
  mrbbc_gc_enter(&frame, r, 9);
  r[0] = *recv;
  r[1] = *blk;
  r[2] = enum_elements(&r[0], names[kind]);
  if (hash_out) mrbbc_hash_new(&r[3], 0);
  else r[3] = new_ary_value(0);
  r[4] = nil_value(); /* argv[0] of a yield; the element is r[5], the index r[6] */
  for (i = 0; i < ary_of(&r[2])->len; i++) {
    int keep;
    r[5] = ary_of(&r[2])->items[i];
    r[6] = int_value(off + i);
    mrbbc_yield(&r[7], &r[1], &r[4], 2);
    if (mrbbc_unwinding()) break;
    switch (kind) {
      case MRBBC_WI_MAP:
        mrbbc_ary_push(&r[3], &r[7]);
        break;
      case MRBBC_WI_SELECT:
      case MRBBC_WI_REJECT:
        keep = mrbbc_truthy_ptr(&r[7]) == (kind == MRBBC_WI_SELECT);
        if (!keep) break;
        if (hash_out) mrbbc_hash_set(&r[3], &ary_of(&r[5])->items[0], &ary_of(&r[5])->items[1]);
        else mrbbc_ary_push(&r[3], &r[5]);
        break;
      case MRBBC_WI_FILTER_MAP:
        if (mrbbc_truthy_ptr(&r[7])) mrbbc_ary_push(&r[3], &r[7]);
        break;
      case MRBBC_WI_FLAT_MAP:
        if (tag_of(&r[7]) == MRBBC_ARY) {
          long j;
          for (j = 0; j < ary_of(&r[7])->len; j++) {
            r[8] = ary_of(&r[7])->items[j];
            mrbbc_ary_push(&r[3], &r[8]);
          }
        } else {
          mrbbc_ary_push(&r[3], &r[7]);
        }
        break;
      default:
        break;
    }
  }
  *dst = kind == MRBBC_WI_EACH ? r[0] : r[3];
  mrbbc_gc_leave(&frame);
}

/* ---- inject and reduce, find_index, and each_line ---- */

/* recv.name(arg) for the operator a Symbol (or String) names, as inject(:sym) and a Symbol block of inject call it: the
 * program's method of an instance, else the builtin operators (+, -, *, /, %, **, &, |, ^, <=>, the comparisons, ==, !=,
 * >> and <<). Any other name is not lowered. */
static void sym_call2(MV *dst, const char *name, const MV *recv, const MV *arg) {
  static const struct { const char *name; int op; } ops[] = {
    {"+", MRBBC_OP_ADD}, {"-", MRBBC_OP_SUB}, {"*", MRBBC_OP_MUL}, {"/", MRBBC_OP_DIV}, {"%", MRBBC_OP_MOD},
    {"**", MRBBC_OP_POW}, {"&", MRBBC_OP_AND}, {"|", MRBBC_OP_OR}, {"^", MRBBC_OP_XOR}, {"<=>", MRBBC_OP_CMP},
    {"<", MRBBC_OP_LT}, {"<=", MRBBC_OP_LE}, {">", MRBBC_OP_GT}, {">=", MRBBC_OP_GE}, {"==", MRBBC_OP_EQ},
    {"!=", MRBBC_OP_NEQ}, {">>", MRBBC_OP_SHR}};
  char msg[160];
  size_t t;
  int id = user_method(recv, name, 1);
  if (id >= 0) {
    call_user(dst, id, recv, arg);
    return;
  }
  if (strcmp(name, "<<") == 0) {
    mrbbc_append(dst, recv, arg);
    return;
  }
  for (t = 0; t < sizeof ops / sizeof ops[0]; t++) {
    if (strcmp(name, ops[t].name) == 0) {
      mrbbc_binop(ops[t].op, dst, recv, arg);
      return;
    }
  }
  if (tag_of(recv) == MRBBC_OBJ) no_method(name, recv);
  snprintf(msg, sizeof msg, "inject of the method %.64s is not lowered yet", name);
  mrbbc_raise("NotImplementedError", msg);
}

/* Enumerable#inject and reduce of an Array, a Hash (its [key, value] pairs) or a Range of Integers: init is the start (NULL
 * for none: the first element is the start, and an empty receiver gives nil). op names the method that combines the
 * accumulator with each element (inject(:sym), inject(init, :sym)); without op the block (or a Symbol block, which names
 * the method) is given the two. */
static void enum_inject(MV *dst, const MV *recv, const MV *blk, const MV *init, const MV *op, const char *name) {
  MV r[8];
  MrbbcGCFrame frame;
  long i = 0;
  char msg[160];
  mrbbc_gc_enter(&frame, r, 8);
  if (op != NULL && tag_of(op) != MRBBC_SYM && tag_of(op) != MRBBC_STR) {
    mrbbc_send0(&r[7], op, MRBBC_M_INSPECT);
    snprintf(msg, sizeof msg, "%.100s is not a symbol nor a string", str_of(&r[7])->p);
    mrbbc_raise("TypeError", msg);
  }
  if (op == NULL && tag_of(blk) != MRBBC_BLK && tag_of(blk) != MRBBC_SYM) {
    snprintf(msg, sizeof msg, "%s with a block of this kind is not lowered yet", name);
    mrbbc_raise("NotImplementedError", msg);
  }
  r[0] = enum_elements(recv, name);
  r[1] = op != NULL ? *op : *blk;
  if (init != NULL) {
    r[2] = *init;
  } else if (ary_of(&r[0])->len) {
    r[2] = ary_of(&r[0])->items[0];
    i = 1;
  }
  for (; i < ary_of(&r[0])->len; i++) {
    r[5] = r[2];
    r[6] = ary_of(&r[0])->items[i];
    if (tag_of(&r[1]) == MRBBC_BLK) {
      r[4] = nil_value();  /* argv[0] of the yield: the receiver slot; the accumulator and the element follow */
      mrbbc_yield(&r[3], &r[1], &r[4], 2);
    } else {
      sym_call2(&r[3], tag_of(&r[1]) == MRBBC_SYM ? sym_of(&r[1]) : str_of(&r[1])->p, &r[5], &r[6]);
    }
    if (mrbbc_unwinding()) break;
    r[2] = r[3];
  }
  *dst = r[2];
  mrbbc_gc_leave(&frame);
}

/* find_index { |x| } of an Array, a Hash (its pairs) or a Range of Integers: the index of the first element the block is
 * truthy for, or nil */
void mrbbc_find_index_blk(MV *dst, const MV *recv, const MV *blk) {
  MV r[2];
  MrbbcGCFrame frame;
  mrbbc_gc_enter(&frame, r, 2);
  if (enum_multi_block(&r[1], recv, blk)) {
    /* an Enumerator's several values per element: the block gets them as several (enum_multi_block) */
    r[0] = *recv;
    mrbbc_ary_index_blk(dst, &r[0], &r[1]);
    mrbbc_gc_leave(&frame);
    return;
  }
  if (tag_of(recv) == MRBBC_ARY) {
    mrbbc_ary_index_blk(dst, recv, blk);
    mrbbc_gc_leave(&frame);
    return;
  }
  r[0] = enum_elements(recv, "find_index");
  r[1] = *blk;
  mrbbc_ary_index_blk(dst, &r[0], &r[1]);
  mrbbc_gc_leave(&frame);
}

/* The end of a line [start, end) without its newline ("\n", or "\r\n"), as CRuby's chomp_newline */
static long chomp_newline_at(const char *p, long start, long end) {
  if (end > start && p[end - 1] == '\n') {
    end--;
    if (end > start && p[end - 1] == '\r') end--;
  }
  return end;
}

static void lines_push(MV *out, const MV *src, long start, long n) {
  MV line = new_str_enc(str_of(src)->enc, str_of(src)->p + start, n);
  mrbbc_ary_push(out, &line);
}

/* The lines of the String src as CRuby's each_line splits it (rb_str_enumerate_lines), appended to the Array *out (both
 * rooted by the caller): sep is the separator String (each line keeps it, unless chomp; chomp of the "\n" separator also
 * drops a "\r" before it). An empty separator is paragraph mode: a run of two or more newlines ends a paragraph, which
 * keeps two of them, and the rest are skipped. */
static void str_split_lines(MV *out, const MV *src, const MV *sep, int chomp) {
  long len = str_of(src)->len, seplen = str_of(sep)->len, pos = 0;
  int rsnewline = seplen == 1 && str_of(sep)->p[0] == '\n';
  if (len == 0) return;
  if (seplen == 0) {
    long subptr = 0, subend = 0, eol = -1;
    int has_sub = 1;
    while (subend < len) {
      long chomp_rslen = 0, rslen = 0;
      const char *p = str_of(src)->p;
      do {
        /* a "\r\n" is one newline; any other byte is one step (a UTF-8 continuation byte is never a newline) */
        long nn = p[subend] == '\r' && subend + 1 < len ? 1 : 0;
        rslen = nn + 1;
        if (p[subend + nn] == '\n') {
          if (eol == subend) break;
          subend += rslen;
          if (has_sub) {
            eol = subend;
            chomp_rslen = -rslen;
          }
        } else {
          if (!has_sub) {
            has_sub = 1;
            subptr = subend;
          }
          subend += rslen;
        }
        rslen = 0;
      } while (subend < len);
      if (!has_sub) break;
      if (rslen == 0) chomp_rslen = 0;
      lines_push(out, src, subptr, subend - subptr + (chomp ? chomp_rslen : rslen));
      has_sub = 0;
      eol = -1;
    }
    return;
  }
  while (pos < len) {
    const char *p = str_of(src)->p, *sp = str_of(sep)->p;
    long k, end, sub_end;
    for (k = pos; k + seplen <= len; k++)
      if (memcmp(p + k, sp, (size_t)seplen) == 0) break;
    if (k + seplen > len) break;
    end = sub_end = k + seplen;
    if (chomp) sub_end = rsnewline ? chomp_newline_at(p, pos, end) : end - seplen;
    lines_push(out, src, pos, sub_end - pos);
    pos = end;
  }
  if (pos < len) {
    const char *p = str_of(src)->p;
    long end = len;
    if (chomp) {
      if (rsnewline) end = chomp_newline_at(p, pos, len);
      else if (len - pos >= seplen && memcmp(p + len - seplen, str_of(sep)->p, (size_t)seplen) == 0) end -= seplen;
    }
    lines_push(out, src, pos, end - pos);
  }
}

/* String#each_line([sep][, chomp: bool]) { |line| } (and IO#each_line of a File.open's IO, over the content it has not read
 * yet, which it then has read): each line, as str_split_lines makes them, is yielded in turn; the result is the receiver.
 * A nil separator yields the whole String. args are the positional arguments (nargs of them, at most one) and kw the
 * keyword pairs, key and value (nkw pairs). */
void mrbbc_each_line(MV *dst, const MV *recv, const MV *blk, const MV *args, long nargs, const MV *kw, long nkw) {
  MV r[8];
  MrbbcGCFrame frame;
  char msg[160];
  int chomp = 0, io = 0;
  long i;
  if (tag_of(recv) != MRBBC_STR) {
#if MRBBC_LIBUV
    io = tag_of(recv) == MRBBC_OBJ && strcmp(obj_of(recv)->cls->name, "File") == 0;
#endif
    if (!io) no_method("each_line", recv);
  }
  if (nargs > 1) mrbbc_raise("NotImplementedError", "each_line with a limit is not lowered yet");
  mrbbc_gc_enter(&frame, r, 8);
  for (i = 0; i < nkw; i++) {
    if (tag_of(&kw[2 * i]) != MRBBC_SYM || strcmp(sym_of(&kw[2 * i]), "chomp") != 0) {
      mrbbc_send0(&r[0], &kw[2 * i], MRBBC_M_INSPECT);
      snprintf(msg, sizeof msg, "unknown keyword: %.100s", str_of(&r[0])->p);
      mrbbc_raise("ArgumentError", msg);
    }
    chomp = mrbbc_truthy_ptr(&kw[2 * i + 1]);
  }
  if (nargs == 1 && tag_of(&args[0]) != MRBBC_STR && tag_of(&args[0]) != MRBBC_NIL) {
    snprintf(msg, sizeof msg, "no implicit conversion of %s into String", type_text(&args[0]));
    mrbbc_raise("TypeError", msg);
  }
  iter_block_check(blk);
  r[0] = *recv;
  r[1] = *blk;
  r[3] = nargs == 1 ? args[0] : new_str_value("\n", 1);
  if (io) {
#if MRBBC_LIBUV
    MV closed, empty;
    mrbbc_getiv(&closed, &r[0], "file_closed");
    if (tag_of(&closed) == MRBBC_TRUE) mrbbc_raise("IOError", "closed stream");
    mrbbc_getiv(&r[2], &r[0], "file_data");
    if (tag_of(&r[2]) != MRBBC_STR) mrbbc_raise("IOError", "not opened for reading");
    empty = new_str_value("", 0);
    mrbbc_setiv(&r[0], "file_data", &empty);
#endif
  } else {
    /* the lines are taken from a copy: the block may change the receiver */
    r[2] = new_str_enc(str_of(&r[0])->enc, str_of(&r[0])->p, str_of(&r[0])->len);
  }
  r[4] = new_ary_value(0);
  if (tag_of(&r[3]) == MRBBC_NIL) mrbbc_ary_push(&r[4], io ? &r[2] : &r[0]);
  else str_split_lines(&r[4], &r[2], &r[3], chomp);
  for (i = 0; i < ary_of(&r[4])->len; i++) {
    r[6] = nil_value();  /* argv[0] of the yield: the receiver slot; the line follows */
    r[7] = ary_of(&r[4])->items[i];
    mrbbc_yield(&r[5], &r[1], &r[6], 1);
    if (mrbbc_unwinding()) break;
  }
  *dst = r[0];
  mrbbc_gc_leave(&frame);
}

#if !MRBBC_NO_URI
/* ---- URI (CRuby 4.0's uri library: the RFC 3986 parser, URI::Generic, HTTP, HTTPS, WS, WSS and File) ----
 * The module URI and its classes are made on first use (uri_init): the constant URI, the self call URI(str) and the URI
 * builtins of the lowering (mrbbc_uri_send) make them. A URI is an object of its class with CRuby's instance variables
 * (@scheme, @user, @password, @host, @port, @path, @query, @opaque, @fragment); its methods are here, by name. The parser is
 * CRuby's: the patterns of URI::RFC3986_Parser (RFC3986_URI, RFC3986_relative_ref and the component patterns of its
 * regexp Hash), compiled by Onigmo as CRuby compiles them, and the RFC 2396 pattern of URI.regexp (X_ABS_URI). The
 * messages of URI::InvalidURIError, InvalidComponentError and BadURIError are CRuby's. A URI of the ftp, mailto, ldap and
 * ldaps schemes (URI::FTP, MailTo, LDAP and LDAPS, whose components differ) raises NotImplementedError; the classes exist
 * for is_a? and rescue. */

/* (the group names are CRuby's with "_" for "-", which this Onigmo does not take in a name) */
static const char uri_rx_abs[] =
    "\\A\n"
    "    (?<seg>(?:%\\h\\h|[!$&-.0-9:;=@A-Z_a-z~/])){0}\n"
    "    (?<URI>\n"
    "      (?<scheme>[A-Za-z][+\\-.0-9A-Za-z]*+):\n"
    "      (?<hier_part>//\n"
    "        (?<authority>\n"
    "          (?:(?<userinfo>(?:%\\h\\h|[!$&-.0-9:;=A-Z_a-z~])*+)@)?\n"
    "          (?<host>(?<IP_literal>\\[(?:(?<IPv6address>(?:\\h{1,4}:){6}(?<ls32>\\h{1,4}:\\h{1,4}|(?<IPv4address>(?<dec_octet>[1-9]\\d|1\\d{2}|2[0-4]\\d|25[0-5]|\\d)\\.\\g<dec_octet>\\.\\g<dec_octet>\\.\\g<dec_octet>))|::(?:\\h{1,4}:){5}\\g<ls32>|\\h{1,4}?::(?:\\h{1,4}:){4}\\g<ls32>|(?:(?:\\h{1,4}:)?\\h{1,4})?::(?:\\h{1,4}:){3}\\g<ls32>|(?:(?:\\h{1,4}:){,2}\\h{1,4})?::(?:\\h{1,4}:){2}\\g<ls32>|(?:(?:\\h{1,4}:){,3}\\h{1,4})?::\\h{1,4}:\\g<ls32>|(?:(?:\\h{1,4}:){,4}\\h{1,4})?::\\g<ls32>|(?:(?:\\h{1,4}:){,5}\\h{1,4})?::\\h{1,4}|(?:(?:\\h{1,4}:){,6}\\h{1,4})?::)|(?<IPvFuture>v\\h++\\.[!$&-.0-9:;=A-Z_a-z~]++))\\])|\\g<IPv4address>|(?<reg_name>(?:%\\h\\h|[!$&-.0-9;=A-Z_a-z~])*+))\n"
    "          (?::(?<port>\\d*+))?\n"
    "        )\n"
    "        (?<path_abempty>(?:/\\g<seg>*+)?)\n"
    "      | (?<path_absolute>/((?!/)\\g<seg>++)?)\n"
    "      | (?<path_rootless>(?!/)\\g<seg>++)\n"
    "      | (?<path_empty>)\n"
    "      )\n"
    "      (?:\\?(?<query>[^\\#]*+))?\n"
    "      (?:\\#(?<fragment>(?:%\\h\\h|[!$&-.0-9:;=@A-Z_a-z~/?])*+))?\n"
    "    )\\z";
static const char uri_rx_rel[] =
    "\\A\n"
    "    (?<seg>(?:%\\h\\h|[!$&-.0-9:;=@A-Z_a-z~/])){0}\n"
    "    (?<relative_ref>\n"
    "      (?<relative_part>//\n"
    "        (?<authority>\n"
    "          (?:(?<userinfo>(?:%\\h\\h|[!$&-.0-9:;=A-Z_a-z~])*+)@)?\n"
    "          (?<host>(?<IP_literal>\\[(?:(?<IPv6address>(?:\\h{1,4}:){6}(?<ls32>\\h{1,4}:\\h{1,4}|(?<IPv4address>(?<dec_octet>[1-9]\\d|1\\d{2}|2[0-4]\\d|25[0-5]|\\d)\\.\\g<dec_octet>\\.\\g<dec_octet>\\.\\g<dec_octet>))|::(?:\\h{1,4}:){5}\\g<ls32>|\\h{1,4}?::(?:\\h{1,4}:){4}\\g<ls32>|(?:(?:\\h{1,4}:)?\\h{1,4})?::(?:\\h{1,4}:){3}\\g<ls32>|(?:(?:\\h{1,4}:){,2}\\h{1,4})?::(?:\\h{1,4}:){2}\\g<ls32>|(?:(?:\\h{1,4}:){,3}\\h{1,4})?::\\h{1,4}:\\g<ls32>|(?:(?:\\h{1,4}:){,4}\\h{1,4})?::\\g<ls32>|(?:(?:\\h{1,4}:){,5}\\h{1,4})?::\\h{1,4}|(?:(?:\\h{1,4}:){,6}\\h{1,4})?::)|(?<IPvFuture>v\\h++\\.[!$&-.0-9:;=A-Z_a-z~]++))\\])|\\g<IPv4address>|(?<reg_name>(?:%\\h\\h|[!$&-.0-9;=A-Z_a-z~])*+)(?<!/))?\n"
    "          (?::(?<port>\\d*+))?\n"
    "        )\n"
    "        (?<path_abempty>(?:/\\g<seg>*+)?)\n"
    "      | (?<path_absolute>/\\g<seg>*+)\n"
    "      | (?<path_noscheme>(?:%\\h\\h|[!$&-.0-9;=@A-Z_a-z~])++(?:/\\g<seg>*+)?)\n"
    "      | (?<path_empty>)\n"
    "      )\n"
    "      (?:\\?(?<query>[^#]*+))?\n"
    "      (?:\\#(?<fragment>(?:%\\h\\h|[!$&-.0-9:;=@A-Z_a-z~/?])*+))?\n"
    "    )\\z";
static const char uri_rx_scheme[] =
    "\\A[A-Za-z][+\\-.0-9A-Za-z]*+\\z";
static const char uri_rx_userinfo[] =
    "\\A(?-mix:(?:%\\h\\h|[!$&-.0-9:;=A-Z_a-z~])*+)\\z";
static const char uri_rx_host[] =
    "\\A(?x-mi:\n"
    "      (?<IP_literal>\\[(?:\n"
    "          (?<IPv6address>\n"
    "            (?:\\h{1,4}:){6}\n"
    "            (?<ls32>\\h{1,4}:\\h{1,4}\n"
    "            | (?<IPv4address>(?<dec_octet>[1-9]\\d|1\\d{2}|2[0-4]\\d|25[0-5]|\\d)\n"
    "                \\.\\g<dec_octet>\\.\\g<dec_octet>\\.\\g<dec_octet>)\n"
    "            )\n"
    "          | ::(?:\\h{1,4}:){5}\\g<ls32>\n"
    "          | \\h{1,4}?::(?:\\h{1,4}:){4}\\g<ls32>\n"
    "          | (?:(?:\\h{1,4}:)?\\h{1,4})?::(?:\\h{1,4}:){3}\\g<ls32>\n"
    "          | (?:(?:\\h{1,4}:){,2}\\h{1,4})?::(?:\\h{1,4}:){2}\\g<ls32>\n"
    "          | (?:(?:\\h{1,4}:){,3}\\h{1,4})?::\\h{1,4}:\\g<ls32>\n"
    "          | (?:(?:\\h{1,4}:){,4}\\h{1,4})?::\\g<ls32>\n"
    "          | (?:(?:\\h{1,4}:){,5}\\h{1,4})?::\\h{1,4}\n"
    "          | (?:(?:\\h{1,4}:){,6}\\h{1,4})?::\n"
    "          )\n"
    "        | (?<IPvFuture>v\\h++\\.[!$&-.0-9:;=A-Z_a-z~]++)\n"
    "        )\\])\n"
    "    | \\g<IPv4address>\n"
    "    | (?<reg_name>(?:%\\h\\h|[!$&-.0-9;=A-Z_a-z~])*+)\n"
    "    )\\z";
static const char uri_rx_abs_path[] =
    "\\A/(?:%\\h\\h|[!$&-.0-9:;=@A-Z_a-z~/])*+\\z";
static const char uri_rx_rel_path[] =
    "\\A(?!/)(?:%\\h\\h|[!$&-.0-9:;=@A-Z_a-z~/])++\\z";
static const char uri_rx_opaque[] =
    "\\A(?:[^/].*)?\\z";
static const char uri_rx_port[] =
    "\\A[\\x09\\x0a\\x0c\\x0d ]*+\\d*[\\x09\\x0a\\x0c\\x0d ]*\\z";
/* RFC2396_Parser's UNSAFE (the default of DEFAULT_PARSER.escape) */
static const char uri_rx_unsafe[] = "[^\\-_.!~*'()a-zA-Z\\d;\\/?:@&=+$,\\[\\]]";
static const char uri_rx_2396[] =
    "\n"
    "        ([a-zA-Z][\\-+.a-zA-Z\\d]*):                           (?# 1: scheme)\n"
    "        (?:\n"
    "           ((?:[\\-_.!~*'()a-zA-Z\\d;?:@&=+$,]|%[a-fA-F\\d]{2})(?:[\\-_.!~*'()a-zA-Z\\d;/?:@&=+$,\\[\\]]|%[a-fA-F\\d]{2})*)                    (?# 2: opaque)\n"
    "        |\n"
    "           (?:(?:\n"
    "             //(?:\n"
    "                 (?:(?:((?:[\\-_.!~*'()a-zA-Z\\d;:&=+$,]|%[a-fA-F\\d]{2})*)@)?        (?# 3: userinfo)\n"
    "                   (?:((?:(?:[a-zA-Z0-9\\-.]|%\\h\\h)+|\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}|\\[(?:(?:[a-fA-F\\d]{1,4}:)*(?:[a-fA-F\\d]{1,4}|\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}\\.\\d{1,3})|(?:(?:[a-fA-F\\d]{1,4}:)*[a-fA-F\\d]{1,4})?::(?:(?:[a-fA-F\\d]{1,4}:)*(?:[a-fA-F\\d]{1,4}|\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}\\.\\d{1,3}))?)\\]))(?::(\\d*))?))? (?# 4: host, 5: port)\n"
    "               |\n"
    "                 ((?:[\\-_.!~*'()a-zA-Z\\d$,;:@&=+]|%[a-fA-F\\d]{2})+)                 (?# 6: registry)\n"
    "               )\n"
    "             |\n"
    "             (?!//))                           (?# XXX: '//' is the mark for hostport)\n"
    "             (/(?:[\\-_.!~*'()a-zA-Z\\d:@&=+$,]|%[a-fA-F\\d]{2})*(?:;(?:[\\-_.!~*'()a-zA-Z\\d:@&=+$,]|%[a-fA-F\\d]{2})*)*(?:/(?:[\\-_.!~*'()a-zA-Z\\d:@&=+$,]|%[a-fA-F\\d]{2})*(?:;(?:[\\-_.!~*'()a-zA-Z\\d:@&=+$,]|%[a-fA-F\\d]{2})*)*)*)?                    (?# 7: path)\n"
    "           )(?:\\?((?:[\\-_.!~*'()a-zA-Z\\d;/?:@&=+$,\\[\\]]|%[a-fA-F\\d]{2})*))?                 (?# 8: query)\n"
    "        )\n"
    "        (?:\\#((?:[\\-_.!~*'()a-zA-Z\\d;/?:@&=+$,\\[\\]]|%[a-fA-F\\d]{2})*))?                  (?# 9: fragment)\n"
    "      ";

enum { UC_URI, UC_ERROR, UC_INVALID_URI, UC_INVALID_COMPONENT, UC_BAD_URI, UC_GENERIC, UC_HTTP, UC_HTTPS, UC_WS, UC_WSS,
       UC_FTP, UC_FILE, UC_MAILTO, UC_LDAP, UC_LDAPS, UC_PARSER, UC_COUNT };
static MClass *uri_cls[UC_COUNT];
static int uri_ready = 0;

/* the instance variables of a URI, in CRuby's order */
enum { UI_SCHEME, UI_USER, UI_PASSWORD, UI_HOST, UI_PORT, UI_PATH, UI_QUERY, UI_OPAQUE, UI_FRAGMENT, UI_COUNT };
static const char *const uri_ivars[UI_COUNT] = {"@scheme", "@user",  "@password", "@host",    "@port",
                                                "@path",   "@query", "@opaque",   "@fragment"};

/* the compiled patterns (uri_rx), by the order of uri_rx_src */
enum { URX_ABS, URX_REL, URX_SCHEME, URX_USERINFO, URX_HOST, URX_ABS_PATH, URX_REL_PATH, URX_OPAQUE, URX_PORT, URX_UNSAFE,
       URX_COUNT };
static OnigRegex uri_rx_cache[URX_COUNT];

static OnigRegex uri_rx(int k) {
  static const char *const srcs[URX_COUNT] = {uri_rx_abs,        uri_rx_rel,      uri_rx_scheme, uri_rx_userinfo,
                                              uri_rx_host,       uri_rx_abs_path, uri_rx_rel_path, uri_rx_opaque,
                                              uri_rx_port,       uri_rx_unsafe};
  if (uri_rx_cache[k] == NULL) {
    OnigErrorInfo einfo;
    const char *s = srcs[k];
    /* RFC3986_URI and RFC3986_relative_ref are /x patterns; the component patterns embed their own options */
    OnigOptionType opt = k == URX_ABS || k == URX_REL ? ONIG_OPTION_EXTEND : ONIG_OPTION_NONE;
    int r = onig_new(&uri_rx_cache[k], (const OnigUChar *)s, (const OnigUChar *)s + strlen(s), opt, ONIG_ENCODING_UTF8,
                     ONIG_SYNTAX_RUBY, &einfo);
    if (r != ONIG_NORMAL) {
      OnigUChar err[ONIG_MAX_ERROR_MESSAGE_LEN];
      char msg[ONIG_MAX_ERROR_MESSAGE_LEN + 64];
      onig_error_code_to_str(err, r, &einfo);
      snprintf(msg, sizeof msg, "a URI pattern does not compile: %s", (const char *)err);
      mrbbc_raise("RegexpError", msg);
    }
  }
  return uri_rx_cache[k];
}

/* Whether the pattern k matches the n bytes at p (each pattern is anchored at both ends, \A and \z, or is searched) */
static int uri_rx_match(int k, const char *p, long n) {
  int r = onig_search(uri_rx(k), (const OnigUChar *)p, (const OnigUChar *)p + n, (const OnigUChar *)p,
                      (const OnigUChar *)p + n, NULL, ONIG_OPTION_NONE);
  return r >= 0;
}

static MClass *uri_make_class(const char *name, MClass *super, int module) {
  MClass *c = find_full(name);
  if (c != NULL) return c;
  c = gc_alloc(GC_CLS, sizeof *c);
  c->key = c->name = name;
  c->is_module = module;
  c->super = module ? NULL : super;
  meth_epoch++;
  c->next = class_registry;
  class_registry = c;
  return c;
}

static void uri_init(void) {
  static const struct { const char *name; int super; int module; } defs[UC_COUNT] = {
      {"URI", -1, 1},           {"URI::Error", -2, 0},       {"URI::InvalidURIError", UC_ERROR, 0},
      {"URI::InvalidComponentError", UC_ERROR, 0},          {"URI::BadURIError", UC_ERROR, 0},
      {"URI::Generic", -1, 0},  {"URI::HTTP", UC_GENERIC, 0}, {"URI::HTTPS", UC_HTTP, 0},
      {"URI::WS", UC_GENERIC, 0}, {"URI::WSS", UC_WS, 0},     {"URI::FTP", UC_GENERIC, 0},
      {"URI::File", UC_GENERIC, 0}, {"URI::MailTo", UC_GENERIC, 0}, {"URI::LDAP", UC_GENERIC, 0},
      {"URI::LDAPS", UC_LDAP, 0}, {"URI::RFC3986_Parser", -1, 0}};
  static const struct { int k; int port; } ports[] = {{UC_HTTP, 80},  {UC_HTTPS, 443}, {UC_WS, 80},     {UC_WSS, 443},
                                                      {UC_FTP, 21},   {UC_LDAP, 389},  {UC_LDAPS, 636}};
  MV roots[2];
  MrbbcGCFrame frame;
  int k;
  size_t i;
  if (uri_ready) return;
  for (k = 0; k < UC_COUNT; k++) {
    MClass *sup = defs[k].super == -2 ? builtin_cls(BC_STANDARD_ERROR) : defs[k].super >= 0 ? uri_cls[defs[k].super]
                                                                                             : object_cls();
    uri_cls[k] = uri_make_class(defs[k].name, sup, defs[k].module);
  }
  /* URI::Generic includes URI (a URI is_a? URI) */
  if (!has_ancestor(uri_cls[UC_GENERIC], uri_cls[UC_URI]))
    cls_list_add(&uri_cls[UC_GENERIC]->incs, &uri_cls[UC_GENERIC]->ninc, &uri_cls[UC_GENERIC]->capinc, uri_cls[UC_URI]);
  uri_ready = 1;
  mrbbc_gc_enter(&frame, roots, 2);
  /* DEFAULT_PORT of each class, and URI::DEFAULT_PARSER and RFC3986_PARSER (the parser object) */
  for (k = UC_GENERIC; k <= UC_LDAPS; k++) {
    roots[0] = ptr_value(MRBBC_CLS, uri_cls[k]);
    roots[1] = nil_value();
    for (i = 0; i < sizeof ports / sizeof ports[0]; i++)
      if (ports[i].k == k) roots[1] = int_value(ports[i].port);
    mrbbc_setconst(&roots[0], "DEFAULT_PORT", &roots[1]);
  }
  {
    MObj *o = gc_alloc(GC_OBJ, sizeof *o);
    o->cls = uri_cls[UC_PARSER];
    set_obj(&roots[1], MRBBC_OBJ, o);
    roots[0] = ptr_value(MRBBC_CLS, uri_cls[UC_URI]);
    mrbbc_setconst(&roots[0], "DEFAULT_PARSER", &roots[1]);
    mrbbc_setconst(&roots[0], "RFC3986_PARSER", &roots[1]);
  }
  mrbbc_gc_leave(&frame);
}

static MClass *uri_module_cls(void) {
  uri_init();
  return uri_cls[UC_URI];
}

/* The URI class of c (Generic, HTTP, ...: the nearest in its superclass chain), or -1 */
static int uri_kind_of(const MClass *c) {
  int k;
  if (!uri_ready) return -1;
  for (; c != NULL; c = c->super)
    for (k = UC_GENERIC; k <= UC_LDAPS; k++)
      if (c == uri_cls[k]) return k;
  return -1;
}

static int uri_kind(const MV *v) {
  if (!uri_ready || tag_of(v) != MRBBC_OBJ) return -1;
  return uri_kind_of(obj_of(v)->cls);
}

static int is_uri_object(const MV *v) { return uri_kind(v) >= 0; }

static int uri_http(int k) { return k == UC_HTTP || k == UC_HTTPS; }
static int uri_ws(int k) { return k == UC_WS || k == UC_WSS; }

static MV uri_default_port(int k) {
  switch (k) {
    case UC_HTTP: case UC_WS: return int_value(80);
    case UC_HTTPS: case UC_WSS: return int_value(443);
    case UC_FTP: return int_value(21);
    case UC_LDAP: return int_value(389);
    case UC_LDAPS: return int_value(636);
    default: return nil_value();
  }
}

static MV uri_get(const MV *u, int i) {
  MV v;
  mrbbc_getiv(&v, u, uri_ivars[i]);
  return v;
}

static void uri_put(const MV *u, int i, const MV *v) { mrbbc_setiv(u, uri_ivars[i], v); }

static void uri_raise(int k, const char *prefix, const char *a, long an) __attribute__((noreturn));
/* raises URI::InvalidURIError, InvalidComponentError or BadURIError: the message is prefix and the an bytes at a */
static void uri_raise(int k, const char *prefix, const char *a, long an) {
  char msg[1024];
  size_t m = strlen(prefix);
  if (m > 120) m = 120;
  memcpy(msg, prefix, m);
  if (a == NULL) an = 0;
  if (an > (long)(sizeof msg - m - 1)) an = (long)(sizeof msg - m - 1);
  if (an > 0) memcpy(msg + m, a, (size_t)an);
  msg[m + (size_t)an] = '\0';
  mrbbc_raise(uri_cls[k]->name, msg);
}

/* a String's bytes, or NULL (a URI component of nil) */
static const char *uri_bytes(const MV *v, long *n) {
  if (tag_of(v) != MRBBC_STR) {
    *n = 0;
    return NULL;
  }
  *n = str_of(v)->len;
  return str_of(v)->p;
}

static int uri_str_is(const MV *v, const char *s) {
  return tag_of(v) == MRBBC_STR && str_of(v)->len == (long)strlen(s) && memcmp(str_of(v)->p, s, strlen(s)) == 0;
}

/* a String argument of a setter (CRuby compares it with a Regexp: anything else is a TypeError there) */
static void uri_need_str(const MV *v) {
  char msg[160];
  if (tag_of(v) == MRBBC_STR) return;
  snprintf(msg, sizeof msg, "no implicit conversion of %s into String", tag_of(v) == MRBBC_NIL ? "nil" : type_text(v));
  mrbbc_raise("TypeError", msg);
}

static int uri_hex(int c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static int uri_hexval(int c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; }

static MV uri_downcase(const MV *v) {
  long i, n;
  MV r;
  if (tag_of(v) != MRBBC_STR) return *v;
  n = str_of(v)->len;
  r = new_str_enc(str_of(v)->enc, str_of(v)->p, n);
  for (i = 0; i < n; i++) {
    char c = str_of(&r)->p[i];
    if (c >= 'A' && c <= 'Z') str_of(&r)->p[i] = (char)(c + 32);
  }
  return r;
}

/* Generic#set_port of a String: nil when empty, else its to_i */
static MV uri_port_value(const MV *v) {
  long i = 0, n;
  const char *p;
  int64_t x = 0;
  int neg = 0;
  if (tag_of(v) != MRBBC_STR) return *v;
  p = str_of(v)->p;
  n = str_of(v)->len;
  if (n == 0) return nil_value();
  while (i < n && (p[i] == ' ' || (p[i] >= '\t' && p[i] <= '\r'))) i++;
  if (i < n && (p[i] == '+' || p[i] == '-')) neg = p[i++] == '-';
  for (; i < n && p[i] >= '0' && p[i] <= '9'; i++) {
    if (x > (INT64_MAX - 9) / 10) mrbbc_raise("NotImplementedError", "a URI port past 64 bits is not lowered yet");
    x = x * 10 + (p[i] - '0');
  }
  return int_value(neg ? -x : x);
}

/* Generic#query= and fragment= of a String (nil clears it): tab, CR and LF are removed, and the bytes outside the component's
 * characters are %-escaped (a query also raises "invalid percent escape" for a % before two non-hex bytes) */
static void uri_set_escaped(const MV *u, int which, const MV *v) {
  Buf b = BUF_INIT;
  MV r;
  const char *p;
  long n, i;
  int mark;
  if (tag_of(v) == MRBBC_NIL) {
    r = nil_value();
    uri_put(u, which, &r);
    return;
  }
  if (tag_of(v) != MRBBC_STR) no_method("to_str", v);
  if (which == UI_QUERY) {
    MV op = uri_get(u, UI_OPAQUE);
    if (tag_of(&op) != MRBBC_NIL) uri_raise(UC_INVALID_URI, "query conflicts with opaque", NULL, 0);
  }
  p = str_of(v)->p;
  n = str_of(v)->len;
  for (i = 0; i < n; i++) {
    if (p[i] == '\t' || p[i] == '\r' || p[i] == '\n') continue;
    buf_char(&b, p[i]);
  }
  p = b.p != NULL ? b.p : "";
  n = (long)b.n;
  if (which == UI_QUERY) {
    for (i = 0; i + 2 < n; i++) {
      if (p[i] == '%' && !uri_hex((unsigned char)p[i + 1]) && !uri_hex((unsigned char)p[i + 2])) {
        char bad[4];
        memcpy(bad, p + i, 3);
        bad[3] = '\0';
        buf_release(&b);
        uri_raise(UC_INVALID_URI, "invalid percent escape: ", bad, 3);
      }
    }
  }
  {
    Buf o = BUF_INIT;
    for (i = 0; i < n; i++) {
      unsigned char c = (unsigned char)p[i];
      int keep;
      if (c == '%' && i + 2 < n + 0 && uri_hex((unsigned char)p[i + 1]) && uri_hex((unsigned char)p[i + 2])) keep = 1;
      else if (which == UI_QUERY)
        keep = c == '!' || (c >= '$' && c <= '&') || (c >= '(' && c <= ';') || c == '=' || (c >= '?' && c <= '_') ||
               (c >= 'a' && c <= '~');
      else
        keep = c >= '!' && c <= '~';
      if (keep) {
        buf_char(&o, (char)c);
      } else {
        char h[4];
        snprintf(h, sizeof h, "%%%02X", c);
        buf_str(&o, h);
      }
    }
    buf_release(&b);
    r = new_str_enc(MRBBC_ENC_USASCII, o.p != NULL ? o.p : "", (long)o.n);
    buf_release(&o);
  }
  mark = gc_protect(&r);
  uri_put(u, which, &r);
  gc_unprotect(mark);
}

/* Generic#set_userinfo(user) of a "user:password" String (or nil): split at the first colon */
static void uri_set_userinfo(const MV *u, const MV *ui) {
  MV user = nil_value(), pass = nil_value();
  int m1 = gc_protect(&user), m2 = gc_protect(&pass);
  (void)m2;
  if (uri_kind(u) == UC_FILE) {  /* URI::File keeps no userinfo */
    gc_unprotect(m1);
    return;
  }
  if (tag_of(ui) == MRBBC_STR) {
    const char *p = str_of(ui)->p, *colon = memchr(p, ':', (size_t)str_of(ui)->len);
    long n = str_of(ui)->len;
    if (colon == NULL) {
      user = new_str_value(p, n);
    } else {
      user = new_str_value(p, (long)(colon - p));
      pass = new_str_value(colon + 1, n - (long)(colon - p) - 1);
    }
  }
  uri_put(u, UI_USER, &user);
  uri_put(u, UI_PASSWORD, &pass);
  gc_unprotect(m1);
}

static void uri_set_host(const MV *u, const MV *v) {
  if (uri_kind(u) == UC_FILE && (tag_of(v) == MRBBC_NIL || uri_str_is(v, "localhost"))) {
    MV e = new_str_value("", 0);
    int mark = gc_protect(&e);
    uri_put(u, UI_HOST, &e);
    gc_unprotect(mark);
    return;
  }
  uri_put(u, UI_HOST, v);
}

static void uri_set_port(const MV *u, const MV *v) {
  MV p;
  if (uri_kind(u) == UC_FILE) return;  /* URI::File has no port */
  p = uri_port_value(v);
  uri_put(u, UI_PORT, &p);
}

/* A new URI of the class k with every instance variable nil (dst is a root of the caller) */
static void uri_alloc(MV *dst, int k) {
  MObj *o = gc_alloc(GC_OBJ, sizeof *o);
  MV nil = nil_value();
  int i;
  o->cls = uri_cls[k];
  set_obj(dst, MRBBC_OBJ, o);
  for (i = 0; i < UI_COUNT; i++) mrbbc_setiv(dst, uri_ivars[i], &nil);
}

/* URI.for and Generic#initialize (arg_check false): the components in c[] (scheme, userinfo, host, port, path, opaque, query,
 * fragment; nil or Strings) */
enum { UP_SCHEME, UP_USERINFO, UP_HOST, UP_PORT, UP_PATH, UP_OPAQUE, UP_QUERY, UP_FRAGMENT, UP_COUNT };
static void uri_build(MV *dst, MV *c) {
  int k = UC_GENERIC;
  MV v;
  if (tag_of(&c[UP_SCHEME]) == MRBBC_STR) {
    char up[16];
    long n = str_of(&c[UP_SCHEME])->len, i;
    static const struct { const char *name; int k; } schemes[] = {
        {"HTTP", UC_HTTP}, {"HTTPS", UC_HTTPS}, {"WS", UC_WS}, {"WSS", UC_WSS}, {"FILE", UC_FILE},
        {"FTP", UC_FTP},   {"MAILTO", UC_MAILTO}, {"LDAP", UC_LDAP}, {"LDAPS", UC_LDAPS}};
    if (n < (long)sizeof up) {
      size_t s;
      for (i = 0; i < n; i++) {
        char ch = str_of(&c[UP_SCHEME])->p[i];
        up[i] = ch >= 'a' && ch <= 'z' ? (char)(ch - 32) : ch;
      }
      up[n] = '\0';
      for (s = 0; s < sizeof schemes / sizeof schemes[0]; s++)
        if (strcmp(schemes[s].name, up) == 0) k = schemes[s].k;
    }
  }
  if (k == UC_FTP || k == UC_MAILTO || k == UC_LDAP || k == UC_LDAPS) {
    char msg[160];
    snprintf(msg, sizeof msg, "%s (a URI of its scheme) is not lowered yet", uri_cls[k]->name);
    mrbbc_raise("NotImplementedError", msg);
  }
  uri_alloc(dst, k);
  v = uri_downcase(&c[UP_SCHEME]);
  if (tag_of(&v) == MRBBC_STR) HDR(ptr_of(&v))->frozen = 1;
  uri_put(dst, UI_SCHEME, &v);
  uri_set_host(dst, &c[UP_HOST]);
  uri_set_port(dst, &c[UP_PORT]);
  uri_set_userinfo(dst, &c[UP_USERINFO]);
  uri_put(dst, UI_PATH, &c[UP_PATH]);
  uri_set_escaped(dst, UI_QUERY, &c[UP_QUERY]);
  uri_put(dst, UI_OPAQUE, &c[UP_OPAQUE]);
  uri_set_escaped(dst, UI_FRAGMENT, &c[UP_FRAGMENT]);
  if (tag_of(&c[UP_PATH]) == MRBBC_NIL && tag_of(&c[UP_OPAQUE]) == MRBBC_NIL) {
    v = new_str_value("", 0);
    uri_put(dst, UI_PATH, &v);
  }
  v = uri_get(dst, UI_PORT);
  if (tag_of(&v) == MRBBC_NIL) {
    v = uri_default_port(k);
    if (tag_of(&v) != MRBBC_NIL) uri_put(dst, UI_PORT, &v);
  }
}

/* String#dump of a URI string for "URI must be ascii only" (UTF-8 characters as \uXXXX, other bytes as bytes_dump's) */
static void uri_dump(Buf *b, const char *p, long n) {
  long i = 0;
  buf_char(b, '"');
  while (i < n) {
    unsigned char c = (unsigned char)p[i];
    long len = c >= 0x80 ? utf8_span(p + i, n - i) : 1;
    char tmp[32];
    if (c >= 0x80 && len > 1) {
      unsigned cp = (unsigned)utf8_codepoint(p + i, len);  /* at most U+10FFFF */
      if (cp > 0xFFFF) snprintf(tmp, sizeof tmp, "\\u{%X}", cp);
      else snprintf(tmp, sizeof tmp, "\\u%04X", cp);
      buf_str(b, tmp);
      i += len;
      continue;
    }
    if (c == '#' && i + 1 < n && (p[i + 1] == '{' || p[i + 1] == '$' || p[i + 1] == '@')) {
      buf_str(b, "\\#");
      i++;
      continue;
    }
    bytes_dump(tmp, sizeof tmp, p + i, 1);
    buf_str(b, tmp);
    i++;
  }
  buf_char(b, '"');
}

static void uri_bad(const MV *v) __attribute__((noreturn));
static void uri_bad(const MV *v) {
  Buf b = BUF_INIT;
  char msg[1024];
  inspect_value(&b, v);
  snprintf(msg, sizeof msg, "bad URI (is not URI?): %.*s", (int)(b.n < 900 ? b.n : 900), b.p != NULL ? b.p : "");
  buf_release(&b);
  mrbbc_raise(uri_cls[UC_INVALID_URI]->name, msg);
}

/* the group of a named capture of the match, as a new String, or nil */
static MV uri_group(OnigRegex re, OnigRegion *region, const char *p, const char *name) {
  int g = onig_name_to_backref_number(re, (const OnigUChar *)name, (const OnigUChar *)name + strlen(name), region);
  if (g < 0 || region->beg[g] < 0) return nil_value();
  return new_str_value(p + region->beg[g], region->end[g] - region->beg[g]);
}

/* URI.parse(str) (RFC3986_Parser#split, then URI.for): dst a root of the caller */
static void uri_parse(MV *dst, const MV *str) {
  MV roots[UP_COUNT + 2];
  MrbbcGCFrame frame;
  OnigRegion *region;
  const char *p;
  long n, i;
  OnigRegex re;
  if (tag_of(str) != MRBBC_STR) uri_bad(str);
  mrbbc_gc_enter(&frame, roots, UP_COUNT + 2);
  roots[UP_COUNT] = *str;
  p = str_of(str)->p;
  n = str_of(str)->len;
  for (i = 0; i < n; i++) {
    if ((unsigned char)p[i] >= 0x80) {
      Buf b = BUF_INIT;
      char msg[1024];
      uri_dump(&b, p, n);
      snprintf(msg, sizeof msg, "URI must be ascii only %.*s", (int)(b.n < 900 ? b.n : 900), b.p);
      buf_release(&b);
      mrbbc_raise(uri_cls[UC_INVALID_URI]->name, msg);
    }
  }
  region = onig_region_new();
  re = uri_rx(URX_ABS);
  if (onig_search(re, (const OnigUChar *)p, (const OnigUChar *)p + n, (const OnigUChar *)p, (const OnigUChar *)p + n,
                  region, ONIG_OPTION_NONE) >= 0) {
    roots[UP_QUERY] = uri_group(re, region, p, "query");
    roots[UP_SCHEME] = uri_group(re, region, p, "scheme");
    roots[UP_OPAQUE] = uri_group(re, region, p, "path_rootless");
    roots[UP_FRAGMENT] = uri_group(re, region, p, "fragment");
    if (tag_of(&roots[UP_OPAQUE]) != MRBBC_NIL) {
      if (tag_of(&roots[UP_QUERY]) != MRBBC_NIL) {
        Buf b = BUF_INIT;
        buf_put(&b, str_of(&roots[UP_OPAQUE])->p, (size_t)str_of(&roots[UP_OPAQUE])->len);
        buf_char(&b, '?');
        buf_put(&b, str_of(&roots[UP_QUERY])->p, (size_t)str_of(&roots[UP_QUERY])->len);
        roots[UP_OPAQUE] = new_str_value(b.p, (long)b.n);
        buf_release(&b);
        roots[UP_QUERY] = nil_value();
      }
    } else {
      roots[UP_USERINFO] = uri_group(re, region, p, "userinfo");
      roots[UP_HOST] = uri_group(re, region, p, "host");
      roots[UP_PORT] = uri_group(re, region, p, "port");
      roots[UP_PATH] = uri_group(re, region, p, "path_abempty");
      if (tag_of(&roots[UP_PATH]) == MRBBC_NIL) roots[UP_PATH] = uri_group(re, region, p, "path_absolute");
      if (tag_of(&roots[UP_PATH]) == MRBBC_NIL) roots[UP_PATH] = uri_group(re, region, p, "path_empty");
    }
  } else {
    re = uri_rx(URX_REL);
    onig_region_free(region, 1);
    region = onig_region_new();
    if (onig_search(re, (const OnigUChar *)p, (const OnigUChar *)p + n, (const OnigUChar *)p, (const OnigUChar *)p + n,
                    region, ONIG_OPTION_NONE) < 0) {
      onig_region_free(region, 1);
      uri_bad(str);
    }
    roots[UP_USERINFO] = uri_group(re, region, p, "userinfo");
    roots[UP_HOST] = uri_group(re, region, p, "host");
    roots[UP_PORT] = uri_group(re, region, p, "port");
    roots[UP_PATH] = uri_group(re, region, p, "path_abempty");
    if (tag_of(&roots[UP_PATH]) == MRBBC_NIL) roots[UP_PATH] = uri_group(re, region, p, "path_absolute");
    if (tag_of(&roots[UP_PATH]) == MRBBC_NIL) roots[UP_PATH] = uri_group(re, region, p, "path_noscheme");
    if (tag_of(&roots[UP_PATH]) == MRBBC_NIL) roots[UP_PATH] = uri_group(re, region, p, "path_empty");
    roots[UP_QUERY] = uri_group(re, region, p, "query");
    roots[UP_FRAGMENT] = uri_group(re, region, p, "fragment");
  }
  onig_region_free(region, 1);
  uri_build(&roots[UP_COUNT + 1], roots);
  *dst = roots[UP_COUNT + 1];
  mrbbc_gc_leave(&frame);
}

/* RFC3986_Parser#convert_to_uri (URI(), merge's and join's argument) */
static void uri_convert(MV *dst, const MV *v) {
  if (is_uri_object(v)) {
    *dst = *v;
    return;
  }
  if (tag_of(v) == MRBBC_STR) {
    uri_parse(dst, v);
    return;
  }
  mrbbc_raise("ArgumentError", "bad argument (expected URI object or URI string)");
}

static void uri_userinfo(MV *dst, const MV *u) {
  MV user = uri_get(u, UI_USER), pass = uri_get(u, UI_PASSWORD);
  Buf b = BUF_INIT;
  if (tag_of(&user) == MRBBC_NIL || tag_of(&pass) == MRBBC_NIL) {
    *dst = user;
    return;
  }
  buf_put(&b, str_of(&user)->p, (size_t)str_of(&user)->len);
  buf_char(&b, ':');
  buf_put(&b, str_of(&pass)->p, (size_t)str_of(&pass)->len);
  *dst = new_str_value(b.p, (long)b.n);
  buf_release(&b);
}

static void uri_buf_value(Buf *b, const MV *v) {
  if (tag_of(v) == MRBBC_STR) {
    buf_put(b, str_of(v)->p, (size_t)str_of(v)->len);
  } else if (tag_of(v) == MRBBC_INT) {
    char h[32];
    snprintf(h, sizeof h, "%lld", (long long)int_of(v));
    buf_str(b, h);
  } else if (tag_of(v) != MRBBC_NIL) {
    MV s = to_s_string(v);
    buf_put(b, str_of(&s)->p, (size_t)str_of(&s)->len);
  }
}

/* Generic#to_s */
static void uri_to_s_buf(Buf *b, const MV *u) {
  MV scheme = uri_get(u, UI_SCHEME), opaque = uri_get(u, UI_OPAQUE), host = uri_get(u, UI_HOST),
     port = uri_get(u, UI_PORT), path = uri_get(u, UI_PATH), query = uri_get(u, UI_QUERY),
     frag = uri_get(u, UI_FRAGMENT), user = uri_get(u, UI_USER), pass = uri_get(u, UI_PASSWORD),
     dport = uri_default_port(uri_kind(u));
  if (tag_of(&scheme) != MRBBC_NIL) {
    uri_buf_value(b, &scheme);
    buf_char(b, ':');
  }
  if (tag_of(&opaque) != MRBBC_NIL) {
    uri_buf_value(b, &opaque);
  } else {
    if (tag_of(&host) != MRBBC_NIL || uri_str_is(&scheme, "file") || uri_str_is(&scheme, "postgres")) buf_str(b, "//");
    if (tag_of(&user) != MRBBC_NIL) {
      uri_buf_value(b, &user);
      if (tag_of(&pass) != MRBBC_NIL) {
        buf_char(b, ':');
        uri_buf_value(b, &pass);
      }
      buf_char(b, '@');
    }
    if (tag_of(&host) != MRBBC_NIL) uri_buf_value(b, &host);
    if (tag_of(&port) != MRBBC_NIL && !value_eq(&port, &dport)) {
      buf_char(b, ':');
      uri_buf_value(b, &port);
    }
    if (tag_of(&path) != MRBBC_STR) no_method("empty?", &path);
    if ((tag_of(&host) != MRBBC_NIL || tag_of(&port) != MRBBC_NIL) && str_of(&path)->len > 0 && str_of(&path)->p[0] != '/')
      buf_char(b, '/');
    uri_buf_value(b, &path);
    if (tag_of(&query) != MRBBC_NIL) {
      buf_char(b, '?');
      uri_buf_value(b, &query);
    }
  }
  if (tag_of(&frag) != MRBBC_NIL) {
    buf_char(b, '#');
    uri_buf_value(b, &frag);
  }
}

static MV uri_to_s_value(const MV *u) {
  Buf b = BUF_INIT;
  MV r;
  uri_to_s_buf(&b, u);
  r = new_str_value(b.p != NULL ? b.p : "", (long)b.n);
  buf_release(&b);
  return r;
}

/* Generic#inspect: #<URI::HTTP http://...> */
static void uri_inspect(Buf *b, const MV *u) {
  buf_str(b, "#<");
  buf_str(b, obj_of(u)->cls->name);
  buf_char(b, ' ');
  uri_to_s_buf(b, u);
  buf_char(b, '>');
}

/* dup: a new URI of the class with the same instance variables (dst a root) */
static void uri_dup(MV *dst, const MV *u) {
  int i;
  MV src = *u, v;
  int mark = gc_protect(&src);
  MObj *o = gc_alloc(GC_OBJ, sizeof *o);
  MV nil = nil_value();
  o->cls = obj_of(&src)->cls;
  set_obj(dst, MRBBC_OBJ, o);
  for (i = 0; i < UI_COUNT; i++) mrbbc_setiv(dst, uri_ivars[i], &nil);
  for (i = 0; i < UI_COUNT; i++) {
    v = uri_get(&src, i);
    uri_put(dst, i, &v);
  }
  gc_unprotect(mark);
}

/* Generic#normalize! of u */
static void uri_normalize_bang(MV *dst, const MV *u) {
  MV v = uri_get(u, UI_PATH), w;
  int mark = gc_protect(&v);
  *dst = nil_value();
  if (tag_of(&v) == MRBBC_STR && str_of(&v)->len == 0) {
    v = new_str_value("/", 1);
    uri_put(u, UI_PATH, &v);
  }
  v = uri_get(u, UI_SCHEME);
  if (tag_of(&v) == MRBBC_STR) {
    w = uri_downcase(&v);
    if (!value_eq(&v, &w)) {
      v = w;
      uri_put(u, UI_SCHEME, &v);
    }
  }
  v = uri_get(u, UI_HOST);
  if (tag_of(&v) == MRBBC_STR) {
    w = uri_downcase(&v);
    if (!value_eq(&v, &w)) {
      v = w;
      uri_set_host(u, &v);
      *dst = v;
    }
  }
  gc_unprotect(mark);
}

/* Generic#==: the same class, and the components (the class's COMPONENT) of the normalized URIs equal */
static int uri_eq(const MV *a, const MV *b) {
  MV roots[3];
  MrbbcGCFrame frame;
  int k = uri_kind(a), eq = 1, i;
  if (uri_kind(b) < 0 || obj_of(a)->cls != obj_of(b)->cls) return 0;
  mrbbc_gc_enter(&frame, roots, 3);
  uri_dup(&roots[0], a);
  uri_normalize_bang(&roots[2], &roots[0]);
  uri_dup(&roots[1], b);
  uri_normalize_bang(&roots[2], &roots[1]);
  for (i = 0; i < UI_COUNT && eq; i++) {
    MV x, y;
    if (i == UI_OPAQUE && (uri_http(k) || uri_ws(k) || k == UC_FILE)) continue;
    if (i == UI_FRAGMENT && (uri_ws(k) || k == UC_FILE)) continue;
    if ((i == UI_USER || i == UI_PASSWORD || i == UI_PORT || i == UI_QUERY) && k == UC_FILE) continue;
    x = uri_get(&roots[0], i);
    y = uri_get(&roots[1], i);
    if (i == UI_USER || i == UI_PASSWORD) {
      /* the component is userinfo: user, or user:password */
      if (i == UI_PASSWORD) continue;
      uri_userinfo(&roots[2], &roots[0]);
      x = roots[2];
      {
        int m = gc_protect(&x);
        uri_userinfo(&roots[2], &roots[1]);
        gc_unprotect(m);
      }
      y = roots[2];
    }
    eq = value_eq(&x, &y);
  }
  mrbbc_gc_leave(&frame);
  return eq;
}

/* split(path, "/", -1) as pieces of the path's bytes */
typedef struct UriSeg { const char *p; long n; } UriSeg;
typedef struct UriSegs { UriSeg *v; long n, cap; } UriSegs;

static void uri_seg_push(UriSegs *s, const char *p, long n) {
  if (s->n == s->cap) {
    UriSeg *g = realloc(s->v, (size_t)(s->cap = s->cap ? s->cap * 2 : 8) * sizeof *g);
    if (g == NULL) mrbbc_raise("NoMemoryError", "failed to allocate memory");
    s->v = g;
  }
  s->v[s->n].p = p;
  s->v[s->n].n = n;
  s->n++;
}

static void uri_seg_split(UriSegs *s, const char *p, long n) {
  long i, start = 0;
  if (n == 0) return;  /* "".split("/", -1) is [] */
  for (i = 0; i <= n; i++) {
    if (i == n || p[i] == '/') {
      uri_seg_push(s, p + start, i - start);
      start = i + 1;
    }
  }
}

static int uri_seg_is(const UriSeg *g, const char *s) { return g->n == (long)strlen(s) && memcmp(g->p, s, (size_t)g->n) == 0; }

static void uri_seg_remove(UriSegs *s, long at, long count) {
  if (at < 0 || at >= s->n) return;
  if (at + count > s->n) count = s->n - at;
  memmove(s->v + at, s->v + at + count, (size_t)(s->n - at - count) * sizeof *s->v);
  s->n -= count;
}

/* Generic#merge_path(base, rel) into b */
static void uri_merge_path(Buf *b, const MStr *base, const MStr *rel) {
  UriSegs bp = {NULL, 0, 0}, rp = {NULL, 0, 0}, tmp = {NULL, 0, 0};
  long i, j;
  int trailer;
  uri_seg_split(&bp, base->p, base->len);
  uri_seg_split(&rp, rel->p, rel->len);
  if (bp.n > 0 && uri_seg_is(&bp.v[bp.n - 1], "..")) uri_seg_push(&bp, "", 0);
  for (;;) {
    for (i = 0; i < bp.n && !uri_seg_is(&bp.v[i], ".."); i++) {}
    if (i == bp.n) break;
    /* slice!(i - 1, 2): at i 0 the start -1 is the last element */
    if (i == 0) uri_seg_remove(&bp, bp.n - 1, 2);
    else uri_seg_remove(&bp, i - 1, 2);
  }
  if (rp.n > 0 && rp.v[0].n == 0) {
    bp.n = 0;
    uri_seg_remove(&rp, 0, 1);
  }
  if (rp.n > 0 && (uri_seg_is(&rp.v[rp.n - 1], ".") || uri_seg_is(&rp.v[rp.n - 1], ".."))) uri_seg_push(&rp, "", 0);
  for (i = 0; i < rp.n; i++) {
    if (uri_seg_is(&rp.v[i], ".")) continue;
    if (uri_seg_is(&rp.v[i], "..") && !(tmp.n == 0 || uri_seg_is(&tmp.v[tmp.n - 1], ".."))) tmp.n--;
    else uri_seg_push(&tmp, rp.v[i].p, rp.v[i].n);
  }
  trailer = tmp.n > 0;
  if (bp.n == 0) uri_seg_push(&bp, "", 0);
  else if (trailer) bp.n--;
  for (i = 0; i < tmp.n; i++) {
    if (uri_seg_is(&tmp.v[i], "..")) {
      if (bp.n > 1) bp.n--;
    } else {
      for (j = i; j < tmp.n; j++) uri_seg_push(&bp, tmp.v[j].p, tmp.v[j].n);
      trailer = 0;
      break;
    }
  }
  if (trailer) uri_seg_push(&bp, "", 0);
  for (i = 0; i < bp.n; i++) {
    if (i) buf_char(b, '/');
    buf_put(b, bp.v[i].p, (size_t)bp.v[i].n);
  }
  free(bp.v);
  free(rp.v);
  free(tmp.v);
}

/* Generic#merge(oth) (and +): RFC 3986's resolution of oth against u (dst a root) */
static void uri_merge(MV *dst, const MV *u, const MV *oth) {
  MV r[5];
  MrbbcGCFrame frame;
  int authority, i;
  mrbbc_gc_enter(&frame, r, 5);
  r[0] = *u;
  uri_convert(&r[1], oth);
  r[2] = uri_get(&r[1], UI_SCHEME);
  if (tag_of(&r[2]) != MRBBC_NIL) {
    *dst = r[1];
    mrbbc_gc_leave(&frame);
    return;
  }
  r[2] = uri_get(&r[0], UI_SCHEME);
  if (tag_of(&r[2]) == MRBBC_NIL) uri_raise(UC_BAD_URI, "both URI are relative", NULL, 0);
  uri_dup(&r[2], &r[0]);
  authority = 0;
  for (i = UI_USER; i <= UI_PORT; i++) {
    r[3] = uri_get(&r[1], i);
    if (tag_of(&r[3]) != MRBBC_NIL) authority = 1;
  }
  r[3] = uri_get(&r[1], UI_PATH);
  r[4] = uri_get(&r[1], UI_QUERY);
  if ((tag_of(&r[3]) == MRBBC_NIL || (tag_of(&r[3]) == MRBBC_STR && str_of(&r[3])->len == 0)) && !authority &&
      tag_of(&r[4]) == MRBBC_NIL) {
    r[3] = uri_get(&r[1], UI_FRAGMENT);
    if (tag_of(&r[3]) != MRBBC_NIL) uri_set_escaped(&r[2], UI_FRAGMENT, &r[3]);
    *dst = r[2];
    mrbbc_gc_leave(&frame);
    return;
  }
  r[3] = nil_value();
  uri_put(&r[2], UI_QUERY, &r[3]);
  uri_put(&r[2], UI_FRAGMENT, &r[3]);
  if (authority) {
    /* set_authority(user, password, host, port || default_port), then the reference's path */
    for (i = UI_USER; i <= UI_PORT; i++) {
      r[3] = uri_get(&r[1], i);
      if (i == UI_PORT && tag_of(&r[3]) == MRBBC_NIL) r[3] = uri_default_port(uri_kind(&r[2]));
      uri_put(&r[2], i, &r[3]);
    }
    r[3] = uri_get(&r[1], UI_PATH);
    uri_put(&r[2], UI_PATH, &r[3]);
  } else {
    r[3] = uri_get(&r[2], UI_PATH);
    r[4] = uri_get(&r[1], UI_PATH);
    if (tag_of(&r[3]) == MRBBC_STR && tag_of(&r[4]) == MRBBC_STR) {
      Buf b = BUF_INIT;
      uri_merge_path(&b, str_of(&r[3]), str_of(&r[4]));
      r[3] = new_str_value(b.p != NULL ? b.p : "", (long)b.n);
      buf_release(&b);
      uri_put(&r[2], UI_PATH, &r[3]);
    }
  }
  r[3] = uri_get(&r[1], UI_QUERY);
  if (tag_of(&r[3]) != MRBBC_NIL) uri_set_escaped(&r[2], UI_QUERY, &r[3]);
  r[3] = uri_get(&r[1], UI_FRAGMENT);
  if (tag_of(&r[3]) != MRBBC_NIL) uri_set_escaped(&r[2], UI_FRAGMENT, &r[3]);
  *dst = r[2];
  mrbbc_gc_leave(&frame);
}

/* URI.join(*strs) and RFC3986_Parser#join: the first converted, then each merged in turn */
static void uri_join(MV *dst, const MV *args, long n) {
  MV r[1];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, r, 1);
  uri_convert(&r[0], n > 0 ? &args[0] : &r[0]);
  for (i = 1; i < n; i++) uri_merge(&r[0], &r[0], &args[i]);
  *dst = r[0];
  mrbbc_gc_leave(&frame);
}

/* _encode_uri_component: the bytes of str.to_s, those outside [*\-.0-9A-Z_a-z] %-escaped (a space is + for www-form) */
static void uri_encode_component(MV *dst, const MV *v, int www) {
  MV s = to_s_string(v);
  Buf b = BUF_INIT;
  long i;
  int mark = gc_protect(&s);
  for (i = 0; i < str_of(&s)->len; i++) {
    unsigned char c = (unsigned char)str_of(&s)->p[i];
    if (c == '*' || c == '-' || c == '.' || c == '_' || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
        (c >= 'a' && c <= 'z')) {
      buf_char(&b, (char)c);
    } else if (c == ' ' && www) {
      buf_char(&b, '+');
    } else {
      char h[4];
      snprintf(h, sizeof h, "%%%02X", c);
      buf_str(&b, h);
    }
  }
  *dst = new_str_enc(MRBBC_ENC_USASCII, b.p != NULL ? b.p : "", (long)b.n);
  buf_release(&b);
  gc_unprotect(mark);
}

/* the %XX escapes (and + as a space for www-form) of n bytes at p decoded into b */
static void uri_decode_bytes(Buf *b, const char *p, long n, int www) {
  long i;
  for (i = 0; i < n; i++) {
    if (www && p[i] == '+') {
      buf_char(b, ' ');
    } else if (p[i] == '%' && i + 2 < n + 0 && uri_hex((unsigned char)p[i + 1]) && uri_hex((unsigned char)p[i + 2])) {
      buf_char(b, (char)(uri_hexval((unsigned char)p[i + 1]) * 16 + uri_hexval((unsigned char)p[i + 2])));
      i += 2;
    } else {
      buf_char(b, p[i]);
    }
  }
}

/* _decode_uri_component: ArgumentError for a % not before two hex digits; the String is UTF-8 */
static void uri_decode_component(MV *dst, const MV *v, int www) {
  const char *p;
  long n, i;
  Buf b = BUF_INIT;
  uri_need_str(v);
  p = str_of(v)->p;
  n = str_of(v)->len;
  for (i = 0; i < n; i++) {
    if (p[i] == '%' && !(i + 2 < n && uri_hex((unsigned char)p[i + 1]) && uri_hex((unsigned char)p[i + 2]))) {
      char msg[1024];
      snprintf(msg, sizeof msg, "invalid %%-encoding (%.*s)", (int)(n < 900 ? n : 900), p);
      mrbbc_raise("ArgumentError", msg);
    }
  }
  uri_decode_bytes(&b, p, n, www);
  *dst = new_str_value(b.p != NULL ? b.p : "", (long)b.n);
  buf_release(&b);
}

/* URI.encode_www_form(enum): a Hash's pairs, or an Array's [key, value] elements (a key alone has no =; an Array value
 * gives one pair per element) */
static void uri_encode_www_form(MV *dst, const MV *e) {
  MV r[6];
  MrbbcGCFrame frame;
  Buf out = BUF_INIT;
  long i, n, j;
  int first = 1;
  mrbbc_gc_enter(&frame, r, 6);
  r[0] = *e;
  if (tag_of(e) == MRBBC_HASH) n = hash_of(e)->len;
  else if (tag_of(e) == MRBBC_ARY) n = ary_of(e)->len;
  else {
    no_method("map", e);
  }
  for (i = 0; i < n; i++) {
    if (tag_of(&r[0]) == MRBBC_HASH) {
      if (i >= hash_of(&r[0])->len) break;
      r[1] = hash_of(&r[0])->keys[i];
      r[2] = hash_of(&r[0])->vals[i];
    } else {
      if (i >= ary_of(&r[0])->len) break;
      r[3] = ary_of(&r[0])->items[i];
      if (tag_of(&r[3]) == MRBBC_ARY) {
        r[1] = ary_of(&r[3])->len > 0 ? ary_of(&r[3])->items[0] : nil_value();
        r[2] = ary_of(&r[3])->len > 1 ? ary_of(&r[3])->items[1] : nil_value();
      } else {
        r[1] = r[3];
        r[2] = nil_value();
      }
    }
    if (!first) buf_char(&out, '&');
    first = 0;
    uri_encode_component(&r[4], &r[1], 1);
    if (tag_of(&r[2]) == MRBBC_NIL) {
      buf_put(&out, str_of(&r[4])->p, (size_t)str_of(&r[4])->len);
    } else if (tag_of(&r[2]) == MRBBC_ARY) {
      for (j = 0; j < ary_of(&r[2])->len; j++) {
        if (j) buf_char(&out, '&');
        buf_put(&out, str_of(&r[4])->p, (size_t)str_of(&r[4])->len);
        r[3] = ary_of(&r[2])->items[j];
        if (tag_of(&r[3]) != MRBBC_NIL) {
          buf_char(&out, '=');
          uri_encode_component(&r[5], &r[3], 1);
          buf_put(&out, str_of(&r[5])->p, (size_t)str_of(&r[5])->len);
        }
      }
    } else {
      buf_put(&out, str_of(&r[4])->p, (size_t)str_of(&r[4])->len);
      buf_char(&out, '=');
      uri_encode_component(&r[5], &r[2], 1);
      buf_put(&out, str_of(&r[5])->p, (size_t)str_of(&r[5])->len);
    }
  }
  *dst = new_str_value(out.p != NULL ? out.p : "", (long)out.n);
  buf_release(&out);
  mrbbc_gc_leave(&frame);
}

/* URI.decode_www_form(str): the [key, value] pairs of the &-separated fields, each decoded and scrubbed as UTF-8 */
static void uri_decode_www_form(MV *dst, const MV *v) {
  MV r[5];
  MrbbcGCFrame frame;
  long i, n, start;
  uri_need_str(v);
  n = str_of(v)->len;
  for (i = 0; i < n; i++)
    if ((unsigned char)str_of(v)->p[i] >= 0x80)
      mrbbc_raise("ArgumentError", "the input of URI.decode_www_form must be ASCII only string");
  mrbbc_gc_enter(&frame, r, 5);
  r[0] = *v;
  r[1] = new_ary_value(0);
  start = 0;
  while (start < n) {
    const char *p = str_of(&r[0])->p;
    const char *amp = memchr(p + start, '&', (size_t)(n - start));
    long end = amp != NULL ? (long)(amp - p) : n, k;
    const char *eq = memchr(p + start, '=', (size_t)(end - start));
    long kend = eq != NULL ? (long)(eq - p) : end;
    Buf b = BUF_INIT, c = BUF_INIT;
    uri_decode_bytes(&b, p + start, kend - start, 1);
    r[2] = new_str_value(b.p != NULL ? b.p : "", (long)b.n);
    buf_release(&b);
    p = str_of(&r[0])->p;
    if (eq != NULL) uri_decode_bytes(&c, p + kend + 1, end - kend - 1, 1);
    r[3] = new_str_value(c.p != NULL ? c.p : "", (long)c.n);
    buf_release(&c);
    mrbbc_str_scrub(&r[2], &r[2], &r[2], 0);
    mrbbc_str_scrub(&r[3], &r[3], &r[3], 0);
    r[4] = new_ary_value(2);
    mrbbc_ary_push(&r[4], &r[2]);
    mrbbc_ary_push(&r[4], &r[3]);
    mrbbc_ary_push(&r[1], &r[4]);
    k = amp != NULL ? end + 1 : n;
    start = k;
  }
  *dst = r[1];
  mrbbc_gc_leave(&frame);
}

/* RFC2396_Parser#escape(str[, unsafe]): each match of unsafe (a Regexp, or a String's characters) as %XX of its bytes */
static void uri_escape(MV *dst, const MV *str, const MV *unsafe) {
  MV r[2];
  MrbbcGCFrame frame;
  OnigRegex re;
  OnigRegion *region;
  Buf b = BUF_INIT;
  long at = 0, n;
  const char *p;
  uri_need_str(str);
  mrbbc_gc_enter(&frame, r, 2);
  r[0] = *str;
  if (unsafe == NULL) {
    re = uri_rx(URX_UNSAFE);
  } else if (tag_of(unsafe) == MRBBC_REGEXP) {
    r[1] = *unsafe;
    re = rx_of(&r[1])->re;
  } else if (tag_of(unsafe) == MRBBC_STR) {
    /* Regexp.new("[#{Regexp.quote(unsafe)}]") */
    long m;
    char *esc = escape_literal(str_of(unsafe), &m);
    char *src = alloc((size_t)m + 3);
    src[0] = '[';
    memcpy(src + 1, esc, (size_t)m);
    src[m + 1] = ']';
    free(esc);
    set_obj(&r[1], MRBBC_REGEXP, gc_alloc(GC_REGEX, sizeof(MRegex)));
    regex_compile(rx_of(&r[1]), src, m + 2, 0);
    free(src);
    re = rx_of(&r[1])->re;
  } else {
    uri_need_str(unsafe);
    re = NULL;
  }
  region = onig_region_new();
  p = str_of(&r[0])->p;
  n = str_of(&r[0])->len;
  while (at <= n) {
    long s = onig_search(re, (const OnigUChar *)p, (const OnigUChar *)p + n, (const OnigUChar *)p + at,
                         (const OnigUChar *)p + n, region, ONIG_OPTION_NONE);
    long e, k;
    if (s < 0) break;
    e = region->end[0];
    buf_put(&b, p + at, (size_t)(s - at));
    for (k = s; k < e; k++) {
      char h[4];
      snprintf(h, sizeof h, "%%%02X", (unsigned char)p[k]);
      buf_str(&b, h);
    }
    if (e == s) {
      if (s < n) buf_char(&b, p[s]);
      at = s + 1;
    } else {
      at = e;
    }
  }
  if (at < n) buf_put(&b, p + at, (size_t)(n - at));
  onig_region_free(region, 1);
  *dst = new_str_enc(str_of(&r[0])->enc, b.p != NULL ? b.p : "", (long)b.n);
  buf_release(&b);
  mrbbc_gc_leave(&frame);
}

/* URI.regexp([schemes]) and RFC3986_Parser#make_regexp: RFC 2396's X_ABS_URI (/x), after a lookahead of the schemes */
static void uri_regexp(MV *dst, const MV *schemes) {
  Buf b = BUF_INIT;
  MV r[1];
  MrbbcGCFrame frame;
  if (schemes != NULL && tag_of(schemes) != MRBBC_NIL) {
    long i;
    if (tag_of(schemes) != MRBBC_ARY) mrbbc_raise("NotImplementedError", "URI.regexp of these schemes is not lowered yet");
    buf_str(&b, "(?=(?i:");
    if (ary_of(schemes)->len == 0) buf_str(&b, "(?!)");
    for (i = 0; i < ary_of(schemes)->len; i++) {
      const MV *s = &ary_of(schemes)->items[i];
      long m;
      char *esc;
      if (tag_of(s) != MRBBC_STR) mrbbc_raise("NotImplementedError", "URI.regexp of these schemes is not lowered yet");
      if (i) buf_char(&b, '|');
      esc = escape_literal(str_of(s), &m);
      buf_put(&b, esc, (size_t)m);
      free(esc);
    }
    buf_str(&b, "):)");
  }
  buf_str(&b, uri_rx_2396);
  mrbbc_gc_enter(&frame, r, 1);
  set_obj(&r[0], MRBBC_REGEXP, gc_alloc(GC_REGEX, sizeof(MRegex)));
  regex_compile(rx_of(&r[0]), b.p, (long)b.n, 2 /* EXTENDED */);
  buf_release(&b);
  *dst = r[0];
  mrbbc_gc_leave(&frame);
}

/* URI(x) (Kernel#URI): a URI itself, a String parsed, else ArgumentError. argv[0] is self, argv[1] the argument. */
void mrbbc_kernel_uri(MV *dst, MV *argv, long argc) {
  MV r[1];
  MrbbcGCFrame frame;
  uri_init();
  if (argc != 1) {
    char msg[96];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 1)", argc);
    mrbbc_raise("ArgumentError", msg);
  }
  mrbbc_gc_enter(&frame, r, 1);
  uri_convert(&r[0], &argv[1]);
  *dst = r[0];
  mrbbc_gc_leave(&frame);
}

static void uri_arity(long argc, long lo, long hi) {
  char msg[96];
  if (argc >= lo && argc <= hi) return;
  if (lo == hi) snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld)", argc, lo);
  else snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld..%ld)", argc, lo, hi);
  mrbbc_raise("ArgumentError", msg);
}

/* the methods of the module URI (URI.parse, join, the www-form codecs and regexp) and of the parser object */
static int uri_module_send(MV *dst, const MV *args, long argc, const char *name, int parser) {
  if (strcmp(name, "parse") == 0) {
    uri_arity(argc, 1, 1);
    uri_parse(dst, &args[0]);
  } else if (strcmp(name, "join") == 0) {
    uri_join(dst, args, argc);
  } else if (parser ? strcmp(name, "make_regexp") == 0 : strcmp(name, "regexp") == 0) {
    uri_arity(argc, 0, 1);
    uri_regexp(dst, argc ? &args[0] : NULL);
  } else if (parser && strcmp(name, "escape") == 0) {
    uri_arity(argc, 1, 2);
    uri_escape(dst, &args[0], argc == 2 ? &args[1] : NULL);
  } else if (parser && strcmp(name, "unescape") == 0) {
    Buf b = BUF_INIT;
    uri_arity(argc, 1, 2);
    if (argc == 2) mrbbc_raise("NotImplementedError", "unescape with a pattern is not lowered yet");
    uri_need_str(&args[0]);
    uri_decode_bytes(&b, str_of(&args[0])->p, str_of(&args[0])->len, 0);
    *dst = new_str_enc(str_of(&args[0])->enc, b.p != NULL ? b.p : "", (long)b.n);
    buf_release(&b);
  } else if (!parser && (strcmp(name, "encode_www_form_component") == 0 || strcmp(name, "encode_uri_component") == 0 ||
                         strcmp(name, "decode_www_form_component") == 0 || strcmp(name, "decode_uri_component") == 0 ||
                         strcmp(name, "encode_www_form") == 0 || strcmp(name, "decode_www_form") == 0)) {
    int www = strstr(name, "www") != NULL;
    uri_arity(argc, 1, 2);
    if (argc == 2 && tag_of(&args[1]) != MRBBC_NIL)
      mrbbc_raise("NotImplementedError", "the encoding argument of a URI codec is not lowered yet");
    if (strcmp(name, "encode_www_form") == 0) uri_encode_www_form(dst, &args[0]);
    else if (strcmp(name, "decode_www_form") == 0) uri_decode_www_form(dst, &args[0]);
    else if (name[0] == 'e') uri_encode_component(dst, &args[0], www);
    else uri_decode_component(dst, &args[0], www);
  } else {
    return 0;
  }
  return 1;
}

/* a setter of a URI (scheme=, host=, ...): CRuby's check_*, then set_* */
static void uri_setter(MV *dst, const MV *u, const MV *v, const char *name) {
  int k = uri_kind(u);
  MV opaque = uri_get(u, UI_OPAQUE), user, tmp;
  int has_opaque = tag_of(&opaque) != MRBBC_NIL, mark;
  long n;
  const char *p;
  *dst = *v;
  if (strcmp(name, "scheme=") == 0) {
    if (tag_of(v) != MRBBC_NIL) {
      uri_need_str(v);
      p = uri_bytes(v, &n);
      if (!uri_rx_match(URX_SCHEME, p, n)) uri_raise(UC_INVALID_COMPONENT, "bad component(expected scheme component): ", p, n);
    }
    tmp = uri_downcase(v);
    mark = gc_protect(&tmp);
    uri_put(u, UI_SCHEME, &tmp);
    gc_unprotect(mark);
  } else if (strcmp(name, "host=") == 0 || strcmp(name, "hostname=") == 0) {
    MV nil = nil_value();
    tmp = *v;
    mark = gc_protect(&tmp);
    if (name[4] == 'n' && tag_of(v) == MRBBC_STR) {
      /* hostname=: an IPv6 address gets its brackets */
      p = uri_bytes(v, &n);
      if (!(n > 0 && p[0] == '[' && p[n - 1] == ']') && memchr(p, ':', (size_t)n) != NULL) {
        Buf b = BUF_INIT;
        buf_char(&b, '[');
        buf_put(&b, p, (size_t)n);
        buf_char(&b, ']');
        tmp = new_str_value(b.p, (long)b.n);
        buf_release(&b);
      }
    }
    if (tag_of(&tmp) != MRBBC_NIL) {
      if (has_opaque) uri_raise(UC_INVALID_URI, "cannot set host with registry or opaque", NULL, 0);
      uri_need_str(&tmp);
      p = uri_bytes(&tmp, &n);
      if (!uri_rx_match(URX_HOST, p, n) || (uri_http(k) && n == 0))
        uri_raise(UC_INVALID_COMPONENT, "bad component(expected host component): ", p, n);
    }
    uri_set_host(u, &tmp);
    uri_set_userinfo(u, &nil);
    gc_unprotect(mark);
  } else if (strcmp(name, "port=") == 0) {
    MV nil = nil_value();
    if (tag_of(v) != MRBBC_NIL) {
      if (has_opaque) uri_raise(UC_INVALID_URI, "cannot set port with registry or opaque", NULL, 0);
      if (tag_of(v) != MRBBC_INT) {
        uri_need_str(v);
        p = uri_bytes(v, &n);
        if (!uri_rx_match(URX_PORT, p, n)) {
          Buf b = BUF_INIT;
          inspect_value(&b, v);
          tmp = new_str_value(b.p, (long)b.n);
          buf_release(&b);
          uri_raise(UC_INVALID_COMPONENT, "bad component(expected port component): ", str_of(&tmp)->p, str_of(&tmp)->len);
        }
      }
    }
    uri_set_port(u, v);
    uri_set_userinfo(u, &nil);
    *dst = uri_get(u, UI_PORT);
  } else if (strcmp(name, "path=") == 0) {
    MV scheme = uri_get(u, UI_SCHEME);
    if (tag_of(v) != MRBBC_NIL && has_opaque) uri_raise(UC_INVALID_URI, "path conflicts with opaque", NULL, 0);
    if (tag_of(v) != MRBBC_NIL) {
      uri_need_str(v);
      p = uri_bytes(v, &n);
      if (tag_of(&scheme) != MRBBC_NIL && !uri_str_is(&scheme, "ftp")) {
        if (n > 0 && !uri_rx_match(URX_ABS_PATH, p, n))
          uri_raise(UC_INVALID_COMPONENT, "bad component(expected absolute path component): ", p, n);
      } else if (n > 0 && !uri_rx_match(URX_ABS_PATH, p, n) && !uri_rx_match(URX_REL_PATH, p, n)) {
        uri_raise(UC_INVALID_COMPONENT, "bad component(expected relative path component): ", p, n);
      }
    }
    uri_put(u, UI_PATH, v);
  } else if (strcmp(name, "query=") == 0) {
    uri_set_escaped(u, UI_QUERY, v);
  } else if (strcmp(name, "fragment=") == 0) {
    uri_set_escaped(u, UI_FRAGMENT, v);
  } else if (strcmp(name, "user=") == 0 || strcmp(name, "userinfo=") == 0) {
    /* user=(v): check_user(v), then set_user (set_userinfo(v), which splits v at its first colon); userinfo=(v):
     * check_userinfo (check_user of the user part, check_password of the password part), then set_userinfo */
    MV uname = nil_value(), pass = nil_value();
    int m1, info = name[4] != '=';
    if (info && tag_of(v) == MRBBC_NIL) {
      *dst = nil_value();
      return;
    }
    if (k == UC_FILE)
      uri_raise(UC_INVALID_URI, info ? "cannot set userinfo for file URI" : "cannot set user for file URI", NULL, 0);
    m1 = gc_protect(&uname);
    gc_protect(&pass);
    if (!info) {
      if (has_opaque) uri_raise(UC_INVALID_URI, "cannot set user with opaque", NULL, 0);
      if (tag_of(v) != MRBBC_NIL) {
        uri_need_str(v);
        p = uri_bytes(v, &n);
        if (!uri_rx_match(URX_USERINFO, p, n))
          uri_raise(UC_INVALID_COMPONENT, "bad component(expected userinfo component or user component): ", p, n);
      }
    }
    if (info && tag_of(v) == MRBBC_ARY) {
      uname = ary_of(v)->len > 0 ? ary_of(v)->items[0] : nil_value();
      pass = ary_of(v)->len > 1 ? ary_of(v)->items[1] : nil_value();
    } else if (tag_of(v) != MRBBC_NIL) {
      const char *colon;
      uri_need_str(v);
      p = uri_bytes(v, &n);
      colon = memchr(p, ':', (size_t)n);
      uname = new_str_value(p, colon != NULL ? (long)(colon - p) : n);
      if (colon != NULL) {
        p = uri_bytes(v, &n);
        colon = memchr(p, ':', (size_t)n);
        pass = new_str_value(colon + 1, n - (long)(colon - p) - 1);
      }
    }
    if (info) {
      if (has_opaque) uri_raise(UC_INVALID_URI, "cannot set user with opaque", NULL, 0);
      if (tag_of(&uname) != MRBBC_NIL) {
        uri_need_str(&uname);
        p = uri_bytes(&uname, &n);
        if (!uri_rx_match(URX_USERINFO, p, n))
          uri_raise(UC_INVALID_COMPONENT, "bad component(expected userinfo component or user component): ", p, n);
      }
      if (tag_of(&pass) != MRBBC_NIL) {
        if (tag_of(&uname) == MRBBC_NIL) uri_raise(UC_INVALID_URI, "password component depends user component", NULL, 0);
        uri_need_str(&pass);
        p = uri_bytes(&pass, &n);
        if (!uri_rx_match(URX_USERINFO, p, n)) uri_raise(UC_INVALID_COMPONENT, "bad password component", NULL, 0);
      }
    }
    uri_put(u, UI_USER, &uname);
    uri_put(u, UI_PASSWORD, &pass);
    if (info) {
      *dst = new_ary_value(2);
      mrbbc_ary_push(dst, &uname);
      mrbbc_ary_push(dst, &pass);
    }
    gc_unprotect(m1);
  } else if (strcmp(name, "password=") == 0) {
    if (k == UC_FILE) uri_raise(UC_INVALID_URI, "cannot set password for file URI", NULL, 0);
    if (has_opaque) uri_raise(UC_INVALID_URI, "cannot set password with opaque", NULL, 0);
    user = uri_get(u, UI_USER);
    if (tag_of(v) != MRBBC_NIL) {
      if (tag_of(&user) == MRBBC_NIL) uri_raise(UC_INVALID_URI, "password component depends user component", NULL, 0);
      uri_need_str(v);
      p = uri_bytes(v, &n);
      if (!uri_rx_match(URX_USERINFO, p, n)) uri_raise(UC_INVALID_COMPONENT, "bad password component", NULL, 0);
    }
    uri_put(u, UI_PASSWORD, v);
  } else if (strcmp(name, "opaque=") == 0) {
    if (tag_of(v) != MRBBC_NIL) {
      int i;
      for (i = UI_USER; i <= UI_PATH; i++) {
        MV c = uri_get(u, i);
        if (i != UI_PASSWORD && tag_of(&c) != MRBBC_NIL)
          uri_raise(UC_INVALID_URI, "cannot set opaque with host, port, userinfo or path", NULL, 0);
      }
      uri_need_str(v);
      p = uri_bytes(v, &n);
      if (!uri_rx_match(URX_OPAQUE, p, n)) uri_raise(UC_INVALID_COMPONENT, "bad component(expected opaque component): ", p, n);
    }
    uri_put(u, UI_OPAQUE, v);
  } else {
    no_method(name, u);
  }
}

/* the methods of a URI object by name */
static void uri_object_send(MV *dst, const MV *u, const MV *args, long argc, const char *name) {
  static const struct { const char *name; int iv; } readers[] = {
      {"scheme", UI_SCHEME}, {"host", UI_HOST},   {"port", UI_PORT},   {"path", UI_PATH},         {"query", UI_QUERY},
      {"opaque", UI_OPAQUE}, {"user", UI_USER},   {"password", UI_PASSWORD}, {"fragment", UI_FRAGMENT}};
  int k = uri_kind(u);
  size_t i;
  size_t len = strlen(name);
  if (len > 1 && name[len - 1] == '=' && strcmp(name, "==") != 0) {
    uri_arity(argc, 1, 1);
    uri_setter(dst, u, &args[0], name);
    return;
  }
  if (strcmp(name, "merge") == 0 || strcmp(name, "+") == 0 || strcmp(name, "join") == 0) {
    uri_arity(argc, 1, 1);
    if (name[0] == 'j') no_method(name, u);
    uri_merge(dst, u, &args[0]);
    return;
  }
  if (strcmp(name, "merge!") == 0) {
    MV r[2];
    MrbbcGCFrame frame;
    int j;
    uri_arity(argc, 1, 1);
    mrbbc_gc_enter(&frame, r, 2);
    r[0] = *u;
    uri_merge(&r[1], &r[0], &args[0]);
    if (uri_eq(&r[0], &r[1])) {
      *dst = nil_value();
    } else {
      if (obj_of(&r[0])->cls != obj_of(&r[1])->cls) {
        char msg[200];
        snprintf(msg, sizeof msg, "expected %s object", obj_of(&r[0])->cls->name);
        mrbbc_raise("ArgumentError", msg);
      }
      for (j = 0; j < UI_COUNT; j++) {
        MV v = uri_get(&r[1], j);
        uri_put(&r[0], j, &v);
      }
      *dst = r[0];
    }
    mrbbc_gc_leave(&frame);
    return;
  }
  uri_arity(argc, 0, 0);
  for (i = 0; i < sizeof readers / sizeof readers[0]; i++) {
    if (strcmp(readers[i].name, name) == 0) {
      *dst = uri_get(u, readers[i].iv);
      return;
    }
  }
  if (strcmp(name, "hostname") == 0) {
    MV h = uri_get(u, UI_HOST);
    if (tag_of(&h) == MRBBC_STR && str_of(&h)->len >= 2 && str_of(&h)->p[0] == '[' && str_of(&h)->p[str_of(&h)->len - 1] == ']')
      *dst = new_str_value(str_of(&h)->p + 1, str_of(&h)->len - 2);
    else
      *dst = h;
  } else if (strcmp(name, "userinfo") == 0) {
    uri_userinfo(dst, u);
  } else if (strcmp(name, "to_s") == 0 || strcmp(name, "to_str") == 0) {
    *dst = uri_to_s_value(u);
  } else if (strcmp(name, "inspect") == 0) {
    Buf b = BUF_INIT;
    uri_inspect(&b, u);
    *dst = new_str_value(b.p, (long)b.n);
    buf_release(&b);
  } else if (strcmp(name, "absolute?") == 0 || strcmp(name, "absolute") == 0 || strcmp(name, "relative?") == 0) {
    MV s = uri_get(u, UI_SCHEME);
    *dst = bool_value((tag_of(&s) != MRBBC_NIL) == (name[0] == 'a'));
  } else if (strcmp(name, "hierarchical?") == 0) {
    MV s = uri_get(u, UI_PATH);
    *dst = bool_value(tag_of(&s) != MRBBC_NIL);
  } else if (strcmp(name, "default_port") == 0) {
    *dst = uri_default_port(k);
  } else if (strcmp(name, "normalize") == 0) {
    MV r[2];
    MrbbcGCFrame frame;
    mrbbc_gc_enter(&frame, r, 2);
    uri_dup(&r[0], u);
    uri_normalize_bang(&r[1], &r[0]);
    *dst = r[0];
    mrbbc_gc_leave(&frame);
  } else if (strcmp(name, "normalize!") == 0) {
    uri_normalize_bang(dst, u);
  } else if (strcmp(name, "dup") == 0 || strcmp(name, "clone") == 0) {
    uri_dup(dst, u);
  } else if (strcmp(name, "request_uri") == 0 && (uri_http(k) || uri_ws(k))) {
    MV path = uri_get(u, UI_PATH), query = uri_get(u, UI_QUERY);
    Buf b = BUF_INIT;
    if (tag_of(&path) == MRBBC_NIL) {
      *dst = nil_value();
      return;
    }
    if (!(str_of(&path)->len > 0 && str_of(&path)->p[0] == '/')) buf_char(&b, '/');
    buf_put(&b, str_of(&path)->p, (size_t)str_of(&path)->len);
    if (tag_of(&query) != MRBBC_NIL) {
      buf_char(&b, '?');
      uri_buf_value(&b, &query);
    }
    *dst = new_str_value(b.p != NULL ? b.p : "", (long)b.n);
    buf_release(&b);
  } else if (strcmp(name, "authority") == 0 || (strcmp(name, "origin") == 0 && uri_http(k))) {
    MV port = uri_get(u, UI_PORT), host = uri_get(u, UI_HOST), dport = uri_default_port(k);
    Buf b = BUF_INIT;
    if (!uri_http(k)) {
      /* Generic#authority: [user, password, host, port], or nil */
      MV r[1];
      MrbbcGCFrame frame;
      int j, any = 0;
      for (j = UI_USER; j <= UI_PORT; j++) {
        MV c = uri_get(u, j);
        if (tag_of(&c) != MRBBC_NIL) any = 1;
      }
      if (!any) {
        *dst = nil_value();
        return;
      }
      mrbbc_gc_enter(&frame, r, 1);
      r[0] = new_ary_value(4);
      for (j = UI_USER; j <= UI_PORT; j++) {
        MV c = uri_get(u, j);
        mrbbc_ary_push(&r[0], &c);
      }
      *dst = r[0];
      mrbbc_gc_leave(&frame);
      return;
    }
    if (name[0] == 'o') {
      MV s = uri_get(u, UI_SCHEME);
      uri_buf_value(&b, &s);
      buf_str(&b, "://");
    }
    if (value_eq(&port, &dport) && name[0] == 'a') {
      *dst = host;
      buf_release(&b);
      return;
    }
    uri_buf_value(&b, &host);
    if (!value_eq(&port, &dport)) {
      buf_char(&b, ':');
      uri_buf_value(&b, &port);
    }
    *dst = new_str_value(b.p != NULL ? b.p : "", (long)b.n);
    buf_release(&b);
  } else if (strcmp(name, "decoded_user") == 0 || strcmp(name, "decoded_password") == 0) {
    MV v = uri_get(u, name[8] == 'u' ? UI_USER : UI_PASSWORD);
    if (tag_of(&v) == MRBBC_NIL) *dst = v;
    else uri_decode_component(dst, &v, 0);
  } else {
    no_method(name, u);
  }
}

/* The URI builtins of the lowering (the names uri_method lists in mrb_lower.cpp): argv[0] is the receiver, argv[1..argc] the
 * arguments. URI.parse and the module's other methods, URI::DEFAULT_PARSER's, a URI class's default_port, and a URI's
 * readers and setters; any other receiver is NoMethodError (a core class's: NotImplementedError, as an unknown constant's
 * send is). */
void mrbbc_uri_send(MV *dst, MV *argv, long argc, const char *name) {
  const MV *recv = &argv[0];
  int k;
  if (tag_of(recv) == MRBBC_CLS && strncmp(cls_of(recv)->name, "URI", 3) == 0) uri_init();
  if (tag_of(recv) == MRBBC_CLS && uri_ready && cls_of(recv) == uri_cls[UC_URI]) {
    if (uri_module_send(dst, &argv[1], argc, name, 0)) return;
    {
      char msg[200];
      snprintf(msg, sizeof msg, "URI.%s is not lowered yet", name);
      mrbbc_raise("NotImplementedError", msg);
    }
  }
  if (tag_of(recv) == MRBBC_CLS && (k = uri_kind_of(cls_of(recv))) >= 0) {
    if (strcmp(name, "default_port") == 0) {
      uri_arity(argc, 0, 0);
      *dst = uri_default_port(k);
      return;
    }
    {
      char msg[200];
      snprintf(msg, sizeof msg, "%s.%s is not lowered yet", cls_of(recv)->name, name);
      mrbbc_raise("NotImplementedError", msg);
    }
  }
  if (uri_ready && tag_of(recv) == MRBBC_OBJ && obj_of(recv)->cls == uri_cls[UC_PARSER]) {
    if (uri_module_send(dst, &argv[1], argc, name, 1)) return;
    no_method(name, recv);
  }
  if (is_uri_object(recv)) {
    uri_object_send(dst, recv, &argv[1], argc, name);
    return;
  }
  if (tag_of(recv) == MRBBC_CLS && core_name(cls_of(recv)->name)) mrbbc_send_unknown_const(recv, name);
  no_method(name, recv);
}

/* the hooks of the generic builtins: a URI's to_s, ==, + and path (zero-argument path is File#path's builtin), merge and
 * merge! (Hash's), and URI.join of one argument (Array#join's) */
static int uri_hook(MV *dst, const MV *recv, const MV *arg, const char *name) {
  MV argv[2];
  if (!uri_ready) return 0;
  if (!(is_uri_object(recv) || (tag_of(recv) == MRBBC_CLS && cls_of(recv) == uri_cls[UC_URI]) ||
        (tag_of(recv) == MRBBC_OBJ && obj_of(recv)->cls == uri_cls[UC_PARSER])))
    return 0;
  argv[0] = *recv;
  argv[1] = arg != NULL ? *arg : nil_value();
  mrbbc_uri_send(dst, argv, arg != NULL ? 1 : 0, name);
  return 1;
}
#else
/* MRBBC_NO_URI: the constant URI and Kernel#URI raise; nothing else makes a URI, so the hooks answer no */
static void uri_absent(void) __attribute__((noreturn));
static void uri_absent(void) { mrbbc_raise("NotImplementedError", "URI is not in this build of the runtime (MRBBC_NO_URI)"); }
static MClass *uri_module_cls(void) { uri_absent(); }
static int is_uri_object(const MV *v) { (void)v; return 0; }
static MV uri_to_s_value(const MV *u) { (void)u; uri_absent(); }
static void uri_inspect(Buf *b, const MV *u) { (void)b, (void)u; uri_absent(); }
static int uri_eq(const MV *a, const MV *b) { (void)a, (void)b; uri_absent(); }
static int uri_hook(MV *dst, const MV *recv, const MV *arg, const char *name) {
  (void)dst, (void)recv, (void)arg, (void)name;
  return 0;
}
void mrbbc_kernel_uri(MV *dst, MV *argv, long argc) { (void)dst, (void)argv, (void)argc; uri_absent(); }
void mrbbc_uri_send(MV *dst, MV *argv, long argc, const char *name) {
  (void)dst, (void)argv, (void)argc, (void)name;
  uri_absent();
}
#endif /* MRBBC_NO_URI */

#if !MRBBC_SEPARATE_GEMS
#include "mrbrt_gem_time.c"
#endif

/* Process.clock_gettime(id, unit) */
static void time_clock_gettime(MV *dst, const MV *recv, const MV *id, const MV *unit) {
  MV f;
  const char *u = tag_of(unit) == MRBBC_SYM ? sym_of(unit) : "";
  char msg[160];
  sys_clock_gettime(&f, recv, id);
  if (strcmp(u, "float_second") == 0) { *dst = f; return; }
  {
    double s = flt_of(&f);
    if (strcmp(u, "float_millisecond") == 0) *dst = flt_value(s * 1e3);
    else if (strcmp(u, "float_microsecond") == 0) *dst = flt_value(s * 1e6);
    else if (strcmp(u, "second") == 0) *dst = int_value((int64_t)floor(s));
    else if (strcmp(u, "millisecond") == 0) *dst = int_value((int64_t)floor(s * 1e3));
    else if (strcmp(u, "microsecond") == 0) *dst = int_value((int64_t)floor(s * 1e6));
    else if (strcmp(u, "nanosecond") == 0) *dst = int_value((int64_t)floor(s * 1e9));
    else {
      Buf b = BUF_INIT;
      inspect_value(&b, unit);
      snprintf(msg, sizeof msg, "unexpected unit: %.*s", (int)(b.n < 120 ? b.n : 120), b.p ? b.p : "");
      buf_release(&b);
      mrbbc_raise("ArgumentError", msg);
    }
  }
}

/* Time's methods by name (mrbbc_time_send): argv is the receiver then argc arguments, and the keyword hash after them when
 * kw is 1. eql?, Process.clock_gettime(id, unit) and File::Stat#ctime are here; Time's own are time_send_gem's (mruby-time). */
void mrbbc_time_send(MV *dst, const MV *argv, long argc, long kw, const char *name) {
  const MV *recv = &argv[0];
  char msg[200];
  if (strcmp(name, "eql?") == 0 && argc == 1 && kw == 0) {
    /* eql?: a Time's instant; the builtin values' (key_eql: the same class and value, an Array's elements eql?) */
    switch (tag_of(recv)) {
      case MRBBC_TIME: case MRBBC_INT: case MRBBC_FLT: case MRBBC_BIG: case MRBBC_STR: case MRBBC_SYM: case MRBBC_NIL:
      case MRBBC_TRUE: case MRBBC_FALSE: case MRBBC_ARY: case MRBBC_RANGE: case MRBBC_CPX:
        *dst = bool_value(key_eql(recv, &argv[1]));
        return;
      default:
        snprintf(msg, sizeof msg, "eql? of %s is not lowered yet", class_name(recv));
        mrbbc_raise("NotImplementedError", msg);
    }
  }
  if (time_send_gem(dst, argv, argc, kw, name)) return;
  if (strcmp(name, "clock_gettime") == 0 && argc == 2 && kw == 0) {
    time_clock_gettime(dst, recv, &argv[1], &argv[2]);
    return;
  }
  if (argc == 0 && kw == 0 && strcmp(name, "ctime") == 0 && stat_read(dst, recv, name)) return; /* File::Stat#ctime */
  no_method(name, recv);
}

/* ---- Set (core in Ruby 4.0), Mutex and Monitor ----
 * A Set is an instance of the builtin class Set (BC_SET, or a subclass) whose hidden ivar "set" is a Hash of its elements to
 * true: the Hash's order is the insertion order, and its key comparison is eql? and hash (key_eql), so 1 and 1.0 are two
 * elements and a program class's eql? and hash are honored, as CRuby's. Set's own methods are mrbbc_set_send (the names
 * only Set has) and the hooks of the shared builtins (size, include?, <<, delete, the operators, ==, inspect, ...);
 * the Enumerable methods run on the elements as an Array (set_elements), as a Range's do, and each gives the Set itself.
 * The mutating ones (select!, reject!, map!, delete_if, keep_if, filter!) run on that Array and the Set is made again from it.
 * The program runs on one thread, so a Mutex's lock never waits: lock of a locked Mutex is the deadlock CRuby reports
 * (ThreadError "deadlock; recursive locking"), and synchronize yields with the lock held and unlocks when the block
 * finishes, breaks or raises. A Monitor (Monitor.new, or an object of a class that includes MonitorMixin) counts its
 * entries, so synchronize re-enters it. */
static int is_set(const MV *v) {
  MClass *c;
  if (tag_of(v) != MRBBC_OBJ || bcls[BC_SET] == NULL) return 0;
  for (c = obj_of(v)->cls; c != NULL; c = c->super)
    if (c == bcls[BC_SET]) return 1;
  return 0;
}

static MHash *set_table(const MV *set) {
  MV h = nil_value();
  mrbbc_getiv(&h, set, "set");
  if (tag_of(&h) != MRBBC_HASH) mrbbc_raise("TypeError", "uninitialized Set");
  return hash_of(&h);
}

/* a new empty Set of the class cls (Set when NULL) */
static void set_new(MV *dst, MClass *cls) {
  MV r[2];
  MrbbcGCFrame frame;
  MObj *o;
  mrbbc_gc_enter(&frame, r, 2);
  o = gc_alloc(GC_OBJ, sizeof *o);
  o->cls = cls != NULL ? cls : builtin_cls(BC_SET);
  o->ivars = NULL;
  o->sdefs = NULL;
  set_obj(&r[0], MRBBC_OBJ, o);
  mrbbc_setiv(&r[0], "set", &r[1]);  /* the ivar first: storing into it later does not allocate */
  mrbbc_hash_new(&r[1], 0);
  mrbbc_setiv(&r[0], "set", &r[1]);
  *dst = r[0];
  mrbbc_gc_leave(&frame);
}

/* CRuby's FrozenError of a frozen Set names it: "can't modify frozen Set: Set[1, 2]" */
static void set_check_mutable(const MV *set) {
  if (value_frozen(set)) {
    Buf b = BUF_INIT;
    char msg[320];
    inspect_value(&b, set);
    snprintf(msg, sizeof msg, "can't modify frozen %s: %.*s", obj_of(set)->cls->name, (int)(b.n < 256 ? b.n : 256),
             b.p ? b.p : "");
    buf_release(&b);
    mrbbc_raise("FrozenError", msg);
  }
}

static int set_member(const MV *set, const MV *v) { return hash_index(set_table(set), v) >= 0; }

/* adds v (no check of the frozen state); 1 when it was not there */
static int set_put(const MV *set, const MV *v) {
  MV h, t = bool_value(1);
  mrbbc_getiv(&h, set, "set");
  if (hash_index(hash_of(&h), v) >= 0) return 0;
  mrbbc_hash_set(&h, v, &t);
  return 1;
}

/* removes v (no check of the frozen state); 1 when it was there */
static int set_drop(const MV *set, const MV *v) {
  MHash *h = set_table(set);
  long k = hash_index(h, v);
  if (k < 0) return 0;
  hash_dirty(h);
  memmove(&h->keys[k], &h->keys[k + 1], (size_t)(h->len - k - 1) * sizeof(MV));
  memmove(&h->vals[k], &h->vals[k + 1], (size_t)(h->len - k - 1) * sizeof(MV));
  h->len--;
  return 1;
}

static void set_clear(const MV *set) {
  MHash *h = set_table(set);
  hash_dirty(h);
  h->len = 0;
}

/* the elements, in order, as a new Array */
static void set_elements(MV *dst, const MV *set) {
  MV r[2];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, r, 2);
  r[0] = *set;
  r[1] = new_ary_value(set_table(&r[0])->len);
  for (i = 0; i < set_table(&r[0])->len; i++) mrbbc_ary_push(&r[1], &set_table(&r[0])->keys[i]);
  *dst = r[1];
  mrbbc_gc_leave(&frame);
}

/* The values of an enumerable argument (Set.new, merge, the operators' other side): a Set's elements, an Array's, a
 * Hash's [key, value] pairs, a Range's Integers. nil is none for Set.new (allow_nil); anything else is CRuby's
 * ArgumentError. */
static void set_enum_values(MV *dst, const MV *v, int allow_nil, const char *what) {
  if (is_set(v)) {
    set_elements(dst, v);
    return;
  }
  if (tag_of(v) == MRBBC_ARY) {
    *dst = *v;
    return;
  }
  if (tag_of(v) == MRBBC_HASH || tag_of(v) == MRBBC_RANGE) {
    *dst = enum_elements(v, "each");
    return;
  }
  if (allow_nil && tag_of(v) == MRBBC_NIL) {
    *dst = new_ary_value(0);
    return;
  }
  mrbbc_raise("ArgumentError", what);
}

/* adds each value of the enumerable v to set (merge, Set.new) */
static void set_merge_enum(const MV *set, const MV *v, int allow_nil) {
  MV r[2];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, r, 2);
  r[0] = *set;
  set_enum_values(&r[1], v, allow_nil, "value must be enumerable");
  for (i = 0; i < ary_of(&r[1])->len; i++) set_put(&r[0], &ary_of(&r[1])->items[i]);
  mrbbc_gc_leave(&frame);
}

/* a new Set of the values of an Array */
static void set_of_ary(MV *dst, const MV *ary, MClass *cls) {
  MV r[2];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, r, 2);
  r[0] = *ary;
  set_new(&r[1], cls);
  for (i = 0; i < ary_of(&r[0])->len; i++) set_put(&r[1], &ary_of(&r[0])->items[i]);
  *dst = r[1];
  mrbbc_gc_leave(&frame);
}

/* the Set's table made again from the Array ary (after a mutating method ran on its elements) */
static void set_replace_from(const MV *set, const MV *ary) {
  long i;
  set_clear(set);
  for (i = 0; i < ary_of(ary)->len; i++) set_put(set, &ary_of(ary)->items[i]);
}

/* Set#== (a Set of the same size whose every element is in the other), and eql? (the same, as CRuby's) */
static int set_eq(const MV *a, const MV *b) {
  MHash *x, *y;
  long i;
  if (!is_set(b)) return 0;
  if (same_value(a, b)) return 1;
  x = set_table(a);
  y = set_table(b);
  if (x->len != y->len) return 0;
  for (i = 0; i < x->len; i++)
    if (hash_index(y, &x->keys[i]) < 0) return 0;
  return 1;
}

/* subset (a in b), with proper: a smaller */
static int set_subset(const MV *a, const MV *b, int proper) {
  MHash *x = set_table(a), *y = set_table(b);
  long i;
  if (x->len > y->len || (proper && x->len == y->len)) return 0;
  for (i = 0; i < x->len; i++)
    if (hash_index(y, &x->keys[i]) < 0) return 0;
  return 1;
}

static void set_need_set(const MV *v) {
  if (!is_set(v)) mrbbc_raise("ArgumentError", "value must be a set");
}

/* |, &, -, ^ of a Set and an enumerable, in CRuby 4.0's order: | is self's then the other's new values; & iterates self
 * when it is the smaller Set, else the other; - keeps self's order; ^ is self's values not in the other, then the
 * other's not in self */
static void set_combine(MV *dst, const MV *a, const MV *b, int op) {
  MV r[4];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, r, 4);
  r[0] = *a;
  set_enum_values(&r[1], b, 0, "value must be enumerable");
  set_new(&r[2], obj_of(&r[0])->cls);
  if (op == MRBBC_OP_OR || op == MRBBC_OP_ADD) {
    set_elements(&r[3], &r[0]);
    for (i = 0; i < ary_of(&r[3])->len; i++) set_put(&r[2], &ary_of(&r[3])->items[i]);
    for (i = 0; i < ary_of(&r[1])->len; i++) set_put(&r[2], &ary_of(&r[1])->items[i]);
  } else if (op == MRBBC_OP_AND) {
    if (is_set(b) && set_table(&r[0])->len < set_table(b)->len) {
      set_elements(&r[3], &r[0]);
      for (i = 0; i < ary_of(&r[3])->len; i++)
        if (set_member(b, &ary_of(&r[3])->items[i])) set_put(&r[2], &ary_of(&r[3])->items[i]);
    } else {
      for (i = 0; i < ary_of(&r[1])->len; i++)
        if (set_member(&r[0], &ary_of(&r[1])->items[i])) set_put(&r[2], &ary_of(&r[1])->items[i]);
    }
  } else {
    /* -, and the first half of ^: self's values not in the other */
    set_of_ary(&r[3], &r[1], NULL);
    for (i = 0; i < set_table(&r[0])->len; i++) {
      MV item = set_table(&r[0])->keys[i];
      if (!set_member(&r[3], &item)) set_put(&r[2], &item);
    }
    if (op == MRBBC_OP_XOR) {
      for (i = 0; i < ary_of(&r[1])->len; i++)
        if (!set_member(&r[0], &ary_of(&r[1])->items[i])) set_put(&r[2], &ary_of(&r[1])->items[i]);
    }
  }
  *dst = r[2];
  mrbbc_gc_leave(&frame);
}

/* the operators of a Set receiver (mrbbc_binop); 0 for one Set does not have */
static int set_binop(int op, MV *dst, const MV *a, const MV *b) {
  switch (op) {
    case MRBBC_OP_OR: case MRBBC_OP_ADD: case MRBBC_OP_AND: case MRBBC_OP_SUB: case MRBBC_OP_XOR:
      set_combine(dst, a, b, op);
      return 1;
    case MRBBC_OP_EQ: case MRBBC_OP_NEQ: {
      int eq = set_eq(a, b);
      *dst = bool_value(op == MRBBC_OP_EQ ? eq : !eq);
      return 1;
    }
    case MRBBC_OP_LE: case MRBBC_OP_LT:
      set_need_set(b);
      *dst = bool_value(set_subset(a, b, op == MRBBC_OP_LT));
      return 1;
    case MRBBC_OP_GE: case MRBBC_OP_GT:
      set_need_set(b);
      *dst = bool_value(set_subset(b, a, op == MRBBC_OP_GT));
      return 1;
    case MRBBC_OP_CMP:
      /* Set#<=>: 0 when equal, -1 a proper subset, 1 a proper superset, else nil (a value that is no Set too) */
      if (!is_set(b)) *dst = nil_value();
      else if (set_eq(a, b)) *dst = int_value(0);
      else if (set_subset(a, b, 1)) *dst = int_value(-1);
      else if (set_subset(b, a, 1)) *dst = int_value(1);
      else *dst = nil_value();
      return 1;
    default: return 0;
  }
}

/* Set#inspect and to_s: CRuby 4.0's Set[1, 2] (Set[] when empty; a Set in itself is Set[...]); a subclass's name */
static void set_inspect(Buf *b, const MV *v) {
  const MHash *h = set_table(v);
  long k;
  int i, seen = 0, pushed;
  for (i = 0; i < inspect_depth; i++)
    if (inspecting[i] == (const MAry *)(const void *)h) seen = 1;
  buf_str(b, obj_of(v)->cls->name);
  if (seen) {
    buf_str(b, "[...]");
    return;
  }
  buf_char(b, '[');
  pushed = inspect_depth < INSPECT_DEPTH;
  if (pushed) inspecting[inspect_depth++] = (const MAry *)(const void *)h;
  for (k = 0; k < h->len; k++) {
    if (k) buf_str(b, ", ");
    inspect_value(b, &h->keys[k]);
  }
  if (pushed) inspect_depth--;
  buf_char(b, ']');
}

/* The hash of a value, consistent with key_eql (Object#hash; CRuby's values differ from run to run, so only equal hashes of
 * eql? values matter): a String's is mruby's byte hash (kMHash); a program's hash method answers for its instances. */
static uint32_t str_hash32(const MStr *str) {
  uint32_t hash = UINT32_C(0x811c9dc5);
  long i;
  for (i = 0; i < str->len; i++) {
    hash *= UINT32_C(0x01000193);
    hash ^= (unsigned char)str->p[i];
  }
  return hash;
}
static uint64_t value_hash(const MV *v, int depth) {
  uint64_t c;
  long i;
  if (depth > 32) return 0;
  switch (tag_of(v)) {
    case MRBBC_NIL: c = 1; break;
    case MRBBC_TRUE: c = 2; break;
    case MRBBC_FALSE: c = 3; break;
    case MRBBC_INT: c = (uint64_t)int_of(v); break;
    case MRBBC_FLT: {
      double d = flt_of(v);
      if (d == 0) d = 0;
      memcpy(&c, &d, sizeof c);
      break;
    }
    case MRBBC_STR: c = str_hash32(str_of(v)); break;
    case MRBBC_SYM: c = bytes_code(sym_of(v), strlen(sym_of(v))); break;
    case MRBBC_BIG: {
      char *t = big_text_of(v);
      c = bytes_code(t, strlen(t));
      free(t);
      break;
    }
    case MRBBC_ARY:
      c = (uint64_t)ary_of(v)->len;
      for (i = 0; i < ary_of(v)->len; i++) c = mix64(c * 31 + value_hash(&ary_of(v)->items[i], depth + 1));
      break;
    case MRBBC_HASH:
      /* the pairs in any order */
      c = (uint64_t)hash_of(v)->len;
      for (i = 0; i < hash_of(v)->len; i++)
        c += mix64(value_hash(&hash_of(v)->keys[i], depth + 1) * 31 + value_hash(&hash_of(v)->vals[i], depth + 1));
      break;
    case MRBBC_RANGE: {
      const MRange *r = (const MRange *)ptr_of(v);
      c = mix64(value_hash(&r->first, depth + 1) * 31 + value_hash(&r->last, depth + 1)) + (uint64_t)r->exclude;
      break;
    }
    case MRBBC_CPX:
      c = mix64(value_hash(&((const MCpx *)ptr_of(v))->re, depth + 1) * 31 + value_hash(&((const MCpx *)ptr_of(v))->im, depth + 1));
      break;
    case MRBBC_TIME:
      /* the same instant, as Time#eql? (time_hash_code) */
      c = time_hash_code(v);
      break;
    case MRBBC_OBJ: {
      int id = user_method(v, "hash", 0);
      if (id >= 0) {
        MV out = nil_value();
        int pm = gc_protect(&out);
        call_user(&out, id, v, NULL);
        gc_unprotect(pm);
        if (tag_of(&out) == MRBBC_INT) c = (uint64_t)int_of(&out);
        else if (tag_of(&out) == MRBBC_BIG) c = value_hash(&out, depth + 1);
        else mrbbc_raise("TypeError", "the hash method must return an Integer");
        break;
      }
      if (is_set(v)) {
        /* the elements in any order */
        const MHash *h = set_table(v);
        c = (uint64_t)h->len;
        for (i = 0; i < h->len; i++) c += mix64(value_hash(&h->keys[i], depth + 1));
        break;
      }
      if ((obj_of(v)->cls->is_struct || obj_of(v)->cls->is_data) && user_method(v, "eql?", 1) < 0) {
        c = (uint64_t)(uintptr_t)obj_of(v)->cls;
        for (i = 0; i < obj_of(v)->cls->nsmembers; i++) {
          MV m = nil_value();
          mrbbc_getiv(&m, v, obj_of(v)->cls->smembers[i]);
          c = mix64(c * 31 + value_hash(&m, depth + 1));
        }
        break;
      }
      c = (uint64_t)(uintptr_t)ptr_of(v);
      break;
    }
    default: c = (uint64_t)(uintptr_t)ptr_of(v); break;
  }
  return mix64(c + (uint64_t)tag_of(v) * UINT64_C(0x9E3779B97F4A7C15));
}

/* Object#hash of a value (kMHash): a String's is mruby's byte hash, any other's value_hash (a non-negative Integer) */
static void hash_of_value(MV *dst, const MV *v) {
  if (tag_of(v) == MRBBC_STR) {
    *dst = int_value((int64_t)str_hash32(str_of(v)));
    return;
  }
  *dst = int_value((int64_t)(value_hash(v, 0) >> 2));
}

/* eql? and hash of an instance whose class has a program eql? or hash (key_eql): the hashes equal (a program's hash, else
 * the identity), then eql? (a program's, else the identity), as CRuby's Hash and uniq compare keys */
static int user_key_eql(const MV *x, const MV *y) {
  MV r[3];
  MrbbcGCFrame frame;
  int id, eq;
  if (value_hash(x, 0) != value_hash(y, 0)) return 0;
  id = user_method(x, "eql?", 1);
  if (id < 0) return same_value(x, y);
  mrbbc_gc_enter(&frame, r, 3);
  r[0] = *x;
  r[1] = *y;
  call_user(&r[2], id, &r[0], &r[1]);
  eq = mrbbc_truthy_ptr(&r[2]);
  mrbbc_gc_leave(&frame);
  return eq;
}

/* Set.new's arguments: the enumerable (or nil), each value mapped by the block when one is given */
static void set_init(const MV *obj, long argc, long kw, const MV *blk) {
  MV r[5];
  MrbbcGCFrame frame;
  long i;
  if (kw == 1 || argc > 1) {
    char msg[128];
    snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected 0..1)", argc + (kw == 1));
    mrbbc_raise("ArgumentError", msg);
  }
  mrbbc_gc_enter(&frame, r, 5);
  r[0] = *obj;
  r[1] = argc == 1 ? obj[1] : nil_value();
  r[2] = blk != NULL ? *blk : nil_value();
  mrbbc_hash_new(&r[3], 0);
  mrbbc_setiv(&r[0], "set", &r[3]);
  set_enum_values(&r[3], &r[1], 1, "value must be enumerable");
  for (i = 0; i < ary_of(&r[3])->len; i++) {
    if (tag_of(&r[2]) == MRBBC_BLK) {
      MV args[2];
      args[0] = nil_value();
      args[1] = ary_of(&r[3])->items[i];
      mrbbc_yield(&r[4], &r[2], args, 1);
      if (mrbbc_unwinding()) break;
    } else {
      r[4] = ary_of(&r[3])->items[i];
    }
    set_put(&r[0], &r[4]);
  }
  mrbbc_gc_leave(&frame);
}

/* Set[...] of a class (argv[1..argc-1]); 0 when cls is no Set class */
static int set_class_aref(MV *dst, const MV *cls, const MV *args, long nargs) {
  MV r[2];
  MrbbcGCFrame frame;
  MClass *c;
  long i;
  if (tag_of(cls) != MRBBC_CLS || bcls[BC_SET] == NULL) return 0;
  for (c = cls_of(cls); c != NULL && c != bcls[BC_SET]; c = c->super) {}
  if (c == NULL) return 0;
  mrbbc_gc_enter(&frame, r, 2);
  r[0] = *cls;
  set_new(&r[1], cls_of(&r[0]));
  for (i = 0; i < nargs; i++) set_put(&r[1], &args[i]);
  *dst = r[1];
  mrbbc_gc_leave(&frame);
  return 1;
}

/* the SEND0 builtins of a Set receiver (mrbbc_send0); 0 for the others (class, frozen?, freeze, object_id, nil?, !, which
 * any object has, and the names Set lacks) */
static int set_send0(MV *dst, const MV *recv, int m) {
  MV r[3];
  MrbbcGCFrame frame;
  switch (m) {
    case MRBBC_M_SIZE: case MRBBC_M_LENGTH: case MRBBC_M_COUNT:
      *dst = int_value(set_table(recv)->len);
      return 1;
    case MRBBC_M_EMPTY_P:
      *dst = bool_value(set_table(recv)->len == 0);
      return 1;
    case MRBBC_M_TO_S: case MRBBC_M_INSPECT: {
      Buf b = BUF_INIT;
      set_inspect(&b, recv);
      *dst = new_str_value(b.p ? b.p : "", (long)b.n);
      buf_release(&b);
      return 1;
    }
    case MRBBC_M_HASH:
      if (user_method(recv, "hash", 0) >= 0) return 0;
      hash_of_value(dst, recv);
      return 1;
    case MRBBC_M_DUP: case MRBBC_M_CLONE: {
      int frozen = m == MRBBC_M_CLONE && value_frozen(recv);
      mrbbc_gc_enter(&frame, r, 3);
      r[0] = *recv;
      set_elements(&r[1], &r[0]);
      set_of_ary(&r[2], &r[1], obj_of(&r[0])->cls);
      if (frozen) HDR(ptr_of(&r[2]))->frozen = 1;
      *dst = r[2];
      mrbbc_gc_leave(&frame);
      return 1;
    }
    case MRBBC_M_TO_A:
      set_elements(dst, recv);
      return 1;
    case MRBBC_M_CLEAR:
      set_check_mutable(recv);
      set_clear(recv);
      *dst = *recv;
      return 1;
    case MRBBC_M_FIRST: case MRBBC_M_MIN: case MRBBC_M_MAX: case MRBBC_M_MINMAX: case MRBBC_M_SORT: case MRBBC_M_SUM:
    case MRBBC_M_TALLY: case MRBBC_M_UNIQ: case MRBBC_M_JOIN: case MRBBC_M_COMPACT:
      /* Enumerable's: the elements' Array answers */
      mrbbc_gc_enter(&frame, r, 3);
      r[0] = *recv;
      set_elements(&r[1], &r[0]);
      mrbbc_send0(&r[2], &r[1], m);
      *dst = r[2];
      mrbbc_gc_leave(&frame);
      return 1;
    default: return 0;
  }
}

/* ---- Mutex and Monitor of one thread ---- */
static int mutex_obj(const MV *v) {
  return tag_of(v) == MRBBC_OBJ && bcls[BC_MUTEX] != NULL && has_ancestor(obj_of(v)->cls, bcls[BC_MUTEX]);
}
/* a Monitor, or an object of a class that includes MonitorMixin (or that extends it) */
static int monitor_obj(const MV *v) {
  if (tag_of(v) != MRBBC_OBJ) return 0;
  if (bcls[BC_MONITOR] != NULL && has_ancestor(obj_of(v)->cls, bcls[BC_MONITOR])) return 1;
  if (bcls[BC_MONITOR_MIXIN] == NULL) return 0;
  return has_ancestor(obj_of(v)->cls, bcls[BC_MONITOR_MIXIN]) ||
         (obj_of(v)->ext != NULL && extends_module(v, bcls[BC_MONITOR_MIXIN]));
}

/* the lock count of a Mutex (0 or 1) or a Monitor (its entries) */
static int64_t lock_count(const MV *v) {
  MV n = nil_value();
  mrbbc_getiv(&n, v, "mon_count");
  return tag_of(&n) == MRBBC_INT ? int_of(&n) : 0;
}
static void lock_set(const MV *v, int64_t n) {
  MV c = int_value(n);
  MIvar **head = ivars_of(v), *node;
  /* a frozen Mutex still locks (its state is not an attribute the program sees) */
  if (head != NULL && (node = ivar_node(head, "mon_count")) != NULL) {
    node->val = c;
    return;
  }
  if (value_frozen(v)) mrbbc_raise("NotImplementedError", "locking a frozen Mutex or Monitor is not lowered yet");
  mrbbc_setiv(v, "mon_count", &c);
}
static void lock_enter(const MV *v) {
  int64_t n = lock_count(v);
  if (mutex_obj(v) && n > 0) mrbbc_raise("ThreadError", "deadlock; recursive locking");
  lock_set(v, n + 1);
}
static void lock_exit(const MV *v) {
  int64_t n = lock_count(v);
  if (n <= 0) {
    if (mutex_obj(v)) mrbbc_raise("ThreadError", "Attempt to unlock a mutex which is not locked");
    mrbbc_raise("ThreadError", "current thread not owner");
  }
  lock_set(v, n - 1);
}

typedef struct SyncCall {
  MV roots[5]; /* block, self, the block's value, pending exit value, the lock */
  long status;
  MV *home;
} SyncCall;

static void sync_body(void *data) {
  SyncCall *call = data;
  mrbbc_yield(&call->roots[2], &call->roots[0], &call->roots[1], 0);
  if (mrbbc_unwinding()) mrbbc_unwind_hold(&call->status, &call->roots[3], &call->home);
}

/* synchronize { } of a Mutex or a Monitor: the lock is held while the block runs and released however it ends (a value,
 * a break or a return out of it, a raise); the value is the block's */
static void lock_synchronize(MV *dst, const MV *lock, const MV *blk) {
  SyncCall call;
  MrbbcGCFrame frame;
  MrbbcCallError error;
  int ok;
  if (tag_of(blk) != MRBBC_BLK) mrbbc_raise("ThreadError", "must be called with a block");
  mrbbc_gc_enter(&frame, call.roots, 5);
  mrbbc_error_roots(&frame, &error, &error);
  call.roots[0] = *blk;
  call.roots[4] = *lock;
  call.status = 0;
  call.home = NULL;
  mrbbc_blk_args(&call.roots[1], &call.roots[0]);
  lock_enter(&call.roots[4]);
  ok = mrbbc_protect(sync_body, &call, &error);
  lock_exit(&call.roots[4]);
  if (!ok) mrbbc_reraise(&error);
  if (call.status != 0) mrbbc_unwind_release(call.status, &call.roots[3], &call.home);
  *dst = call.roots[2];
  mrbbc_gc_leave(&frame);
}

static int set_name_is(const char *name, const char *const *names) {
  for (; *names != NULL; names++)
    if (strcmp(name, *names) == 0) return 1;
  return 0;
}

static void set_arity(long given, long lo, long hi) {
  char msg[128];
  if (given >= lo && (hi < 0 || given <= hi)) return;
  if (hi < 0) snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld+)", given, lo);
  else if (lo == hi) snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld)", given, lo);
  else snprintf(msg, sizeof msg, "wrong number of arguments (given %ld, expected %ld..%ld)", given, lo, hi);
  mrbbc_raise("ArgumentError", msg);
}

/* Array#union, difference and intersection of any number of Arrays: |, - and & with each in turn */
static void ary_multi_op(MV *dst, const MV *argv, long argc, int op) {
  MV r[2];
  MrbbcGCFrame frame;
  long i;
  mrbbc_gc_enter(&frame, r, 2);
  r[0] = argv[0];
  if (argc == 0) {
    /* a copy (union and difference) or a new Array of the distinct elements (intersection, union) */
    if (op == MRBBC_OP_SUB) {
      r[1] = new_ary_value(0);
      mrbbc_binop(MRBBC_OP_ADD, &r[0], &r[0], &r[1]);
    } else {
      mrbbc_send0(&r[0], &r[0], MRBBC_M_UNIQ);
    }
  }
  for (i = 0; i < argc; i++) {
    r[1] = argv[1 + i];
    mrbbc_binop(op, &r[0], &r[0], &r[1]);
  }
  *dst = r[0];
  mrbbc_gc_leave(&frame);
}

/* The methods only Set, Array#union/difference/intersection, eql?, to_set, Mutex and Monitor have, by name (mrb_lower.cpp's
 * set_send): argv[0] is the receiver and argv[1..argc] the arguments; blk is the block or nil. Another receiver is
 * NoMethodError. */
void mrbbc_set_send(MV *dst, MV *argv, long argc, const MV *blk, const char *name) {
  static const char *const lock_names[] = {"synchronize", "mon_synchronize", "lock", "unlock", "try_lock", "locked?",
                                           "owned?", "mon_enter", "mon_exit", "enter", "exit", "mon_locked?",
                                           "mon_owned?", "try_enter", "mon_try_enter", "mon_initialize", NULL};
  MV r[4];
  MrbbcGCFrame frame;
  const MV *recv = &argv[0];
  long i;
  if (strcmp(name, "eql?") == 0) {
    set_arity(argc, 1, 1);
    *dst = bool_value(key_eql(recv, &argv[1]));
    return;
  }
  if (set_name_is(name, lock_names)) {
    int mutex = mutex_obj(recv), monitor = !mutex && monitor_obj(recv);
    if (strcmp(name, "mon_initialize") == 0) {
      /* MonitorMixin#mon_initialize: the object's monitor, not entered */
      if (!monitor) no_method(name, recv);
      set_arity(argc, 0, 0);
      lock_set(recv, 0);
      *dst = nil_value();
      return;
    }
    if (!mutex && !monitor) no_method(name, recv);
    if (mutex && (strncmp(name, "mon_", 4) == 0 || strcmp(name, "enter") == 0 || strcmp(name, "exit") == 0 ||
                  strcmp(name, "try_enter") == 0))
      no_method(name, recv);
    if (monitor && (strcmp(name, "lock") == 0 || strcmp(name, "unlock") == 0 || strcmp(name, "locked?") == 0 ||
                    strcmp(name, "owned?") == 0 || strcmp(name, "try_lock") == 0))
      no_method(name, recv);
    set_arity(argc, 0, 0);
    if (strcmp(name, "synchronize") == 0 || strcmp(name, "mon_synchronize") == 0) {
      lock_synchronize(dst, recv, blk);
    } else if (strcmp(name, "lock") == 0 || strcmp(name, "mon_enter") == 0 || strcmp(name, "enter") == 0) {
      lock_enter(recv);
      *dst = mutex ? *recv : nil_value();
    } else if (strcmp(name, "unlock") == 0 || strcmp(name, "mon_exit") == 0 || strcmp(name, "exit") == 0) {
      lock_exit(recv);
      *dst = mutex ? *recv : nil_value();
    } else if (strcmp(name, "try_lock") == 0) {
      int free_now = lock_count(recv) == 0;
      if (free_now) lock_enter(recv);
      *dst = bool_value(free_now);
    } else if (strcmp(name, "try_enter") == 0 || strcmp(name, "mon_try_enter") == 0) {
      lock_enter(recv);
      *dst = bool_value(1);
    } else {
      /* locked?, owned? (the one thread owns any lock that is held), mon_locked? and mon_owned? */
      *dst = bool_value(lock_count(recv) > 0);
    }
    return;
  }
  if (strcmp(name, "to_set") == 0) {
    set_arity(argc, 0, 0);
    if (is_set(recv) && tag_of(blk) != MRBBC_BLK) {
      *dst = *recv;
      return;
    }
    if (!is_set(recv) && tag_of(recv) != MRBBC_ARY && tag_of(recv) != MRBBC_HASH && tag_of(recv) != MRBBC_RANGE)
      no_method(name, recv);
    mrbbc_gc_enter(&frame, r, 4);
    r[0] = *recv;
    set_new(&r[1], NULL);
    r[2] = r[0];  /* set_init's argument, after the new Set */
    set_init(&r[1], 1, 0, blk);
    *dst = r[1];
    mrbbc_gc_leave(&frame);
    return;
  }
  if (tag_of(recv) == MRBBC_ARY &&
      (strcmp(name, "union") == 0 || strcmp(name, "difference") == 0 || strcmp(name, "intersection") == 0)) {
    for (i = 1; i <= argc; i++) {
      if (tag_of(&argv[i]) != MRBBC_ARY) {
        char msg[160];
        snprintf(msg, sizeof msg, "no implicit conversion of %s into Array", type_text(&argv[i]));
        mrbbc_raise("TypeError", msg);
      }
    }
    ary_multi_op(dst, argv, argc,
                 name[0] == 'u' ? MRBBC_OP_OR : name[0] == 'd' ? MRBBC_OP_SUB : MRBBC_OP_AND);
    return;
  }
  if (!is_set(recv)) no_method(name, recv);
  if (strcmp(name, "add") == 0 || strcmp(name, "add?") == 0) {
    int added;
    set_arity(argc, 1, 1);
    set_check_mutable(recv);
    added = set_put(recv, &argv[1]);
    *dst = name[3] == '?' && !added ? nil_value() : *recv;
  } else if (strcmp(name, "delete?") == 0) {
    set_arity(argc, 1, 1);
    set_check_mutable(recv);
    *dst = set_drop(recv, &argv[1]) ? *recv : nil_value();
  } else if (strcmp(name, "subset?") == 0 || strcmp(name, "superset?") == 0 || strcmp(name, "proper_subset?") == 0 ||
             strcmp(name, "proper_superset?") == 0) {
    int super = strstr(name, "superset") != NULL, proper = name[0] == 'p';
    set_arity(argc, 1, 1);
    set_need_set(&argv[1]);
    *dst = bool_value(super ? set_subset(&argv[1], recv, proper) : set_subset(recv, &argv[1], proper));
  } else if (strcmp(name, "disjoint?") == 0 || strcmp(name, "intersect?") == 0) {
    int hit = 0;
    set_arity(argc, 1, 1);
    mrbbc_gc_enter(&frame, r, 4);
    r[0] = *recv;
    if (!is_set(&argv[1]) && tag_of(&argv[1]) != MRBBC_ARY) mrbbc_raise("ArgumentError", "value must be enumerable");
    set_enum_values(&r[1], &argv[1], 0, "value must be enumerable");
    for (i = 0; i < ary_of(&r[1])->len && !hit; i++) hit = set_member(&r[0], &ary_of(&r[1])->items[i]);
    *dst = bool_value(name[0] == 'd' ? !hit : hit);
    mrbbc_gc_leave(&frame);
  } else if (strcmp(name, "union") == 0 || strcmp(name, "intersection") == 0 || strcmp(name, "difference") == 0) {
    set_arity(argc, 1, 1);
    set_combine(dst, recv, &argv[1], name[0] == 'u' ? MRBBC_OP_OR : name[0] == 'i' ? MRBBC_OP_AND : MRBBC_OP_SUB);
  } else if (strcmp(name, "subtract") == 0) {
    set_arity(argc, 1, 1);
    set_check_mutable(recv);
    mrbbc_gc_enter(&frame, r, 4);
    r[0] = *recv;
    set_enum_values(&r[1], &argv[1], 0, "value must be enumerable");
    for (i = 0; i < ary_of(&r[1])->len; i++) set_drop(&r[0], &ary_of(&r[1])->items[i]);
    *dst = r[0];
    mrbbc_gc_leave(&frame);
  } else if (strcmp(name, "merge") == 0) {
    set_check_mutable(recv);
    for (i = 1; i <= argc; i++) set_merge_enum(recv, &argv[i], 0);
    *dst = *recv;
  } else if (strcmp(name, "clear") == 0) {
    set_arity(argc, 0, 0);
    set_check_mutable(recv);
    set_clear(recv);
    *dst = *recv;
  } else {
    no_method(name, recv);
  }
}

/* a Set receiver of a mutating Enumerable-like method (select!, filter!, keep_if, reject!, delete_if, map!): the method
 * runs on the elements' Array (fn's call), and the Set is made again from what remains; the value is the Set, or nil
 * for select!, filter! and reject! when nothing was removed */
static void set_mutate(MV *dst, const MV *set, const MV *blk, int kind, int nil_when_same) {
  MV r[4];
  MrbbcGCFrame frame;
  long before;
  set_check_mutable(set);
  mrbbc_gc_enter(&frame, r, 4);
  r[0] = *set;
  r[1] = *blk;
  set_elements(&r[2], &r[0]);
  before = ary_of(&r[2])->len;
  if (kind == 0) mrbbc_iter(&r[3], &r[2], &r[1], MRBBC_I_MAP_BANG);
  else if (kind == 1) mrbbc_iter(&r[3], &r[2], &r[1], MRBBC_I_REJECT_BANG);
  else if (kind == 2) mrbbc_core_more(&r[3], &r[2], &r[1], NULL, 0, MRBBC_CM_KEEP_IF);
  else mrbbc_blk_misc(&r[3], &r[2], &r[1], NULL, 0, MRBBC_B_DELETE_IF);
  set_replace_from(&r[0], &r[2]);
  *dst = nil_when_same && ary_of(&r[2])->len == before ? nil_value() : r[0];
  mrbbc_gc_leave(&frame);
}

#if MRBBC_SEPARATE_GEMS
/* ---- the gem parts' stand-ins ----
 * With MRBBC_SEPARATE_GEMS, a build without a gem leaves its object (mrbrt_gem_*.c) out of the link: these weak definitions
 * take the place of the functions the rest of the runtime calls in it. A predicate answers no (nothing is a Time class or a
 * Lazy); the others are reached only with a value of the gem's (a Complex, a Time), which nothing makes without the gem, or
 * through a class the lowering hides (mrbbc_gem_hide_const), so each raises NotImplementedError naming the gem. */
static void gem_absent(const char *gem) __attribute__((noreturn));
static void gem_absent(const char *gem) {
  char msg[120];
  snprintf(msg, sizeof msg, "%s is not in this build of the runtime", gem);
  mrbbc_raise("NotImplementedError", msg);
}
#define RT_ABSENT __attribute__((weak)) RT_SHARED
#define CPX_ABSENT gem_absent("mruby-complex")
#define TIME_ABSENT gem_absent("mruby-time")
RT_ABSENT void cpx_binop(int op, MV *dst, const MV *a, const MV *b) { (void)op, (void)dst, (void)a, (void)b; CPX_ABSENT; }
RT_ABSENT int cpx_send0(MV *dst, const MV *recv, int m) { (void)dst, (void)recv, (void)m; CPX_ABSENT; }
RT_ABSENT void cpx_format(Buf *b, const MV *v) { (void)b, (void)v; CPX_ABSENT; }
RT_ABSENT int cpx_eq(const MV *a, const MV *b) { (void)a, (void)b; CPX_ABSENT; }
RT_ABSENT void num_complex_send0(MV *dst, const MV *recv, int m) { (void)dst, (void)recv, (void)m; CPX_ABSENT; }
RT_ABSENT void cpx_class_new(MV *dst, const MV *recv, const MV *args, long nargs, int polar) {
  (void)dst, (void)recv, (void)args, (void)nargs, (void)polar;
  CPX_ABSENT;
}
RT_ABSENT int time_send_gem(MV *dst, const MV *argv, long argc, long kw, const char *name) {
  (void)dst, (void)argv, (void)argc, (void)kw, (void)name;
  return 0; /* mrbbc_time_send answers eql?, Process.clock_gettime and File::Stat#ctime without it */
}
RT_ABSENT int time_send0(MV *dst, const MV *recv, int m) { (void)dst, (void)recv, (void)m; TIME_ABSENT; }
RT_ABSENT void time_binop(int op, MV *dst, const MV *a, const MV *b) { (void)op, (void)dst, (void)a, (void)b; TIME_ABSENT; }
RT_ABSENT void time_inspect_buf(Buf *b, const struct MTime *t) { (void)b, (void)t; TIME_ABSENT; }
RT_ABSENT int time_eq_values(const MV *a, const MV *b) { (void)a, (void)b; TIME_ABSENT; }
RT_ABSENT int time_key_cmp(const MV *a, const MV *b) { (void)a, (void)b; TIME_ABSENT; }
RT_ABSENT uint64_t time_hash_code(const MV *v) { (void)v; TIME_ABSENT; }
RT_ABSENT void time_init(const MV *obj, long argc, long kw) { (void)obj, (void)argc, (void)kw; TIME_ABSENT; }
RT_ABSENT void time_alloc(MV *dst) { (void)dst; TIME_ABSENT; }
RT_ABSENT int time_class_p(const MV *v) { (void)v; return 0; }
RT_ABSENT int time_responds(const char *name) { (void)name; return 0; }
RT_ABSENT void time_floor_ceil(MV *dst, const MV *recv, int mode) { (void)dst, (void)recv, (void)mode; TIME_ABSENT; }
#if MRBBC_LIBUV
RT_ABSENT MV time_from_ns(int64_t sec, int32_t nsec) { (void)sec, (void)nsec; TIME_ABSENT; }
RT_ABSENT double time_arg_seconds(const MV *v) { (void)v; TIME_ABSENT; }
#endif
/* the entries the lowered code calls (mrbrt.h): each send site of a removed gem's method has a guard first
 * (mrbbc_gem_guard), whose NoMethodError comes before the call for every receiver the gem's builtin would serve */
__attribute__((weak)) void mrbbc_kernel_complex(MV *dst, MV *argv, long argc) { (void)dst, (void)argv, (void)argc; CPX_ABSENT; }
__attribute__((weak)) void mrbbc_random(MV *dst, const MV *recv, const MV *args, long nargs, const MV *key, const MV *val,
                                        int which) {
  (void)dst, (void)recv, (void)args, (void)nargs, (void)key, (void)val, (void)which;
  gem_absent("mruby-random");
}
RT_ABSENT void random_init(const MV *obj, long argc, long kw) { (void)obj, (void)argc, (void)kw; gem_absent("mruby-random"); }
RT_ABSENT int lazy_value(const MV *v) { (void)v; return 0; }
RT_ABSENT void lazy_force(MV *dst, const MV *lz, long limit, const MV *each_blk, int one) {
  (void)dst, (void)lz, (void)limit, (void)each_blk, (void)one;
  gem_absent("mruby-enum-lazy");
}
RT_ABSENT void lazy_add(MV *dst, const MV *lz, int op, const MV *val) { (void)dst, (void)lz, (void)op, (void)val; gem_absent("mruby-enum-lazy"); }
RT_ABSENT void lazy_of(MV *dst, const MV *recv) { (void)dst, (void)recv; gem_absent("mruby-enum-lazy"); }
#endif
