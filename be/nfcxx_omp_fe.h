/* nfcxx Path B: `#pragma omp` lines in the front end (scripts/setup-pathb.sh includes this in its copies of EDG's preproc.c,
   pragma.c and statements.c). With NFCXX_IR_OPENMP=1 in the environment (scripts/pathb-dump.rb --openmp) such a line is kept
   in the IL as an unrecognized pragma, its text macro-expanded, bound to the statement that follows it; be/nfcxx_omp.h lowers
   it. Without the variable every unknown pragma is ignored, as before. */
#ifndef NFCXX_OMP_FE_H
#define NFCXX_OMP_FE_H
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

inline int nfcxx_openmp_on(void)
{
  static int on = -1;
  if (on < 0) { const char *v = getenv("NFCXX_IR_OPENMP"); on = v != NULL && strcmp(v, "1") == 0; }
  return on;
}

/* Every `omp` line of the source, by its place: the text (file-scope directives are read from it), and whether
   the line got a statement. passed: the front end read past it without giving it one. That also happens when it looks
   ahead to tell a declaration from an expression, and the line is bound when the tokens are read again; only a line
   passed and never bound is lost, which be/nfcxx_omp.h reports. */
typedef struct nfcxx_omp_text {
  unsigned long seq, column;
  char *text;
  int passed, bound;
  int local;        /* local: a threadprivate in a function (its variables: the hidden statements T:ITEM) */
  int generic;      /* it stands before a template, or in one: each instance has it again (nfcxx_omp_varies) */
  struct nfcxx_omp_text *next;
  char *more;                      /* the texts that were here before: of the other directives of a macro */
} nfcxx_omp_text;

inline nfcxx_omp_text **nfcxx_omp_list(void)
{
  static nfcxx_omp_text *list;
  return &list;
}

inline nfcxx_omp_text *nfcxx_omp_note(unsigned long seq, unsigned long column, const char *text)
{
  nfcxx_omp_text **t = nfcxx_omp_list();
  size_t n = 0;
  for (; *t != NULL; t = &(*t)->next) if ((*t)->seq == seq && (*t)->column == column) return *t;
  *t = (nfcxx_omp_text *)calloc(1, sizeof **t);
  if (*t == NULL) abort();
  while (text != NULL && text[n] != '\0' && text[n] != '\n') n++;
  (*t)->text = (char *)calloc(1, n + 1);
  if ((*t)->text == NULL) abort();
  if (n > 0) memcpy((*t)->text, text, n);
  (*t)->seq = seq;
  (*t)->column = column;
  return *t;
}

/* OpenMP 6.0 writes a directive of two words with `_` too: `omp declare_reduction`. The rest reads it with spaces. */
inline void nfcxx_omp_spaced(const char *text)
{
  static const char *const names[] = { "declare_induction", "declare_mapper", "declare_reduction", "declare_simd", "declare_target", "declare_variant", "target_data", "target_enter_data",
    "target_exit_data", "target_update", "cancellation_point", NULL };
  char *p = (char *)text + strspn(text, " \t");
  int i;
  if (strncmp(p, "omp", 3) != 0) return;
  p += 3 + strspn(p + 3, " \t");
  if (strncmp(p, "begin", 5) == 0 && strchr(" \t", p[5]) != NULL) p += 5; else if (strncmp(p, "end", 3) == 0 && strchr(" \t", p[3]) != NULL) p += 3;
  p += strspn(p, " \t");
  for (i = 0; names[i] != NULL; i++) {
    size_t n = strlen(names[i]);
    if (strncmp(p, names[i], n) != 0 || p[n] == '_' || (p[n] >= '0' && p[n] <= '9') || (p[n] >= 'a' && p[n] <= 'z') || (p[n] >= 'A' && p[n] <= 'Z')) continue;
    for (; n > 0; n--, p++) if (*p == '_') *p = ' ';
    return;
  }
}

/* The text of a line, which its note has as it is written, once its macros are expanded. */
inline void nfcxx_omp_retext(unsigned long seq, unsigned long column, const char *text)
{
  nfcxx_omp_text *t = nfcxx_omp_note(seq, column, text);
  char *n = (char *)calloc(1, strlen(text) + 1);
  if (n == NULL) abort();
  strcpy(n, text);      /* the old one stays: it can be the text of another directive, as those of a macro are all at one place */
  if (strcmp(t->text, text) != 0) {
    char *all = (char *)calloc(1, strlen(t->text) + (t->more != NULL ? strlen(t->more) : 0) + 2);
    if (all == NULL) abort();
    strcpy(all, t->text);
    strcat(all, " ");
    if (t->more != NULL) strcat(all, t->more);
    t->more = all;
  }
  t->text = n;
}

/* Does an `omp` line have this word? */
inline int nfcxx_omp_names(const char *id, size_t len)
{
  nfcxx_omp_text *t;
  const char *p;
  int k;
  for (t = *nfcxx_omp_list(); t != NULL; t = t->next)
    for (k = 0; k < 2; k++)
    for (p = k == 0 ? t->text : t->more != NULL ? t->more : ""; *p != '\0';) {
      size_t n = strspn(p, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_");
      if (n == len && strncmp(p, id, n) == 0) return 1;
      p += n != 0 ? n : 1;
    }
  return 0;
}

/* `__has_attribute(omp::directive)`: ns and name are at identifiers in the text. C has them too, but says no, as gcc 13. */
inline int nfcxx_omp_has_attribute(const char *ns, const char *name, int c)
{
  size_t n = strspn(name, "abcdefghijklmnopqrstuvwxyz_"), k = ns != NULL ? strspn(ns, "abcdefghijklmnopqrstuvwxyz_") : 0;
  if (n > 4 && strncmp(name, "__", 2) == 0) { name += 2; n -= 4; }
  if (k == 7 && strncmp(ns, "__omp__", 7) == 0) { ns += 2; k = 3; }
  if (c || ns == NULL || !nfcxx_openmp_on() || k != 3 || strncmp(ns, "omp", 3) != 0) return 0;
  return (n == 9 && strncmp(name, "directive", 9) == 0) || (n == 8 && strncmp(name, "sequence", 8) == 0);
}

/* The variables that a `threadprivate` made thread_local. add: this is one. */
inline int nfcxx_omp_thread_marked(const void *var, int add)
{
  static const void **list;
  static size_t n, cap;
  size_t i;
  for (i = 0; i < n; i++) if (list[i] == var) return 1;
  if (!add) return 0;
  if (n == cap) {
    cap = 2 * cap + 16;
    list = (const void **)realloc((void *)list, cap * sizeof *list);
    if (list == NULL) abort();
  }
  list[n++] = var;
  return 1;
}

/* Has a class a constructor, destructor or copy operation of its own? add: 1 when it has one, 2 when a copy is
   more than its bytes, 4 for a destructor; -1: look it up (-1: not known). Recorded
   while its symbols are there: those made in a function are gone when the back end runs. */
inline int nfcxx_omp_class_marked(const void *type, int add)
{
  struct mark { const void *type; int cls; struct mark *next; };
  static struct mark *table[256];
  struct mark **m = &table[((size_t)type >> 4) % 256];
  for (; *m != NULL; m = &(*m)->next) if ((*m)->type == type) return (*m)->cls;
  if (add < 0) return -1;
  *m = (struct mark *)calloc(1, sizeof **m);
  if (*m == NULL) abort();
  (*m)->type = type;
  return (*m)->cls = add;
}

/* Statements that the front end puts before a construct for its clauses: `EXPR;`, scanned like the program's own code, so that
   names, templates, lambda captures and overloads mean what they do there. be/nfcxx_omp.h does not run them where they stand: it
   looks one up by its key when it lowers the clause. Keys (the text without spaces):
     S0:ITEM S1:ITEM   the addresses of the first and the last element of an array section in a reduction
     VN:ITEM           how many elements an array of variable length has (or the one that a reference means)
     DV:LINE           a call of the variant that the directive of this line names for the function (nfcxx_omp_name_variants)
     E:EXPR            the value of an expression in a clause, (long)(EXPR); I:EXPR: of an if or final, 0 or 1
     L:ITEM L!:ITEM    an item of the directive allocate whose alignment is set, or cannot be
     V:ITEM            the address of an item of a list; A:ITEM: of a depend clause; C:ITEM: of a thread_local variable in copyin
     dflt: copy: asgn: dtor:ITEM   a call of the helper that does this for the item's class (nfcxx_omp_prelude)
     implicit:NAMES    after a task: the local objects of classes that it may take copies of
     comb:OP:ITEM init:OP:ITEM     calls of the functions made from a `declare reduction` */
typedef struct nfcxx_omp_hidden {
  void *stmt;
  char *key;
  void *routine;                /* DV: the function whose variant it calls */
  struct nfcxx_omp_hidden *next;
} nfcxx_omp_hidden;

inline nfcxx_omp_hidden **nfcxx_omp_hiddens(void)
{
  static nfcxx_omp_hidden *list;
  return &list;
}

/* A function defined between `begin declare variant` and its end: it has the name fresh, and is a variant of the function base. */
typedef struct nfcxx_omp_pair { void *base, *to; struct nfcxx_omp_pair *next; } nfcxx_omp_pair;      /* an instance, and the variant's (NULL: none) */
typedef struct nfcxx_omp_between { char *base, *fresh, *match; int generic, special, friendly, len; unsigned long seq; nfcxx_omp_pair *pairs; struct nfcxx_omp_between *next; } nfcxx_omp_between;
inline nfcxx_omp_between **nfcxx_omp_betweens(void) { static nfcxx_omp_between *list; return &list; }

/* A `declare variant` that stands before a function (each instance of a template is one). settled: for an instance, its text with the
   conditions as numbers. to: the variant, when the front end has found it (nfcxx_omp_undefined_variants). */
typedef struct nfcxx_omp_varied { void *routine, *to; unsigned long seq; char *text, *settled; int done; struct nfcxx_omp_varied *next; } nfcxx_omp_varied;
inline nfcxx_omp_varied **nfcxx_omp_varieds(void) { static nfcxx_omp_varied *list; return &list; }
inline void nfcxx_omp_varies(void *routine, unsigned long seq, const char *text)
{
  nfcxx_omp_varied *x;
  size_t n = text != NULL ? strlen(text) : 0;
  nfcxx_omp_between *b;
  if (routine == NULL || text == NULL || strncmp(text, "omp", 3) != 0 || strstr(text, "variant") == NULL) return;
  for (b = *nfcxx_omp_betweens(); b != NULL; b = b->next) {      /* an explicit specialization between such lines (nfcxx_omp_between_lines) */
    const char *at = b->special ? strstr(text, b->fresh) : NULL;
    if (at == NULL || at[strlen(b->fresh)] != ')') continue;
    if (b->pairs == NULL && (b->pairs = (nfcxx_omp_pair *)calloc(1, sizeof *b->pairs)) == NULL) abort();
    b->pairs->base = routine;
    return;
  }
  for (x = *nfcxx_omp_varieds(); x != NULL; x = x->next) if (x->routine == routine && x->seq == seq) return;
  if ((x = (nfcxx_omp_varied *)calloc(1, sizeof *x)) == NULL || (x->text = (char *)calloc(1, n + 1)) == NULL) abort();
  memcpy(x->text, text, n);
  x->routine = routine;
  x->seq = seq;
  x->next = *nfcxx_omp_varieds();
  *nfcxx_omp_varieds() = x;
}

inline const char *nfcxx_omp_op_name(const char *op)
{
  static const char *const names[] = { "+", "add", "-", "sub", "*", "mul", "&", "and", "|", "or", "^", "xor", "&&", "land", "||", "lor", NULL };
  int i;
  if (strncmp(op, "operator", 8) == 0 && op[8] != '\0' && strchr("+-*&|^", op[8]) != NULL) op += 8;
  for (i = 0; names[i] != NULL; i += 2) if (strcmp(names[i], op) == 0) return names[i + 1];
  return op;
}

/* The operator that `N::operator+`, `operator+` or `N::min` names: `+`, `min`. Another name without its scope. */
inline const char *nfcxx_omp_op_plain(const char *op)
{
  const char *t = strrchr(op, ':');
  if (t != NULL) op = t + 1;
  return strncmp(op, "operator", 8) == 0 && op[8] != '\0' && strchr("+-*&|^", op[8]) != NULL ? op + 8 : op;
}
inline int nfcxx_omp_op_builtin(const char *op)
{
  op = nfcxx_omp_op_plain(op);
  return nfcxx_omp_op_name(op) != op || strcmp(op, "min") == 0 || strcmp(op, "max") == 0;
}

inline char *nfcxx_omp_cat(const char *first, ...);
inline char *nfcxx_omp_prelude(int c11)
{
  const char *nothrow = c11 ? "noexcept" : "throw()";
  return nfcxx_omp_cat("namespace __nfcxx_omp { template <int I> struct at { void *p; at(void *q) : p(q) {} }; } "
         "template <int I> void *operator new(__typeof__(sizeof 0), __nfcxx_omp::at<I> a) ", nothrow, " { return a.p; } "
         "template <int I> void operator delete(void *, __nfcxx_omp::at<I>) ", nothrow, " {} "
         "namespace __nfcxx_omp { "
         "typedef __typeof__(sizeof 0) sz; "
         "template <class T> void dflt(T *p) { ::new (at<0>((void *)p)) T; } "
         "template <class T, sz N> void dflt(T (*p)[N]) { for (sz i = 0; i < N; i++) dflt(&(*p)[i]); } "
         "template <class T, bool> struct from { typedef const T type; }; template <class T> struct from<T, false> { typedef T type; }; "      /* T(T &) alone */
         "template <class T> void copy(T *p, void *q) { ::new (at<0>((void *)p)) T(*(typename from<T, __is_constructible(T, const T &)>::type *)q); } "
         "template <class T, sz N> void copy(T (*p)[N], void *q) { for (sz i = 0; i < N; i++) copy(&(*p)[i], (void *)&(*(T (*)[N])q)[i]); } "
         "template <class T> void asgn(T *p, void *q) { *p = *(const T *)q; } "
         "template <class T, sz N> void asgn(T (*p)[N], void *q) { for (sz i = 0; i < N; i++) asgn(&(*p)[i], (void *)&(*(T (*)[N])q)[i]); } "
         "template <class T> void dtor(T *p) { p->~T(); } "
         "template <class T, sz N> void dtor(T (*p)[N]) { for (sz i = N; i > 0; i--) dtor(&(*p)[i - 1]); } "
         "template <class T> void make(void *p, T *) { ::new (at<0>(p)) T(); } "
         "template <class T> void cadd(T &a, T &b) { a = a + b; } template <class T> void cmul(T &a, T &b) { a = a * b; } "
         "template <class T> void cland(T &a, T &b) { a = a && b; } template <class T> void clor(T &a, T &b) { a = a || b; } "
         "template <class T> void cnum0(void *p, T &) { *(T *)p = 0; } template <class T> void cnum1(void *p, T &) { *(T *)p = 1; } "
         "template <class T> T &elem(T &x) { return x; } "
         "template <int I> long count(long d, long s, bool also) { return (s > 0 ? d < 0 : d > 0) ? 0 : also ? d / s + 1 : (d + s + (s > 0 ? -1 : 1)) / s; } "
         "template <class T> const T &same(const T &x) { return x; } template <class T> T *same(T *x) { return x; } "      /* (the second takes an array of variable length too) */
         "template <class T> T step(const T &b, long n) { T r(b); r += n; return r; } template <class T, sz N> T &elem(T (&x)[N]) { return x[0]; } "
         "template <class T, sz N, sz M> T &elem(T (&x)[N][M]) { return x[0][0]; } "
         "} ", c11 ? "namespace __nfcxx_omp {"
         " template <class T> auto beg(T &&x) -> decltype(x.begin()) { return x.begin(); } template <class T> auto fin(T &&x) -> decltype(x.end()) { return x.end(); }"
         " template <class T, sz N> T *beg(T (&x)[N]) { return x; } template <class T, sz N> T *fin(T (&x)[N]) { return x + N; } } " : "", (char *)NULL);
}

/* ---- text ---- */

typedef struct nfcxx_omp_str { char *s; size_t n, cap; } nfcxx_omp_str;
inline void nfcxx_omp_add(nfcxx_omp_str *b, const char *t, size_t n)
{
  if (b->n + n + 1 > b->cap) {
    b->cap = 2 * (b->n + n + 64);
    b->s = (char *)realloc(b->s, b->cap);
    if (b->s == NULL) abort();
  }
  memcpy(b->s + b->n, t, n);
  b->s[b->n += n] = '\0';
}
/* The strings up to a null pointer, one after the other. */
inline char *nfcxx_omp_cat(const char *first, ...)
{
  nfcxx_omp_str b = { NULL, 0, 0 };
  va_list ap;
  const char *t;
  nfcxx_omp_add(&b, "", 0);
  va_start(ap, first);
  for (t = first; t != NULL; t = va_arg(ap, const char *)) nfcxx_omp_add(&b, t, strlen(t));
  va_end(ap);
  return b.s;
}
inline char *nfcxx_omp_trim(const char *a, const char *b)
{
  char *r;
  while (a < b && strchr(" \t\n", *a) != NULL) a++;
  while (b > a && strchr(" \t\n", b[-1]) != NULL) b--;
  r = (char *)calloc(1, (size_t)(b - a) + 1);
  if (r == NULL) abort();
  if (b > a) memcpy(r, a, (size_t)(b - a));
  return r;
}
inline char *nfcxx_omp_key(const char *kind, const char *text)
{
  nfcxx_omp_str b = { NULL, 0, 0 };
  nfcxx_omp_add(&b, kind, strlen(kind));
  for (; *text != '\0'; text++) if (strchr(" \t\n", *text) == NULL) nfcxx_omp_add(&b, text, 1);
  return b.s;
}
/* The end of the text at p that comes before one of stop outside of brackets (and of a string). angle: < > are brackets. */
inline const char *nfcxx_omp_upto(const char *p, const char *stop, int angle)
{
  int depth = 0;
  for (; *p != '\0'; p++) {
    if (*p == '"' || *p == '\'') {
      char q = *p++;
      while (*p != '\0' && *p != q) p += *p == '\\' && p[1] != '\0' ? 2 : 1;
      if (*p == '\0') return p;
      continue;
    }
    if (depth == 0 && *p == ':' && p[1] == ':') { p++; continue; }
    if (depth == 0 && strchr(stop, *p) != NULL) return p;
    if (strchr("([{", *p) != NULL || (angle && *p == '<')) depth++;
    else if (strchr(")]}", *p) != NULL || (angle && *p == '>')) { if (depth-- == 0) return p; }
  }
  return p;
}
inline char *nfcxx_omp_word(const char **p)
{
  const char *a = *p + strspn(*p, " \t\n,"), *b = a;
  while ((*b >= 'a' && *b <= 'z') || (*b >= 'A' && *b <= 'Z') || (*b >= '0' && *b <= '9') || *b == '_') b++;
  *p = b;
  return nfcxx_omp_trim(a, b);
}

/* ---- declare reduction ---- */

/* One declared in a block is found only while the block's scope is open. C++: owner is the local struct with its functions. C: line is
   the directive, whose expressions are scanned where they are used (nfcxx_omp_block_reduction). */
typedef struct nfcxx_omp_op { char *name, *owner, *line; long scope, serial; struct nfcxx_omp_op *next; } nfcxx_omp_op;
/* `isa` of a selector: "|avx2|...|", the ones that the code is compiled for (nfcxx_omp_find_isas), or NULL before that is known. The
   lowering has those of the function (its `target` attribute) there while it looks for a variant; "?": they are not known. */
inline char *&nfcxx_omp_isas(void) { static char *isas; return isas; }
/* The names of gcc's -m options. Most have the macro __NAME__ (nfcxx_omp_isa_macro). */
inline const char *const *nfcxx_omp_isa_names(void)
{
  static const char *const names[] = { "mmx", "sse", "sse2", "sse3", "ssse3", "sse4.1", "sse4.2", "sse4a", "avx", "avx2", "fma", "fma4", "xop", "f16c", "popcnt", "abm", "lzcnt", "bmi",
    "bmi2", "tbm", "lwp", "aes", "vaes", "sha", "pclmul", "vpclmulqdq", "gfni", "avx512f", "avx512bw", "avx512cd", "avx512dq", "avx512vl", "avx512er", "avx512pf", "avx512ifma", "avx512vbmi",
    "avx512vbmi2", "avx512vnni", "avx512bitalg", "avx512vpopcntdq", "avx512bf16", "avx512fp16", "avx512vp2intersect", "avx5124vnniw", "avx5124fmaps", "avxvnni", "avxifma", "avxvnniint8",
    "avxneconvert", "cmpccxadd", "amx-tile", "amx-int8", "amx-bf16", "amx-fp16", "amx-complex", "raoint", "prefetchi", "kl", "widekl", "3dnow", "3dnowa", "adx", "rdrnd", "rdseed",
    "rdpid", "rtm", "hle", "movbe", "movdiri", "movdir64b", "fxsr", "xsave", "xsaveopt", "xsavec", "xsaves", "clflushopt", "clwb", "clzero", "cldemote", "crc32", "cx16", "enqcmd", "fsgsbase",
    "hreset", "mwait", "mwaitx", "pconfig", "pku", "prefetchwt1", "prfchw", "ptwrite", "sahf", "serialize", "sgx", "shstk", "tsxldtrk", "uintr", "waitpkg", "wbnoinvd", NULL };
  return names;
}
inline char *nfcxx_omp_isa_macro(const char *isa)
{
  static const char *const odd[] = { "3dnow", "__3dNOW__", "3dnowa", "__3dNOW_A__", "cx16", "__GCC_HAVE_SYNC_COMPARE_AND_SWAP_16", "sahf", "__LAHF_SAHF__", NULL };
  char *m = nfcxx_omp_cat("__", isa, "__", (char *)NULL), *c;
  int i;
  for (i = 0; odd[i] != NULL; i += 2) if (strcmp(odd[i], isa) == 0) return nfcxx_omp_cat(odd[i + 1], (char *)NULL);
  for (c = m; *c != '\0'; c++) *c = *c >= 'a' && *c <= 'z' ? (char)(*c - 'a' + 'A') : *c == '.' || *c == '-' ? '_' : *c;
  return m;
}

/* Does a `requires` line say this: `CLAUSE` or `CLAUSE(ARGUMENT)`? argument NULL: with any, or none. */
inline int nfcxx_omp_requires(const char *clause, const char *argument)
{
  nfcxx_omp_text *t;
  for (t = *nfcxx_omp_list(); t != NULL; t = t->next) {
    const char *p = t->text;
    if (strcmp(nfcxx_omp_word(&p), "omp") != 0 || strcmp(nfcxx_omp_word(&p), "requires") != 0) continue;
    for (;;) {
      char *w = nfcxx_omp_word(&p), *a = NULL;
      if (w[0] == '\0') break;
      if (p[strspn(p, " \t")] == '(') {
        p = strchr(p, '(') + 1;
        a = nfcxx_omp_trim(p, nfcxx_omp_upto(p, "", 0));
        p = nfcxx_omp_upto(p, "", 0);
        if (*p == ')') p++;
      }
      if (strcmp(w, clause) == 0 && (argument == NULL || (a != NULL && strcmp(a, argument) == 0))) return 1;
    }
  }
  return 0;
}

/* The constructs from the innermost `target` on, as "|target|parallel|for|": those before it are not around what runs in it. */
inline const char *nfcxx_omp_in_target(const char *constructs)
{
  const char *q;
  while ((q = strstr(constructs + 1, "|target|")) != NULL) constructs = q;
  return constructs;
}

/* A context selector (`set={trait(...), ...}, ...` in p) matches where this code runs: 1, 0, or -1 when that is not known when it is compiled.
   Everything runs on the host, with libgomp, as gcc's code, and what gcc has no match for has none here. traits: "|set/trait/property|..."
   of it; *score: as OpenMP counts it (the construct at place n from the innermost: 2^n; of N constructs, kind 2^N, arch 2^(N+1), isa 2^(N+2)).
   cond: evaluates a user condition (1, 0, -1), or NULL. constructs: "|parallel|for|", the constructs around the code from the outermost, or
   NULL when they are not known. dyn: NULL, or where the conditions that are known only when the program runs go, as one expression (NULL:
   there is none); the selector then matches when that holds. */
inline int nfcxx_omp_matches(const char *p, char **traits, long *score, int (*cond)(const char *), const char *constructs, char **dyn)
{
  int all = 1, around = 0;
  const char *c;
  if (dyn != NULL) *dyn = NULL;
  *traits = nfcxx_omp_cat("|", (char *)NULL);
  *score = 1;
  if (constructs != NULL) {
    constructs = nfcxx_omp_in_target(constructs);
    for (c = constructs + 1; *c != '\0'; c++) around += *c == '|';
    if (around > 50) around = 50;
  }
  while (*(p += strspn(p, " \t\n,")) != '\0') {
    char *set = nfcxx_omp_word(&p);
    const char *end;
    p += strspn(p, " \t\n");
    if (set[0] == '\0' || *p != '=') return -1;
    p += 1 + strspn(p + 1, " \t\n");
    if (*p != '{') return -1;
    end = nfcxx_omp_upto(++p, "", 0);
    if (*end != '}') return -1;
    while ((p += strspn(p, " \t\n,")) < end) {
      char *t = nfcxx_omp_word(&p), *prop = nfcxx_omp_cat("", (char *)NULL), *entry;
      int m = -1;
      if (t[0] == '\0') return -1;
      entry = nfcxx_omp_cat(set, "/", t, "/", (char *)NULL);
      p += strspn(p, " \t\n");
      if (*p == '(') {
        const char *a = p + 1, *b = nfcxx_omp_upto(a, "", 0), *q = a + strspn(a, " \t\n");
        if (*b != ')') return -1;
        p = b + 1;
        if (strncmp(q, "score", 5) == 0 && q[5 + strspn(q + 5, " \t\n")] == '(') {
          const char *e;
          char *n, *left;
          q = strchr(q, '(') + 1;
          e = nfcxx_omp_upto(q, "", 0);
          if (*e != ')') return -1;
          n = nfcxx_omp_trim(q, e);
          q = e + 1 + strspn(e + 1, " \t\n");
          if (*q == ':') {
            *score += strtol(n, &left, 0);
            if (left == n || left[strspn(left, "uUlL")] != '\0') return -1;
            *traits = nfcxx_omp_cat(*traits, entry, " score ", n, "|", (char *)NULL);
            a = q + 1;
          }
        }
        prop = nfcxx_omp_trim(a, b);
      }
      if (strcmp(set, "user") == 0 && strcmp(t, "condition") == 0) {
        m = strcmp(prop, "1") == 0 || strcmp(prop, "true") == 0 ? 1 : strcmp(prop, "0") == 0 || strcmp(prop, "false") == 0 ? 0 : cond != NULL ? cond(prop) : -1;
        if (m < 0 && dyn != NULL && prop[0] != '\0') {
          *dyn = *dyn != NULL ? nfcxx_omp_cat(*dyn, " && (", prop, ")", (char *)NULL) : nfcxx_omp_cat("(", prop, ")", (char *)NULL);
          m = 1;
        }
        *traits = nfcxx_omp_cat(*traits, entry, nfcxx_omp_key("", prop), "|", (char *)NULL);
      } else if (strcmp(set, "construct") == 0) {      /* the constructs named are around the code, in this order */
        const char *f;
        int n = 0;
        if (constructs == NULL || strstr("|target|teams|parallel|for|simd|dispatch|", nfcxx_omp_cat("|", t, "|", (char *)NULL)) == NULL) return -1;
        f = strstr(constructs, nfcxx_omp_cat("|", t, "|", (char *)NULL));
        m = f != NULL;
        if (f != NULL) {
          constructs = f + 1 + strlen(t);
          for (c = constructs + 1; *c != '\0'; c++) n += *c == '|';
          *score += 1L << (n < 50 ? n : 50);
        }
        *traits = nfcxx_omp_cat(*traits, entry, "|", (char *)NULL);
      } else {
        const char *q = prop, *e, *yes = NULL;
        int device = strcmp(set, "device") == 0, implementation = strcmp(set, "implementation") == 0;
        if (!device && !implementation) return -1;
        m = 0;      /* a trait that is not known, and an `extension`, has no match */
        if (device && strcmp(t, "kind") == 0) { yes = "|any|host|cpu|"; *score += 1L << around; }
        else if (device && strcmp(t, "arch") == 0) {
#if defined(__aarch64__)
          yes = "|aarch64|arm64|";
#else
          yes = "|x86|x86_64|";
#endif
          *score += 2L << around;
        } else if (device && strcmp(t, "isa") == 0) {
#if defined(__aarch64__)
          yes = "|";
#else
          yes = nfcxx_omp_isas();
          if (yes == NULL || yes[0] == '?') return -1;
#endif
          *score += 4L << around;
        } else if (device) return -1;
        else if (implementation && strcmp(t, "vendor") == 0) yes = "|gnu|";
        else if (implementation && strcmp(t, "atomic_default_mem_order") == 0)
          m = nfcxx_omp_requires(t, NULL) ? nfcxx_omp_requires(t, prop) : strcmp(prop, "relaxed") == 0;
        else if (implementation && strstr("|unified_address|unified_shared_memory|dynamic_allocators|reverse_offload|", nfcxx_omp_cat("|", t, "|", (char *)NULL)) != NULL)
          m = nfcxx_omp_requires(t, NULL);
        if (yes != NULL) m = 1;
        if (yes == NULL || *q == '\0') *traits = nfcxx_omp_cat(*traits, entry, nfcxx_omp_key("", prop), "|", (char *)NULL);
        if (yes != NULL && *q == '\0') return -1;
        for (; yes != NULL && *q != '\0'; q = *e == ',' ? e + 1 : e) {      /* all of the properties */
          char *w;
          e = nfcxx_omp_upto(q, ",", 0);
          w = nfcxx_omp_trim(q, e);
          if (w[0] == '"' && strlen(w) > 2) { w++; w[strlen(w) - 1] = '\0'; }
          *traits = nfcxx_omp_cat(*traits, entry, w, "|", (char *)NULL);
          if (strstr(yes, nfcxx_omp_cat("|", w, "|", (char *)NULL)) == NULL) m = 0;
          if (*e != ',' && *e != '\0') return -1;
        }
      }
      if (m < 0) return -1;
      all &= m;
    }
    p = end + 1;
  }
  return all;
}

/* Is the selector with these traits a part of the other one, which has more? It then counts less, whatever the scores. */
inline int nfcxx_omp_part_of(const char *traits, const char *other)
{
  const char *t = traits + 1, *e;
  int more;
  for (; (e = strchr(t, '|')) != NULL; t = e + 1) if (strstr(other, nfcxx_omp_cat("|", nfcxx_omp_trim(t, e), "|", (char *)NULL)) == NULL) return 0;
  for (more = 0, t = other + 1; (e = strchr(t, '|')) != NULL; t = e + 1) more |= strstr(traits, nfcxx_omp_cat("|", nfcxx_omp_trim(t, e), "|", (char *)NULL)) == NULL;
  return more;
}
/* Constructs that can be around code, in any order. */
#define nfcxx_omp_any_construct "|target|teams|parallel|for|simd|dispatch|teams|parallel|for|simd|dispatch|teams|parallel|for|simd|dispatch|teams|parallel|for|simd|dispatch|teams|parallel|for|simd|dispatch|"

/* The text of a `declare variant` line with its conditions and scores as numbers: value gives that of a constant expression. */
inline char *nfcxx_omp_settled(const char *text, long (*value)(const char *))
{
  static const char *const what[] = { "score", "condition", NULL };
  nfcxx_omp_str b = { NULL, 0, 0 };
  const char *p = strstr(text, "match");
  int i;
  if (p == NULL || (p = strchr(p, '(')) == NULL) return nfcxx_omp_cat(text, (char *)NULL);
  nfcxx_omp_add(&b, text, (size_t)(p - text));
  while (*p != '\0') {
    const char *q = p, *a, *z;
    char *w;
    if (*p == '"') { for (q = p + 1; *q != '\0' && *q != '"'; q++) if (*q == '\\' && q[1] != '\0') q++; if (*q != '\0') q++; nfcxx_omp_add(&b, p, (size_t)(q - p)); p = q; continue; }
    if (strchr(" \t\n,", *p) != NULL || (w = nfcxx_omp_word(&q))[0] == '\0') { nfcxx_omp_add(&b, p, 1); p++; continue; }
    for (i = 0; what[i] != NULL && strcmp(what[i], w) != 0; i++) ;
    a = q + strspn(q, " \t\n");
    if (what[i] == NULL || *a != '(' || *(z = nfcxx_omp_upto(a + 1, "", 0)) != ')') { nfcxx_omp_add(&b, p, (size_t)(q - p)); p = q; continue; }
    nfcxx_omp_add(&b, w, strlen(w));
    nfcxx_omp_add(&b, "(", 1);
    a++;
    if (i == 1) {      /* condition(score(N): EXPR) */
      const char *s = a, *f;
      char *sw = nfcxx_omp_word(&s);
      s += strspn(s, " \t\n");
      if (strcmp(sw, "score") == 0 && *s == '(' && *(f = nfcxx_omp_upto(s + 1, "", 0)) == ')' && f[1 + strspn(f + 1, " \t\n")] == ':') {
        char n[64];
        snprintf(n, sizeof n, "score(%ld): ", value(nfcxx_omp_trim(s + 1, f)));
        nfcxx_omp_add(&b, n, strlen(n));
        a = strchr(f, ':') + 1;
      }
    }
    {
      char *x = nfcxx_omp_trim(a, z), n[64];
      snprintf(n, sizeof n, "%ld)", i == 1 ? (long)(value(nfcxx_omp_cat("(", x, ") ? 1 : 0", (char *)NULL)) != 0) : value(x));
      nfcxx_omp_add(&b, n, strlen(n));
    }
    p = z + 1;
  }
  return b.s;
}

inline nfcxx_omp_op **nfcxx_omp_ops(void)
{
  static nfcxx_omp_op *list;
  return &list;
}
inline int nfcxx_omp_declared(const char *op)
{
  nfcxx_omp_op *o;
  const char *t = strrchr(op, ':');
  op = nfcxx_omp_op_name(t != NULL ? t + 1 : op);
  for (o = *nfcxx_omp_ops(); o != NULL; o = o->next) if (strcmp(o->name, op) == 0) return 1;
  return 0;
}

/* The parts of `omp declare reduction(OP : TYPES : COMBINER) initializer(INIT)`: 1 when the line is one. *init: NULL without one. */
inline int nfcxx_omp_reduction_parts(const char *p, char **op, char **types, char **comb, char **init)
{
  const char *q;
  char *w;
  *init = NULL;
  if (strcmp(nfcxx_omp_word(&p), "omp") != 0 || strcmp(nfcxx_omp_word(&p), "declare") != 0 || strcmp(nfcxx_omp_word(&p), "reduction") != 0) return 0;
  p += strspn(p, " \t");
  if (*p++ != '(') return 0;
  q = nfcxx_omp_upto(p, ":", 0); if (*q != ':') return 0;
  *op = nfcxx_omp_key(nfcxx_omp_op_name(nfcxx_omp_key("", nfcxx_omp_trim(p, q))), "");
  p = q + 1; q = nfcxx_omp_upto(p, ":", 1); if (*q != ':') return 0;
  *types = nfcxx_omp_trim(p, q);
  p = q + 1; q = nfcxx_omp_upto(p, "", 0); if (*q != ')') return 0;
  *comb = nfcxx_omp_trim(p, q);
  p = q + 1;
  w = nfcxx_omp_word(&p);
  if (strcmp(w, "initializer") == 0) {
    p += strspn(p, " \t");
    if (*p++ != '(') return 0;
    q = nfcxx_omp_upto(p, "", 0); if (*q != ')') return 0;
    *init = nfcxx_omp_trim(p, q);
  } else if (w[0] != '\0') return 0;
  return 1;
}
/* Is INIT `omp_priv = ...`, `omp_priv(...)` or `omp_priv{...}`, and not a call? */
inline int nfcxx_omp_init_assigns(const char *init)
{
  const char *p;
  if (init == NULL || strncmp(init, "omp_priv", 8) != 0) return 0;
  p = init + 8 + strspn(init + 8, " \t");
  return *p != '\0' && strchr("=({", *p) != NULL;
}
inline nfcxx_omp_op *nfcxx_omp_new_op(char *name, char *owner, const char *line, long scope)
{
  nfcxx_omp_op *o = (nfcxx_omp_op *)calloc(1, sizeof *o);
  if (o == NULL) abort();
  o->name = name;
  o->owner = owner;
  o->line = nfcxx_omp_cat(line, (char *)NULL);
  o->scope = scope;
  o->next = *nfcxx_omp_ops();
  *nfcxx_omp_ops() = o;
  return o;
}

/* text with each word `word` made to: what the directive calls omp_priv is the object itself, whose address the program may keep. */
inline char *nfcxx_omp_renamed(const char *text, const char *word, const char *to)
{
  nfcxx_omp_str b = { NULL, 0, 0 };
  size_t n = strlen(word);
  const char *p = text != NULL ? text : "";
  nfcxx_omp_add(&b, "", 0);
  while (*p != '\0') {
    const char *a = p;
    if (*p == '"' || *p == '\'') {
      for (p++; *p != '\0' && *p != *a; p++) if (*p == '\\' && p[1] != '\0') p++;
      if (*p != '\0') p++;
    } else if (*p == '_' || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9')) {
      while (*p == '_' || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9')) p++;
      if ((size_t)(p - a) == n && strncmp(a, word, n) == 0) { nfcxx_omp_add(&b, to, strlen(to)); continue; }
    } else p++;
    nfcxx_omp_add(&b, a, (size_t)(p - a));
  }
  return b.s;
}
/* C++: what follows omp_priv in `omp_priv = X`, `omp_priv(X)` or `omp_priv{X}`, as the initializer of a new-expression. */
inline char *nfcxx_omp_cxx_init(const char *init)
{
  const char *p = strstr(init, "omp_priv");
  p = p != NULL ? p + 8 + strspn(p + 8, " \t") : "()";
  if (*p != '=') return nfcxx_omp_cat(p, (char *)NULL);
  p += 1 + strspn(p + 1, " \t");
  return *p == '{' ? nfcxx_omp_cat(p, (char *)NULL) : nfcxx_omp_cat("(", p, ")", (char *)NULL);
}
/* C: the initializer of a reduction as statements over the pointers p, and q to the original. type: of the object. */
inline char *nfcxx_omp_c_init(const char *init, const char *type, const char *p, const char *q)
{
  char *at = nfcxx_omp_cat("(*", p, ")", (char *)NULL), *orig = nfcxx_omp_cat("(*", q, ")", (char *)NULL), *t;
  if (init == NULL) return nfcxx_omp_cat("__builtin_memset(", p, ", 0, sizeof ", at, ");", (char *)NULL);
  if (nfcxx_omp_init_assigns(init)) {
    const char *e = strchr(init, '=');
    e = e != NULL ? e + 1 + strspn(e + 1, " \t") : "0";
    t = nfcxx_omp_renamed(nfcxx_omp_renamed(e, "omp_priv", at), "omp_orig", orig);
    return *e == '{' ? nfcxx_omp_cat("{ __typeof__(", type, ") __init = ", t, "; ", at, " = __init; }", (char *)NULL) : nfcxx_omp_cat(at, " = ", t, ";", (char *)NULL);
  }
  t = nfcxx_omp_renamed(nfcxx_omp_renamed(init, "omp_priv", at), "omp_orig", orig);
  return nfcxx_omp_cat("__builtin_memset(", p, ", 0, sizeof ", at, "); (void)(", t, ");", (char *)NULL);
}

/* `omp declare reduction(OP : TYPE, ... : COMBINER) initializer(...)` as functions of the program: the text of
   __nfcxx_omp_comb_OP(omp_out, omp_in) and __nfcxx_omp_init_OP(new object, omp_orig) for each type; or NULL for another line. In C, which
   has no overloads, the names end in a number, and be/nfcxx_omp.h finds the one for a type by its parameter. In C one without an
   initializer has no init function (the lowering clears the object), and in C++ outside of a class (outside) a template makes the object:
   the type may be complete only later. C++: __nfcxx_omp_part_OP(omp_priv, omp_orig) is the initializer for a part of an object
   that is made already, a base of its class (nfcxx_omp_base_reduction); there is none for `omp_priv = X`. */
inline char *nfcxx_omp_reduction_text(const char *line, int c, int outside)
{
  static int serial;
  const char *q, *t;
  char *op, *types, *comb, *init, *out = nfcxx_omp_cat("", (char *)NULL);
  if (!nfcxx_omp_reduction_parts(line, &op, &types, &comb, &init)) return NULL;
  for (t = types; *t != '\0'; t = *q == ',' ? q + 1 : q) {
    char num[32] = "", *type, *set;
    int assign = nfcxx_omp_init_assigns(init);
    q = nfcxx_omp_upto(t, ",", 1);
    type = nfcxx_omp_trim(t, q);
    if (c) sprintf(num, "__%d", serial++);
    if (c) {
      char *cc = nfcxx_omp_renamed(nfcxx_omp_renamed(comb, "omp_out", "(*__p)"), "omp_in", "(*__q)");
      out = nfcxx_omp_cat(out, "static __attribute__((used)) void __nfcxx_omp_comb_", op, num, "(__typeof__(", type, ") *__p, __typeof__(", type,
                          ") *__q) { (void)(", cc, "); (void)__p; (void)__q; }\n", (char *)NULL);
      if (init != NULL)
        out = nfcxx_omp_cat(out, "static __attribute__((used)) void __nfcxx_omp_init_", op, num, "(__typeof__(", type, ") *__p, __typeof__(", type,
                          ") *__q) { ", nfcxx_omp_c_init(init, type, "__p", "__q"), " (void)__q; }\n", (char *)NULL);
    } else {
      set = assign ? nfcxx_omp_cat("__nfcxx_omp_type &omp_priv = *(__nfcxx_omp_type *)__p; (void)omp_priv; ::new (::__nfcxx_omp::at<0>(__p)) __nfcxx_omp_type", nfcxx_omp_cxx_init(init), ";", (char *)NULL)
            : init != NULL ? nfcxx_omp_cat("::new (::__nfcxx_omp::at<0>(__p)) __nfcxx_omp_type; __nfcxx_omp_type &omp_priv = *(__nfcxx_omp_type *)__p; (void)(", init, ");", (char *)NULL)
            : nfcxx_omp_cat(outside ? "::__nfcxx_omp::make(__p, (__nfcxx_omp_type *)0);" : "::new (::__nfcxx_omp::at<0>(__p)) __nfcxx_omp_type();", (char *)NULL);
      out = nfcxx_omp_cat(out, "static inline __attribute__((unused)) void __nfcxx_omp_comb_", op, "(", type, " &omp_out, ", type, " &omp_in) { (void)omp_in; (void)(", comb, "); }\n",
                          "static inline __attribute__((unused)) void __nfcxx_omp_init_", op, "(void *__p, ", type, " &omp_orig) { typedef ", type, " __nfcxx_omp_type; (void)omp_orig; ", set, " }\n",
                          (char *)NULL);
      if (!assign) out = nfcxx_omp_cat(out, "static inline __attribute__((unused)) void __nfcxx_omp_part_", op, "(", type, " &omp_priv, ", type, " &omp_orig) { (void)omp_priv; (void)omp_orig; (void)(",
                                       init != NULL ? init : "0", "); }\n", (char *)NULL);
    }
  }
  return out;
}

/* The parts of `omp declare induction(ID : TYPES) inductor(E) collector(E)`: 1 when the line is one. */
inline int nfcxx_omp_induction_parts(const char *p, char **op, char **types, char **inductor, char **collector)
{
  const char *q;
  char *w;
  *inductor = *collector = NULL;
  if (strcmp(nfcxx_omp_word(&p), "omp") != 0) return 0;
  if (strcmp(nfcxx_omp_word(&p), "declare") != 0 || strcmp(nfcxx_omp_word(&p), "induction") != 0) return 0;
  p += strspn(p, " \t");
  if (*p++ != '(') return 0;
  q = nfcxx_omp_upto(p, ":", 0); if (*q != ':') return 0;
  *op = nfcxx_omp_cat("ind_", nfcxx_omp_op_name(nfcxx_omp_key("", nfcxx_omp_trim(p, q))), (char *)NULL);
  p = q + 1; q = nfcxx_omp_upto(p, "", 0); if (*q != ')') return 0;
  *types = nfcxx_omp_trim(p, q);
  for (p = q + 1; (w = nfcxx_omp_word(&p))[0] != '\0'; p = q + 1) {
    char **to = strcmp(w, "inductor") == 0 ? inductor : strcmp(w, "collector") == 0 ? collector : NULL;
    p += strspn(p, " \t");
    if (to == NULL || *to != NULL || *p++ != '(') return 0;
    q = nfcxx_omp_upto(p, "", 0); if (*q != ')') return 0;
    *to = nfcxx_omp_trim(p, q);
  }
  return *inductor != NULL && *collector != NULL;
}
/* The types of the variable and of the step in the next item of a `declare induction`, `T` or `(T, S)`; the text after it. */
inline const char *nfcxx_omp_induction_types(const char *t, char **var, char **step)
{
  const char *q = nfcxx_omp_upto(t, ",", 1), *c;
  *var = *step = nfcxx_omp_trim(t, q);
  if ((*var)[0] == '(' && *(c = nfcxx_omp_upto(*var + 1, ",", 1)) == ',') {
    const char *e = nfcxx_omp_upto(c + 1, "", 1);
    *step = nfcxx_omp_trim(c + 1, e);
    *var = nfcxx_omp_trim(*var + 1, c);
  }
  return *q == ',' ? q + 1 : q;
}
/* `omp declare induction(...)` as functions of the program, or NULL for another line. For each type, __nfcxx_omp_ind_ID(x, s, i) makes x, which
   has the value from before the loop, what it is at the start of iteration i: the inductor with the collector's step. C has no overloads: the
   names end in the number *serial and up (nfcxx_omp_induction_call). */
inline char *nfcxx_omp_induction_text(const char *line, int c, long *serial)
{
  static long next;
  char *op, *types, *inductor, *collector, *out = nfcxx_omp_cat("", (char *)NULL), *var, *step;
  const char *t;
  if (!nfcxx_omp_induction_parts(line, &op, &types, &inductor, &collector)) return NULL;
  *serial = next;
  for (t = types; *t != '\0'; ) {
    char num[32] = "";
    t = nfcxx_omp_induction_types(t, &var, &step);
    if (c) sprintf(num, "__%ld", next++);
    if (c)
      out = nfcxx_omp_cat(out, "static __attribute__((used)) void __nfcxx_omp_", op, num, "(__typeof__(", var, ") *__v, __typeof__(", step, ") __s, long omp_idx) { __typeof__(", step,
                          ") omp_step = (", nfcxx_omp_renamed(collector, "omp_step", "__s"), "); (void)omp_idx; (void)omp_step; (void)(", nfcxx_omp_renamed(inductor, "omp_var", "(*__v)"), "); } ", (char *)NULL);
    else
      out = nfcxx_omp_cat(out, "static inline __attribute__((unused)) ", step, " __nfcxx_omp_col_", op, "(", var, " *, ", step, " omp_step, long omp_idx) { (void)omp_idx; return (", collector, "); } ",
                          "static inline __attribute__((unused)) void __nfcxx_omp_", op, "(", var, " &omp_var, ", step, " __s, long omp_idx) { ", step, " omp_step(__nfcxx_omp_col_", op, "((", var,
                          " *)0, __s, omp_idx)); (void)omp_step; (void)(", inductor, "); } ", (char *)NULL);
  }
  return out;
}
#endif

#if defined(NFCXX_OMP_CLASSES) || defined(NFCXX_OMP_STATEMENTS)
BEGIN_EDG_NAMESPACE
static void nfcxx_omp_mark_class(a_type_ptr t)
{
  int copy = !is_trivially_copyable_type(t);
  (void)nfcxx_omp_class_marked(t, (copy || type_has_nontrivial_default_constructor(t) ? 1 : 0) | (copy ? 2 : 0) | (type_has_nontrivial_destructor(t) ? 4 : 0));
}
END_EDG_NAMESPACE
#endif

#if defined(NFCXX_OMP_PRAGMAS) || defined(NFCXX_OMP_STATEMENTS)
BEGIN_EDG_NAMESPACE
/* `omp error` that is not at(execution): a message now */
static int nfcxx_omp_error(const char *p, a_source_position *pos)
{
  const char *a;
  char *msg;
  if (strcmp(nfcxx_omp_word(&p), "omp") != 0 || strcmp(nfcxx_omp_word(&p), "error") != 0 || strstr(nfcxx_omp_key("", p), "at(execution)") != NULL) return 0;
  a = strstr(p, "message");
  msg = a != NULL && (a = strchr(a, '(')) != NULL ? nfcxx_omp_trim(a + 1, nfcxx_omp_upto(a + 1, "", 0)) : nfcxx_omp_cat("", (char *)NULL);
  msg = nfcxx_omp_cat("omp error", msg[0] != '\0' ? ": " : "", msg, (char *)NULL);
  if (strstr(nfcxx_omp_key("", p), "severity(warning)") != NULL) pos_st_warning(ec_warning_directive, pos, msg);
  else pos_st_error(ec_error_directive, pos, msg);
  return 1;
}
END_EDG_NAMESPACE
#endif

#if defined(NFCXX_OMP_CLASSES) || defined(NFCXX_OMP_LISTS)
BEGIN_EDG_NAMESPACE
void nfcxx_omp_at_end(void);
END_EDG_NAMESPACE
#endif

#ifdef NFCXX_OMP_LEXER
BEGIN_EDG_NAMESPACE
/* `[[omp::directive(D)]]` and `[[omp::sequence(directive(D), ...)]]` are `#pragma omp D` before the token that follows. get_token comes here
   with the first `[` that it read from the source, so that whatever looks ahead or keeps tokens has the pragmas on the token, as for a
   #pragma. The other attributes of the list stay. `declare simd` has nothing to do here, and may stand after a declarator, where no
   pragma can. */
typedef struct nfcxx_omp_spelled { char *text; a_source_position pos; int keep; } nfcxx_omp_spelled;

static int nfcxx_omp_is_name(const char *t, const char *name) { return strcmp(t, name) == 0 || strcmp(t, nfcxx_omp_cat("__", name, "__", (char *)NULL)) == 0; }
/* t[a, b): `directive(...)`, `sequence(...)` or `decl(...)`, with or without `omp::`. 1 when it is one of them. */
static int nfcxx_omp_attribute(nfcxx_omp_spelled *t, int a, int b, int bare, a_pending_pragma_list *out)
{
  int i, depth, from;
  char *text;
  if (b - a > 2 && nfcxx_omp_is_name(t[a].text, "omp") && strcmp(t[a + 1].text, "::") == 0) a += 2;
  else if (!bare) return 0;
  if (b - a < 3 || strcmp(t[a + 1].text, "(") != 0 || strcmp(t[b - 1].text, ")") != 0) return 0;
  if (nfcxx_omp_is_name(t[a].text, "sequence")) {
    for (depth = 0, from = i = a + 2; i < b; i++) {
      if (i == b - 1 || (depth == 0 && strcmp(t[i].text, ",") == 0)) { if (i > from && !nfcxx_omp_attribute(t, from, i, 1, out)) return 0; from = i + 1; }
      else if (strcmp(t[i].text, "(") == 0) depth++;
      else if (strcmp(t[i].text, ")") == 0) depth--;
    }
    return 1;
  }
  if (!nfcxx_omp_is_name(t[a].text, "directive")) return 0;
  text = nfcxx_omp_cat("omp", (char *)NULL);
  for (depth = 0, i = a + 2; i < b - 1; i++) {      /* a comma between clauses is not needed */
    if (strcmp(t[i].text, "(") == 0) depth++;
    else if (strcmp(t[i].text, ")") == 0) depth--;
    else if (depth == 0 && strcmp(t[i].text, ",") == 0) continue;
    text = nfcxx_omp_cat(text, " ", t[i].text, (char *)NULL);
  }
  nfcxx_omp_spaced(text);
  if (strcmp(text, "omp declare simd") == 0 || strncmp(text, "omp declare simd ", 17) == 0) return 1;
  {
    a_shared_pending_pragma ppp(pragma_description_for_pragma_kind[(int)pk_unrecognized]);
    ppp->id_position = ppp->pragma_position = t[a].pos;
    ppp->is_function_style_pragma = TRUE;
    ppp->pragma_text = copy_string_to_region(file_scope_region_number, text);
    nfcxx_omp_retext(t[a].pos.seq, t[a].pos.column, text);
    out->push_back(ppp);
  }
  return 1;
}

/* The spelling of the token just read. get_token has looked beyond a string for more of it. */
static char *nfcxx_omp_spelling(void)
{
  nfcxx_omp_str b = { NULL, 0, 0 };
  a_const_char *p, *end;
  if (curr_token == tok_rparen || curr_token == tok_comma || curr_token == tok_lbracket || curr_token == tok_rbracket)      /* so the one after a string was read already */
    return nfcxx_omp_cat(curr_token == tok_rparen ? ")" : curr_token == tok_comma ? "," : curr_token == tok_lbracket ? "[" : "]", (char *)NULL);
  if (curr_token == tok_identifier && locator_for_curr_id.symbol_header != NULL)
    return nfcxx_omp_trim(locator_for_curr_id.symbol_header->identifier, locator_for_curr_id.symbol_header->identifier + locator_for_curr_id.symbol_header->identifier_length);
  if (curr_token != tok_string_literal || const_for_curr_token.kind != (a_constant_repr_kind)ck_string) return nfcxx_omp_trim(start_of_curr_token, start_of_curr_token + len_of_curr_token);
  p = const_for_curr_token.variant.string.value;
  end = p + const_for_curr_token.variant.string.length - 1;
  nfcxx_omp_add(&b, "\"", 1);
  for (; p < end; p++) {
    char c[8];
    if (*p < ' ' || *p == '"' || *p == '\\' || *p > '~') sprintf(c, "\\%03o", (unsigned)(unsigned char)*p); else { c[0] = *p; c[1] = '\0'; }
    nfcxx_omp_add(&b, c, strlen(c));
  }
  nfcxx_omp_add(&b, "\"", 1);
  return b.s;
}

static int nfcxx_omp_attributes_busy;
static a_token_kind nfcxx_omp_attributes(void)
{
  static nfcxx_omp_spelled *t;
  static int cap;
  a_token_cache seen;
  a_pending_pragma_list before(*curr_token_pragmas), made;
  a_boolean was_caching = caching_tokens;
  int n = 0, depth = 0, bare = 0, from, i, omp = 0;
  int left = 0;      /* attributes that are not OpenMP's: their tokens stay */
  nfcxx_omp_attributes_busy = 1;
  caching_tokens = TRUE;
  cache_curr_token(&seen);
  if (get_token() == tok_lbracket) {
    for (;;) {      /* up to the `]` of the list */
      cache_curr_token(&seen);
      if (get_token() == tok_end_of_source || (depth == 0 && curr_token == tok_rbracket)) break;
      if (n == cap) { cap = 2 * cap + 64; if ((t = (nfcxx_omp_spelled *)realloc((void *)t, (size_t)cap * sizeof *t)) == NULL) abort(); }
      t[n].text = nfcxx_omp_spelling();
      t[n].pos = pos_curr_token;
      t[n].keep = 0;
      if (curr_token == tok_lparen || curr_token == tok_lbracket || curr_token == tok_lbrace) depth++;
      else if (curr_token == tok_rparen || curr_token == tok_rbracket || curr_token == tok_rbrace) depth--;
      if (n > 0 && nfcxx_omp_is_name(t[n - 1].text, "omp"))
        omp |= n > 1 && curr_token == tok_colon && strcmp(t[n - 2].text, "using") == 0 ? bare = 1 : depth == 0 && curr_token == tok_colon_colon;
      n++;
    }
    if (omp) {
      cache_curr_token(&seen);
      omp = curr_token == tok_rbracket && get_token() == tok_rbracket;
    }
  }
  if (!omp) {      /* (rescan_cached_tokens keeps the current token) */
    rescan_cached_tokens(&seen);
    caching_tokens = was_caching;
    nfcxx_omp_attributes_busy = 0;
    return curr_token;
  }
  from = bare ? 3 : 0;      /* using omp : */
  for (depth = 0, i = from; i <= n; i++) {
    if (i == n || (depth == 0 && strcmp(t[i].text, ",") == 0)) {
      if (i > from && !nfcxx_omp_attribute(t, from, i, bare, &made)) {
        int k = !bare ? from + 2 : from;
        if ((bare || (nfcxx_omp_is_name(t[from].text, "omp") && i > from + 2)) && (nfcxx_omp_is_name(t[k].text, "directive") || nfcxx_omp_is_name(t[k].text, "sequence")))
          pos_error(ec_exp_lparen, &t[k].pos);      /* no list of directives */
        for (k = from - (left > 0); k < i; k++) t[k].keep = 1;      /* with the comma before it */
        left++;
      }
      from = i + 1;
    } else if (strcmp(t[i].text, "(") == 0 || strcmp(t[i].text, "[") == 0 || strcmp(t[i].text, "{") == 0) depth++;
    else if (strcmp(t[i].text, ")") == 0 || strcmp(t[i].text, "]") == 0 || strcmp(t[i].text, "}") == 0) depth--;
  }
  if (left > 0) cache_curr_token(&seen);
  nfcxx_omp_attributes_busy = 0;
  (void)get_token();      /* what follows, with the pragmas of its own: another list of attributes is read here */
  if (left == 0 && curr_token == tok_semicolon && curr_token_pragmas->is_empty() && !made.is_empty() && !was_caching &&
      (scope_stack_top().kind == (a_scope_kind)sck_file || scope_stack_top().kind == (a_scope_kind)sck_namespace || scope_stack_top().kind == (a_scope_kind)sck_class_struct_union))
    (void)get_token();      /* `[[omp::directive(threadprivate(x))]];` between declarations */
  if (left > 0) {
    a_token_cache kept;
    rescan_cached_tokens(&seen);
    for (i = -2; i < n + 2; i++) {      /* `[[`, the list, `]]` */
      if (i < 0 || i >= n || t[i].keep || (bare && i < 3)) cache_curr_token(&kept);
      (void)get_token();
    }
    rescan_cached_tokens(&kept);
  }
  caching_tokens = was_caching;
  {
    a_pending_pragma_list all(before);
    for (a_shared_pending_pragma &spp : made) all.push_back(spp);
    for (a_shared_pending_pragma &spp : *curr_token_pragmas) all.push_back(spp);
    curr_token_pragmas->clear();
    if (!all.is_empty()) add_to_curr_token_pragma_list(all);
    any_initial_get_token_tests_needed = TRUE;
  }
  return curr_token;
}
END_EDG_NAMESPACE
#endif

#if defined(NFCXX_OMP_STATEMENTS) || defined(NFCXX_OMP_PRAGMAS)
BEGIN_EDG_NAMESPACE
static int nfcxx_omp_in(const char *w, const char *list) { return w[0] != '\0' && strstr(list, nfcxx_omp_cat("|", w, "|", (char *)NULL)) != NULL; }

/* Is p a directive that has a statement? A declaration is none in C: such a line before one is lost (be/nfcxx_omp.h refuses it). */
static int nfcxx_omp_has_statement(const char *p)
{
  const char *q;
  char *w;
  if (p == NULL || strcmp(nfcxx_omp_word(&p), "omp") != 0) return 0;
  w = nfcxx_omp_word(&p);
  q = p;
  if (strcmp(w, "ordered") == 0) return strstr(p, "depend") == NULL && strstr(p, "doacross") == NULL;
  if (strcmp(w, "target") == 0) return !nfcxx_omp_in(nfcxx_omp_word(&q), "|update|enter|exit|");
  return nfcxx_omp_in(w, "|parallel|for|simd|task|taskloop|sections|section|single|master|masked|critical|atomic|taskgroup|teams|distribute|loop|scope|tile|unroll|stripe|"
                         "reverse|interchange|fuse|split|taskgraph|assume|scan|dispatch|");
}
END_EDG_NAMESPACE
#endif

#if defined(NFCXX_OMP_STATEMENTS) || defined(NFCXX_OMP_TEMPLATES)
BEGIN_EDG_NAMESPACE
/* An explicit specialization has the pragmas of its template too, but not its variants, as with gcc: is x one of them? */
static int nfcxx_omp_inherited(nfcxx_omp_varied *x)
{
  nfcxx_omp_varied *y;
  a_symbol_ptr sym = symbol_for((a_routine_ptr)x->routine);
  a_template_instance_ptr tip = sym != NULL && is_simple_function_symbol(sym) ? sym->variant.routine.instance_ptr : NULL;
  if (!((a_routine_ptr)x->routine)->is_specialized) return 0;
  if (tip != NULL && tip->template_sym != NULL && symbol_is(tip->template_sym, sk_function_template) && tip->template_sym->variant.template_info->pragmas_bound_to_template != NULL)
    for (a_shared_pending_pragma &spp : *tip->template_sym->variant.template_info->pragmas_bound_to_template) if (spp->id_position.seq == x->seq) return 1;
  for (y = *nfcxx_omp_varieds(); y != NULL; y = y->next)
    if (y != x && y->seq == x->seq && ((a_routine_ptr)y->routine)->is_prototype_instantiation) return 1;
  return 0;
}
END_EDG_NAMESPACE
#endif

#if defined(NFCXX_OMP_PRAGMAS) || defined(NFCXX_OMP_TEMPLATES)
BEGIN_EDG_NAMESPACE
/* The value of a constant expression, where no statement can stand. */
static long nfcxx_omp_file_number(const char *text)
{
  a_constant c;
  a_boolean over = FALSE;
  if (text[strspn(text, "0123456789")] == '\0') return strtol(text, NULL, 0);
  insert_string_into_token_stream(nfcxx_omp_cat("(long)(", text, ") __nfcxx_omp_end", (char *)NULL), /*insert_after=*/FALSE, /*p_expand_macros=*/FALSE, /*suspend_caching=*/TRUE, pos_curr_token);
  clear_constant(&c, (a_constant_repr_kind)ck_error);
  scan_integral_constant_expression(&c);
  while (curr_token != tok_end_of_source && (curr_token != tok_identifier || strcmp(locator_for_curr_id.symbol_header->identifier, "__nfcxx_omp_end") != 0)) (void)get_token();
  if (curr_token != tok_end_of_source) (void)get_token();
  return c.kind == (a_constant_repr_kind)ck_integer ? (long)value_of_integer_constant(&c, &over) : 0;
}
END_EDG_NAMESPACE
#endif

#if defined(NFCXX_OMP_PRAGMAS) || defined(NFCXX_OMP_WRAPUP)
/* The instruction sets of the unit, from the macros of its -m options: where a `declare variant` is read, else at the end of the unit
   (for its vector helpers, ir_vh_unit_target). */
BEGIN_EDG_NAMESPACE
static void nfcxx_omp_find_isas(void)
{
  const char *const *n;
  char *isas = nfcxx_omp_cat("|", (char *)NULL);
  if (nfcxx_omp_isas() != NULL) return;
  for (n = nfcxx_omp_isa_names(); *n != NULL; n++) {
    a_symbol_locator loc;
    char *m = nfcxx_omp_isa_macro(*n);
    clear_locator(&loc, &pos_curr_token);
    if (find_macro_symbol_by_name(m, strlen(m), &loc) != NULL) isas = nfcxx_omp_cat(isas, *n, "|", strcmp(*n, "sse4.2") == 0 ? "sse4|" : "", (char *)NULL);
  }
  nfcxx_omp_isas() = isas;
}
END_EDG_NAMESPACE
#endif

#ifdef NFCXX_OMP_PRAGMAS
BEGIN_EDG_NAMESPACE
/* `int f [[omp::directive(declare variant(g) match(...))]] (int)`: the current token is a declarator's name or the `(` after it,
   and has the pragma. It belongs to the declaration: a template's keeps it for its instances (nfcxx_omp_template_held), whose own
   scan of the tokens finds it again. */
static a_pending_pragma_list *nfcxx_omp_held;
static int nfcxx_omp_variant_line(a_pending_pragma *ppp)
{
  const char *p = ppp->pragma_text;
  return ppp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized && p != NULL && strcmp(nfcxx_omp_word(&p), "omp") == 0 &&
         strcmp(nfcxx_omp_word(&p), "declare") == 0 && strcmp(nfcxx_omp_word(&p), "variant") == 0;
}
void nfcxx_omp_declarator(void)
{
  int some = 0;
  if (!nfcxx_openmp_on() || curr_token_pragmas->is_empty() || scope_stack_top().in_disambiguation) return;
  for (a_shared_pending_pragma &spp : *curr_token_pragmas) some |= nfcxx_omp_variant_line(spp.ptr());
  if (!some) return;
  a_pending_pragma_list all(*curr_token_pragmas), **list = &scope_stack[depth_scope_stack].curr_construct_pragmas;
  int kind = (int)scope_stack_top().kind;
  curr_token_pragmas->clear();
  if (kind == (int)sck_template_declaration) list = &nfcxx_omp_held;
  if (*list == NULL) *list = new_fe<a_pending_pragma_list>();
  for (a_shared_pending_pragma &spp : all) {
    if (!nfcxx_omp_variant_line(spp.ptr())) { curr_token_pragmas->push_back(spp); continue; }
    nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, spp->pragma_text)->passed = 1;      /* lost, if nothing binds it */
    if (kind != (int)sck_template_instantiation) (*list)->push_back(spp);
  }
}

/* EDG binds no pragma to an explicit specialization or instantiation. keep: a specialization has its `declare variant`; those before an
   instantiation wait for the function that it names (nfcxx_omp_instantiated), and one that names none is refused, not ignored. */
a_pending_pragma_list *nfcxx_omp_instance_lines;
void nfcxx_omp_cannot_bind(int keep)
{
  a_pending_pragma_list **list = &scope_stack[depth_scope_stack].curr_construct_pragmas, own;
  if (nfcxx_openmp_on() && *list != NULL) {
    a_pending_pragma_list all(**list);
    (*list)->clear();
    for (a_shared_pending_pragma &spp : all) {
      if (!nfcxx_omp_variant_line(spp.ptr())) { (*list)->push_back(spp); continue; }
      nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, spp->pragma_text)->passed = 1;
      own.push_back(spp);
    }
  }
  cannot_bind_to_curr_construct();
  if (nfcxx_omp_instance_lines != NULL) nfcxx_omp_instance_lines->clear();
  if (own.is_empty()) return;
  if (!keep) list = &nfcxx_omp_instance_lines;
  if (*list == NULL) *list = new_fe<a_pending_pragma_list>();
  for (a_shared_pending_pragma &spp : own) (*list)->push_back(spp);
}
/* `template int f<1>(int);`: the instance has the variants of the lines before it, and no other instance has them, as with gcc. */
void nfcxx_omp_instantiated(a_routine_ptr r)
{
  if (nfcxx_omp_instance_lines == NULL || r == NULL) return;
  for (a_shared_pending_pragma &spp : *nfcxx_omp_instance_lines) {
    nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, spp->pragma_text)->bound = 1;
    nfcxx_omp_varies((void *)r, spp->id_position.seq, spp->pragma_text);
  }
}

/* The declaration of a template has been read: what its declarator had goes to the pragmas of the template. */
void nfcxx_omp_template_held(a_pending_pragma_list **bound)
{
  if (nfcxx_omp_held == NULL || nfcxx_omp_held->is_empty()) return;
  if (*bound == NULL) *bound = new_fe<a_pending_pragma_list>();
  for (a_shared_pending_pragma &spp : *nfcxx_omp_held) {
    nfcxx_omp_text *t = nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, spp->pragma_text);
    t->bound = t->generic = 1;
    (*bound)->push_back(spp);
  }
  nfcxx_omp_held->clear();
}

/* The static variable that a name (x, N::x, ::x, S::x) means here, or NULL. */
static a_variable_ptr nfcxx_omp_static_var(const char *name, a_source_position *pos)
{
  a_symbol_ptr sym = NULL;
  int global = strncmp(name, "::", 2) == 0;
  if (global) name += 2;
  for (;;) {
    a_symbol_locator loc;
    const char *e = strstr(name, "::");
    size_t n = e != NULL ? (size_t)(e - name) : strlen(name);
    clear_locator(&loc, pos);
    (void)find_symbol(nfcxx_omp_trim(name, name + n), n, &loc);
    if (sym == NULL) sym = global ? file_scope_id_lookup(NULL, &loc, IDL_NO_OPTIONS) : normal_id_lookup(&loc, IDL_NO_OPTIONS);
    else if (sym->kind == (a_symbol_kind)sk_namespace) sym = namespace_qualified_id_lookup(&loc, sym->variant.namespace_info.ptr, IDL_NO_OPTIONS);
    else if (is_type_symbol(sym) && is_class_struct_union_type(type_symbol_type(sym))) sym = class_qualified_id_lookup(&loc, skip_typerefs(type_symbol_type(sym)), IDL_NO_OPTIONS);
    else return NULL;
    if (sym != NULL) reduce_projection_symbol_to_fundamental_symbol(sym);
    if (sym == NULL) return NULL;
    if (e == NULL) break;
    name = e + 2;
  }
  if (!symbol_is(sym, sk_variable) && !symbol_is(sym, sk_static_data_member)) return NULL;
  return variable_for_symbol(sym);
}

/* C++: `threadprivate(LIST)` outside of a function makes the variables thread_local: an object of a class is then made by each thread
   at its first use. (In C, and for a name not found here, be/nfcxx_omp.h does it, or says why not.) */
static void nfcxx_omp_thread_vars(a_pending_pragma *ppp)
{
  const char *p = ppp->pragma_text, *e;
  int all = 1;
  if (C_mode() || strcmp(nfcxx_omp_word(&p), "omp") != 0 || strcmp(nfcxx_omp_word(&p), "threadprivate") != 0) return;
  if (*(p += strspn(p, " \t")) != '(') return;
  for (p++; *p != '\0' && *p != ')'; p = *e == ',' ? e + 1 : e) {
    a_variable_ptr v;
    e = nfcxx_omp_upto(p, ",", 0);
    v = nfcxx_omp_static_var(nfcxx_omp_key("", nfcxx_omp_trim(p, e)), &ppp->id_position);
    if (v != NULL && var_has_static_or_thread_storage_duration(v)) { v->is_thread_local = TRUE; (void)nfcxx_omp_thread_marked(v, 1); }
    else all = 0;
  }
  if (all) nfcxx_omp_note(ppp->id_position.seq, ppp->id_position.column, ppp->pragma_text)->local = 1;
}

/* `allocate(LIST) align(N)` outside of a function, N a constant: the variables get the alignment. (Their memory is the same with every
   predefined allocator.) */
static void nfcxx_omp_align_vars(a_pending_pragma *ppp)
{
  const char *p = ppp->pragma_text, *e, *al;
  long n;
  int all = 1;
  if (strcmp(nfcxx_omp_word(&p), "omp") != 0 || strcmp(nfcxx_omp_word(&p), "allocate") != 0) return;
  if (*(p += strspn(p, " \t")) != '(') return;
  e = nfcxx_omp_upto(p + 1, "", 0);
  for (al = strstr(e, "align"); al != NULL && al[5 + strspn(al + 5, " \t")] != '('; al = strstr(al + 5, "align")) ;
  if (al == NULL) return;
  al = strchr(al, '(') + 1;
  al += strspn(al, " \t");
  n = strtol(al, (char **)&e, 0);
  if (e == al || e[strspn(e, " \tuUlL")] != ')') n = nfcxx_omp_file_number(nfcxx_omp_trim(al, nfcxx_omp_upto(al, "", 0)));
  if (n <= 0 || (n & (n - 1)) != 0) return;
  for (p++; *p != '\0' && *p != ')'; p = *e == ',' ? e + 1 : e) {
    a_variable_ptr v;
    e = nfcxx_omp_upto(p, ",", 0);
    v = nfcxx_omp_static_var(nfcxx_omp_key("", nfcxx_omp_trim(p, e)), &ppp->id_position);
    if (v != NULL && var_has_static_or_thread_storage_duration(v)) { if (n > (long)alignment_of_variable(v)) v->alignment = (a_targ_alignment)n; }
    else all = 0;
  }
  if (all) nfcxx_omp_note(ppp->id_position.seq, ppp->id_position.column, ppp->pragma_text)->local = 2;
}

static void nfcxx_omp_tokens(a_token_cache *out, const char *text, a_source_position *pos)
{
  insert_string_into_token_stream(nfcxx_omp_cat(text, " __nfcxx_omp_end", (char *)NULL), /*insert_after=*/FALSE, /*p_expand_macros=*/FALSE, /*suspend_caching=*/TRUE, *pos);
  while (curr_token != tok_identifier || strcmp(locator_for_curr_id.symbol_header->identifier, "__nfcxx_omp_end") != 0) {
    cache_curr_token(out);
    (void)get_token_to_be_cached();
  }
  (void)get_token_to_be_cached();
}

/* The functions of the reductions declared so far, by place. A class template is read again for each of its instances, and the front end
   finds a member's template by the number of its first token: it has to be the same tokens each time. */
typedef struct nfcxx_omp_made { a_source_position pos; char *line; a_token_cache *tokens; struct nfcxx_omp_made *next; } nfcxx_omp_made;
static nfcxx_omp_made *nfcxx_omp_mades;

static int nfcxx_omp_in_instance(void)      /* of a class template, whose tokens are read again for each one */
{
  int n;
  for (n = depth_scope_stack; n > 0; n--)
    if (scope_stack[n].kind == (a_scope_kind)sck_template_declaration || scope_stack[n].kind == (a_scope_kind)sck_template_instantiation) return 1;
  return 0;
}

/* `begin declare variant match(SELECTOR)`: the declarations up to `end declare variant` are left out when the selector cannot match. Else
   the functions defined there get names of their own. 1 when that was done. */
static void nfcxx_omp_between_name(a_token_cache *out, const char *fresh, const a_cached_token &was, a_source_position *pos)
{
  a_token_cache one;
  nfcxx_omp_tokens(&one, fresh, pos);
  a_cached_token token(*one[0]);
  token.set_seq_number(was.get_starting_seq_number());      /* the front end finds a template's body by these numbers, which go up */
  token.set_source_position(*was.get_source_position());
  out->append_token(token);
}
/* The end of the name of such a function: from where it stands and its selector. A header's have the same names in each file that has the
   header, and no two others have the same one: the linker keeps one of the functions of a name that are inline or made from a template. */
static void nfcxx_omp_between_place(char *out, size_t size, const a_source_position *pos, const char *match, int index)
{
  a_const_char *name = NULL, *full = NULL;
  a_line_number line = 0;
  a_boolean at_end;
  char at[80];
  const char *part[3];
  unsigned long long h = 14695981039346656037ull;
  int i;
  (void)conv_seq_to_file_and_line(pos->seq, &name, &full, &line, &at_end);
  snprintf(at, sizeof at, "|%lu|%lu|%d|", (unsigned long)line, (unsigned long)pos->column, index);
  part[0] = full != NULL ? full : name != NULL ? name : "";
  part[1] = at;
  part[2] = match;
  for (i = 0; i < 3; i++) {
    const char *c;
    for (c = part[i]; *c != '\0'; c++) h = (h ^ (unsigned char)*c) * 1099511628211ull;
  }
  snprintf(out, size, "__nfcxx_ompv%016llx", h);
}
static int nfcxx_omp_between_lines(a_pending_pragma *ppp)
{
  static int count;
  const char *p = ppp->pragma_text;
  char *match, *traits;
  long score;
  int again = nfcxx_omp_in_instance() || is_template_dependent_context(), special = 0, args = 0, known;
  int k, i, n, done = 0, start, depth, name = -1, bad = 0, put = 0, tmpl = 0, type = 0, op = 0;
  int member = scope_stack_top().kind == (a_scope_kind)sck_class_struct_union;
  a_symbol_header_ptr own = member && scope_stack_top().assoc_type != NULL ? symbol_for(scope_stack_top().assoc_type)->header : NULL;
  char num[60];
  int k2;
  a_token_cache in, out;
  a_source_position pos = ppp->id_position;
  if (strcmp(nfcxx_omp_word(&p), "omp") != 0 || strcmp(nfcxx_omp_word(&p), "begin") != 0 || strcmp(nfcxx_omp_word(&p), "declare") != 0 ||
      strcmp(nfcxx_omp_word(&p), "variant") != 0 || strcmp(nfcxx_omp_word(&p), "match") != 0) return 0;
  p += strspn(p, " \t");
  if (*p != '(' || *nfcxx_omp_upto(p + 1, "", 0) != ')') return 0;
  match = nfcxx_omp_trim(p + 1, nfcxx_omp_upto(p + 1, "", 0));
  k = nfcxx_omp_matches(match, &traits, &score, NULL, nfcxx_omp_any_construct, NULL);
  if (k < 0) return 0;
  while (curr_token != tok_end_of_source) {
    if (!curr_token_pragmas->is_empty()) {
      const char *q = (*curr_token_pragmas)[0]->pragma_text;
      if (q != NULL && strcmp(nfcxx_omp_word(&q), "omp") == 0 && strcmp(nfcxx_omp_word(&q), "end") == 0 && strcmp(nfcxx_omp_word(&q), "declare") == 0 &&
          strcmp(nfcxx_omp_word(&q), "variant") == 0) { done = 1; break; }
    }
    cache_curr_token(&in);
    (void)get_token_to_be_cached();
  }
  n = (int)in.length();
  if (again) snprintf(num, sizeof num, "static_assert(true, \"\");");      /* (the front end looks for the types of a template in its instances) */
  else snprintf(num, sizeof num, "struct __nfcxx_omp_none%d;", count++);
  nfcxx_omp_tokens(&out, num, &pos);      /* so that something follows the lines before it */
  if (done) {
    a_pending_pragma_list left;
    for (i = 0; i < (int)curr_token_pragmas->length(); i++) {
      a_shared_pending_pragma &spp = (*curr_token_pragmas)[(size_t)i];
      nfcxx_omp_text *t;
      if (i > 0) { left.push_back(spp); continue; }
      t = nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, spp->pragma_text);
      t->text = nfcxx_omp_cat("omp nothing", (char *)NULL);
      t->bound = 1;
    }
    curr_token_pragmas->clear();
    for (a_shared_pending_pragma &spp : left) curr_token_pragmas->push_back(spp);
  }
  /* an instance of a class template: its functions have no bodies here, so the ones that had one are known from the template */
  for (i = 0; again && k > 0 && i < n; i++) {
    nfcxx_omp_between *b = NULL;
    if (!in[(size_t)i]->is_pragma())
      for (b = *nfcxx_omp_betweens(); b != NULL && (b->seq == 0 || b->seq != (unsigned long)in[(size_t)i]->get_starting_seq_number()); b = b->next) ;
    if (b == NULL) continue;
    for (; put < i; put++) out.append_token(in[(size_t)put]);
    nfcxx_omp_between_name(&out, b->fresh, *in[(size_t)i], &pos);
    put = i + b->len;
  }
  known = put > 0;
  for (i = start = 0; k > 0 && !known && i < n; i++) {
    a_token_kind t = in[(size_t)i]->get_kind();
    if (in[(size_t)i]->is_pragma()) continue;
    if (t == tok_semicolon || t == tok_rbrace) { start = i + 1; name = -1; bad = tmpl = type = op = special = args = 0; continue; }
    if (t == tok_template) {      /* its parameters */
      tmpl = 1;
      if (i + 2 < n && in[(size_t)i + 1]->get_kind() == tok_lt && in[(size_t)i + 2]->get_kind() == tok_gt) special = i + 3;
      for (depth = 0, k2 = 0, i++; i < n; i++) {
        a_token_kind u = in[(size_t)i]->get_kind();
        if (u == tok_lparen) k2++;
        else if (u == tok_rparen) k2--;
        else if (k2 == 0 && u == tok_lt) depth++;
        else if (k2 == 0 && u == tok_gt && --depth <= 0) break;
        else if (k2 == 0 && u == tok_shift_right && (depth -= 2) <= 0) break;
      }
      continue;
    }
    if (t == tok_class || t == tok_struct || t == tok_union || t == tok_enum) type = 1;
    if (t == tok_virtual || (t == tok_friend && tmpl) || t == tok_compl || t == tok_requires) bad = 1;
    if (t == tok_operator && name < 0) {
      name = i++;
      for (op = i; i < n && (in[(size_t)i]->get_kind() != tok_lparen || i == op); i++)
        if (in[(size_t)i]->get_kind() == tok_identifier || is_keyword_token(in[(size_t)i]->get_kind())) bad = 1;      /* a conversion, new */
      if (op < i && in[(size_t)op]->get_kind() == tok_lparen && i < op + 2) i = op + 2;      /* operator() */
      op = i--;                        /* the end of its name */
      continue;
    }
    if (name < 0 && special > 0 && t == tok_identifier && i + 1 < n && in[(size_t)i + 1]->get_kind() == tok_lt) {      /* f<1>(...); a class in the type has no `(` after it */
      for (depth = k2 = 0, args = i + 1; args < n; args++) {
        a_token_kind u = in[(size_t)args]->get_kind();
        if (u == tok_lparen) k2++;
        else if (u == tok_rparen) k2--;
        else if (k2 == 0 && u == tok_lt) depth++;
        else if (k2 == 0 && u == tok_gt && --depth <= 0) break;
        else if (k2 == 0 && u == tok_shift_right && (depth -= 2) <= 0) break;
      }
      if (args + 1 < n && in[(size_t)args + 1]->get_kind() == tok_lparen) {
        name = i;
        if (in[(size_t)i - 1]->get_kind() == tok_colon_colon) bad = 1;
        i = args;
      } else {
        i = args;
        args = 0;
      }
      continue;
    }
    if (name < 0 && t == tok_identifier && i + 1 < n && in[(size_t)i + 1]->get_kind() == tok_lparen) {
      name = i;
      if (own != NULL && in[(size_t)i]->get_symbol_locator()->symbol_header == own) bad = 1;      /* a constructor */
      if (i > 0 && in[(size_t)i - 1]->get_kind() == tok_colon_colon) bad = 1;
    }
    if (t == tok_lparen || t == tok_lbracket) {
      for (depth = 0; i < n; i++) {
        a_token_kind u = in[(size_t)i]->get_kind();
        if (u == tok_lparen || u == tok_lbracket) depth++;
        else if ((u == tok_rparen || u == tok_rbracket) && --depth == 0) break;
      }
      continue;
    }
    if (t != tok_lbrace) continue;
    if (start < i && in[(size_t)start]->get_kind() == tok_namespace) { start = i + 1; name = -1; bad = tmpl = type = op = special = args = 0; continue; }
    if (start < i && in[(size_t)start]->get_kind() == tok_extern && i == start + 2) { start = i + 1; name = -1; bad = tmpl = type = op = 0; continue; }
    if (tmpl && name < 0 && !type) bad = 1;
    if (special > 0 && (type || member || op != 0)) bad = 1;
    if (bad) break;
    if (name >= 0) {
      nfcxx_omp_between *b = (nfcxx_omp_between *)calloc(1, sizeof *b);
      a_symbol_header_ptr h = op == 0 ? in[(size_t)name]->get_symbol_locator()->symbol_header : NULL;
      if (b == NULL) abort();
      nfcxx_omp_between_place(num, sizeof num, in[(size_t)name]->get_source_position(), match, name);
      if (h != NULL) b->base = nfcxx_omp_trim(h->identifier, h->identifier + h->identifier_length);
      else for (b->base = nfcxx_omp_cat("operator", (char *)NULL), depth = name + 1; depth < op; depth++) b->base = nfcxx_omp_cat(b->base, token_names[in[(size_t)depth]->get_kind()], (char *)NULL);
      b->fresh = nfcxx_omp_cat(h != NULL ? b->base : "__nfcxx_omp_op", num, (char *)NULL);
      if (again) b->seq = (unsigned long)in[(size_t)name]->get_starting_seq_number();
      b->generic = (tmpl && special == 0) || again;
      b->match = match;
      {
        nfcxx_omp_between *had = NULL;
        if (again) for (had = *nfcxx_omp_betweens(); had != NULL && had->seq != b->seq; had = had->next) ;
        if (had == NULL) {      /* a macro has several at one place */
          char *first = b->fresh;
          int same = 1;
          for (;;) {
            for (had = *nfcxx_omp_betweens(); had != NULL && strcmp(had->fresh, b->fresh) != 0; had = had->next) ;
            if (had == NULL) break;
            snprintf(num, sizeof num, "_%d", ++same);
            b->fresh = nfcxx_omp_cat(first, num, (char *)NULL);
          }
        } else b->fresh = had->fresh;
        b->special = special > 0;
        for (depth = start; again && depth < name; depth++) b->friendly |= !in[(size_t)depth]->is_pragma() && in[(size_t)depth]->get_kind() == tok_friend;
        b->len = op != 0 ? op - name : 1;
        if (had == NULL) {
          b->next = *nfcxx_omp_betweens();
          *nfcxx_omp_betweens() = b;
        }
      }
      for (; put < start; put++) out.append_token(in[(size_t)put]);
      if (special > 0) {      /* template <> int f<1>(int) { ... }: a function, and the specialization again, with a line of its own */
        nfcxx_omp_tokens(&out, "__attribute__((__unused__))", &pos);
        for (depth = special; depth < name; depth++) out.append_token(in[(size_t)depth]);
        nfcxx_omp_tokens(&out, b->fresh, &pos);
        for (depth = args > 0 ? args + 1 : name + 1; depth < i; depth++) out.append_token(in[(size_t)depth]);
        for (k2 = 0, depth = i; depth < n; depth++) {
          a_token_kind u = in[(size_t)depth]->get_kind();
          out.append_token(in[(size_t)depth]);
          if (u == tok_lbrace) k2++;
          else if (u == tok_rbrace && --k2 == 0) break;
        }
        for (; put <= (args > 0 ? args : name); put++) out.append_token(in[(size_t)put]);
        {      /* the line is on the `(` */
          a_shared_pending_pragma line(pragma_description_for_pragma_kind[(int)pk_unrecognized]);
          a_pending_pragma_list was(*curr_token_pragmas);
          line->id_position = line->pragma_position = pos;
          line->is_function_style_pragma = TRUE;
          line->pragma_text = copy_string_to_region(file_scope_region_number, nfcxx_omp_cat("omp declare variant(", b->fresh, ") match(", match, ")", (char *)NULL));
          curr_token_pragmas->clear();
          curr_token_pragmas->push_back(line);
          a_token_cache one;
          cache_curr_token(&one);      /* the line, then the token */
          if (one.length() > 1) out.append_token(one[0]);
          curr_token_pragmas->clear();
          for (a_shared_pending_pragma &spp : was) curr_token_pragmas->push_back(spp);
        }
        for (; put < i; put++) out.append_token(in[(size_t)put]);
        nfcxx_omp_tokens(&out, ";", &pos);
        put = depth + 1;
        i = depth;
        start = i + 1;
        name = -1;
        tmpl = type = op = special = args = 0;
        continue;
      }
      for (; put < start; put++) out.append_token(in[(size_t)put]);
      if (!tmpl && !member) nfcxx_omp_tokens(&out, "__attribute__((__unused__))", &pos);      /* no message when nothing calls it */
      for (; put < name; put++) out.append_token(in[(size_t)put]);
      nfcxx_omp_between_name(&out, b->fresh, *in[(size_t)name], &pos);
      put = op != 0 ? op : put + 1;
    }
    for (depth = 0; i < n; i++) {
      a_token_kind u = in[(size_t)i]->get_kind();
      if (u == tok_lbrace) depth++;
      else if (u == tok_rbrace && --depth == 0) break;
    }
    start = i + 1;
    name = -1;
    tmpl = type = op = special = args = 0;
  }
  if (k > 0 || !done) for (; put < n; put++) out.append_token(in[(size_t)put]);
  rescan_cached_tokens(&out);
  if (!done || bad) return 0;      /* the lowering then refuses the line */
  nfcxx_omp_note(ppp->id_position.seq, ppp->id_position.column, ppp->pragma_text)->text = nfcxx_omp_cat("omp nothing", (char *)NULL);
  return 1;
}


/* `omp WORD ...` where no directive starts with WORD: gcc says so, and has no more to do with the line. 1 when it was one. */
static int nfcxx_omp_no_directive(a_pending_pragma *ppp)
{
  const char *p = ppp->pragma_text;
  char *w;
  nfcxx_omp_text *t;
  if (strcmp(nfcxx_omp_word(&p), "omp") != 0) return 0;
  w = nfcxx_omp_word(&p);
  if (strstr("|allocate|allocators|assume|assumes|atomic|barrier|begin|cancel|cancellation|critical|declare|declare_induction|declare_mapper|declare_reduction|declare_simd|"
             "declare_target|declare_variant|depobj|dispatch|distribute|end|error|flatten|flush|for|fuse|groupprivate|interchange|interop|loop|masked|master|metadirective|nothing|ordered|parallel|"
             "requires|reverse|scan|scope|section|sections|simd|single|split|stripe|target|target_data|target_enter_data|target_exit_data|target_update|task|task_iteration|taskgraph|taskgroup|"
             "taskloop|taskwait|taskyield|teams|threadprivate|tile|unroll|workdistribute|", nfcxx_omp_cat("|", w, "|", (char *)NULL)) != NULL) return 0;
  t = nfcxx_omp_note(ppp->id_position.seq, ppp->id_position.column, ppp->pragma_text);
  if (!t->bound) pos_st_warning(ec_warning_directive, &ppp->id_position, nfcxx_omp_cat("ignoring `#pragma omp", w[0] != '\0' ? " " : "", w, "`, which is no OpenMP directive", (char *)NULL));
  t->text = nfcxx_omp_cat("omp nothing", (char *)NULL);
  t->bound = 1;
  return 1;
}

/* A pragma at the start of a declaration or statement: 1 when it was a `declare reduction`, whose functions are declared here now. */
static int nfcxx_omp_declares(a_pending_pragma *ppp)
{
  nfcxx_omp_made *m;
  char *t, *op, *types, *comb, *init;
  long serial = 0;
  a_scope_kind kind = scope_stack_top().kind;
  int block = depth_innermost_function_scope != NO_SCOPE_NUMBER && kind != (a_scope_kind)sck_class_struct_union, dependent = 0, n;
  if (!nfcxx_openmp_on() || ppp->descr_ptr->kind != (a_pragma_kind)pk_unrecognized || ppp->pragma_text == NULL) return 0;
  nfcxx_omp_find_isas();
  if (nfcxx_omp_no_directive(ppp)) return 1;
  if (curr_token != tok_template && !is_template_dependent_context()) {
    const char *p = ppp->pragma_text;
    (void)nfcxx_omp_word(&p);
    if (strcmp(nfcxx_omp_word(&p), "declare") == 0 && strcmp(nfcxx_omp_word(&p), "variant") == 0) {
      ppp->pragma_text = nfcxx_omp_settled(ppp->pragma_text, nfcxx_omp_file_number);
      nfcxx_omp_note(ppp->id_position.seq, ppp->id_position.column, ppp->pragma_text)->text = nfcxx_omp_cat(ppp->pragma_text, (char *)NULL);
    }
  }
  if (curr_token == tok_template || is_template_dependent_context()) nfcxx_omp_note(ppp->id_position.seq, ppp->id_position.column, ppp->pragma_text)->generic = 1;
  if (depth_innermost_function_scope == NO_SCOPE_NUMBER) { nfcxx_omp_thread_vars(ppp); nfcxx_omp_align_vars(ppp); }
  if (kind == (a_scope_kind)sck_file && nfcxx_omp_error(ppp->pragma_text, &ppp->id_position)) return 1;
  if ((kind == (a_scope_kind)sck_file || kind == (a_scope_kind)sck_namespace ||
       kind == (a_scope_kind)sck_class_struct_union) && nfcxx_omp_between_lines(ppp)) return 1;
  if (block) return 0;      /* nfcxx_omp_prepare */
  if (nfcxx_omp_induction_parts(ppp->pragma_text, &op, &types, &comb, &init)) t = nfcxx_omp_induction_text(ppp->pragma_text, C_mode(), &serial);
  else if (nfcxx_omp_reduction_parts(ppp->pragma_text, &op, &types, &comb, &init)) t = nfcxx_omp_reduction_text(ppp->pragma_text, C_mode(), kind != (a_scope_kind)sck_class_struct_union);
  else return 0;
  for (n = 0; t[n] != '\0'; n++) if (t[n] == '\n') t[n] = ' ';
  nfcxx_omp_new_op(op, NULL, ppp->pragma_text, -1)->serial = serial;
  if (kind == (a_scope_kind)sck_class_struct_union)
    for (n = depth_scope_stack; n > 0; n--)
      if (scope_stack[n].kind == (a_scope_kind)sck_template_declaration || scope_stack[n].kind == (a_scope_kind)sck_template_instantiation) dependent = 1;
  if (dependent) {
    a_token_cache again;
    for (m = nfcxx_omp_mades; m != NULL; m = m->next)
      if (m->pos.seq == ppp->id_position.seq && m->pos.column == ppp->id_position.column && strcmp(m->line, ppp->pragma_text) == 0) break;
    if (m == NULL) {
      m = (nfcxx_omp_made *)calloc(1, sizeof *m);
      if (m == NULL) abort();
      m->pos = ppp->id_position;
      m->line = nfcxx_omp_cat(ppp->pragma_text, (char *)NULL);
      m->tokens = new_fe<a_token_cache>();
      nfcxx_omp_tokens(m->tokens, t, &m->pos);
      m->next = nfcxx_omp_mades;
      nfcxx_omp_mades = m;
    }
    for (n = 0; n < (int)m->tokens->length(); n++) again.append_token((*m->tokens)[(size_t)n]);
    rescan_cached_tokens(&again);
    return 1;
  }
  insert_string_into_token_stream(t, /*insert_after=*/FALSE, /*p_expand_macros=*/FALSE, /*suspend_caching=*/FALSE, ppp->id_position);
  return 1;
}

/* Before the end of a class, a namespace or the file is looked for: the lines that stand there have no declaration after them. The
   functions of a `declare reduction` are declared, and what names variables has done its work when it is read. */
void nfcxx_omp_at_end(void)
{
  int some = 0;
  if (!nfcxx_openmp_on() || (curr_token != tok_rbrace && curr_token != tok_end_of_source) || curr_token_pragmas->is_empty() || scope_stack_top().in_disambiguation) return;
  for (a_shared_pending_pragma &spp : *curr_token_pragmas) some |= spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized && spp->pragma_text != NULL;
  if (!some) return;
  a_pending_pragma_list list(*curr_token_pragmas);
  curr_token_pragmas->clear();
  for (a_shared_pending_pragma &spp : list) {
    const char *p = spp->pragma_text;
    if (nfcxx_omp_declares(spp.ptr())) continue;
    if (spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized && p != NULL && strcmp(nfcxx_omp_word(&p), "omp") == 0) {
      char *w = nfcxx_omp_word(&p), *w2 = nfcxx_omp_word(&p);
      if (strcmp(w, "threadprivate") == 0 || (strcmp(w, "declare") == 0 && strcmp(w2, "target") == 0) || (strcmp(w, "end") == 0 && (strcmp(w2, "declare") == 0 || strcmp(w2, "assumes") == 0))) {
        nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, spp->pragma_text)->bound = 1;
        continue;
      }
    }
    curr_token_pragmas->push_back(spp);
  }
}
END_EDG_NAMESPACE
#endif

#ifdef NFCXX_OMP_STATEMENTS
BEGIN_EDG_NAMESPACE
/* Scan `text;` as a statement before the current one, for the clause with this key. */
static an_expr_node_ptr nfcxx_omp_hide_tokens(const char *key, a_token_cache *text)
{
  a_source_position pos = pos_curr_token;
  a_statement_ptr sp;
  an_expr_node_ptr e;
  nfcxx_omp_hidden *h = (nfcxx_omp_hidden *)calloc(1, sizeof *h);
  if (h == NULL) abort();
  if (text != NULL) rescan_cached_tokens(text);
  sp = add_statement_at_stmt_pos(stmk_expr, &pos, /*compiler_generated=*/TRUE);
  e = scan_void_expression(/*repeated_in_loop=*/FALSE, /*marked_as_gnu_extension=*/FALSE, /*is_statement_expr=*/FALSE, (a_dynamic_init_ptr *)NULL,
                           (an_init_component *)NULL);
  sp->expr = e;
  while (curr_token != tok_semicolon && curr_token != tok_end_of_source) (void)get_token();
  if (curr_token == tok_semicolon) (void)get_token();
  h->stmt = (void *)sp;
  h->key = nfcxx_omp_key(key, "");
  h->next = *nfcxx_omp_hiddens();
  *nfcxx_omp_hiddens() = h;
  return e;
}

static an_expr_node_ptr nfcxx_omp_hide(const char *key, const char *text)
{
  insert_string_into_token_stream(nfcxx_omp_cat("(void)(", text, ");", (char *)NULL), /*insert_after=*/FALSE, /*p_expand_macros=*/FALSE, /*suspend_caching=*/TRUE, pos_curr_token);
  return nfcxx_omp_hide_tokens(key, NULL);
}

/* The variable whose address the scanned expression e is, or NULL. */
static a_variable_ptr nfcxx_omp_item_var(an_expr_node_ptr e)
{
  while (e != NULL && (e->kind == enk_operation || e->kind == enk_builtin_operation))
    e = e->kind == enk_operation ? e->variant.operation.operands : e->variant.builtin_operation.operands;
  if (e != NULL && e->kind == enk_variable) return e->variant.variable.ptr;
  if (e != NULL && e->kind == enk_constant && e->variant.constant.ptr->kind == (a_constant_repr_kind)ck_address &&
      e->variant.constant.ptr->variant.address.kind == (an_address_base_kind)abk_variable) return e->variant.constant.ptr->variant.address.variant.variable;
  return NULL;
}

/* The type of the object whose address expression e (V:ITEM) is; its elements' for an array. NULL: not known (in a template). */
static a_type_ptr nfcxx_omp_item_type(an_expr_node_ptr e)
{
  a_type_ptr t;
  while (e != NULL && e->kind == enk_operation && e->variant.operation.kind == (an_expr_operator_kind)eok_cast) e = e->variant.operation.operands;
  if (e == NULL || e->type == NULL) return NULL;
  t = skip_typerefs(e->type);
  if (t->kind != (a_type_kind)tk_pointer) return NULL;
  t = skip_typerefs(t->variant.pointer.type);
  while (t->kind == (a_type_kind)tk_array) t = skip_typerefs(t->variant.array.element_type);
  return t;
}

/* Is name a member of the object here (or not known yet, in a template)? */
static int nfcxx_omp_is_member(const char *name)
{
  a_symbol_locator loc;
  a_symbol_ptr sym;
  clear_locator(&loc, &pos_curr_token);
  (void)find_symbol(name, strlen(name), &loc);
  sym = normal_id_lookup(&loc, IDL_NO_OPTIONS);
  if (sym != NULL) reduce_projection_symbol_to_fundamental_symbol(sym);
  return sym != NULL && symbol_is(sym, sk_field);
}

/* Is the scope of a reduction declared in a block open here? */
static int nfcxx_omp_visible(nfcxx_omp_op *o)
{
  int n;
  for (n = depth_scope_stack; o->scope >= 0 && n > 0; n--) if ((long)scope_stack[n].number == o->scope) return 1;
  return 0;
}

/* The reduction of a block that op means here for elements of type t (NULL: not known, in a template), or NULL. *type: its type, as written. */
static nfcxx_omp_op *nfcxx_omp_block_op(const char *op, a_type_ptr t, char **type)
{
  nfcxx_omp_op *o;
  const char *p, *q;
  for (o = *nfcxx_omp_ops(); o != NULL; o = o->next) {
    char *name, *types, *comb, *init;
    if (strcmp(o->name, op) != 0 || !nfcxx_omp_visible(o) || !nfcxx_omp_reduction_parts(o->line, &name, &types, &comb, &init)) continue;
    for (p = types; *p != '\0'; p = *q == ',' ? q + 1 : q) {
      a_type_ptr rt;
      q = nfcxx_omp_upto(p, ",", 1);
      *type = nfcxx_omp_trim(p, q);
      rt = nfcxx_omp_item_type(nfcxx_omp_hide("", nfcxx_omp_cat("(__typeof__(", *type, ") *)0", (char *)NULL)));
      if (t == NULL || rt == NULL || identical_types(make_unqualified_type(rt), make_unqualified_type(t))) return o;
    }
  }
  return NULL;
}

/* C: a reduction declared in a block, for item: its expressions as statement expressions over two pointers, which the lowering sets. */
static void nfcxx_omp_block_reduction(const char *op, const char *item, const char *text)
{
  nfcxx_omp_op *o;
  const char *name = nfcxx_omp_op_name(op);
  char *ckey = nfcxx_omp_key(nfcxx_omp_cat("bcomb:", op, ":", (char *)NULL), item), *ikey = nfcxx_omp_key(nfcxx_omp_cat("binit:", op, ":", (char *)NULL), item);
  char *type, *types, *comb, *init, *c = nfcxx_omp_cat("0", (char *)NULL), *i = c, *oname;
  for (o = *nfcxx_omp_ops(); o != NULL && (strcmp(o->name, name) != 0 || o->scope < 0); o = o->next) ;
  if (o == NULL) return;
  o = nfcxx_omp_block_op(name, nfcxx_omp_item_type(nfcxx_omp_hide("", nfcxx_omp_cat("&(", text, ")", (char *)NULL))), &type);
  if (o != NULL) {
    char *head, *tname;
    (void)nfcxx_omp_reduction_parts(o->line, &oname, &types, &comb, &init);
    tname = type;
    type = nfcxx_omp_cat("__typeof__(", type, ") ", (char *)NULL);
    head = nfcxx_omp_cat("({ ", type, "*__nfcxx_omp_p, *__nfcxx_omp_q; (void)&__nfcxx_omp_p; (void)&__nfcxx_omp_q; ", (char *)NULL);
    c = nfcxx_omp_cat(head, "(void)(", nfcxx_omp_renamed(nfcxx_omp_renamed(comb, "omp_out", "(*__nfcxx_omp_p)"), "omp_in", "(*__nfcxx_omp_q)"), "); (void)0; })", (char *)NULL);
    i = nfcxx_omp_cat(head, nfcxx_omp_c_init(init, tname, "__nfcxx_omp_p", "__nfcxx_omp_q"), " (void)0; })", (char *)NULL);
  }
  (void)nfcxx_omp_hide(ckey, c);      /* `0`: not the one of a block before */
  (void)nfcxx_omp_hide(ikey, i);
}

/* The type of the variable that a name means here, or that it refers to; NULL when it is no variable. */
static a_symbol_ptr nfcxx_omp_name_symbol(const char *name)
{
  a_symbol_locator loc;
  a_symbol_ptr sym;
  if (name[0] == '\0' || name[strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")] != '\0' || (name[0] >= '0' && name[0] <= '9')) return NULL;
  clear_locator(&loc, &pos_curr_token);
  (void)find_symbol(name, strlen(name), &loc);
  sym = normal_id_lookup(&loc, IDL_NO_OPTIONS);
  if (sym != NULL) reduce_projection_symbol_to_fundamental_symbol(sym);
  return sym;
}
static a_type_ptr nfcxx_omp_name_type(const char *name)
{
  a_symbol_ptr sym = nfcxx_omp_name_symbol(name);
  a_variable_ptr v;
  a_type_ptr t;
  if (sym == NULL || !symbol_is(sym, sk_variable) || (v = variable_for_symbol(sym)) == NULL || v->type == NULL) return NULL;
  t = skip_typerefs(v->type);
  return is_any_reference_type(t) ? skip_typerefs(t->variant.pointer.type) : t;
}

/* An array of variable length: the number of its elements. nfcxx_omp_vla_elem: its first one. */
static char *nfcxx_omp_vla_elem;
static int nfcxx_omp_vla(const char *item)
{
  a_type_ptr t = nfcxx_omp_name_type(item);
  char *e = nfcxx_omp_cat(item, (char *)NULL);
  int vla = 0;
  if (t == NULL || t->kind != (a_type_kind)tk_array) return 0;
  for (; t->kind == (a_type_kind)tk_array; t = skip_typerefs(t->variant.array.element_type)) {
    vla |= is_vla_type(t);
    e = nfcxx_omp_cat(e, "[0]", (char *)NULL);
  }
  nfcxx_omp_vla_elem = e;
  if (vla) (void)nfcxx_omp_hide(nfcxx_omp_key("VN:", item), nfcxx_omp_cat("(long)(sizeof(", item, ") / sizeof(", e, "))", (char *)NULL));
  return vla;
}

static void decl_statement(a_boolean marked_as_gnu_extension, a_boolean *p_okay_in_constexpr_body);

/* The class of the first parameter of the function that the scanned expression e calls, or NULL. */
static a_type_ptr nfcxx_omp_call_class(an_expr_node_ptr e)
{
  a_type_ptr t;
  while (e != NULL && e->kind == enk_operation && e->variant.operation.kind != (an_expr_operator_kind)eok_call) e = e->variant.operation.operands;
  if (e == NULL || e->kind != enk_operation) return NULL;
  e = e->variant.operation.operands;
  while (e != NULL && e->kind == enk_operation) e = e->variant.operation.operands;
  if (e == NULL || e->kind != enk_routine) return NULL;
  t = skip_typerefs(e->variant.routine.ptr->type);
  if (t->kind != (a_type_kind)tk_routine || t->variant.routine.extra_info->param_type_list == NULL) return NULL;
  t = skip_typerefs(t->variant.routine.extra_info->param_type_list->type);
  return is_any_reference_type(t) ? skip_typerefs(t->variant.pointer.type) : NULL;
}

/* C++: hide the calls of the functions comb and init for item. When the reduction was declared for a base of the item's class t, they are
   those of a local struct: the object is made whole, and the reduction gets the base in it. */
static void nfcxx_omp_reduction_calls(const char *op, const char *item, const char *elem, const char *scope, const char *n, a_type_ptr t)
{
  static int serial;
  char num[32], *s, *owner, *ckey = nfcxx_omp_key(nfcxx_omp_cat("comb:", op, ":", (char *)NULL), item), *ikey = nfcxx_omp_key(nfcxx_omp_cat("init:", op, ":", (char *)NULL), item);
  char *call = nfcxx_omp_cat(scope, "__nfcxx_omp_comb_", n, "(", elem, ", ", elem, ")", (char *)NULL);
  a_type_ptr c = NULL;
  if (t != NULL && is_class_struct_union_type(t) && !is_template_dependent_type(t)) {
    c = nfcxx_omp_call_class(nfcxx_omp_hide("", call));
    if (c != NULL && (is_template_dependent_type(c) || identical_types(make_unqualified_type(c), make_unqualified_type(t)))) c = NULL;
  }
  if (c == NULL) {
    (void)nfcxx_omp_hide(ckey, call);
    (void)nfcxx_omp_hide(ikey, nfcxx_omp_cat(scope, "__nfcxx_omp_init_", n, "((void *)0, ", elem, ")", (char *)NULL));
    return;
  }
  sprintf(num, "%d", ++serial);
  owner = nfcxx_omp_cat("__nfcxx_omp_base_", num, (char *)NULL);
  s = nfcxx_omp_cat("struct ", owner, " { typedef __typeof__(", elem, ") t; static void comb(t &a, t &b) { ", scope, "__nfcxx_omp_comb_", n, "(a, b); } "
                    "static void init(void *p, t &b) { ::new (::__nfcxx_omp::at<0>(p)) t(); ", scope, "__nfcxx_omp_part_", n, "(*(t *)p, b); } };", (char *)NULL);
  insert_string_into_token_stream(s, /*insert_after=*/FALSE, /*p_expand_macros=*/FALSE, /*suspend_caching=*/FALSE, pos_curr_token);
  decl_statement(/*marked_as_gnu_extension=*/FALSE, /*p_okay_in_constexpr_body=*/NULL);
  (void)nfcxx_omp_hide(ckey, nfcxx_omp_cat(owner, "::comb(", elem, ", ", elem, ")", (char *)NULL));
  (void)nfcxx_omp_hide(ikey, nfcxx_omp_cat(owner, "::init((void *)0, ", elem, ")", (char *)NULL));
}

/* A built-in operator on a _Complex object, whose arithmetic the front end lowers: 1 when t is such a type and op one that it has. */
static int nfcxx_omp_complex(const char *op, const char *item, const char *text, a_type_ptr t)
{
  char *ckey = nfcxx_omp_key(nfcxx_omp_cat(C_mode() ? "bcomb:" : "comb:", op, ":", (char *)NULL), item), *ikey = nfcxx_omp_key(nfcxx_omp_cat(C_mode() ? "binit:" : "init:", op, ":", (char *)NULL), item);
  const char *o = nfcxx_omp_op_plain(op);
  int add = strcmp(o, "+") == 0 || strcmp(o, "-") == 0, one = strcmp(o, "*") == 0 || strcmp(o, "&&") == 0;
  if (t == NULL || t->kind != (a_type_kind)tk_complex || !(add || one || strcmp(o, "||") == 0)) return 0;
  if (C_mode()) {
    char *head = nfcxx_omp_cat("({ __typeof__(", text, ") *__nfcxx_omp_p, *__nfcxx_omp_q; (void)&__nfcxx_omp_p; (void)&__nfcxx_omp_q; *__nfcxx_omp_p = ", (char *)NULL);
    (void)nfcxx_omp_hide(ckey, nfcxx_omp_cat(head, "*__nfcxx_omp_p ", add ? "+" : o, " *__nfcxx_omp_q; (void)0; })", (char *)NULL));
    (void)nfcxx_omp_hide(ikey, nfcxx_omp_cat(head, one ? "1" : "0", "; (void)0; })", (char *)NULL));
  } else {
    const char *f = add ? "cadd" : o[0] == '*' ? "cmul" : o[0] == '&' ? "cland" : "clor";
    (void)nfcxx_omp_hide(ckey, nfcxx_omp_cat("::__nfcxx_omp::", f, "(::__nfcxx_omp::elem(", text, "), ::__nfcxx_omp::elem(", text, "))", (char *)NULL));
    (void)nfcxx_omp_hide(ikey, nfcxx_omp_cat("::__nfcxx_omp::", one ? "cnum1" : "cnum0", "((void *)0, ::__nfcxx_omp::elem(", text, "))", (char *)NULL));
  }
  return 1;
}

/* The hidden statements for an item of a clause: text is the item, or the first element of an array section. */
/* Is the name a bit-field, of the object that `this` points to? */
static int nfcxx_omp_bit_field(const char *name)
{
  a_symbol_ptr sym = C_mode() ? NULL : nfcxx_omp_name_symbol(name);
  return sym != NULL && symbol_is(sym, sk_field) && sym->variant.field.ptr != NULL && sym->variant.field.ptr->is_bit_field;
}

static void nfcxx_omp_item_as(const char *clause, const char *op, const char *item, const char *text)
{
  static const struct { const char *clause, *fns[4]; } needs[] = {
    { "private", { "dflt", "dtor", NULL } }, { "firstprivate", { "copy", "dtor", NULL } }, { "lastprivate", { "dflt", "asgn", "dtor", NULL } },
    { "copyin", { "asgn", NULL } }, { "copyprivate", { "asgn", NULL } }, { "reduction", { "dtor", NULL } }, { "inscan", { "copy", "asgn", "dtor", NULL } }, { "in_reduction", { "dtor", NULL } }, { "task_reduction", { "dtor", NULL } },
    { NULL, { NULL } } };
  a_type_ptr t;
  an_expr_node_ptr e;
  a_variable_ptr v;
  int i, k, cls;
  if (text == item && nfcxx_omp_bit_field(item)) { (void)nfcxx_omp_hide(nfcxx_omp_key("VB:", item), nfcxx_omp_cat("*(long *)0 = (long)(", item, ")", (char *)NULL)); return; }      /* it has no address; its value alone would be dropped */
  if (text == item && nfcxx_omp_vla(item)) {
    if (!C_mode()) (void)nfcxx_omp_hide(nfcxx_omp_key("V:", item), nfcxx_omp_cat("__builtin_addressof(", text, ")", (char *)NULL));
    for (t = nfcxx_omp_name_type(item); t->kind == (a_type_kind)tk_array; ) t = skip_typerefs(t->variant.array.element_type);
    if (op == NULL && (C_mode() || (!is_class_struct_union_type(t) && t->kind != (a_type_kind)tk_template_param))) return;
    text = nfcxx_omp_vla_elem;         /* a template cannot take the array */
  }
  if (C_mode()) {
    if (op != NULL && nfcxx_omp_op_builtin(op)) {
      t = text == item ? nfcxx_omp_name_type(item) : NULL;
      while (t != NULL && t->kind == (a_type_kind)tk_array) { t = skip_typerefs(t->variant.array.element_type); text = nfcxx_omp_cat(text, "[0]", (char *)NULL); }
      if (t == NULL) t = nfcxx_omp_item_type(nfcxx_omp_hide("", nfcxx_omp_cat("&(", text, ")", (char *)NULL)));
      if (nfcxx_omp_complex(op, item, text, t)) return;
    }
    if (op != NULL) nfcxx_omp_block_reduction(op, item, text);
    if (strcmp(clause, "detach") == 0) (void)nfcxx_omp_hide(nfcxx_omp_key("D:", item), nfcxx_omp_cat("&(", item, ")", (char *)NULL));      /* the task sets it: no warning */
    return;
  }
  e = nfcxx_omp_hide(nfcxx_omp_key(text == item ? "V:" : "S0:", item), nfcxx_omp_cat("__builtin_addressof(", text, ")", (char *)NULL));
  t = nfcxx_omp_item_type(e);
  if (strcmp(clause, "copyin") == 0 && (v = nfcxx_omp_item_var(e)) != NULL && v->is_thread_local)
    (void)nfcxx_omp_hide(nfcxx_omp_key("C:", item), nfcxx_omp_cat("__builtin_addressof(", item, ")", (char *)NULL));
  if (t != NULL && is_class_struct_union_type(t) && !is_template_dependent_type(t))
    nfcxx_omp_mark_class(t);
  cls = t == NULL || is_class_struct_union_type(t) || t->kind == (a_type_kind)tk_template_param;
  if (cls)
    for (i = 0; needs[i].clause != NULL; i++)
      for (k = 0; strcmp(needs[i].clause, clause) == 0 && needs[i].fns[k] != NULL; k++) {
        const char *f = needs[i].fns[k];
        (void)nfcxx_omp_hide(nfcxx_omp_key(nfcxx_omp_cat(f, ":", (char *)NULL), item),
                             nfcxx_omp_cat("::__nfcxx_omp::", f, "((__typeof__(", text, ") *)0", f[0] == 'd' ? ")" : ", (void *)0)", (char *)NULL));
      }
  if (op != NULL && nfcxx_omp_op_builtin(op) && nfcxx_omp_complex(op, item, text, t)) return;
  if (op != NULL && nfcxx_omp_declared(op)) {
    const char *l = strrchr(op, ':');
    char *scope = l != NULL ? nfcxx_omp_trim(op, l + 1) : nfcxx_omp_cat("", (char *)NULL);
    const char *n = nfcxx_omp_op_name(l != NULL ? l + 1 : op);
    if (nfcxx_omp_op_builtin(op) && !cls) return;
    if (l == NULL) {
      char *type;
      nfcxx_omp_op *o = nfcxx_omp_block_op(n, t, &type);
      if (o != NULL && o->owner != NULL) scope = nfcxx_omp_cat(o->owner, "::", (char *)NULL);
    }
    nfcxx_omp_reduction_calls(op, item, nfcxx_omp_cat("::__nfcxx_omp::elem(", text, ")", (char *)NULL), scope, n, t);
  }
}

static void nfcxx_omp_item(const char *clause, const char *op, const char *item) { nfcxx_omp_item_as(clause, op, item, item); }

/* Does the directive dir have item in a `firstprivate`? One that is lastprivate too needs no default constructor. */
static int nfcxx_omp_firsts(const char *dir, const char *item)
{
  const char *p = dir, *q, *e;
  while ((p = strstr(p, "firstprivate")) != NULL) {
    p += strlen("firstprivate");
    if (*(q = p + strspn(p, " \t")) != '(') continue;
    for (q++; *q != '\0' && *q != ')'; q = *e == ',' ? e + 1 : e) {
      e = nfcxx_omp_upto(q, ",", 0);
      if (strcmp(nfcxx_omp_trim(q, e), item) == 0) return 1;
      if (e == q && *e != ',') break;
    }
  }
  return 0;
}

/* An item with subscripts or array sections [FIRST : COUNT]: the texts of its base, its first and its last element. 0 when it has none. */
static int nfcxx_omp_section(const char *item, char **base, char **first, char **last)
{
  const char *r = item, *br = nfcxx_omp_upto(r, "[", 0);
  if (*br != '[') return 0;
  *base = nfcxx_omp_trim(item, br);
  *first = *last = *base;
  while (*(br = nfcxx_omp_upto(r, "[", 0)) == '[') {
    const char *close = nfcxx_omp_upto(br + 1, "", 0), *colon = nfcxx_omp_upto(br + 1, ":?", 0);
    char *lo, *n;
    if (*close != ']' || (r != item && br != r + strspn(r, " \t"))) return 0;
    lo = nfcxx_omp_trim(br + 1, *colon == ':' ? colon : close);
    if (lo[0] == '\0') lo = nfcxx_omp_cat("0", (char *)NULL);
    if (*colon == ':') {
      n = nfcxx_omp_trim(colon + 1, close);
      if (n[0] == '\0') n = nfcxx_omp_cat("(long)(sizeof(", *first, ") / sizeof((", *first, ")[0])) - (", lo, ")", (char *)NULL);
      n = nfcxx_omp_cat("(", lo, ") + (", n, ") - 1", (char *)NULL);
    } else n = lo;
    *first = nfcxx_omp_cat(*first, "[", lo, "]", (char *)NULL);
    *last = nfcxx_omp_cat(*last, "[", n, "]", (char *)NULL);
    r = close + 1;
  }
  return r[strspn(r, " \t")] == '\0';
}

/* An array section in a reduction. */
static void nfcxx_omp_section_item(const char *clause, const char *op, const char *item)
{
  char *base, *first, *last;
  if (!nfcxx_omp_section(item, &base, &first, &last)) return;
  if (C_mode()) (void)nfcxx_omp_hide(nfcxx_omp_key("S0:", item), nfcxx_omp_cat("&(", first, ")", (char *)NULL));
  else (void)nfcxx_omp_hide(nfcxx_omp_key("V:", base), nfcxx_omp_cat("__builtin_addressof(", base, ")", (char *)NULL));
  (void)nfcxx_omp_hide(nfcxx_omp_key("S1:", item), nfcxx_omp_cat(C_mode() ? "&(" : "__builtin_addressof(", last, ")", (char *)NULL));
  nfcxx_omp_item_as(clause, op, item, first);
}

/* ---- the objects of classes that a task copies without naming them ---- */

static void nfcxx_omp_take(a_token_cache *out)
{
  cache_curr_token(out);
  (void)get_token_to_be_cached();
}

/* The tokens up to the one that closes the bracket which the current token opens. */
static void nfcxx_omp_take_group(a_token_cache *out)
{
  int depth = 0;
  do {
    if (curr_token == tok_end_of_source) return;
    if (curr_token == tok_lparen || curr_token == tok_lbracket || curr_token == tok_lbrace) depth++;
    else if (curr_token == tok_rparen || curr_token == tok_rbracket || curr_token == tok_rbrace) depth--;
    nfcxx_omp_take(out);
  } while (depth > 0);
}

/* The tokens of the statement that starts at the current one. */
static void nfcxx_omp_take_statement(a_token_cache *out)
{
  a_token_kind k = curr_token;
  if (k == tok_lbrace) { nfcxx_omp_take_group(out); return; }
  if (k == tok_for || k == tok_while || k == tok_if || k == tok_switch) {
    while (curr_token != tok_lparen && curr_token != tok_lbrace && curr_token != tok_semicolon && curr_token != tok_end_of_source) nfcxx_omp_take(out);
    if (curr_token == tok_lparen) nfcxx_omp_take_group(out);
    nfcxx_omp_take_statement(out);
    if (k == tok_if && curr_token == tok_else) { nfcxx_omp_take(out); nfcxx_omp_take_statement(out); }
    return;
  }
  if (k == tok_do || k == tok_try) {
    nfcxx_omp_take(out);
    nfcxx_omp_take_statement(out);
    while (k == tok_try && curr_token == tok_catch) {
      nfcxx_omp_take(out);
      if (curr_token == tok_lparen) nfcxx_omp_take_group(out);
      nfcxx_omp_take_statement(out);
    }
    if (k == tok_try) return;
  }
  while (curr_token != tok_semicolon && curr_token != tok_end_of_source && curr_token != tok_rbrace) {
    if (curr_token == tok_lparen || curr_token == tok_lbracket || curr_token == tok_lbrace) nfcxx_omp_take_group(out); else nfcxx_omp_take(out);
  }
  if (curr_token == tok_semicolon) nfcxx_omp_take(out);
}

/* The last parallel or teams construct that was met: where it is, and the scope around it. */
static a_source_position nfcxx_omp_region;
static long nfcxx_omp_region_scope = -1;
static a_routine_ptr nfcxx_omp_region_routine;
static char *nfcxx_omp_privates;       /* `|NAME|...|`: what clauses of the function's constructs have named as private */

static int nfcxx_omp_before(a_source_position *a, a_source_position *b) { return a->seq < b->seq || (a->seq == b->seq && a->column < b->column); }

/* Can the local variable v be private here, so that a task gets a copy? The lowering decides that; this keeps the front end from making the
   copy constructor of a class for a variable that is shared, which may have none. */
static int nfcxx_omp_maybe_private(a_variable_ptr v, const char *name)
{
  int n;
  if (nfcxx_omp_region_scope < 0 || !nfcxx_omp_before(&v->source_corresp.decl_position, &nfcxx_omp_region)) return 1;
  if (strstr(nfcxx_omp_privates, nfcxx_omp_cat("|", name, "|", (char *)NULL)) != NULL) return 1;
  /* after the region: then the scope around that is closed, or the innermost */
  if ((long)scope_stack_top().number == nfcxx_omp_region_scope && nfcxx_omp_before(&nfcxx_omp_region, &pos_curr_token)) return 1;
  for (n = depth_scope_stack; n > 0; n--) if ((long)scope_stack[n].number == nfcxx_omp_region_scope) return 0;
  return 1;
}

/* A task or taskloop: the hidden statements for the local objects of classes that it names, and `implicit:NAMES`. same: a construct that
   starts a region is on this statement too. target: only the arrays of variable length are looked for (VN:NAME tells the back end that a
   reference means one). */
static void nfcxx_omp_implicit(a_pending_pragma_list *list, int same, int target)
{
  a_token_cache body, again;
  size_t i, n;
  int vla;
  char *names = nfcxx_omp_cat("", (char *)NULL), *said = nfcxx_omp_cat("|", (char *)NULL);
  for (a_shared_pending_pragma &spp : *list)
    if (spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized && spp->pragma_text != NULL && (target || strstr(spp->pragma_text, "task") != NULL))      /* not of a construct around the task */
      for (const char *p = spp->pragma_text; *p != '\0'; ) { char *w = nfcxx_omp_word(&p); if (w[0] != '\0') said = nfcxx_omp_cat(said, w, "|", (char *)NULL); else if (*p != '\0') p++; }
  if (!target)
    for (a_shared_pending_pragma &spp : *list)      /* nothing is copied; a class may have no copy constructor */
      if (spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized && spp->pragma_text != NULL && strstr(spp->pragma_text, "task") != NULL &&
          strstr(nfcxx_omp_key("", spp->pragma_text), "default(shared)") != NULL) return;
  nfcxx_omp_take_statement(&body);
  n = body.length();
  for (i = 0; i < n; i++) again.append_token(body[i]);
  rescan_cached_tokens(&again);
  for (i = 0; i < n; i++) {
    a_symbol_header_ptr h;
    a_symbol_locator loc;
    a_symbol_ptr sym;
    a_variable_ptr v;
    a_type_ptr t;
    char *name;
    if (!body[i]->is_identifier() || (h = body[i]->get_symbol_locator()->symbol_header) == NULL || h->identifier == NULL) continue;
    if (i > 0) { a_token_kind k = body[i - 1]->get_kind(); if (k == tok_period || k == tok_arrow || k == tok_colon_colon) continue; }
    name = nfcxx_omp_trim(h->identifier, h->identifier + h->identifier_length);
    if (strstr(nfcxx_omp_cat("|", names, "|", (char *)NULL), nfcxx_omp_cat("|", name, "|", (char *)NULL)) != NULL) continue;
    clear_locator(&loc, &pos_curr_token);
    (void)find_symbol(name, h->identifier_length, &loc);
    sym = normal_id_lookup(&loc, IDL_NO_OPTIONS);
    if (sym != NULL) reduce_projection_symbol_to_fundamental_symbol(sym);
    if (sym == NULL || !symbol_is(sym, sk_variable) || (v = variable_for_symbol(sym)) == NULL || v->type == NULL || var_has_static_or_thread_storage_duration(v)) continue;
    vla = (t = nfcxx_omp_name_type(name)) != NULL && t->kind == (a_type_kind)tk_array && is_vla_type(t);
    if (target) {
      names = nfcxx_omp_cat(names, names[0] != '\0' ? "|" : "", name, (char *)NULL);
      if (vla) (void)nfcxx_omp_vla(name);
      continue;
    }
    if (C_mode() && !vla) continue;
    t = skip_typerefs(v->type);
    if (is_any_reference_type(t)) t = skip_typerefs(t->variant.pointer.type);
    while (t->kind == (a_type_kind)tk_array) t = skip_typerefs(t->variant.array.element_type);
    if (!vla && (!is_class_struct_union_type(t) || is_template_dependent_type(t) || is_trivially_copyable_type(t))) continue;
    if (strstr(said, nfcxx_omp_cat("|", name, "|", (char *)NULL)) != NULL && strstr(said, "firstprivate") == NULL) continue;
    if (same ? strstr(nfcxx_omp_privates, nfcxx_omp_cat("|", name, "|", (char *)NULL)) == NULL : !nfcxx_omp_maybe_private(v, name)) continue;
    nfcxx_omp_item("firstprivate", NULL, name);
    names = nfcxx_omp_cat(names, names[0] != '\0' ? "|" : "", name, (char *)NULL);
  }
  if (!target) (void)nfcxx_omp_hide(nfcxx_omp_cat("implicit:", names, (char *)NULL), "0");
}

/* default(private) and default(firstprivate) on parallel or teams, default(private) on a task: the local objects of classes and the arrays of
   variable length in the statement that no clause names are
   named in one, whose operations the front end then finds. A name that is declared there first is left alone. */
int nfcxx_omp_on_target(a_variable_ptr v);      /* be/nfcxx_omp.h */
/* map: what `defaultmap` of a target says about arrays and classes, instead; a scalar is firstprivate there without it. */
static void nfcxx_omp_defaults(a_pending_pragma *ppp, int map)
{
  a_token_cache body, again;
  const char *p = ppp->pragma_text;
  char *names = nfcxx_omp_cat("", (char *)NULL), *said = nfcxx_omp_cat("|", (char *)NULL), *text, *kind = NULL;
  size_t i, n;
  int region = 0, task = 0, target = 0, parts = 0, vla;
  if (strcmp(nfcxx_omp_word(&p), "omp") != 0) return;
  while (*(p += strspn(p, " \t\n,")) != '\0') {
    char *w = nfcxx_omp_word(&p);
    if (w[0] == '\0') return;
    if (strcmp(w, "parallel") == 0 || strcmp(w, "teams") == 0) region = 1;
    if (strcmp(w, "task") == 0 || strcmp(w, "taskloop") == 0) task = 1;
    if (strcmp(w, "target") == 0) target = map;
    if (nfcxx_omp_in(w, "|parallel|teams|simd|loop|")) parts = map;
    p += strspn(p, " \t\n");
    if (*p != '(') continue;
    text = nfcxx_omp_trim(p + 1, nfcxx_omp_upto(p + 1, "", 0));
    if (strcmp(w, map ? "defaultmap" : "default") == 0) {
      const char *c = nfcxx_omp_upto(text, ":", 0);
      if (*c == ':') {      /* only the variables of a category */
        if (nfcxx_omp_in(nfcxx_omp_trim(c + 1, c + strlen(c)), "|all|aggregate|")) kind = nfcxx_omp_trim(text, c);
      } else kind = text;
    }
    p = nfcxx_omp_upto(p + 1, "", 0);
    if (*p != '\0') p++;
    for (const char *q = text; *q != '\0'; ) { char *x = nfcxx_omp_word(&q); if (x[0] != '\0') said = nfcxx_omp_cat(said, x, "|", (char *)NULL); else if (*q != '\0') q++; }
  }
  if (map && !target) return;
  if (kind == NULL || !((strcmp(kind, "private") == 0 && (region || task || target)) || (strcmp(kind, "firstprivate") == 0 && (region || target)))) return;      /* (firstprivate of a task: nfcxx_omp_implicit) */
  nfcxx_omp_take_statement(&body);
  n = body.length();
  for (i = 0; i < n; i++) again.append_token(body[i]);
  rescan_cached_tokens(&again);
  for (i = 0; i < n; i++) {
    a_symbol_header_ptr h;
    a_symbol_locator loc;
    a_symbol_ptr sym;
    a_variable_ptr v;
    a_type_ptr t;
    char *name;
    if (!body[i]->is_identifier() || (h = body[i]->get_symbol_locator()->symbol_header) == NULL || h->identifier == NULL) continue;
    if (i > 0) { a_token_kind k = body[i - 1]->get_kind(); if (k == tok_period || k == tok_arrow || k == tok_colon_colon) continue; }
    name = nfcxx_omp_trim(h->identifier, h->identifier + h->identifier_length);
    if (strstr(said, nfcxx_omp_cat("|", name, "|", (char *)NULL)) != NULL) continue;
    said = nfcxx_omp_cat(said, name, "|", (char *)NULL);
    if (i > 0 && body[i - 1]->is_identifier()) continue;
    clear_locator(&loc, &pos_curr_token);
    (void)find_symbol(name, h->identifier_length, &loc);
    sym = normal_id_lookup(&loc, IDL_NO_OPTIONS);
    if (sym != NULL) reduce_projection_symbol_to_fundamental_symbol(sym);
    if (sym == NULL || !symbol_is(sym, sk_variable) || (v = variable_for_symbol(sym)) == NULL || v->type == NULL || (target ? nfcxx_omp_on_target(v) : var_has_static_or_thread_storage_duration(v))) continue;
    t = skip_typerefs(v->type);
    if (is_any_reference_type(t)) t = skip_typerefs(t->variant.pointer.type);
    if (target && (t->kind == (a_type_kind)tk_array || is_class_struct_union_type(t))) {
      names = nfcxx_omp_cat(names, names[0] != '\0' ? ", " : "", name, (char *)NULL);
      continue;
    }
    for (vla = 0; t->kind == (a_type_kind)tk_array; t = skip_typerefs(t->variant.array.element_type)) vla |= is_vla_type(t);
    if (!vla && (!is_class_struct_union_type(t) || is_template_dependent_type(t) || (is_trivially_copyable_type(t) && !type_has_nontrivial_default_constructor(t)))) continue;
    names = nfcxx_omp_cat(names, names[0] != '\0' ? ", " : "", name, (char *)NULL);
  }
  if (names[0] == '\0') return;
  if (parts) kind = nfcxx_omp_cat("__nfcxx_omp_first", (char *)NULL);      /* only the target's part of a combined directive */
  text = nfcxx_omp_cat(nfcxx_omp_trim(ppp->pragma_text, ppp->pragma_text + strlen(ppp->pragma_text)), " ", kind, "(", names, ")", (char *)NULL);
  nfcxx_omp_note(ppp->id_position.seq, ppp->id_position.column, ppp->pragma_text)->text = text;
  ppp->pragma_text = text;
}


static void nfcxx_omp_value(const char *kind, const char *text)
{
  if (text[strspn(text, "0123456789uUlL")] == '\0') return;      /* the back end reads a number itself */
  {
    char *value = kind[0] == 'I' ? nfcxx_omp_cat("((", text, ") ? 1 : 0)", (char *)NULL) : nfcxx_omp_cat("(long)(", text, ")", (char *)NULL), *key = nfcxx_omp_key(kind, text);
    an_expr_node_ptr e = nfcxx_omp_hide(key, value);
    /* objects made in it are destroyed after it: the value is kept over that */
    if (e != NULL && e->kind == enk_object_lifetime)
      (void)nfcxx_omp_hide(key, nfcxx_omp_cat("({ long __nfcxx_omp_v = ", value, "; __nfcxx_omp_v; })", (char *)NULL));
  }
}

/* The value of an integer constant expression, or other when it is none. */
static long nfcxx_omp_constant(const char *text, long other)
{
  an_expr_node_ptr e = nfcxx_omp_hide("", nfcxx_omp_cat("(long)(", text, ")", (char *)NULL));
  a_boolean over = FALSE;
  while (e != NULL && e->kind == enk_operation && e->variant.operation.kind == (an_expr_operator_kind)eok_cast) e = e->variant.operation.operands;
  if (e == NULL || e->kind != enk_constant || e->variant.constant.ptr->kind != (a_constant_repr_kind)ck_integer) return other;
  return (long)value_of_integer_constant(e->variant.constant.ptr, &over);
}

static long nfcxx_omp_number(const char *text) { return nfcxx_omp_constant(text, 0); }
static int nfcxx_omp_condition(const char *text)
{
  long v = nfcxx_omp_constant(nfcxx_omp_cat("(", text, ") ? 1 : 0", (char *)NULL), -1);
  return v < 0 ? -1 : v != 0;
}

/* `metadirective when(SELECTOR: DIRECTIVE) ... default(DIRECTIVE)`: the line with the directive that is chosen, or NULL when that is not
   known when the program is compiled. */
typedef struct nfcxx_omp_chain { int n; char *cond[32], *dir[32], *other; } nfcxx_omp_chain;
static const char *nfcxx_omp_constructs(void);
static char *nfcxx_omp_choose(const char *p, nfcxx_omp_chain *chain)
{
  char *dir[32], *traits[32], *dyn[32], *best = NULL;
  long score[32], top = -1;
  int n = 0, i, k, some = 0;
  chain->n = 0;
  while (*(p += strspn(p, " \t\n,")) != '\0') {
    char *w = nfcxx_omp_word(&p);
    const char *a, *b, *q;
    p += strspn(p, " \t\n");
    if (*p != '(' || n == 32) return NULL;
    a = p + 1;
    b = nfcxx_omp_upto(a, "", 0);
    if (*b != ')') return NULL;
    p = b + 1;
    if (nfcxx_omp_in(w, "|default|otherwise|")) {
      if (best == NULL) best = nfcxx_omp_trim(a, b);
      continue;
    }
    if (strcmp(w, "when") != 0 || *(q = nfcxx_omp_upto(a, ":", 0)) != ':') return NULL;
    k = nfcxx_omp_matches(nfcxx_omp_trim(a, q), &traits[n], &score[n], nfcxx_omp_condition, nfcxx_omp_constructs(), &dyn[n]);
    if (k < 0) return NULL;
    if (k > 0) { some |= dyn[n] != NULL; dir[n++] = nfcxx_omp_trim(q + 1, b); }
  }
  for (i = 0; i < n; i++) {
    for (k = 0; k < n && score[i] != 0; k++) if (k != i && nfcxx_omp_part_of(traits[i], traits[k])) score[i] = 0;
    if (score[i] > top && !some) { top = score[i]; best = dir[i]; }
  }
  if (some) {      /* conditions of the running program: the one with the highest score that holds */
    for (;;) {
      for (i = 0, k = -1; i < n; i++) if (score[i] >= 0 && (k < 0 || score[i] > score[k])) k = i;
      if (k < 0) break;
      score[k] = -1;
      if (dyn[k] == NULL) { best = dir[k]; break; }
      chain->cond[chain->n] = dyn[k];
      chain->dir[chain->n++] = nfcxx_omp_cat("omp ", dir[k][0] == '\0' ? "nothing" : dir[k], (char *)NULL);
    }
    chain->other = nfcxx_omp_cat("omp ", best == NULL || best[0] == '\0' ? "nothing" : best, (char *)NULL);
    return NULL;
  }
  return nfcxx_omp_cat("omp ", best == NULL || best[0] == '\0' ? "nothing" : best, (char *)NULL);
}

/* The depend clauses of a directive, of which one has an iterator: libgomp's whole array (ir_omp_depend has its layout), made and filled by
   a statement expression that the lowering runs. Its memory is malloc's, which the lowering frees. */
static void nfcxx_omp_depend_iterators(const char *p)
{
  static const char *const kinds[] = { "out", "0", "inout", "0", "mutexinoutset", "1", "in", "2", "inoutset", "3", "depobj", "4", NULL };
  char *key = nfcxx_omp_cat("DI:", (char *)NULL), *count = nfcxx_omp_cat("", (char *)NULL), *fill = count;
  while (*(p += strspn(p, " \t\n,")) != '\0') {
    char *w = nfcxx_omp_word(&p), *loops = nfcxx_omp_cat("", (char *)NULL), *kind;
    const char *a, *b, *q, *k = NULL;
    int i;
    p += strspn(p, " \t\n");
    if (*p != '(') { if (w[0] == '\0') return; continue; }
    a = ++p;
    b = nfcxx_omp_upto(p, "", 0);
    if (*b != ')') return;
    p = b + 1;
    if (strcmp(w, "depend") != 0) continue;
    key = nfcxx_omp_cat(key, nfcxx_omp_trim(a, b), "|", (char *)NULL);
    q = a + strspn(a, " \t\n");
    if (strncmp(q, "iterator", 8) == 0 && q[8 + strspn(q + 8, " \t\n")] == '(') {
      const char *x = strchr(q, '(') + 1, *y = nfcxx_omp_upto(x, "", 0);
      if (*y != ')') return;
      while (x < y) {       /* [TYPE] NAME = FIRST : END [: STEP] */
        const char *e = nfcxx_omp_upto(x, ",", 0), *eq = nfcxx_omp_upto(x, "=,", 0), *c1, *c2, *n;
        char *decl, *var, *lo, *hi, *step;
        if (*eq != '=' || *(c1 = nfcxx_omp_upto(eq + 1, ":,", 0)) != ':') return;
        c2 = nfcxx_omp_upto(c1 + 1, ":,", 0);
        decl = nfcxx_omp_trim(x, eq);
        for (n = decl + strlen(decl); n > decl && (n[-1] == '_' || (n[-1] >= '0' && n[-1] <= '9') || (n[-1] >= 'a' && n[-1] <= 'z') || (n[-1] >= 'A' && n[-1] <= 'Z')); n--) ;
        var = nfcxx_omp_trim(n, decl + strlen(decl));
        if (var[0] == '\0') return;
        if (n == decl) decl = nfcxx_omp_cat("int ", var, (char *)NULL);
        lo = nfcxx_omp_trim(eq + 1, c1);
        hi = nfcxx_omp_trim(c1 + 1, c2);
        step = *c2 == ':' ? nfcxx_omp_trim(c2 + 1, e) : nfcxx_omp_cat("1", (char *)NULL);
        loops = nfcxx_omp_cat(loops, "for (", decl, " = (", lo, "); (", step, ") > 0 ? ", var, " < (", hi, ") : ", var, " > (", hi, "); ", var, " += (", step, ")) ", (char *)NULL);
        x = *e == ',' ? e + 1 : e;
      }
      a = y + 1 + strspn(y + 1, " \t\n");
      if (*a != ',') return;
      a++;
    }
    if (*(q = nfcxx_omp_upto(a, ":", 0)) != ':') return;
    kind = nfcxx_omp_trim(a, q);
    for (i = 0; kinds[i] != NULL; i += 2) if (strcmp(kinds[i], kind) == 0) k = kinds[i + 1];
    if (k == NULL) return;
    for (q++; q < b; q++) {
      const char *e = nfcxx_omp_upto(q, ",", 0);
      char *item = nfcxx_omp_trim(q, e), *base, *c, *last, *at;
      if (!nfcxx_omp_section(item, &base, &c, &last)) c = item;
      if (item[0] != '\0') {
        int all = strcmp(item, "omp_all_memory") == 0;
        const char *loops1 = all ? "" : loops, *in = all ? "3" : k;      /* all of the memory: once, which libgomp takes only as an omp_depend_t */
        at = all ? nfcxx_omp_cat("0", (char *)NULL) : nfcxx_omp_cat("(long)(void *)&(", c, ")", (char *)NULL);
        count = nfcxx_omp_cat(count, loops1, "__nfcxx_omp_n[", in, "]++; ", (char *)NULL);
        if (in[0] == '3')      /* an inoutset item is an omp_depend_t made here: the address and the kind */
          fill = nfcxx_omp_cat(fill, loops1, "{ __nfcxx_omp_d[__nfcxx_omp_x] = ", at, "; __nfcxx_omp_d[__nfcxx_omp_x + 1] = ", all ? "3" : "5", "; "
                               "__nfcxx_omp_d[__nfcxx_omp_i[3]++] = (long)(void *)&__nfcxx_omp_d[__nfcxx_omp_x]; __nfcxx_omp_x += 2; } ", (char *)NULL);
        else fill = nfcxx_omp_cat(fill, loops1, "__nfcxx_omp_d[__nfcxx_omp_i[", k, "]++] = ", at, "; ", (char *)NULL);
      }
      q = e;
      if (*q != ',') break;
    }
  }
  (void)nfcxx_omp_hide(nfcxx_omp_key("", key), nfcxx_omp_cat(
    "({ long __nfcxx_omp_n[5] = { 0, 0, 0, 0, 0 }, __nfcxx_omp_i[5], __nfcxx_omp_x, *__nfcxx_omp_d; ", count,
    "__nfcxx_omp_i[0] = 5; __nfcxx_omp_i[1] = 5 + __nfcxx_omp_n[0]; __nfcxx_omp_i[2] = __nfcxx_omp_i[1] + __nfcxx_omp_n[1]; "
    "__nfcxx_omp_i[3] = __nfcxx_omp_i[2] + __nfcxx_omp_n[2]; __nfcxx_omp_i[4] = __nfcxx_omp_i[3] + __nfcxx_omp_n[3]; "
    "__nfcxx_omp_x = __nfcxx_omp_i[4] + __nfcxx_omp_n[4]; "
    "__nfcxx_omp_d = (long *)", C_mode() ? "__builtin_malloc" : "::operator new", "((unsigned long)(__nfcxx_omp_x + 2 * __nfcxx_omp_n[3]) * sizeof(long)); "
    "__nfcxx_omp_d[0] = 0; __nfcxx_omp_d[1] = __nfcxx_omp_x - 5; __nfcxx_omp_d[2] = __nfcxx_omp_n[0]; __nfcxx_omp_d[3] = __nfcxx_omp_n[1]; "
    "__nfcxx_omp_d[4] = __nfcxx_omp_n[2]; ", fill, "(void *)__nfcxx_omp_d; })", (char *)NULL));
}

/* The variants that directives name for the function whose body is being read, as calls with its parameters: a template then gets the
   instance for this one, and `v<T>` means what it does here. DV:LINE, with the function in `routine`. */
static void nfcxx_omp_name_variants(void)
{
  a_routine_ptr r = current_routine_entry();
  nfcxx_omp_varied *x;
  if (r == NULL || C_mode() || is_template_dependent_context()) return;
  for (x = *nfcxx_omp_varieds(); x != NULL; x = x->next) {
    const char *p, *e;
    char *name, *args = nfcxx_omp_cat("", (char *)NULL), *key = NULL;
    char num[40];
    a_variable_ptr v;
    int ok = 1;
    if (x->routine != (void *)r || x->done || nfcxx_omp_inherited(x)) continue;
    x->done = 1;
    if ((p = strstr(x->text, "variant")) == NULL || (p = strchr(p, '(')) == NULL || *(e = nfcxx_omp_upto(p + 1, "", 0)) != ')') continue;
    name = nfcxx_omp_trim(p + 1, e);
    if (r->assoc_template != NULL) x->settled = nfcxx_omp_settled(x->text, nfcxx_omp_number);
    if (strchr(name, '<') == NULL && r->assoc_template == NULL) continue;      /* the lowering finds it by its name */
    for (v = scope_stack[depth_innermost_function_scope].il_scope->variant.routine.parameters; v != NULL; v = v->next) {
      const char *n = v->source_corresp.name;
      if (n == NULL) { ok = 0; break; }
      args = nfcxx_omp_cat(args, args[0] != '\0' ? ", " : "", cpp11_mode ? "static_cast<__decltype(" : "", cpp11_mode ? n : "", cpp11_mode ? ") &&>(" : "", n, cpp11_mode ? ")" : "", (char *)NULL);
    }
    if (!ok) { x->done = r->assoc_template == NULL; continue; }      /* a parameter without a name: nfcxx_omp_undefined_variants */
    snprintf(num, sizeof num, "DV:%lu", x->seq);
    key = nfcxx_omp_cat(num, (char *)NULL);
    (void)nfcxx_omp_hide(key, nfcxx_omp_cat(name, "(", args, ")", (char *)NULL));
    (*nfcxx_omp_hiddens())->routine = (void *)r;
  }
}

/* The hidden statements for the clauses of one directive. */
static void nfcxx_omp_clauses(const char *p, nfcxx_omp_text *line)
{
  char *w = nfcxx_omp_word(&p), *name;
  const char *dir = p;
  int iterators = 0;
  if (strcmp(w, "omp") != 0) return;
  { const char *q = p; name = nfcxx_omp_word(&q); }
  if (current_routine_entry() != nfcxx_omp_region_routine) {
    nfcxx_omp_region_routine = current_routine_entry();
    nfcxx_omp_region_scope = -1;
    nfcxx_omp_privates = nfcxx_omp_cat("|", (char *)NULL);
  }
  {
    const char *q = p;
    if (strcmp(nfcxx_omp_word(&q), "declare") == 0) return;
    q = p;
    if (strcmp(nfcxx_omp_word(&q), "threadprivate") == 0) {
      line->local = 1;
      for (q += strspn(q, " \t("); *q != '\0' && *q != ')'; ) {
        const char *e = nfcxx_omp_upto(q, ",", 0);
        char *item = nfcxx_omp_trim(q, e);
        if (item[0] != '\0') {
          a_variable_ptr v = nfcxx_omp_item_var(nfcxx_omp_hide(nfcxx_omp_key("T:", item), nfcxx_omp_cat("&", item, (char *)NULL)));
          if (!C_mode() && v == NULL && is_template_dependent_context()) (*nfcxx_omp_hiddens())->key[0] = 't';      /* not known before an instance */
          if (!C_mode() && v != NULL && var_has_static_or_thread_storage_duration(v)) {
            v->is_thread_local = TRUE;
            (void)nfcxx_omp_thread_marked(v, 1);
            (*nfcxx_omp_hiddens())->key[0] = 't';        /* done */
          }
        }
        q = *e == ',' ? e + 1 : e;
      }
      return;
    }
  }
  while (*(p += strspn(p, " \t\n,")) != '\0') {
    const char *a, *b, *q;
    char *op = NULL;
    w = nfcxx_omp_word(&p);
    p += strspn(p, " \t\n");
    if (*p != '(') { if (w[0] == '\0') return; continue; }
    a = ++p;
    b = nfcxx_omp_upto(p, "", 0);
    if (*b != ')') return;
    p = b + 1;
    if (strcmp(w, "__nfcxx_omp_first") == 0) w = nfcxx_omp_cat("firstprivate", (char *)NULL);
    if (nfcxx_omp_in(w, "|private|firstprivate|lastprivate|copyin|copyprivate|reduction|in_reduction|task_reduction|detach|")) {
      if (strstr(w, "reduction") != NULL) {
        q = nfcxx_omp_upto(a, ",:", 0);
        if (*q == ',' && *nfcxx_omp_upto(a, ":", 0) == ':') { if (strcmp(nfcxx_omp_trim(a, q), "inscan") == 0) w = nfcxx_omp_cat("inscan", (char *)NULL); a = q + 1; q = nfcxx_omp_upto(a, ":", 0); }     /* reduction(default, +: ...) */
        if (*q != ':') continue;
        op = nfcxx_omp_key("", nfcxx_omp_trim(a, q));
        a = q + 1;
      } else if (*(q = nfcxx_omp_upto(a, ":", 0)) == ':') {
        if (strcmp(w, "lastprivate") != 0) continue;
        a = q + 1;                                                      /* lastprivate(conditional: ...) */
      }
      for (q = a; q < b; q = *q == ',' ? q + 1 : b) {
        const char *e = nfcxx_omp_upto(q, ",", 0);
        char *item = nfcxx_omp_trim(q, e);
        if (item[0] != '\0' && strchr(item, '[') == NULL) nfcxx_omp_item(strcmp(w, "lastprivate") == 0 && nfcxx_omp_firsts(dir, item) ? "copyprivate" : w, op, item);      /* assigned only */
        else if (item[0] != '\0' && op != NULL) nfcxx_omp_section_item(w, op, item);
        if (strncmp(w, "copy", 4) != 0) nfcxx_omp_privates = nfcxx_omp_cat(nfcxx_omp_privates, item, "|", (char *)NULL);
        q = e;
        if (*q != ',') break;
      }
    } else if (nfcxx_omp_in(w, "|priority|device|filter|thread_limit|collapse|ordered|grainsize|num_tasks|num_teams|if|final|novariants|nocontext|nowait|nogroup|")) {
      q = nfcxx_omp_upto(a, ":?", 0);
      if (*q == ':') { if (strcmp(w, "num_teams") == 0) nfcxx_omp_value("E:", nfcxx_omp_trim(a, q)); a = q + 1; }
      nfcxx_omp_value(strcmp(w, "if") == 0 || strcmp(w, "final") == 0 || (w[0] == 'n' && w[1] == 'o') ? "I:" : "E:", nfcxx_omp_trim(a, b));
    } else if (nfcxx_omp_in(w, "|schedule|dist_schedule|")) {
      while (*(q = nfcxx_omp_upto(a, ":", 0)) == ':') a = q + 1;
      q = nfcxx_omp_upto(a, ",", 0);
      if (*q == ',') {
        char *k = nfcxx_omp_trim(a, q);
        if (strcmp(k, "monotonic") == 0 || strcmp(k, "nonmonotonic") == 0) { a = q + 1; q = nfcxx_omp_upto(a, ",", 0); }
        if (*q == ',') nfcxx_omp_value("E:", nfcxx_omp_trim(q + 1, b));
      }
    } else if (nfcxx_omp_in(w, "|num_threads|sizes|partial|counts|")) {
      if (strcmp(w, "num_threads") == 0 && *(q = nfcxx_omp_upto(a, ":?,", 0)) == ':') a = q + 1;
      for (q = a; q < b; q = *q == ',' ? q + 1 : b) {
        const char *e = nfcxx_omp_upto(q, ",", 0);
        char *item = nfcxx_omp_trim(q, e);
        if (strcmp(item, "omp_fill") != 0) nfcxx_omp_value("E:", item);
        q = e;
      }
    } else if (strcmp(w, "apply") == 0) {      /* the clauses of the directives in it */
      if (*(q = nfcxx_omp_upto(a, ":", 0)) == ':') a = q + 1;
      for (q = a; q < b; q = *q == ',' ? q + 1 : b) {
        const char *e = nfcxx_omp_upto(q, ",", 0);
        nfcxx_omp_clauses(nfcxx_omp_cat("omp ", nfcxx_omp_trim(q, e), (char *)NULL), line);
        q = e;
      }
    } else if (strcmp(w, "linear") == 0) {
      const char *end = nfcxx_omp_upto(a, ":", 0);
      if (*end == ':') nfcxx_omp_value("E:", nfcxx_omp_trim(end + 1, b));
      for (q = a; !C_mode() && q < end; q = *q == ',' ? q + 1 : end) {      /* a member: this->x */
        const char *e = nfcxx_omp_upto(q, ",:", 0);
        char *item = nfcxx_omp_trim(q, e);
        a_symbol_ptr sym = nfcxx_omp_name_symbol(item);
        if (sym != NULL && symbol_is(sym, sk_field)) nfcxx_omp_item_as(w, NULL, item, item);
        q = e;
      }
    } else if (strcmp(w, "message") == 0) {
      char *item = nfcxx_omp_trim(a, b);
      (void)nfcxx_omp_hide(nfcxx_omp_key("A:", item), nfcxx_omp_cat("(const char *)(", item, ")", (char *)NULL));
    } else if (strcmp(w, "allocate") == 0 && strcmp(name, "allocate") == 0) {      /* the directive: allocate(LIST) align(N) */
      const char *al = strstr(b, "align");
      long n = 0;
      while (al != NULL && al[5 + strspn(al + 5, " \t")] != '(') al = strstr(al + 5, "align");
      if (al != NULL) {
        const char *x = strchr(al, '(') + 1, *y = nfcxx_omp_upto(x, "", 0);
        n = nfcxx_omp_constant(nfcxx_omp_trim(x, y), -1);
      }
      if ((al = strstr(b, "allocator")) != NULL && *(al += 9 + strspn(al + 9, " \t")) == '(') {
        char *x = nfcxx_omp_trim(al + 1, nfcxx_omp_upto(al + 1, "", 0));
        if (strncmp(x, "omp_", 4) != 0) nfcxx_omp_value("E:", x);
      }
      line->local = 1;
      for (q = a; q < b; q = *q == ',' ? q + 1 : b) {
        const char *e = nfcxx_omp_upto(q, ",", 0);
        char *item = nfcxx_omp_trim(q, e);
        a_variable_ptr v = item[0] == '\0' ? NULL : nfcxx_omp_item_var(nfcxx_omp_hide("", nfcxx_omp_cat("__builtin_addressof(", item, ")", (char *)NULL)));
        if (v != NULL && (n & (n - 1)) == 0 && n > (long)alignment_of_variable(v)) v->alignment = (a_targ_alignment)n;
        if (item[0] != '\0') (void)nfcxx_omp_hide(nfcxx_omp_key(v != NULL && n >= 0 && (n & (n - 1)) == 0 ? "L:" : "L!:", item), "0");
        q = e;
      }
    } else if (strcmp(w, "allocate") == 0) {      /* the clause: an allocator of the program's is an expression */
      const char *c = nfcxx_omp_upto(a, ":", 0);
      for (q = a; *c == ':' && q < c; q = *q == ',' ? q + 1 : q) {
        const char *e = nfcxx_omp_upto(q, ",:", 0), *k = q;
        char *kw = nfcxx_omp_word(&k), *x = nfcxx_omp_trim(q, e);
        k += strspn(k, " \t\n");
        if (strcmp(kw, "allocator") == 0 && *k == '(') { const char *y = nfcxx_omp_upto(k + 1, "", 0); x = nfcxx_omp_trim(k + 1, y); }
        else if (strcmp(kw, "align") == 0 && *k == '(') x = nfcxx_omp_cat("", (char *)NULL);
        if (x[0] != '\0' && strncmp(x, "omp_", 4) != 0) nfcxx_omp_value("E:", x);
        q = e;
      }
    } else if (strcmp(w, "depobj") == 0) {
      char *item = nfcxx_omp_trim(a, b);
      (void)nfcxx_omp_hide(nfcxx_omp_key("A:", item), nfcxx_omp_cat("(void *)&(", item, ")", (char *)NULL));
    } else if (strcmp(w, "depend") == 0) {
      const char *k = a;
      char *kw = nfcxx_omp_word(&k);
      if (strcmp(kw, "iterator") == 0 && k[strspn(k, " \t\n")] == '(' && !iterators++) nfcxx_omp_depend_iterators(dir);
      if (!nfcxx_omp_in(kw, "|in|out|inout|mutexinoutset|inoutset|depobj|") || *(q = nfcxx_omp_upto(a, ":", 0)) != ':') continue;
      for (q++; q < b; q++) {
        const char *e = nfcxx_omp_upto(q, ",", 0);
        char *item = nfcxx_omp_trim(q, e), *base, *c, *last;
        if (!nfcxx_omp_section(item, &base, &c, &last)) c = item;      /* an array section stands for its first element */
        if (item[0] != '\0' && strcmp(item, "omp_all_memory") != 0) (void)nfcxx_omp_hide(nfcxx_omp_key("A:", item), nfcxx_omp_cat("(void *)&(", c, ")", (char *)NULL));
        q = e;
        if (*q != ',') break;
      }
    }
  }
}

/* ---- loops over objects of classes ---- */

typedef struct nfcxx_omp_part { int a, b; } nfcxx_omp_part;      /* tokens [a, b) of the loop's head */

static void nfcxx_omp_put(a_token_cache *out, a_token_cache &head, nfcxx_omp_part p)
{
  int i;
  for (i = p.a; i < p.b; i++) {
    a_cached_token t(*head[(size_t)i]);
    t.set_seq_number(assign_new_token_sequence_number());        /* the parser finds a range of tokens by their numbers, which must go up */
    out->append_token(t);
  }
}

static int nfcxx_omp_is_var(a_token_cache &head, int i, const char *var)
{
  a_symbol_header_ptr h;
  if (!head[(size_t)i]->is_identifier()) return 0;
  h = head[(size_t)i]->get_symbol_locator()->symbol_header;
  return h != NULL && h->identifier != NULL && strcmp(h->identifier, var) == 0;
}

static void nfcxx_omp_put(a_token_cache *out, const char *text, a_source_position *pos)
{
  insert_string_into_token_stream(nfcxx_omp_cat(text, " __nfcxx_omp_end", (char *)NULL), /*insert_after=*/FALSE, /*p_expand_macros=*/FALSE, /*suspend_caching=*/TRUE, *pos);
  while (curr_token != tok_identifier || strcmp(locator_for_curr_id.symbol_header->identifier, "__nfcxx_omp_end") != 0) {
    cache_curr_token(out);
    (void)get_token_to_be_cached();
  }
  (void)get_token_to_be_cached();
}

/* 1 when one of the directives has this clause, naming var. */
static int nfcxx_omp_clause_names(a_pending_pragma_list *list, const char *clause, const char *var)
{
  for (a_shared_pending_pragma &spp : *list) {
    const char *p = spp->pragma_text, *q;
    while (p != NULL && *p != '\0') {
      char *w = nfcxx_omp_word(&p);
      if (w[0] == '\0') { if (*p != '\0') p++; continue; }
      if (strcmp(w, clause) != 0) continue;
      p += strspn(p, " \t(");
      for (q = nfcxx_omp_upto(p, "", 0); p < q; ) { w = nfcxx_omp_word(&p); if (strcmp(w, var) == 0) return 1; if (w[0] == '\0') p++; }
    }
  }
  return 0;
}

/* The directives of a loop that was written again, for the `for` token with this number (scanning the loop's head can instantiate
   functions with loops of their own). */
typedef struct nfcxx_omp_move { a_token_sequence_number at; a_pending_pragma_list *list; int fresh; struct nfcxx_omp_move *next; } nfcxx_omp_move;
static nfcxx_omp_move *nfcxx_omp_moved;

/* The constructs around the code being read, of one function: "|parallel|for|". A statement leaves them as it found them (nfcxx_omp_guard,
   in the function that reads a statement). */
static char *nfcxx_omp_traits;
static a_routine_ptr nfcxx_omp_traits_routine;
struct nfcxx_omp_guard {
  char *was;
  a_routine_ptr routine;
  nfcxx_omp_guard() : was(nfcxx_omp_traits), routine(nfcxx_omp_traits_routine) {}
  ~nfcxx_omp_guard() { nfcxx_omp_traits = was; nfcxx_omp_traits_routine = routine; }
};
static const char *nfcxx_omp_constructs(void)
{
  return nfcxx_omp_traits != NULL && nfcxx_omp_traits_routine == current_routine_entry() ? nfcxx_omp_traits : "|";
}

/* One loop of the nest. */
typedef struct nfcxx_omp_head {
  a_token_cache t, whole;                             /* `for (...)`; whole: as it was written, when t has a member's name alone */
  int set;                                            /* the program's variable is not declared again: it is private to the construct, and set */
  int kind;                                           /* 0: a loop over a number, or not understood; 1: over an object of a class; 2: range-based */
  int braces;                                         /* `{` before it */
  int own, last, down, also, lead;                          /* own: its variable is declared before the loop, last: and `lastprivate`; also: <= or >=; lead: the step starts with + or - */
  const char *var;
  char *name;                                         /* var as it is written before its first value: `T::t` */
  int member;                                         /* it is a member of the object */
  nfcxx_omp_part type, decl, init, bound, step, range;
} nfcxx_omp_head;

/* The first token of the name that ends with token i: `this->T<int>::t`. */
static int nfcxx_omp_name_start(a_token_cache &head, int i)
{
  while (i >= 3 && head[(size_t)i - 1]->get_kind() == tok_colon_colon) {
    int k = i - 2, depth = 0;
    if (head[(size_t)k]->get_kind() == tok_gt)
      do {
        if (head[(size_t)k]->get_kind() == tok_gt) depth++; else if (head[(size_t)k]->get_kind() == tok_lt) depth--;
        k--;
      } while (depth > 0 && k > 1);
    if (!head[(size_t)k]->is_identifier()) break;
    i = k;
  }
  if (i >= 4 && head[(size_t)i - 1]->get_kind() == tok_arrow && head[(size_t)i - 2]->get_kind() == tok_this) i -= 2;
  return i;
}

/* A loop over a member of the object, whose name is that of the token before the `=` at eq: h->t gets the member's name alone wherever it
   is written with its class, and h->whole the tokens as they were. The new place of the `=`. */
static int nfcxx_omp_member_head(nfcxx_omp_head *h, int eq, int *semi)
{
  a_token_cache part;
  int i, k, n = (int)h->t.length(), from = nfcxx_omp_name_start(h->t, eq - 1), at = eq, s0 = semi[0], s1 = semi[1];
  char *text = nfcxx_omp_cat("", (char *)NULL);
  for (i = from; i < eq; i++) {
    a_token_kind kind = h->t[(size_t)i]->get_kind();
    a_symbol_header_ptr sh = h->t[(size_t)i]->is_identifier() ? h->t[(size_t)i]->get_symbol_locator()->symbol_header : NULL;
    const char *w = sh != NULL ? nfcxx_omp_trim(sh->identifier, sh->identifier + sh->identifier_length) : kind == tok_colon_colon ? "::" : kind == tok_lt ? "<" : kind == tok_gt ? ">" :
                    kind == tok_arrow ? "->" : kind == tok_this ? "this" : kind == tok_comma ? "," : kind == tok_star ? "*" : kind == tok_int ? "int" : kind == tok_long ? "long" : NULL;
    if (w == NULL) return -1;
    text = nfcxx_omp_cat(text, w, " ", (char *)NULL);
  }
  h->name = text;
  for (i = 0; i < n; i++) h->whole.append_token(h->t[(size_t)i]);
  for (i = 0; i < n; i++) part.append_token(h->whole[(size_t)i]);
  h->t.clear();
  for (i = 0; i < n; i++) {
    for (k = i; k < n && k < i + 40; k++) if (nfcxx_omp_is_var(part, k, h->var) && nfcxx_omp_name_start(part, k) == i) break;
    if (k < n && k < i + 40 && k > i) i = k;
    if (i == eq) at = (int)h->t.length();
    if (i == semi[0]) s0 = (int)h->t.length();
    if (i == semi[1]) s1 = (int)h->t.length();
    h->t.append_token(part[(size_t)i]);
  }
  semi[0] = s0;
  semi[1] = s1;
  return at;
}

/* Is one of words a word of the directive's text, outside of the parentheses? */
static int nfcxx_omp_says(const char *p, const char *words)
{
  if (p == NULL || strcmp(nfcxx_omp_word(&p), "omp") != 0) return 0;
  for (;;) {
    char *w = nfcxx_omp_word(&p);
    if (w[0] == '\0') return 0;
    if (nfcxx_omp_in(w, words)) return 1;
    p += strspn(p, " \t\n,");
    if (*p == '(') { p = nfcxx_omp_upto(p + 1, "", 0); if (*p != '\0') p++; p += strspn(p, " \t\n,"); }
  }
}

/* The loop's variable is a member that no clause names: it is private to the construct. */
static void nfcxx_omp_member_private(nfcxx_omp_head *h, a_pending_pragma_list *list)
{
  static const char *const own[] = { "private", "firstprivate", "lastprivate", "linear", NULL };
  int i;
  for (i = 0; own[i] != NULL; i++) if (nfcxx_omp_clause_names(list, own[i], h->var)) return;
  for (a_shared_pending_pragma &spp : *list) {
    char *text;
    if (spp->descr_ptr->kind != (a_pragma_kind)pk_unrecognized || !nfcxx_omp_says(spp->pragma_text, "|for|distribute|taskloop|")) continue;
    text = nfcxx_omp_cat(nfcxx_omp_trim(spp->pragma_text, spp->pragma_text + strlen(spp->pragma_text)), " private(", h->name, ")", (char *)NULL);
    nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, spp->pragma_text)->text = text;
    spp->pragma_text = text;
    return;
  }
}

/* With `simd` and `loop` the variable has its value after the loop: when no clause names it, the directive gets `lastprivate(var)`. */
static void nfcxx_omp_last_by_rule(nfcxx_omp_head *h, a_pending_pragma_list *list)
{
  if (!h->own || h->last || nfcxx_omp_clause_names(list, "private", h->var)) return;
  for (a_shared_pending_pragma &spp : *list) {
    if (spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized && nfcxx_omp_says(spp->pragma_text, "|simd|loop|")) {
      char *text = nfcxx_omp_cat(nfcxx_omp_trim(spp->pragma_text, spp->pragma_text + strlen(spp->pragma_text)), " lastprivate(", h->name, ")", (char *)NULL);
      nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, spp->pragma_text)->text = text;
      spp->pragma_text = text;
      h->last = 1;
      return;
    }
  }
}

/* Read the tokens of a loop's head: 0 when there is none. */
static int nfcxx_omp_read_head(nfcxx_omp_head *h, a_pending_pragma_list *list, nfcxx_omp_head *outer, int nouter)
{
  a_source_position pos = pos_curr_token;
  a_token_cache &head = h->t;
  int depth = 0, colon = -1, semi[3], semis = 0, question = 0, again = 0, n, eq = -1, a, b, rel = 0, i, k;
  a_symbol_header_ptr sh;
  if (curr_token != tok_for) return 0;
  nfcxx_omp_take(&head);
  if (curr_token != tok_lparen) return 0;
  do {
    if (curr_token == tok_end_of_source) break;
    if (curr_token == tok_for) again = 1;                                      /* in a lambda: left alone */
    if (curr_token == tok_lparen || curr_token == tok_lbracket || curr_token == tok_lbrace) depth++;
    else if (curr_token == tok_rparen || curr_token == tok_rbracket || curr_token == tok_rbrace) depth--;
    else if (depth == 1) {
      n = (int)head.length();
      if (curr_token == tok_semicolon) { if (semis < 3) semi[semis] = n; semis++; }
      else if (curr_token == tok_quest_mark) question++;
      else if (curr_token == tok_colon) { if (question > 0) question--; else if (colon < 0) colon = n; }
      else if (curr_token == tok_assign && semis == 0 && eq < 0) eq = n;
    }
    nfcxx_omp_take(&head);
  } while (depth > 0);
  n = (int)head.length() - 1;                                                  /* the `)` */
  if (depth != 0 || again) return 1;
  if (semis == 0 && colon > 2 && cpp11_mode) {
    h->kind = 2;
    h->decl.a = 2; h->decl.b = colon;
    h->range.a = colon + 1; h->range.b = n;
    return 1;
  }
  if (semis != 2 || colon >= 0 || eq <= 2 || !head[(size_t)eq - 1]->is_identifier()) return 1;
  sh = head[(size_t)eq - 1]->get_symbol_locator()->symbol_header;
  h->var = sh != NULL ? sh->identifier : NULL;
  if (h->var == NULL) return 1;
  h->name = nfcxx_omp_trim(sh->identifier, sh->identifier + sh->identifier_length);
  if (nfcxx_omp_name_start(head, eq - 1) == 2 && (eq > 3 || (nfcxx_omp_name_type(h->name) == NULL && nfcxx_omp_is_member(h->name)))) {
    if ((eq = nfcxx_omp_member_head(h, eq, semi)) < 0) return 1;
    h->member = 1;
    n = (int)head.length() - 1;
  }
  h->own = eq == 3;
  if (h->own && !h->member) {      /* the type of a variable tells the kind */
    a_type_ptr t = nfcxx_omp_name_type(h->name);
    if (t != NULL && !is_class_struct_union_type(t) && !is_template_dependent_type(t)) return 1;
  }
  h->decl.a = h->type.a = 2; h->type.b = eq - 1; h->decl.b = eq;
  h->init.a = eq + 1; h->init.b = semi[0];
  a = semi[0] + 1;
  b = semi[1];
#define NFCXX_KIND(i) (head[(size_t)(i)]->get_kind())
#define NFCXX_REL(k) ((k) == tok_lt || (k) == tok_le || (k) == tok_gt || (k) == tok_ge || (k) == tok_ne)
  if (b - a >= 3 && nfcxx_omp_is_var(head, a, h->var) && NFCXX_REL(NFCXX_KIND(a + 1))) { rel = (int)NFCXX_KIND(a + 1); h->bound.a = a + 2; h->bound.b = b; }
  else if (b - a >= 3 && nfcxx_omp_is_var(head, b - 1, h->var) && NFCXX_REL(NFCXX_KIND(b - 2))) { rel = (int)NFCXX_KIND(b - 2); h->bound.a = a; h->bound.b = b - 2; }
  h->also = rel == (int)tok_le || rel == (int)tok_ge;
  a = semi[1] + 1;
  if (rel == 0) return 1;
  if (n - a == 2 && (nfcxx_omp_is_var(head, a, h->var) || nfcxx_omp_is_var(head, a + 1, h->var))) {
    a_token_kind op = nfcxx_omp_is_var(head, a, h->var) ? NFCXX_KIND(a + 1) : NFCXX_KIND(a);
    if (op == tok_minus_minus) h->down = 1; else if (op != tok_plus_plus) return 1;
  } else if (n - a >= 3 && nfcxx_omp_is_var(head, a, h->var) && (NFCXX_KIND(a + 1) == tok_plus_assign || NFCXX_KIND(a + 1) == tok_minus_assign)) {
    h->down = NFCXX_KIND(a + 1) == tok_minus_assign;
    h->step.a = a + 2; h->step.b = n;
  } else if (n - a >= 5 && nfcxx_omp_is_var(head, a, h->var) && NFCXX_KIND(a + 1) == tok_assign && nfcxx_omp_is_var(head, a + 2, h->var) &&
             (NFCXX_KIND(a + 3) == tok_plus || NFCXX_KIND(a + 3) == tok_minus)) {
    h->lead = 1;
    h->step.a = a + 3; h->step.b = n;
  } else if (n - a >= 5 && nfcxx_omp_is_var(head, a, h->var) && NFCXX_KIND(a + 1) == tok_assign && nfcxx_omp_is_var(head, n - 1, h->var) && NFCXX_KIND(n - 2) == tok_plus) {
    h->step.a = a + 2; h->step.b = n - 2;      /* i = 1 - 6 + 7 + i */
  } else return 1;
  if (h->own && nfcxx_omp_clause_names(list, "lastprivate", h->var)) h->last = 1;
  if (nfcxx_omp_clause_names(list, "linear", h->var)) return 1;
  for (i = h->init.a; i < h->init.b; i++)                                      /* an inner loop from an outer one's variable: over numbers */
    for (k = 0; k < nouter; k++) if (outer[k].var != NULL && nfcxx_omp_is_var(head, i, outer[k].var)) return 1;
  {
    /* the type of the first value tells whether the variable is an object of a class */
    a_type_ptr t = NULL;
    an_expr_node_ptr e;
    a_token_cache probe;
    nfcxx_omp_put(&probe, "(void)::__nfcxx_omp::same((", &pos);
    nfcxx_omp_put(&probe, head, h->init);
    nfcxx_omp_put(&probe, "));", &pos);
    e = nfcxx_omp_hide_tokens("", &probe);
    while (e != NULL && t == NULL) {
      if (e->type != NULL && is_class_struct_union_type(e->type)) t = e->type;
      else if (e->kind == enk_operation) e = e->variant.operation.operands;
      else if (e->kind == enk_object_lifetime) e = e->variant.object_lifetime.expr;      /* `x + 1` is an object with a destructor */
      else break;
    }
    if (t != NULL) {
      h->kind = 1;
      nfcxx_omp_last_by_rule(h, list);
      if (h->member && !h->last) { nfcxx_omp_member_private(h, list); h->set = 1; }
    }
  }
  return 1;
}

/* text, with each `@` made the number of the loop. The counter's name `__nfcxx_omp_i@` gets var's too, for the `sink` of a doacross loop. */
static void nfcxx_omp_put_n(a_token_cache *out, const char *text, int n, a_source_position *pos, const char *var = NULL)
{
  char *t = nfcxx_omp_cat("", (char *)NULL), num[2];
  const char *p;
  num[0] = (char)('0' + n);
  num[1] = '\0';
  for (p = text; (text = strchr(p, '@')) != NULL; p = text + 1)
    t = nfcxx_omp_cat(t, nfcxx_omp_trim(p, text), num, text[-1] == 'i' ? "_" : "", text[-1] == 'i' && var != NULL ? var : "", (char *)NULL);
  nfcxx_omp_put(out, nfcxx_omp_cat(t, p, (char *)NULL), pos);
}

/* The loops of a directive in C++ whose variable is an object of a class, or range-based ones: written again, before they are parsed,
   as loops over a number. The loops around the nest only declare; the ones inside it declare the program's variables (a `continue`
   ends those, and `break` is not allowed). Returns 1 when it did that. */
#define NFCXX_OMP_NEST 10
static void nfcxx_omp_put_var(a_token_cache *out, nfcxx_omp_head *l, int k, a_source_position *pos)
{
  if (l->kind == 0) return;
  if (l->set) {
    nfcxx_omp_put_n(out, nfcxx_omp_cat("for (bool __nfcxx_omp_o@ = ((void)(", l->name, " = ::__nfcxx_omp::step(__nfcxx_omp_b@, __nfcxx_omp_i@ * __nfcxx_omp_s@)), true); __nfcxx_omp_o@; __nfcxx_omp_o@ = false)", (char *)NULL), k, pos, l->var);
    return;
  }
  if (l->last) {      /* the variable is private to the construct: set in each iteration, and to its value after the loop in the last one */
    nfcxx_omp_put_n(out, nfcxx_omp_cat("for (bool __nfcxx_omp_o@ = ((void)(", l->name, " = ::__nfcxx_omp::step(__nfcxx_omp_b@, __nfcxx_omp_i@ * __nfcxx_omp_s@)), true); __nfcxx_omp_o@; __nfcxx_omp_o@ = (__nfcxx_omp_i@ == __nfcxx_omp_n@ - 1 ? (void)(",
                                       l->name, " = ::__nfcxx_omp::step(__nfcxx_omp_b@, __nfcxx_omp_n@ * __nfcxx_omp_s@)) : (void)0, false))", (char *)NULL), k, pos, l->var);
    return;
  }
  nfcxx_omp_put_n(out, "for (bool __nfcxx_omp_o@ = true; __nfcxx_omp_o@; __nfcxx_omp_o@ = false) for (", k, pos);
  if (l->kind == 1 && l->own) nfcxx_omp_put(out, nfcxx_omp_cat("__typeof__(", l->var, ") ", l->var, (char *)NULL), pos);
  else nfcxx_omp_put(out, l->t, l->decl);
  nfcxx_omp_put_n(out, l->kind == 2 ? " = *(__nfcxx_omp_b@ + __nfcxx_omp_i@); __nfcxx_omp_o@; __nfcxx_omp_o@ = false)"
                                    : " = ::__nfcxx_omp::step(__nfcxx_omp_b@, __nfcxx_omp_i@ * __nfcxx_omp_s@); __nfcxx_omp_o@; __nfcxx_omp_o@ = false)", k, pos, l->var);
}

static int nfcxx_omp_rewrite_loop(a_pending_pragma_list *list)
{
  a_token_cache out;
  a_source_position pos = pos_curr_token;
  nfcxx_omp_head h[NFCXX_OMP_NEST], *rest = NULL;
  int loop = 0, nest = 1, n, k, i, some = 0, braces = 0, moved = 0, tight = 1, put = 0;
  for (a_shared_pending_pragma &spp : *list) {
    const char *p = spp->pragma_text;
    if (spp->descr_ptr->kind != (a_pragma_kind)pk_unrecognized || p == NULL || strcmp(nfcxx_omp_word(&p), "omp") != 0) continue;
    for (;;) {
      char *w = nfcxx_omp_word(&p);
      if (w[0] == '\0') break;
      if (nfcxx_omp_in(w, "|for|simd|distribute|taskloop|loop|tile|unroll|stripe|reverse|interchange|split|")) loop = 1;
      if (strcmp(w, "interchange") == 0) { if (nest < 2) nest = 2; if (tight < 2) tight = 2; }
      p += strspn(p, " \t");
      if (*p == '(') {
        const char *a = p + 1;
        p = nfcxx_omp_upto(a, "", 0);
        if (strcmp(w, "sizes") == 0 || strcmp(w, "permutation") == 0) {
          int sizes = 1;
          for (; *(a = nfcxx_omp_upto(a, ",", 0)) == ','; a++) sizes++;
          if (sizes > nest) nest = sizes;
          if (sizes > tight) tight = sizes;
        } else if ((strcmp(w, "collapse") == 0 || strcmp(w, "ordered") == 0) && curr_token == tok_for) {
          an_expr_node_ptr e = nfcxx_omp_hide("", nfcxx_omp_cat("(int)(", nfcxx_omp_trim(a, p), ")", (char *)NULL));
          a_boolean over = FALSE;
          while (e != NULL && e->kind == enk_operation) e = e->variant.operation.operands;
          if (e != NULL && e->kind == enk_constant && e->variant.constant.ptr->kind == (a_constant_repr_kind)ck_integer) {
            int m = (int)value_of_integer_constant(e->variant.constant.ptr, &over);
            if (m > nest) nest = m;
            if (w[0] == 'c' && m > tight) tight = m;
          }
        }
        if (*p != '\0') p++;
      }
    }
  }
  if (!loop || curr_token != tok_for) return 0;
  if (nest < 1 || nest > NFCXX_OMP_NEST) nest = 1;
  for (n = 0; n < nest; n++) {
    h[n].kind = h[n].braces = h[n].own = h[n].last = h[n].down = h[n].also = h[n].lead = h[n].member = h[n].set = 0;
    h[n].var = NULL;
    h[n].name = NULL;
    h[n].type.a = h[n].type.b = h[n].step.a = h[n].step.b = 0;
    while (n > 0 && curr_token == tok_lbrace) { h[n].braces++; (void)get_token_to_be_cached(); }
    if (!nfcxx_omp_read_head(&h[n], list, h, n)) { n++; break; }
    some |= h[n].kind;
  }
  /* `for` in the tokens read last when the nest is not as deep as it says: put back as they were */
  if (h[n - 1].t.length() < 3 && n > 1 && some != 0) {      /* something else is between the loops: the ones before it alone */
    rest = &h[--n];
    if (tight > n) tight = n;
  } else if (n < nest || h[n - 1].t.length() < 3) some = 0;
  if (some == 0) {
    for (k = 0; k < n; k++) {
      a_token_cache &all = h[k].member && h[k].whole.length() > 0 ? h[k].whole : h[k].t;
      for (i = 0; i < h[k].braces; i++) nfcxx_omp_put(&out, "{", &pos);
      for (i = 0; i < (int)all.length(); i++) out.append_token(all[(size_t)i]);
    }
    rescan_cached_tokens(&out);
    return 0;
  }
  for (k = 0; k < n; k++) {      /* what the numbers of iterations need */
    nfcxx_omp_head *l = &h[k];
    if (l->kind == 2) {
      nfcxx_omp_put_n(&out, "for (bool __nfcxx_omp_k@ = true; __nfcxx_omp_k@; __nfcxx_omp_k@ = false) for (auto &&__nfcxx_omp_r@ = ", k, &pos);
      nfcxx_omp_put(&out, l->t, l->range);
      nfcxx_omp_put_n(&out, "; __nfcxx_omp_k@; __nfcxx_omp_k@ = false) for (auto __nfcxx_omp_b@ = ::__nfcxx_omp::beg(__nfcxx_omp_r@); __nfcxx_omp_k@; __nfcxx_omp_k@ = false) "
                            "for (const long __nfcxx_omp_n@ = (long)(::__nfcxx_omp::fin(__nfcxx_omp_r@) - __nfcxx_omp_b@); __nfcxx_omp_k@; __nfcxx_omp_k@ = false) ", k, &pos);
    } else if (l->kind == 1) {
      nfcxx_omp_put_n(&out, nfcxx_omp_cat("for (bool __nfcxx_omp_k@ = (", l->own ? "(void)&" : "", l->own ? l->name : "", l->own ? ", " : "", "true); __nfcxx_omp_k@; __nfcxx_omp_k@ = false) for (", (char *)NULL), k, &pos);
      if (l->own) nfcxx_omp_put(&out, nfcxx_omp_cat("__typeof__(", l->name, ")", (char *)NULL), &pos); else nfcxx_omp_put(&out, l->t, l->type);
      nfcxx_omp_put_n(&out, "__nfcxx_omp_b@ = ", k, &pos);
      nfcxx_omp_put(&out, l->t, l->init);
      nfcxx_omp_put_n(&out, nfcxx_omp_cat("; __nfcxx_omp_k@; __nfcxx_omp_k@ = false) for (const long __nfcxx_omp_s@ = ", l->down ? "-" : "", "(long)(", (char *)NULL), k, &pos);
      if (l->step.b > l->step.a) { if (l->lead) nfcxx_omp_put(&out, "0L", &pos); nfcxx_omp_put(&out, l->t, l->step); } else nfcxx_omp_put(&out, "1", &pos);
      nfcxx_omp_put_n(&out, "), __nfcxx_omp_n@ = ::__nfcxx_omp::count<0>((long)((", k, &pos);
      nfcxx_omp_put(&out, l->t, l->bound);
      nfcxx_omp_put_n(&out, nfcxx_omp_cat(") - __nfcxx_omp_b@), __nfcxx_omp_s@, ", l->also ? "true" : "false", "); __nfcxx_omp_k@; __nfcxx_omp_k@ = false) ", (char *)NULL), k, &pos);
    }
  }
  for (k = 0; k < n; k++) {      /* the loops */
    size_t at = out.length();
    a_token_cache &whole = h[k].member && h[k].whole.length() > 0 ? h[k].whole : h[k].t;
    nfcxx_omp_part all = { 0, (int)whole.length() };
    if (h[k].kind == 0) nfcxx_omp_put(&out, whole, all);
    else nfcxx_omp_put_n(&out, "for (long __nfcxx_omp_i@ = 0; __nfcxx_omp_i@ < __nfcxx_omp_n@; ++__nfcxx_omp_i@)", k, &pos, h[k].var);
    if (!moved) {
      nfcxx_omp_move *m = (nfcxx_omp_move *)calloc(1, sizeof *m);
      if (m == NULL) abort();
      m->at = out[at]->get_starting_seq_number();
      m->list = list;
      m->next = nfcxx_omp_moved;
      nfcxx_omp_moved = m;
      moved = 1;
    }
    braces += h[k].braces;
    /* the program's variables, in the innermost loop. `ordered(n)`: the body of each loop that `collapse` does not name runs also when the
       next one has no iterations, whose variable then has its first value */
    if (k < n - 1 && k < tight - 1) continue;
    for (; put <= k; put++) nfcxx_omp_put_var(&out, &h[put], put, &pos);
    if (k < n - 1 && h[k + 1].last)
      nfcxx_omp_put_n(&out, nfcxx_omp_cat("for (bool __nfcxx_omp_oz = ((void)(", h[k + 1].name, " = ::__nfcxx_omp::step(__nfcxx_omp_b@, 0)), true); __nfcxx_omp_oz; __nfcxx_omp_oz = false)", (char *)NULL), k + 1, &pos);
  }
  if (rest != NULL) braces += rest->braces;
  for (i = 0; i < braces; i++) nfcxx_omp_put(&out, "{", &pos);
  for (i = 0; rest != NULL && i < (int)rest->t.length(); i++) out.append_token(rest->t[(size_t)i]);
  rescan_cached_tokens(&out);
  return 1;
}

/* A `declare reduction` in a block. C++: its functions are the static ones of a local struct. */
static void nfcxx_omp_declare_block(const char *line)
{
  static int serial;
  long unused;
  char num[32], *op, *types, *comb, *init, *t;
  int induction = nfcxx_omp_induction_parts(line, &op, &types, &comb, &init);
  nfcxx_omp_op *o;
  if (!induction && !nfcxx_omp_reduction_parts(line, &op, &types, &comb, &init)) return;
  sprintf(num, "%d", ++serial);
  o = nfcxx_omp_new_op(op, C_mode() ? NULL : nfcxx_omp_cat("__nfcxx_omp_red_", num, (char *)NULL), line, (long)scope_stack_top().number);
  if (C_mode()) return;
  t = nfcxx_omp_cat("struct ", o->owner, " { ", induction ? nfcxx_omp_induction_text(line, 0, &unused) : nfcxx_omp_reduction_text(line, 0, 0), "};", (char *)NULL);
  for (types = t; *types != '\0'; types++) if (*types == '\n') *types = ' ';
  insert_string_into_token_stream(t, /*insert_after=*/FALSE, /*p_expand_macros=*/FALSE, /*suspend_caching=*/FALSE, pos_curr_token);
  decl_statement(/*marked_as_gnu_extension=*/FALSE, /*p_okay_in_constexpr_body=*/NULL);
}

/* A metadirective whose choice depends on conditions of the running program: the statement is written once for each directive that can be
   chosen, `if (C1) { S } else if (C2) { S } else { S }`, and each copy gets its directive. */
static int nfcxx_omp_rewrite_meta(a_pending_pragma_list *list, a_pending_pragma *meta, nfcxx_omp_chain *c)
{
  a_token_cache body, out;
  a_source_position pos = pos_curr_token;
  nfcxx_omp_part all;
  nfcxx_omp_move *last = NULL;
  int i;
  if (curr_token == tok_end_of_source) return 0;
  if (curr_token == tok_rbrace) nfcxx_omp_put(&body, ";", &pos);      /* at the end of a block: a directive without a statement */
  else nfcxx_omp_take_statement(&body);
  all.a = 0;
  all.b = (int)body.length();
  for (i = 0; i <= c->n; i++) {
    nfcxx_omp_move *m = (nfcxx_omp_move *)calloc(1, sizeof *m);
    a_pending_pragma_list *nl = new a_pending_pragma_list();
    size_t at;
    if (m == NULL) abort();
    nfcxx_omp_put(&out, i < c->n ? nfcxx_omp_cat("if (", c->cond[i], ") {", (char *)NULL) : "{", &pos);
    at = out.length();
    nfcxx_omp_put(&out, body, all);
    nfcxx_omp_put(&out, i < c->n ? "} else" : "}", &pos);
    for (a_shared_pending_pragma &spp : *list) {
      a_shared_pending_pragma np(*spp);
      if (spp.ptr() == meta) np->pragma_text = i < c->n ? c->dir[i] : c->other;
      nl->push_back(np);
    }
    m->at = out[at]->get_starting_seq_number();
    m->list = nl;
    m->fresh = 1;
    if (last == NULL) { m->next = nfcxx_omp_moved; nfcxx_omp_moved = m; } else { m->next = last->next; last->next = m; }
    last = m;
  }
  rescan_cached_tokens(&out);
  return 1;
}

/* Is the first directive of a token this one (`scan`, `end metadirective`)? *n: how many it has. */
static int nfcxx_omp_first_line(const a_pending_pragma_list &l, const char *want, int *n)
{
  int yes = 0;
  *n = 0;
  for (const a_shared_pending_pragma &spp : l) {
    const char *p = spp->pragma_text, *w = want;
    if ((*n)++ > 0) continue;
    if (spp->descr_ptr->kind != (a_pragma_kind)pk_unrecognized || p == NULL || strcmp(nfcxx_omp_word(&p), "omp") != 0) continue;
    for (yes = 1; yes && *w != '\0'; ) yes = strcmp(nfcxx_omp_word(&p), nfcxx_omp_word(&w)) == 0;
  }
  return yes;
}

static int nfcxx_omp_counts(char *v);
/* Takes the first directive of a cached list out; its text is remembered as read. */
static char *nfcxx_omp_take_line(a_pending_pragma_list *l)
{
  a_pending_pragma_list left;
  char *text = NULL;
  for (a_shared_pending_pragma &spp : *l) {
    if (text == NULL) {
      nfcxx_omp_text *t = nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, spp->pragma_text);
      text = nfcxx_omp_cat(spp->pragma_text, (char *)NULL);
      t->text = nfcxx_omp_cat("omp nothing", (char *)NULL);
      t->bound = 1;
    } else left.push_back(spp);
  }
  l->clear();
  for (a_shared_pending_pragma &spp : left) l->push_back(spp);
  return text;
}

/* C++: the two parts of the body of a loop with an `inscan` reduction, before and after the `scan` line, become blocks of their own: they run
   apart, so the objects of one are no objects of the other (gcc has the same scopes).
   `scan init_complete` ends an initialization phase, whose variables only the input phase uses. It becomes the start of that: which comes first
   when `inclusive`, and after the scan phase when `exclusive`. */
static void nfcxx_omp_part_scan(void)
{
  a_token_cache body, out;
  a_source_position pos = pos_curr_token;
  int i, k = 0, n, at = -1, open = -1, close = -1, init = -1, depth;
  nfcxx_omp_take_statement(&body);
  n = (int)body.length();
  for (i = 0; i < n && at < 0; i++) {
    a_pending_pragma_list *l;
    const char *arg;
    if (!body[(size_t)i]->is_pragma() || !nfcxx_omp_first_line(*(l = body[(size_t)i]->get_pragma_list()), "scan", &k)) continue;
    if (init < 0 && (arg = strstr((*l)[0]->pragma_text, "init_complete")) != NULL && strstr(arg, "clusive") == NULL) {
      arg += strlen("init_complete");
      arg += strspn(arg, " \t\n");
      if (*arg != '(' ? *arg == '\0' : nfcxx_omp_counts(nfcxx_omp_trim(arg + 1, nfcxx_omp_upto(arg + 1, "", 0))) >= 0) init = i;
    } else if (k == 1) at = i;
  }
  if (at >= 0 && init >= 0) {
    a_pending_pragma_list *l = body[(size_t)init]->get_pragma_list();
    const char *arg = strchr((*l)[0]->pragma_text, '(');
    int move = strstr((*body[(size_t)at]->get_pragma_list())[0]->pragma_text, "exclusive") != NULL && (arg == NULL || nfcxx_omp_counts(nfcxx_omp_trim(arg + 1, nfcxx_omp_upto(arg + 1, "", 0))) == 1);
    (void)nfcxx_omp_take_line(l);
    if (!move) init = -1 - init;
  } else init = n;
  for (i = (init >= 0 && init < n ? init : at) - 1, depth = 0; i >= 0 && open < 0; i--) {
    a_token_kind t = body[(size_t)i]->get_kind();
    if (body[(size_t)i]->is_pragma()) continue;
    if (t == tok_rbrace) depth++;
    else if (t == tok_lbrace && depth-- == 0) open = i;
  }
  for (i = at + 1, depth = 0; at >= 0 && i < n && close < 0; i++) {
    a_token_kind t = body[(size_t)i]->get_kind();
    if (body[(size_t)i]->is_pragma()) continue;
    if (t == tok_lbrace) depth++;
    else if (t == tok_rbrace && depth-- == 0) close = i;
  }
  if (init < 0) init = -1 - init;
  else if (init < n && open >= 0 && close >= 0) {
    nfcxx_omp_part a = { 0, open + 1 }, before = { open + 1, init }, scan = { init + (body[(size_t)init]->get_pragma_list()->is_empty() ? 1 : 0), at }, c = { at, at + 1 }, input = { at + 1, close }, e = { close, n };
    nfcxx_omp_put(&out, body, a);
    nfcxx_omp_put(&out, "{", &pos);
    nfcxx_omp_put(&out, body, scan);
    nfcxx_omp_put(&out, "}", &pos);
    nfcxx_omp_put(&out, body, c);
    nfcxx_omp_put(&out, "{", &pos);
    nfcxx_omp_put(&out, body, before);
    nfcxx_omp_put(&out, body, input);
    nfcxx_omp_put(&out, "}", &pos);
    nfcxx_omp_put(&out, body, e);
    rescan_cached_tokens(&out);
    return;
  }
  if (open < 0 || close < 0 || C_mode()) {
    nfcxx_omp_part b = { 0, n };
    if (init < n && body[(size_t)init]->get_pragma_list()->is_empty()) { b.b = init; nfcxx_omp_put(&out, body, b); b.a = init + 1; b.b = n; }
    nfcxx_omp_put(&out, body, b);
  } else {
    int gone = init < n && body[(size_t)init]->get_pragma_list()->is_empty() ? init : at;
    nfcxx_omp_part a = { 0, open + 1 }, b = { open + 1, gone }, b2 = { gone + 1, at }, c = { at, at + 1 }, d = { at + 1, close }, e = { close, n };
    nfcxx_omp_put(&out, body, a);
    nfcxx_omp_put(&out, "{", &pos);
    nfcxx_omp_put(&out, body, b);
    nfcxx_omp_put(&out, body, b2);
    nfcxx_omp_put(&out, "}", &pos);
    nfcxx_omp_put(&out, body, c);
    nfcxx_omp_put(&out, "{", &pos);
    nfcxx_omp_put(&out, body, d);
    nfcxx_omp_put(&out, "}", &pos);
    nfcxx_omp_put(&out, body, e);
  }
  rescan_cached_tokens(&out);
}

/* `begin metadirective ...`: the statements up to `end metadirective` become the one that a `metadirective` stands before. */
static int nfcxx_omp_rewrite_begin(a_pending_pragma_list *list, a_pending_pragma *meta, const char *rest)
{
  a_token_cache body, out;
  a_source_position pos = pos_curr_token;
  nfcxx_omp_part all;
  nfcxx_omp_move *m = (nfcxx_omp_move *)calloc(1, sizeof *m);
  int n = 0, done = 0, others = 0;
  if (m == NULL) abort();
  while (!done && curr_token != tok_rbrace && curr_token != tok_end_of_source) {
    nfcxx_omp_take_statement(&body);
    n++;
    done = nfcxx_omp_first_line(*curr_token_pragmas, "end metadirective", &others);
  }
  all.a = 0;
  all.b = (int)body.length();
  if (done) {
    a_pending_pragma_list left;
    int first = 1;
    for (a_shared_pending_pragma &spp : *curr_token_pragmas) {
      if (first) {
        nfcxx_omp_text *t = nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, spp->pragma_text);
        t->text = nfcxx_omp_cat("omp nothing", (char *)NULL);
        t->bound = 1;
      } else left.push_back(spp);
      first = 0;
    }
    curr_token_pragmas->clear();
    for (a_shared_pending_pragma &spp : left) curr_token_pragmas->push_back(spp);
    meta->pragma_text = nfcxx_omp_cat("omp metadirective ", rest, (char *)NULL);
    nfcxx_omp_note(meta->id_position.seq, meta->id_position.column, meta->pragma_text)->text = meta->pragma_text;
  }
  if (done && n > 1) nfcxx_omp_put(&out, "{", &pos);
  nfcxx_omp_put(&out, body, all);
  if (done && n > 1) nfcxx_omp_put(&out, "}", &pos);
  if (done) {
    m->at = out[0]->get_starting_seq_number();
    m->list = list;
    m->fresh = 1;
    m->next = nfcxx_omp_moved;
    nfcxx_omp_moved = m;
  }
  if (out.length() > 0) rescan_cached_tokens(&out);
  return done;
}

/* ---- induction ---- */

/* The statement that makes the object `at` the value which it has at the start of iteration i of the loop, from its value before the loop;
   NULL: not supported. t: its type (NULL: not known). */
static char *nfcxx_omp_induction_call(const char *op, const char *at, a_type_ptr t, const char *start, const char *step, const char *i)
{
  const char *plain = nfcxx_omp_op_plain(op), *colon = strrchr(op, ':');
  char *name = nfcxx_omp_cat("ind_", nfcxx_omp_op_name(colon != NULL ? colon + 1 : op), (char *)NULL);
  int builtin = strcmp(plain, "+") == 0 || strcmp(plain, "*") == 0, own = 0;
  nfcxx_omp_op *o, *here = NULL;
  for (o = *nfcxx_omp_ops(); o != NULL; o = o->next) {
    if (strcmp(o->name, name) != 0) continue;
    if (o->scope < 0) own = 1; else if (here == NULL && nfcxx_omp_visible(o)) here = o;
  }
  if (builtin && ((!own && here == NULL) || (t != NULL && !is_class_struct_union_type(t)))) {
    if (t != NULL && is_class_struct_union_type(t)) return NULL;
    if (*plain == '+') return nfcxx_omp_cat(at, " = ", start, " + ", step, " * ", i, ";", (char *)NULL);
    /* the power, without a square that the product does not need: it could overflow */
    return nfcxx_omp_cat("{ __typeof__(", start, " * ", step, ") __nfcxx_omp_p = 1, __nfcxx_omp_b = ", step, "; for (long __nfcxx_omp_e = ", i,
                         "; __nfcxx_omp_e > 0; ) { if (__nfcxx_omp_e & 1) __nfcxx_omp_p *= __nfcxx_omp_b; if (__nfcxx_omp_e >>= 1) __nfcxx_omp_b *= __nfcxx_omp_b; } ", at, " = ", start,
                         " * __nfcxx_omp_p; }", (char *)NULL);
  }
  if (!own && here == NULL) return NULL;
  if (!C_mode()) {
    char *scope = here != NULL ? nfcxx_omp_cat(here->owner, "::", (char *)NULL) : colon != NULL ? nfcxx_omp_trim(op, colon + 1) : nfcxx_omp_cat("", (char *)NULL);
    return nfcxx_omp_cat(at, " = ", start, "; ", scope, "__nfcxx_omp_", name, "(", at, ", ", step, ", ", i, ");", (char *)NULL);
  }
  if (here != NULL) return NULL;      /* C has no functions in a block */
  {
    char *list = nfcxx_omp_cat("", (char *)NULL);
    for (o = *nfcxx_omp_ops(); o != NULL; o = o->next) {
      char *id, *types, *a, *b, *var, *st;
      const char *q;
      long n = o->serial;
      if (strcmp(o->name, name) != 0 || !nfcxx_omp_induction_parts(o->line, &id, &types, &a, &b)) continue;
      for (q = types; *q != '\0'; n++) {
        char num[32];
        q = nfcxx_omp_induction_types(q, &var, &st);
        sprintf(num, "__%ld", n);
        list = nfcxx_omp_cat(list, ", void (*)(__typeof__(", var, ") *, __typeof__(", st, ")): __nfcxx_omp_", name, num, (char *)NULL);
      }
    }
    return nfcxx_omp_cat(at, " = ", start, "; _Generic((void (*)(__typeof__(", at, ") *, __typeof__(", step, ")))0", list, ")(&", at, ", ", step, ", ", i, ");", (char *)NULL);
  }
}

typedef struct nfcxx_omp_inducing { char *before, *each, *names, *copies; int n; } nfcxx_omp_inducing;      /* names: "x, y"; copies: ", x0, s" */

/* One `induction(MODIFIERS : LIST)`, whose argument is [a, z): what goes before the loop and at the start of its body. 0: not supported. */
static int nfcxx_omp_induce(nfcxx_omp_inducing *r, const char *a, const char *z, int serial)
{
  const char *c = nfcxx_omp_upto(a, ":", 0), *q, *e;
  char *step = NULL, *op = NULL, num[40], *s, *k, *n;
  int strict = 0;
  if (*c != ':') return 0;
  for (q = a; q < c; q = *e == ',' ? e + 1 : e) {
    const char *m;
    char *t, *w;
    e = nfcxx_omp_upto(q, ",:", 0);
    t = nfcxx_omp_trim(q, e);
    m = t;
    w = nfcxx_omp_word(&m);
    m += strspn(m, " \t\n");
    if (strcmp(w, "step") == 0 && *m == '(' && step == NULL) step = nfcxx_omp_trim(m + 1, nfcxx_omp_upto(m + 1, "", 0));
    else if (strcmp(t, "strict") == 0) strict = 1;
    else if (strcmp(t, "relaxed") == 0) ;
    else if (op == NULL && t[0] != '\0') op = nfcxx_omp_key("", t);
    else return 0;
  }
  if (step == NULL || op == NULL) return 0;
  sprintf(num, "%d", serial);
  k = nfcxx_omp_cat("__nfcxx_omp_ix", num, (char *)NULL);
  n = nfcxx_omp_cat("__nfcxx_omp_next", num, (char *)NULL);
  sprintf(num, "%d_%d", serial, r->n++);
  s = nfcxx_omp_cat("__nfcxx_omp_by", num, (char *)NULL);
  r->before = nfcxx_omp_cat(r->before, "__typeof__(", step, ") ", s, " = (", step, "); ", (char *)NULL);
  r->copies = nfcxx_omp_cat(r->copies, ", ", s, (char *)NULL);
  if (!strict) r->each = nfcxx_omp_cat(r->each, "if (", k, " != ", n, ") ", (char *)NULL);
  r->each = nfcxx_omp_cat(r->each, "{ ", (char *)NULL);
  for (q = c + 1; q < z; q = *e == ',' ? e + 1 : z) {
    char *item, *x0, *call, *elem;
    a_type_ptr t;
    a_symbol_ptr sym;
    int array = 0;
    e = nfcxx_omp_upto(q, ",", 0);
    item = nfcxx_omp_trim(q, e);
    if ((sym = nfcxx_omp_name_symbol(item)) == NULL) return 0;
    t = symbol_is(sym, sk_field) ? skip_typerefs(sym->variant.field.ptr->type) : nfcxx_omp_name_type(item);
    if (t != NULL && is_any_reference_type(t)) t = skip_typerefs(t->variant.pointer.type);
    if (t == NULL && !symbol_is(sym, sk_field)) return 0;
    for (elem = item; t->kind == (a_type_kind)tk_array; t = skip_typerefs(t->variant.array.element_type)) { array = 1; elem = nfcxx_omp_cat(elem, "[0]", (char *)NULL); }
    if (is_template_dependent_type(t)) { if (!array && strcmp(nfcxx_omp_op_plain(op), op) == 0) t = NULL; }
    else if (array && is_class_struct_union_type(t) && !C_mode() && !is_trivially_copyable_type(t)) return 0;
    sprintf(num, "%d_%d", serial, r->n++);
    x0 = nfcxx_omp_cat("__nfcxx_omp_x", num, (char *)NULL);
    if (array) {
      r->before = nfcxx_omp_cat(r->before, "__typeof__(", item, ") ", x0, "; __builtin_memcpy(&", x0, ", &", item, ", sizeof ", item, "); ", (char *)NULL);
      call = nfcxx_omp_induction_call(op, "__nfcxx_omp_v[__nfcxx_omp_j]", t, "__nfcxx_omp_w[__nfcxx_omp_j]", s, k);
      if (call == NULL) return 0;
      r->each = nfcxx_omp_cat(r->each, "{ __typeof__(", elem, ") *__nfcxx_omp_v = (__typeof__(", elem, ") *)", item, ", *__nfcxx_omp_w = (__typeof__(", elem, ") *)", x0,
                              "; for (unsigned long __nfcxx_omp_j = 0; __nfcxx_omp_j < sizeof ", item, " / sizeof *__nfcxx_omp_v; __nfcxx_omp_j++) if (", k,
                              " == 0) __nfcxx_omp_v[__nfcxx_omp_j] = __nfcxx_omp_w[__nfcxx_omp_j]; else { ", call, " } } ", (char *)NULL);
    } else {
      r->before = nfcxx_omp_cat(r->before, "__typeof__(", item, ") ", x0, C_mode() ? " = " : "(", item, C_mode() ? "; " : "); ", (char *)NULL);
      if ((call = nfcxx_omp_induction_call(op, item, t, x0, s, k)) == NULL) return 0;
      r->each = nfcxx_omp_cat(r->each, "if (", k, " == 0) ", item, " = ", x0, "; else { ", call, " } ", (char *)NULL);
    }
    r->names = nfcxx_omp_cat(r->names, r->names[0] != '\0' ? ", " : "", item, (char *)NULL);
    r->copies = nfcxx_omp_cat(r->copies, ", ", x0, (char *)NULL);
  }
  r->each = nfcxx_omp_cat(r->each, "} ", (char *)NULL);
  return 1;
}

/* A loop with `induction(step(S), OP: x)`: x is a copy in each thread or task, which gets its value from the closed form where the thread goes on
   with another iteration than the next one (with `strict`: in each), and the last iteration's is the program's.
     { T x0 = x; S s = S; long k = 0, n = -1;
       #pragma omp D firstprivate(x, x0, s, n) lastprivate(x) linear(k)
       for (HEAD) { if (k != n) x = x0 OP (s, k times); n = k + 1; BODY } }
   be/nfcxx_omp.h makes k the number of the (collapsed) iteration on each loop directive (ir_omp_linear). `simd` alone counts: one thread runs
   its iterations in order. 1 when the statement was written anew. */
static int nfcxx_omp_rewrite_induction(a_pending_pragma_list *list)
{
  static int serial;
  a_pending_pragma *spp0 = NULL;
  a_pending_pragma_list *outer = new a_pending_pragma_list(), *inner = new a_pending_pragma_list();
  nfcxx_omp_inducing r = { NULL, NULL, NULL, NULL, 0 };
  nfcxx_omp_str b = { NULL, 0, 0 };
  const char *p;
  char *text, num[40], *k, *n;
  int shared = 0, simd = 0, target = 0, name = 1, after = 0, i, loops = 1, body = -1, depth;
  a_token_cache all, out;
  a_source_position pos = pos_curr_token;
  size_t at_block, at_loop;
  nfcxx_omp_part part;
  nfcxx_omp_move *m1, *m2;
  if (curr_token != tok_for) return 0;
  for (a_shared_pending_pragma &spp : *list) {
    p = spp->pragma_text;
    if (spp->descr_ptr->kind != (a_pragma_kind)pk_unrecognized || p == NULL || strcmp(nfcxx_omp_word(&p), "omp") != 0) { (spp0 == NULL ? outer : inner)->push_back(spp); continue; }
    if (spp0 != NULL) after = 1;
    { const char *q = p; if (strcmp(nfcxx_omp_word(&q), "declare") != 0 && strstr(p, "induction") != NULL) spp0 = spp.ptr(); }
    (spp0 == NULL ? outer : inner)->push_back(spp);
  }
  if (spp0 == NULL || after || strstr(spp0->pragma_text, "inscan") != NULL) return 0;      /* the lowering refuses the clause */
  r.before = r.each = r.names = r.copies = nfcxx_omp_cat("", (char *)NULL);
  serial++;
  nfcxx_omp_add(&b, "", 0);
  for (p = spp0->pragma_text; *p != '\0'; ) {
    const char *q = p, *a, *z;
    char *w;
    if (strchr(" \t\n,", *p) != NULL || (w = nfcxx_omp_word(&q))[0] == '\0') { nfcxx_omp_add(&b, p, 1); p++; continue; }
    a = q + strspn(q, " \t\n");
    if (name) {
      if (nfcxx_omp_in(w, "|for|distribute|taskloop|")) shared = 1;
      else if (strcmp(w, "simd") == 0) simd = 1;
      else if (strcmp(w, "target") == 0) target = 1;
      else if (!nfcxx_omp_in(w, "|omp|parallel|teams|master|masked|")) name = 0;
    }
    if (*a != '(' || *(z = nfcxx_omp_upto(a + 1, "", 0)) != ')') { nfcxx_omp_add(&b, p, (size_t)(q - p)); p = q; continue; }
    if (strcmp(w, "induction") == 0) { if (!nfcxx_omp_induce(&r, a + 1, z, serial)) return 0; }
    else nfcxx_omp_add(&b, p, (size_t)(z + 1 - p));
    if (strcmp(w, "collapse") == 0) loops = (int)nfcxx_omp_constant(nfcxx_omp_trim(a + 1, z), 0);
    p = z + 1;
  }
  if (r.n == 0 || loops < 1 || (!shared && !simd)) return 0;
  sprintf(num, "%d", serial);
  k = nfcxx_omp_cat("__nfcxx_omp_ix", num, (char *)NULL);
  n = nfcxx_omp_cat("__nfcxx_omp_next", num, (char *)NULL);
  text = shared ? nfcxx_omp_cat(b.s, " firstprivate(", r.names, r.copies, ", ", n, ") lastprivate(", r.names, ") linear(", k, ")", (char *)NULL)
         : target ? nfcxx_omp_cat(b.s, " map(tofrom: ", r.names, ")", (char *)NULL) : b.s;
  nfcxx_omp_take_statement(&all);
  for (i = 0; i < (int)all.length() && loops > 0; i++) {      /* after the heads of the loops */
    if (all[(size_t)i]->is_pragma() || all[(size_t)i]->get_kind() != tok_for) continue;
    while (i < (int)all.length() && !(!all[(size_t)i]->is_pragma() && all[(size_t)i]->get_kind() == tok_lparen)) i++;
    for (depth = 0; i < (int)all.length(); i++) {
      if (all[(size_t)i]->is_pragma()) continue;
      if (all[(size_t)i]->get_kind() == tok_lparen) depth++;
      else if (all[(size_t)i]->get_kind() == tok_rparen && --depth == 0) break;
    }
    if (--loops == 0) body = i + 1;
  }
  if (body < 0 || body >= (int)all.length()) { rescan_cached_tokens(&all); return 0; }
  at_block = out.length();
  nfcxx_omp_put(&out, nfcxx_omp_cat("{ ", r.before, "long ", k, " = ", shared ? "0" : "-1", ", ", n, " = -1; (void)", n, ";", (char *)NULL), &pos);
  at_loop = out.length();
  part.a = 0;
  part.b = body;
  nfcxx_omp_put(&out, all, part);
  nfcxx_omp_put(&out, nfcxx_omp_cat("{ ", shared ? "" : nfcxx_omp_cat(k, "++; ", (char *)NULL), r.each, n, " = ", k, " + 1;", (char *)NULL), &pos);
  part.a = body;
  part.b = (int)all.length();
  nfcxx_omp_put(&out, all, part);
  nfcxx_omp_put(&out, "} }", &pos);
  nfcxx_omp_note(spp0->id_position.seq, spp0->id_position.column, text)->text = text;
  spp0->pragma_text = text;
  if ((m1 = (nfcxx_omp_move *)calloc(1, sizeof *m1)) == NULL || (m2 = (nfcxx_omp_move *)calloc(1, sizeof *m2)) == NULL) abort();
  m1->at = out[at_block]->get_starting_seq_number();
  m1->list = outer;
  m2->at = out[at_loop]->get_starting_seq_number();
  m2->list = inner;
  m1->fresh = m2->fresh = 1;
  m2->next = nfcxx_omp_moved;
  m1->next = m2;
  nfcxx_omp_moved = m1;
  rescan_cached_tokens(&out);
  return 1;
}

/* The words of the directive at p (after `omp`), as "|parallel|for|"; *end: where its clauses start. */
static char *nfcxx_omp_constructs(const char *p, const char **end)
{
  char *r = nfcxx_omp_cat("|", (char *)NULL);
  for (;;) {
    const char *q = p + strspn(p, " \t\n");
    char *w = nfcxx_omp_word(&q);
    if (!nfcxx_omp_in(w, "|parallel|for|sections|section|single|scope|simd|loop|teams|distribute|target|data|enter|exit|update|task|taskloop|taskgroup|masked|master|critical|cancel|"
                         "atomic|flush|ordered|depobj|dispatch|taskwait|unroll|tile|") || (q[strspn(q, " \t\n")] == '(' && r[1] != '\0')) break;
    p = q;
    r = nfcxx_omp_cat(r, w, "|", (char *)NULL);
  }
  *end = p;
  return r;
}

/* Is m the name of a part of the directive with these words, `for` or `parallel for`? */
static int nfcxx_omp_is_part(const char *m, const char *dir)
{
  int n = 0;
  while (m[strspn(m, " \t")] != '\0') {
    if (!nfcxx_omp_in(nfcxx_omp_word(&m), dir)) return 0;
    n++;
  }
  return n > 0;
}

/* 1 or 0: the argument of a clause that says if the clause counts (OpenMP 6.0: `nowait(0)`); -1: only the program knows. */
static int nfcxx_omp_counts(char *v)
{
  long k = strcmp(v, "true") == 0 ? 1 : strcmp(v, "false") == 0 ? 0 : v[0] != '\0' && v[strspn(v, "0123456789")] == '\0' ? strtol(v, NULL, 10) : nfcxx_omp_constant(nfcxx_omp_cat("(", v, ") ? 1 : 0", (char *)NULL), -1);
  return k < 0 ? -1 : k != 0;
}

/* The modifiers of OpenMP 6.0 that any clause can have, taken out of the text (NULL: there are none).
   - The name of a construct, `num_threads(parallel: 4)`: the clause goes to that part of a combined directive. The parts of `parallel for` and the
     like have nothing between them, so it makes no difference there. Where a copy could be made at another place (teams, target, a task) the name of a
     data clause stays, and the back end refuses it.
   - The argument of a clause that says if it counts.
   - `original(private)` of a reduction, on a directive that shares work, is the clause `__nfcxx_omp_own` with the list.
   And what one memory and one kind of device make true anyway, and `default` of a target, which is `defaultmap`. */
static char *nfcxx_omp_unmodified(const char *text)
{
  nfcxx_omp_str b = { NULL, 0, 0 };
  const char *p = text, *start;
  char *dir, *deflt = NULL;
  int data, target, tdata, map = 0;
  nfcxx_omp_add(&b, "", 0);
  if (strcmp(nfcxx_omp_word(&p), "omp") != 0) return NULL;
  dir = nfcxx_omp_constructs(p, &p);
  if (dir[1] == '\0') return NULL;
  data = strstr(dir, "|teams|") == NULL && strstr(dir, "|target|") == NULL && strstr(dir, "|task") == NULL && strstr(dir, "|distribute|") == NULL;
  if (strchr(strchr(dir + 1, '|') + 1, '|') == NULL) data = 1;
  target = strcmp(dir, "|target|") == 0;
  tdata = strcmp(dir, "|target|data|") == 0;
  start = p;
  nfcxx_omp_add(&b, text, (size_t)(p - text));
  while (*p != '\0') {
    const char *q = p, *a, *z, *c, *e;
    char *w, *arg, *own = NULL;
    int k;
    if (strchr(" \t\n,", *p) != NULL || (w = nfcxx_omp_word(&q))[0] == '\0') { nfcxx_omp_add(&b, p, 1); p++; continue; }
    a = q + strspn(q, " \t\n");
    if (*a != '(' || *(z = nfcxx_omp_upto(a + 1, "", 0)) != ')') {
      if (!(strcmp(w, "safesync") == 0 && strstr(dir, "|parallel|") != NULL) && !(tdata && nfcxx_omp_in(w, "|nowait|nogroup|transparent|"))) nfcxx_omp_add(&b, p, (size_t)(q - p));
      p = q;
      continue;
    }
    a++;
    /* the names of the constructs: in `if` the back end reads them; `linear(simd: 2)` is a variable */
    arg = nfcxx_omp_trim(a, z);
    if (!nfcxx_omp_in(w, "|if|linear|map|aligned|depend|to|from|()|") &&
        (data || !nfcxx_omp_in(w, "|private|firstprivate|lastprivate|shared|reduction|in_reduction|task_reduction|allocate|induction|"))) {
      nfcxx_omp_str n = { NULL, 0, 0 };
      int after = nfcxx_omp_in(w, "|default|defaultmap|"), left = 0, hit = 0;
      c = nfcxx_omp_upto(arg, after ? ":" : ":?", 0);
      nfcxx_omp_add(&n, "", 0);
      if (*c == ':' && c[1] != ':') {
        const char *from = after ? c + 1 : arg, *to = after ? arg + strlen(arg) : c;
        for (q = from; q < to; q = *e == ',' ? e + 1 : e) {
          char *m;
          e = nfcxx_omp_upto(q, ",", 0);
          if (e > to) e = to;
          m = nfcxx_omp_trim(q, e);
          if (strcmp(m, "simd") == 0 && strcmp(w, "schedule") == 0) k = 0;       /* a modifier of its own */
          else k = nfcxx_omp_is_part(m, dir);
          if (k && !hit) { hit = 1; continue; }
          if (left++ > 0) nfcxx_omp_add(&n, ", ", 2);
          nfcxx_omp_add(&n, m, strlen(m));
        }
        if (hit && after) arg = left > 0 ? nfcxx_omp_cat(nfcxx_omp_trim(arg, c), ": ", n.s, (char *)NULL) : nfcxx_omp_trim(arg, c);
        else if (hit) {      /* `reduction(for, +: s)`: what is left before the `:` */
          const char *rest = c + 1 + strspn(c + 1, " \t\n");
          arg = left > 0 ? nfcxx_omp_cat(n.s, ": ", rest, (char *)NULL) : nfcxx_omp_trim(rest, rest + strlen(rest));
        }
      }
    }
    k = -2;
    if (nfcxx_omp_in(w, "|nowait|nogroup|full|seq_cst|acq_rel|acquire|release|relaxed|read|write|capture|compare|weak|threads|simd|") ||
        (strcmp(w, "update") == 0 && nfcxx_omp_in("atomic", dir))) k = nfcxx_omp_counts(arg);
    if (nfcxx_omp_in(w, "|untied|mergeable|")) k = 1;      /* hints */
    if (k == 0) { p = z + 1; continue; }
    if (k == 1) { nfcxx_omp_add(&b, w, strlen(w)); p = z + 1; continue; }
    if ((strcmp(w, "safesync") == 0 && strstr(dir, "|parallel|") != NULL) ||      /* each thread makes progress */
        (strcmp(w, "memscope") == 0 && (nfcxx_omp_in("atomic", dir) || nfcxx_omp_in("flush", dir)) && nfcxx_omp_in(arg, "|all|cgroup|device|")) ||
        (strcmp(w, "device_type") == 0 && nfcxx_omp_in("target", dir) && nfcxx_omp_in(arg, "|host|any|")) ||
        (strcmp(w, "priority") == 0 && nfcxx_omp_in("target", dir)) || (tdata && nfcxx_omp_in(w, "|nowait|nogroup|transparent|default|"))) { p = z + 1; continue; }
    if (target && strcmp(w, "default") == 0) { deflt = arg; p = z + 1; continue; }
    if (target && strcmp(w, "defaultmap") == 0 && (*(c = nfcxx_omp_upto(arg, ":", 0)) != ':' || strcmp(nfcxx_omp_trim(c + 1, c + strlen(c)), "all") == 0)) map = 1;
    if (strcmp(w, "reduction") == 0 && *(c = nfcxx_omp_upto(arg, ":", 0)) == ':') {
      for (q = arg; q < c; q = e + 1) {
        const char *g = q;
        e = nfcxx_omp_upto(q, ",", 0);
        if (e >= c) break;
        if (strcmp(nfcxx_omp_word(&g), "original") != 0) continue;
        g += strspn(g, " \t\n");
        if (*g != '(' || strcmp(nfcxx_omp_trim(g + 1, nfcxx_omp_upto(g + 1, "", 0)), "private") != 0) continue;
        if (nfcxx_omp_in("parallel", dir)) ;      /* the thread that comes to it has the original */
        else if ((q == arg || strcmp(nfcxx_omp_key("", nfcxx_omp_trim(arg, q)), "default,") == 0) && (nfcxx_omp_in("for", dir) || nfcxx_omp_in("sections", dir) || nfcxx_omp_in("scope", dir)))
          own = nfcxx_omp_cat(" __nfcxx_omp_own(", nfcxx_omp_trim(c + 1, c + strlen(c)), ")", (char *)NULL);
        else break;
        arg = nfcxx_omp_cat(nfcxx_omp_trim(arg, q), " ", nfcxx_omp_trim(e + 1, e + strlen(e)), (char *)NULL);
        break;
      }
    }
    arg = nfcxx_omp_cat(w, "(", arg, ")", own != NULL ? own : "", (char *)NULL);
    nfcxx_omp_add(&b, arg, strlen(arg));
    p = z + 1;
  }
  if (deflt != NULL && !map && strncmp(deflt, "shared", 6) != 0 && strncmp(deflt, "none", 4) != 0)      /* first: a `defaultmap` of the category wins */
    return nfcxx_omp_cat(nfcxx_omp_trim(b.s, b.s + (start - text)), " defaultmap(", deflt, ") ", b.s + (start - text), (char *)NULL);
  return strcmp(b.s, text) != 0 ? b.s : NULL;
}

/* depobj without an object of its own (OpenMP 6.0), with one clause: `depobj init(in(x): d)` is `depobj(d) depend(in: x)`. */
static char *nfcxx_omp_plain_depobj(const char *text)
{
  const char *p = text, *a, *z, *c;
  char *w, *kind, *obj;
  if (strcmp(nfcxx_omp_word(&p), "omp") != 0 || strcmp(nfcxx_omp_word(&p), "depobj") != 0) return NULL;
  p += strspn(p, " \t\n");
  if (*p == '(' || !nfcxx_omp_in(w = nfcxx_omp_word(&p), "|init|update|destroy|")) return NULL;
  a = p + strspn(p, " \t\n");
  if (*a != '(' || *(z = nfcxx_omp_upto(a + 1, "", 0)) != ')' || z[1 + strspn(z + 1, " \t\n")] != '\0') return NULL;
  a++;
  if (strcmp(w, "destroy") == 0) return nfcxx_omp_cat("omp depobj(", nfcxx_omp_trim(a, z), ") destroy", (char *)NULL);
  if (*(c = nfcxx_omp_upto(a, ":", 0)) != ':') return NULL;
  kind = nfcxx_omp_trim(a, c);
  obj = nfcxx_omp_trim(c + 1, z);
  if (strcmp(w, "update") == 0) return nfcxx_omp_cat("omp depobj(", obj, ") update(", kind, ")", (char *)NULL);
  p = kind;
  w = nfcxx_omp_word(&p);
  p += strspn(p, " \t\n");
  if (*p != '(' || *(z = nfcxx_omp_upto(p + 1, "", 0)) != ')') return NULL;
  return nfcxx_omp_cat("omp depobj(", obj, ") depend(", w, ": ", nfcxx_omp_trim(p + 1, z), ")", (char *)NULL);
}

/* text with the arguments of some clauses in the form that the rest reads: `linear(x: step(E), val)` is `linear(x: E)`, and the number that
   an `align(E)` of an `allocate` clause has. (`val`, `ref` and `uval` say how a function of `declare simd` gets a reference.) */
static char *nfcxx_omp_plainer(const char *text)
{
  nfcxx_omp_str b = { NULL, 0, 0 };
  const char *was = text, *p;
  char *dir, *mod;
  nfcxx_omp_add(&b, "", 0);
  if ((mod = nfcxx_omp_plain_depobj(text)) != NULL || (mod = nfcxx_omp_unmodified(text)) != NULL) text = mod;
  p = text;
  { const char *q = p; (void)nfcxx_omp_word(&q); dir = nfcxx_omp_word(&q); }
  if (strcmp(dir, "declare") == 0 || strcmp(dir, "allocate") == 0 || strcmp(dir, "metadirective") == 0 || 
      (strstr(text, "linear") == NULL && strstr(text, "align") == NULL && strstr(text, "original") == NULL && strstr(text, "threadset") == NULL &&
       strstr(text, "transparent") == NULL && strstr(text, "replayable") == NULL)) return text != was ? (char *)text : NULL;
  while (*p != '\0') {
    const char *q = p, *a, *z, *c, *e;
    char *w;
    if (strchr(" \t\n,", *p) != NULL || (w = nfcxx_omp_word(&q))[0] == '\0') { nfcxx_omp_add(&b, p, 1); p++; continue; }
    a = q + strspn(q, " \t\n");
    if (strcmp(w, "replayable") == 0 && *a != '(') { p = q; continue; }
    if (*a != '(' || *(z = nfcxx_omp_upto(a + 1, "", 0)) != ')') { nfcxx_omp_add(&b, p, (size_t)(q - p)); p = q; continue; }
    a++;
    c = nfcxx_omp_upto(a, ":", 0);
    /* what changes nothing here: the threads of the team may run each task, no task graph is recorded */
    if ((strcmp(w, "threadset") == 0 && nfcxx_omp_in(nfcxx_omp_trim(a, z), "|omp_team|omp_pool|")) || strcmp(w, "replayable") == 0 ||
        (strcmp(w, "transparent") == 0 && strcmp(nfcxx_omp_trim(a, z), "omp_not_impex") == 0)) { p = z + 1; continue; }
    if (*c == ':' && strstr(w, "reduction") != NULL) {      /* original(shared): what it is anyway */
      nfcxx_omp_add(&b, p, (size_t)(a - p));
      for (q = a; q < c; q = e + 1) {
        const char *k = q;
        e = nfcxx_omp_upto(q, ",:", 0);
        if (strcmp(nfcxx_omp_word(&k), "original") == 0) {
          k += strspn(k, " \t\n");
          if (*k == '(' && *e == ',' && nfcxx_omp_in(nfcxx_omp_trim(k + 1, nfcxx_omp_upto(k + 1, "", 0)), "|shared|default|")) continue;
        }
        nfcxx_omp_add(&b, q, (size_t)(e + (*e == ',') - q));
        if (*e != ',') break;
      }
      nfcxx_omp_add(&b, c, (size_t)(z + 1 - c));
      p = z + 1;
      continue;
    }
    if (*c == ':' && strcmp(w, "linear") == 0) {
      char *step = NULL;
      int plain = 0;
      for (q = c + 1; q < z && !plain; q = *e == ',' ? e + 1 : e) {
        const char *k = q, *y;
        char *m = nfcxx_omp_word(&k);
        e = nfcxx_omp_upto(q, ",", 0);
        k += strspn(k, " \t\n");
        if (strcmp(m, "step") == 0 && *k == '(' && (y = nfcxx_omp_upto(k + 1, "", 0)) < e && y + 1 + strspn(y + 1, " \t\n") >= e) step = nfcxx_omp_trim(k + 1, y);
        else if (!nfcxx_omp_in(m, "|val|ref|uval|") || k < e) plain = 1;
      }
      if (!plain) {
        char *list = nfcxx_omp_trim(a, c), *n = step != NULL ? nfcxx_omp_cat("linear(", list, ": ", step, ")", (char *)NULL) : nfcxx_omp_cat("linear(", list, ")", (char *)NULL);
        nfcxx_omp_add(&b, n, strlen(n));
        p = z + 1;
        continue;
      }
    } else if (*c == ':' && strcmp(w, "allocate") == 0) {
      const char *al = a;
      while ((al = strstr(al, "align")) != NULL && al < c && al[5 + strspn(al + 5, " \t\n")] != '(') al += 5;
      if (al != NULL && al < c) {
        const char *x = strchr(al, '(') + 1, *y = nfcxx_omp_upto(x, "", 0);
        char *v = nfcxx_omp_trim(x, y), n[40];
        long k = v[strspn(v, "0123456789uUlL")] == '\0' ? -1 : nfcxx_omp_constant(v, -1);
        if (k > 0) {
          snprintf(n, sizeof n, "%ld", k);
          nfcxx_omp_add(&b, p, (size_t)(x - p));
          nfcxx_omp_add(&b, n, strlen(n));
          nfcxx_omp_add(&b, y, (size_t)(z + 1 - y));
          p = z + 1;
          continue;
        }
      }
    }
    nfcxx_omp_add(&b, p, (size_t)(z + 1 - p));
    p = z + 1;
  }
  return strcmp(b.s, was) != 0 ? b.s : NULL;
}

/* At the start of a statement that has directives. */
/* Is this a directive that has no statement? */
static int nfcxx_omp_alone(const char *p)
{
  char *w;
  if (p == NULL || strcmp(nfcxx_omp_word(&p), "omp") != 0) return 0;
  w = nfcxx_omp_word(&p);
  if (nfcxx_omp_in(w, "|barrier|taskwait|taskyield|flush|cancel|cancellation|depobj|allocate|")) return 1;
  if (strcmp(w, "ordered") == 0) return strstr(p, "depend") != NULL || strstr(p, "doacross") != NULL;
  if (strcmp(w, "error") == 0) return 1;
  if (strcmp(w, "target") != 0) return 0;
  w = nfcxx_omp_word(&p);
  return nfcxx_omp_in(w, "|update|enter|exit|");
}
static void start_potential_decl_statement(an_il_entity_list_entry_ptr *p_entity_list);
static void end_potential_decl_statement(void);
/* In C++ a declaration is a statement, and the region of a directive before it: it is put in a block, which ends its scope there as with gcc. */
static void nfcxx_omp_declaration_block(a_pending_pragma_list *list)
{
  a_token_cache body, out;
  a_source_position pos;
  an_il_entity_list_entry_ptr entities;
  nfcxx_omp_part all;
  int some = 0;
  a_token_kind k = curr_token;
  if (k == tok_lbrace || k == tok_rbrace || k == tok_semicolon || k == tok_for || k == tok_while || k == tok_do || k == tok_if || k == tok_switch || k == tok_try || k == tok_return ||
      k == tok_goto || k == tok_break || k == tok_continue || k == tok_case || k == tok_default) return;
  for (a_shared_pending_pragma &spp : *list) some |= spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized && nfcxx_omp_has_statement(spp->pragma_text);
  if (!some) return;
  start_potential_decl_statement(&entities);
  some = curr_token == tok_using || is_decl_not_expr(DFS_REAL_DECLARATOR_ALLOWED);
  end_potential_decl_statement();
  if (!some) return;
  if (struct_stmt_stack_top().prefix_attributes != NULL) {
    unscan_attributes(struct_stmt_stack_top().prefix_attributes);
    struct_stmt_stack_top().prefix_attributes = NULL;
  }
  pos = pos_curr_token;
  nfcxx_omp_take_statement(&body);
  all.a = 0;
  all.b = (int)body.length();
  nfcxx_omp_put(&out, "{", &pos);
  nfcxx_omp_put(&out, body, all);
  nfcxx_omp_put(&out, "}", &pos);
  rescan_cached_tokens(&out);
}

/* ---- the compound constructs of OpenMP 6.0 ---- */

/* The constructs that a clause can be on, "|parallel|teams|", or NULL: a clause that is not known here. */
static const char *nfcxx_omp_on(const char *w)
{
  static const char *const t[][2] = {
    { "|if|", "|parallel|teams|task|taskloop|target|simd|" }, { "|num_threads|proc_bind|copyin|message|severity|safesync|", "|parallel|" }, { "|num_teams|", "|teams|" },
    { "|thread_limit|", "|teams|target|" }, { "|default|", "|parallel|teams|task|taskloop|" }, { "|shared|", "|parallel|teams|task|taskloop|" },
    { "|private|", "|parallel|teams|for|sections|single|scope|distribute|loop|simd|task|taskloop|target|" },
    { "|firstprivate|", "|parallel|teams|for|sections|single|scope|distribute|task|taskloop|target|" }, { "|lastprivate|", "|for|sections|loop|distribute|taskloop|simd|" },
    { "|reduction|", "|parallel|teams|for|sections|scope|loop|simd|taskloop|" }, { "|in_reduction|", "|target|task|taskloop|" },
    { "|map|device|defaultmap|is_device_ptr|has_device_addr|uses_allocators|device_type|", "|target|" }, { "|depend|", "|target|task|" }, { "|nowait|", "|target|for|sections|single|scope|" },
    { "|priority|", "|target|task|taskloop|" }, { "|final|untied|mergeable|threadset|transparent|replayable|", "|task|taskloop|" }, { "|detach|affinity|", "|task|" },
    { "|grainsize|num_tasks|nogroup|", "|taskloop|" }, { "|filter|", "|masked|" }, { "|copyprivate|", "|single|" }, { "|schedule|ordered|", "|for|" }, { "|dist_schedule|", "|distribute|" },
    { "|collapse|induction|", "|for|distribute|loop|taskloop|simd|" }, { "|order|", "|for|distribute|loop|simd|" }, { "|linear|", "|for|distribute|simd|" }, { "|bind|", "|loop|" },
    { "|simdlen|safelen|aligned|nontemporal|", "|simd|" },
  };
  size_t i;
  for (i = 0; i < sizeof t / sizeof *t; i++) if (nfcxx_omp_in(w, t[i][0])) return t[i][1];
  return NULL;
}

enum { NFCXX_OMP_PARTS = 8 };
typedef struct nfcxx_omp_leaves {      /* one of the directives that a compound one becomes */
  char *words, *plain;                 /* "|parallel|for|", "parallel for" */
  nfcxx_omp_str out;                   /* its clauses */
  char *copies;                        /* "|x|y|": what they give it a copy of */
} nfcxx_omp_leaves;

static int nfcxx_omp_meet(const char *a, const char *b)      /* have two lists of words one in common? */
{
  for (a++; *a != '\0'; a = strchr(a, '|') + 1) if (nfcxx_omp_in(nfcxx_omp_trim(a, strchr(a, '|')), b)) return 1;
  return 0;
}

/* The variable that an item of a list is about: `a` of `a[0:n]`, `*a` and `(a)`. */
static char *nfcxx_omp_base(const char *item)
{
  item += strspn(item, " \t\n(*&");
  return nfcxx_omp_word(&item);
}

/* Where the list of a clause starts: after its modifiers. */
static const char *nfcxx_omp_list_at(const char *arg)
{
  const char *p = arg, *c;
  while (*(c = nfcxx_omp_upto(p, ":", 0)) == ':') {
    if (c[1] == ':') { p = c + 2; continue; }
    return c + 1;
  }
  return arg;
}

/* The items of the list at p that are, or are not, in names. */
static char *nfcxx_omp_items(const char *p, const char *names, int in)
{
  char *r = nfcxx_omp_cat("", (char *)NULL);
  const char *e;
  for (; *p != '\0'; p = *e == ',' ? e + 1 : e) {
    char *item;
    e = nfcxx_omp_upto(p, ",", 0);
    item = nfcxx_omp_trim(p, e);
    if (item[0] != '\0' && nfcxx_omp_in(nfcxx_omp_base(item), names) == in) r = nfcxx_omp_cat(r, r[0] != '\0' ? ", " : "", item, (char *)NULL);
  }
  return r;
}

/* The directive with these words, as the parts that the back end knows: 0 when it knows the whole, or when it is none that OpenMP has. */
static int nfcxx_omp_divide(char *const *w, int n, int always, nfcxx_omp_leaves *part)
{
  int i, k = 0, some = always;
  for (i = 0; i < n; i++) {
    const char *prev = i > 0 ? w[i - 1] : "", *next = i + 1 < n ? w[i + 1] : "";
    int j;
    for (j = 0; j < i; j++) if (strcmp(w[i], w[j]) == 0) return 0;
    if (i > 0 && nfcxx_omp_in(w[i], "|for|sections|single|scope|loop|masked|master|") && strcmp(prev, "parallel") != 0 && !(strcmp(w[i], "loop") == 0 && strcmp(prev, "teams") == 0)) return 0;
    if (i > 0 && strcmp(w[i], "distribute") == 0 && strcmp(prev, "teams") != 0) return 0;
    if (i > 0 && strcmp(w[i], "target") == 0 && !nfcxx_omp_in(prev, "|parallel|single|masked|master|task|")) return 0;
    if (i > 0 && strcmp(w[i], "teams") == 0 && strcmp(prev, "target") != 0) return 0;
    if (i > 0 && strcmp(w[i], "simd") == 0 && nfcxx_omp_in(prev, "|teams|sections|scope|")) return 0;
    if (next[0] != '\0' && nfcxx_omp_in(w[i], "|sections|scope|loop|simd|")) return 0;
    if (next[0] != '\0' && nfcxx_omp_in(w[i], "|for|taskloop|") && strcmp(next, "simd") != 0) return 0;
    if (strcmp(w[i], "distribute") == 0 && next[0] != '\0' && strcmp(next, "simd") != 0 && (strcmp(next, "parallel") != 0 || i + 2 >= n || strcmp(w[i + 2], "for") != 0)) return 0;
    if (n > 1) {
      some |= nfcxx_omp_in(w[i], "|single|scope|task|") || (i > 0 && strcmp(w[i], "target") == 0);
      some |= strcmp(w[i], "taskloop") == 0 && i > 0 && !nfcxx_omp_in(prev, "|masked|master|");
      some |= strcmp(w[i], "parallel") == 0 && i > 0 && !nfcxx_omp_in(prev, "|target|distribute|");
      some |= strcmp(w[i], "simd") == 0 && nfcxx_omp_in(prev, "|parallel|masked|master|");
    }
  }
  if (!some) return 0;
  for (i = 0; i < n; i++) {
    int with = i > 0 && ((nfcxx_omp_in(w[i], "|for|sections|loop|") && (strcmp(w[i - 1], "parallel") == 0 || strcmp(w[i - 1], "teams") == 0)) || strcmp(w[i], "distribute") == 0 ||
                         (strcmp(w[i], "parallel") == 0 && strcmp(w[i - 1], "distribute") == 0) || (strcmp(w[i], "simd") == 0 && nfcxx_omp_in(w[i - 1], "|for|distribute|taskloop|")));
    if (!with) {
      if (k == NFCXX_OMP_PARTS) return 0;
      memset(&part[k], 0, sizeof part[k]);
      part[k].words = part[k].copies = nfcxx_omp_cat("|", (char *)NULL);
      part[k++].plain = nfcxx_omp_cat("", (char *)NULL);
    }
    part[k - 1].words = nfcxx_omp_cat(part[k - 1].words, w[i], "|", (char *)NULL);
    part[k - 1].plain = nfcxx_omp_cat(part[k - 1].plain, with ? " " : "", w[i], (char *)NULL);
  }
  return k;
}

static void nfcxx_omp_give(nfcxx_omp_leaves *l, const char *w, const char *arg)
{
  char *c = arg != NULL ? nfcxx_omp_cat(" ", w, "(", arg, ")", (char *)NULL) : nfcxx_omp_cat(" ", w, (char *)NULL);
  const char *p, *e;
  nfcxx_omp_add(&l->out, c, strlen(c));
  if (arg == NULL || !nfcxx_omp_in(w, "|private|firstprivate|lastprivate|reduction|in_reduction|linear|")) return;
  p = strcmp(w, "linear") == 0 ? arg : nfcxx_omp_list_at(arg);
  for (; *p != '\0' && *p != ':'; p = *e == ',' ? e + 1 : e) {
    char *n;
    e = nfcxx_omp_upto(p, ",:", 0);
    if ((n = nfcxx_omp_base(nfcxx_omp_trim(p, e)))[0] != '\0') l->copies = nfcxx_omp_cat(l->copies, n, "|", (char *)NULL);
  }
}

/* `parallel single`, `teams parallel for`, `target task`: any construct with the next one directly in it can be one directive (6.0, 19.1). It
   becomes one directive for each part, whose clauses are those that 19.2 gives it. always: also when the back end knows the whole. */
static void nfcxx_omp_split(a_pending_pragma_list *list, int always)
{
  a_pending_pragma_list out;
  int some = 0;
  for (a_shared_pending_pragma &spp : *list) {
    const char *p = spp->pragma_text;
    nfcxx_omp_leaves part[NFCXX_OMP_PARTS];
    char *w[16], *dir, *shared, *said, *last, *maps, *late;
    int n = 0, k, i;
    if (spp->descr_ptr->kind != (a_pragma_kind)pk_unrecognized || p == NULL || strcmp(nfcxx_omp_word(&p), "omp") != 0) { out.push_back(spp); continue; }
    for (;;) {
      const char *q = p + strspn(p, " \t\n");
      char *x = nfcxx_omp_word(&q);
      if (n == 16 || !nfcxx_omp_in(x, "|parallel|teams|target|task|taskloop|for|sections|single|scope|simd|loop|distribute|masked|master|") || (q[strspn(q, " \t\n")] == '(' && n > 0)) break;
      w[n++] = x;
      p = q;
    }
    { const char *q = p; if (nfcxx_omp_in(nfcxx_omp_word(&q), "|data|enter|exit|update|")) n = 0; }
    if (n < 2 || (k = nfcxx_omp_divide(w, n, always && strstr(spp->pragma_text, "taskloop") != NULL, part)) < 2) { out.push_back(spp); continue; }
    dir = nfcxx_omp_cat("|", (char *)NULL);
    for (i = 0; i < n; i++) dir = nfcxx_omp_cat(dir, w[i], "|", (char *)NULL);
    shared = said = last = maps = late = nfcxx_omp_cat("|", (char *)NULL);
    for (int round = 0; round < 3; round++) {      /* the lists of `map` and `lastprivate`, the clauses, and `shared` and `allocate`, which depend on the copies */
      const char *z, *a, *q;
      for (q = p; *q != '\0'; ) {
        const char *r = q, *on, *c;
        char *x, *arg = NULL, *to = NULL;
        int first = -1, inner = -1, given = 0;
        if (strchr(" \t\n,", *q) != NULL) { q++; continue; }
        x = nfcxx_omp_word(&r);
        if (x[0] == '\0') { if (round == 1) nfcxx_omp_add(&part[k - 1].out, q, 1); q++; continue; }
        a = r + strspn(r, " \t\n");
        if (*a == '(' && *(z = nfcxx_omp_upto(a + 1, "", 0)) == ')') { arg = nfcxx_omp_trim(a + 1, z); r = z + 1; }
        q = r;
        if (round == 0) {
          if (arg != NULL && nfcxx_omp_in(x, "|map|lastprivate|"))
            for (c = nfcxx_omp_list_at(arg); *c != '\0'; ) {
              const char *e = nfcxx_omp_upto(c, ",", 0);
              char *name = nfcxx_omp_base(nfcxx_omp_trim(c, e));
              if (x[0] == 'm') maps = nfcxx_omp_cat(maps, name, "|", (char *)NULL); else last = nfcxx_omp_cat(last, name, "|", (char *)NULL);
              c = *e == ',' ? e + 1 : e;
            }
          continue;
        }
        if ((round == 2) != nfcxx_omp_in(x, "|shared|allocate|")) continue;
        if (strcmp(x, "allocate") == 0 && arg != NULL) {
          const char *l = nfcxx_omp_list_at(arg);
          for (i = 0; i < k; i++) {
            char *mine = nfcxx_omp_items(l, part[i].copies, 1);
            if (mine[0] != '\0') nfcxx_omp_give(&part[i], x, nfcxx_omp_cat(nfcxx_omp_trim(arg, l), l > arg ? " " : "", mine, (char *)NULL));
            given |= mine[0] != '\0';
          }
          if (!given) nfcxx_omp_give(&part[k - 1], x, arg);
          continue;
        }
        on = nfcxx_omp_on(x);
        /* `private(parallel: x)`: that part alone */
        if (arg != NULL && *(c = nfcxx_omp_upto(arg, ":", 0)) == ':' && c[1] != ':') {
          int after = nfcxx_omp_in(x, "|default|");
          const char *m = after ? c + 1 : arg, *e, *end = after ? arg + strlen(arg) : c;
          for (; m < end && to == NULL; m = *e == ',' ? e + 1 : e) {
            char *t;
            e = nfcxx_omp_upto(m, ",", 0);
            if (e > end) e = end;
            t = nfcxx_omp_trim(m, e);
            if (nfcxx_omp_is_part(t, dir) && !(strcmp(t, "simd") == 0 && strcmp(x, "schedule") == 0) && !nfcxx_omp_in(x, "|linear|map|aligned|depend|")) to = t;
            if (e == end) break;
          }
        }
        for (i = 0; i < k; i++)
          if (to != NULL ? nfcxx_omp_is_part(to, part[i].words) : on != NULL && nfcxx_omp_meet(on, part[i].words)) { if (first < 0) first = i; inner = i; }
        if (first < 0) { nfcxx_omp_give(&part[k - 1], x, arg); continue; }      /* the back end refuses it */
        if (to != NULL) { nfcxx_omp_give(&part[inner], x, arg); continue; }
        if (arg != NULL && strcmp(x, "shared") == 0) {
          for (c = arg; *c != '\0'; ) { const char *e = nfcxx_omp_upto(c, ",", 0); said = nfcxx_omp_cat(said, nfcxx_omp_base(nfcxx_omp_trim(c, e)), "|", (char *)NULL); c = *e == ',' ? e + 1 : e; }
          for (i = first; i <= inner; i++)
            if (nfcxx_omp_meet(on, part[i].words)) { char *mine = nfcxx_omp_items(arg, part[i].copies, 0); if (mine[0] != '\0') nfcxx_omp_give(&part[i], x, mine); }
          continue;
        }
        if (nfcxx_omp_in(x, "|private|linear|induction|")) { nfcxx_omp_give(&part[inner], x, arg); continue; }
        if (nfcxx_omp_in(x, "|nowait|thread_limit|")) { nfcxx_omp_give(&part[strcmp(x, "nowait") == 0 ? first : inner], x, arg); continue; }
        for (i = first; i <= inner; i++) {
          char *mine = arg;
          const char *ws = part[i].words;
          if (!nfcxx_omp_meet(on, ws)) continue;
          if (arg != NULL && strcmp(x, "firstprivate") == 0) {
            if (strcmp(ws, "|teams|") == 0 && nfcxx_omp_in("distribute", dir)) continue;
            if (strcmp(ws, "|parallel|") == 0 && nfcxx_omp_meet("|taskloop|for|sections|single|scope|", dir)) continue;
            if (strcmp(ws, "|target|") == 0) mine = nfcxx_omp_items(nfcxx_omp_items(nfcxx_omp_list_at(arg), maps, 0), last, 0);
            if (mine[0] == '\0') continue;
          }
          if (arg != NULL && strcmp(x, "reduction") == 0) {
            const char *l = nfcxx_omp_list_at(arg);
            if (strcmp(ws, "|parallel|") == 0 && nfcxx_omp_meet("|for|sections|loop|taskloop|scope|", dir)) continue;
            if (strcmp(ws, "|teams|") == 0 && nfcxx_omp_in("loop", dir)) continue;
            c = nfcxx_omp_upto(arg, ",", 0);
            if (i < inner && *c == ',' && c < l && strcmp(nfcxx_omp_trim(arg, c), "task") == 0) mine = nfcxx_omp_trim(c + 1, c + strlen(c));      /* `task` is for the innermost one */
          }
          nfcxx_omp_give(&part[i], x, mine);
        }
        if (arg != NULL && nfcxx_omp_in(x, "|firstprivate|lastprivate|reduction|linear|")) {      /* where they make no copy, the variable is the one outside */
          const char *e;
          for (c = nfcxx_omp_list_at(arg); *c != '\0'; c = *e == ',' ? e + 1 : e) {
            char *item, *name;
            a_symbol_ptr sym;
            e = nfcxx_omp_upto(c, ",", 0);
            item = nfcxx_omp_trim(c, e);
            name = nfcxx_omp_base(item);
            if (name[0] == '\0' || ((sym = nfcxx_omp_name_symbol(name)) != NULL && symbol_is(sym, sk_field))) continue;
            shared = nfcxx_omp_in(name, shared) ? shared : nfcxx_omp_cat(shared, name, "|", (char *)NULL);
            if (x[0] != 'f' && nfcxx_omp_in("target", dir) && !nfcxx_omp_in(name, maps)) { maps = nfcxx_omp_cat(maps, name, "|", (char *)NULL); late = nfcxx_omp_cat(late, late[1] != '\0' ? ", " : "", item, (char *)NULL); }
          }
        }
      }
    }
    for (i = 0; i < k; i++) {
      const char *s, *e;
      char *names = nfcxx_omp_cat("", (char *)NULL);
      a_shared_pending_pragma line(pragma_description_for_pragma_kind[(int)pk_unrecognized]);
      if (i < k - 1 && nfcxx_omp_in(part[i].plain, "|parallel|teams|"))
        for (s = shared + 1; *s != '\0'; s = e + 1) {
          char *name = nfcxx_omp_trim(s, e = strchr(s, '|'));
          if (!nfcxx_omp_in(name, part[i].copies) && !nfcxx_omp_in(name, said)) names = nfcxx_omp_cat(names, names[0] != '\0' ? ", " : "", name, (char *)NULL);
        }
      nfcxx_omp_add(&part[i].out, "", 0);
      line->id_position = line->pragma_position = spp->id_position;
      line->is_function_style_pragma = TRUE;
      line->pragma_text = nfcxx_omp_cat("omp ", part[i].plain, part[i].out.s, names[0] != '\0' ? " shared(" : "", names, names[0] != '\0' ? ")" : "",
                                        strcmp(part[i].plain, "target") == 0 && late[1] != '\0' ? " map(tofrom: " : "", strcmp(part[i].plain, "target") == 0 ? late + 1 : "",
                                        strcmp(part[i].plain, "target") == 0 && late[1] != '\0' ? ")" : "", (char *)NULL);
      nfcxx_omp_note(line->id_position.seq, line->id_position.column, line->pragma_text)->text = (char *)line->pragma_text;
      out.push_back(line);
    }
    some = 1;
  }
  if (!some) return;
  list->clear();
  for (a_shared_pending_pragma &spp : out) list->push_back(spp);
}

/* ---- task_iteration ---- */

/* The `for` (current token) of a taskloop has `task_iteration` in its body. */
static int nfcxx_omp_has_iteration(a_pending_pragma_list *list)
{
  a_token_cache all;
  int some = 0, i, n;
  for (a_shared_pending_pragma &spp : *list) some |= spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized && nfcxx_omp_says(spp->pragma_text, "|taskloop|");
  if (!some || curr_token != tok_for) return 0;
  nfcxx_omp_take_statement(&all);
  some = 0;
  for (i = 0; i < (int)all.length() && !some; i++) some = all[(size_t)i]->is_pragma() && nfcxx_omp_first_line(*all[(size_t)i]->get_pragma_list(), "task_iteration", &n);
  rescan_cached_tokens(&all);
  return some;
}

/* The clauses of `task_iteration` at p for the task of an iteration. Its `if` says if the dependences are there. NULL: not supported. */
static char *nfcxx_omp_iteration(const char *p)
{
  static int serial;
  char *r = nfcxx_omp_cat("", (char *)NULL), *when = NULL, num[32];
  int round;
  for (round = 0; round < 2; round++) {
    const char *q, *a, *z, *c;
    for (q = p; *q != '\0'; q = z + 1) {
      char *w, *arg;
      q += strspn(q, " \t\n,");
      if (*q == '\0') break;
      w = nfcxx_omp_word(&q);
      a = q + strspn(q, " \t\n");
      if (!nfcxx_omp_in(w, "|if|depend|affinity|") || *a != '(' || *(z = nfcxx_omp_upto(a + 1, "", 0)) != ')') return NULL;
      arg = nfcxx_omp_trim(a + 1, z);
      if (w[0] == 'i') {
        c = nfcxx_omp_upto(arg, ":?", 0);
        when = *c == ':' && strcmp(nfcxx_omp_trim(arg, c), "task_iteration") == 0 ? nfcxx_omp_trim(c + 1, c + strlen(c)) : arg;
      } else if (round == 1) {
        if (w[0] == 'd' && when != NULL) {
          const char *k = arg;
          sprintf(num, "__nfcxx_omp_if%d", ++serial);
          if (strcmp(nfcxx_omp_word(&k), "iterator") == 0 && k[strspn(k, " \t\n")] == '(') {
            k += strspn(k, " \t\n") + 1;
            c = nfcxx_omp_upto(k, "", 0);
            arg = nfcxx_omp_cat("iterator(", nfcxx_omp_trim(k, c), ", int ", num, " = 0:((", when, ") ? 1 : 0)", c, (char *)NULL);
          } else arg = nfcxx_omp_cat("iterator(int ", num, " = 0:((", when, ") ? 1 : 0)), ", arg, (char *)NULL);
        }
        r = nfcxx_omp_cat(r, " ", w, "(", arg, ")", (char *)NULL);
      }
    }
  }
  return r;
}

/* A taskloop with `task_iteration`: libgomp's has no dependences. Each iteration becomes a task of its own, as an implementation may do where no
   clause says how many there are:
     #pragma omp taskgroup task_reduction(...)
     for (HEAD) #pragma omp task CLAUSES depend(...) in_reduction(...) firstprivate(i)
       BODY
   A variable of the loop that is declared outside of it is one of the block around: `{ __typeof__(i) i; for (i = ...`. */
static int nfcxx_omp_rewrite_iteration(a_pending_pragma_list *list)
{
  a_pending_pragma *loop = NULL;
  a_pending_pragma_list *outer = new a_pending_pragma_list(), *inner = new a_pending_pragma_list();
  a_token_cache all, out;
  a_source_position pos = pos_curr_token;
  char *task = nfcxx_omp_cat("", (char *)NULL), *group = nfcxx_omp_cat("", (char *)NULL), *vars = nfcxx_omp_cat("", (char *)NULL), *more = nfcxx_omp_cat("", (char *)NULL), *open = nfcxx_omp_cat("{ ", (char *)NULL);
  const char *p;
  int loops = 1, nogroup = 0, bad = 0, i, body = -1, depth, n;
  size_t at_body;
  nfcxx_omp_move *m1, *m2;
  nfcxx_omp_part part;
  for (a_shared_pending_pragma &spp : *list)
    if (spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized && spp->pragma_text != NULL && nfcxx_omp_says(spp->pragma_text, "|taskloop|")) { if (loop != NULL) return 0; loop = spp.ptr(); }
    else if (loop != NULL) return 0;
    else outer->push_back(spp);
  if (loop == NULL) return 0;
  p = loop->pragma_text;
  (void)nfcxx_omp_word(&p);
  if (strcmp(nfcxx_omp_word(&p), "taskloop") != 0) return 0;
  while (*p != '\0') {
    const char *a, *z;
    char *w, *arg = NULL;
    if (strchr(" \t\n,", *p) != NULL) { p++; continue; }
    w = nfcxx_omp_word(&p);
    a = p + strspn(p, " \t\n");
    if (*a == '(' && *(z = nfcxx_omp_upto(a + 1, "", 0)) == ')') { arg = nfcxx_omp_trim(a + 1, z); p = z + 1; }
    if (strcmp(w, "nogroup") == 0) { int k = arg != NULL ? nfcxx_omp_counts(arg) : 1; if (k < 0) return 0; nogroup = k; }
    else if (strcmp(w, "collapse") == 0 && arg != NULL) loops = (int)nfcxx_omp_constant(arg, 0);
    else if (strcmp(w, "grainsize") == 0 && arg != NULL) { const char *c = nfcxx_omp_upto(arg, ":", 0); if (nfcxx_omp_constant(*c == ':' ? nfcxx_omp_trim(c + 1, c + strlen(c)) : arg, 0) != 1) return 0; }
    else if (strcmp(w, "reduction") == 0 && arg != NULL) {
      const char *c = nfcxx_omp_upto(arg, ",", 0);
      if (c < nfcxx_omp_list_at(arg) && strcmp(nfcxx_omp_trim(arg, c), "default") == 0) arg = nfcxx_omp_trim(c + 1, c + strlen(c));
      group = nfcxx_omp_cat(group, " task_reduction(", arg, ")", (char *)NULL);
      task = nfcxx_omp_cat(task, " in_reduction(", arg, ")", (char *)NULL);
    } else if (strcmp(w, "if") == 0 && arg != NULL) {
      const char *c = nfcxx_omp_upto(arg, ":?", 0);
      task = nfcxx_omp_cat(task, " if(", *c == ':' && strcmp(nfcxx_omp_trim(arg, c), "taskloop") == 0 ? nfcxx_omp_trim(c + 1, c + strlen(c)) : arg, ")", (char *)NULL);
    } else if (nfcxx_omp_in(w, "|final|untied|mergeable|default|private|firstprivate|shared|in_reduction|priority|allocate|threadset|transparent|replayable|"))
      task = nfcxx_omp_cat(task, " ", w, arg != NULL ? "(" : "", arg != NULL ? arg : "", arg != NULL ? ")" : "", (char *)NULL);
    else return 0;
  }
  if (loops < 1 || (nogroup && group[0] != '\0')) return 0;
  nfcxx_omp_take_statement(&all);
  for (i = 0; i < (int)all.length() && loops > 0 && !bad; i++) {      /* the heads of the loops, and the variables that they set */
    int from, name = -1, set = -1;
    if (all[(size_t)i]->is_pragma() || all[(size_t)i]->get_kind() != tok_for) continue;
    while (i < (int)all.length() && !(!all[(size_t)i]->is_pragma() && all[(size_t)i]->get_kind() == tok_lparen)) i++;
    for (depth = 0, from = i + 1; i < (int)all.length(); i++) {
      a_token_kind t;
      if (all[(size_t)i]->is_pragma()) continue;
      t = all[(size_t)i]->get_kind();
      if (t == tok_lparen) depth++;
      else if (t == tok_rparen && --depth == 0) break;
      else if (depth == 1 && set < 0 && t == tok_semicolon) set = -2;
      else if (depth == 1 && set == -1 && t == tok_assign) set = i;
      else if (depth == 1 && set == -1 && all[(size_t)i]->is_identifier()) name = i;
    }
    if (set < 0 || name != set - 1) bad = 1;
    else {
      const char *id = all[(size_t)name]->get_symbol_locator()->symbol_header->identifier;
      vars = nfcxx_omp_cat(vars, vars[0] != '\0' ? ", " : "", id, (char *)NULL);
      if (name == from) open = nfcxx_omp_cat(open, "__typeof__(", id, ") ", id, "; ", (char *)NULL);
    }
    if (--loops == 0) body = i + 1;
  }
  for (i = 0; i < (int)all.length() && !bad; i++)
    while (all[(size_t)i]->is_pragma() && nfcxx_omp_first_line(*all[(size_t)i]->get_pragma_list(), "task_iteration", &n)) {
      const char *q = nfcxx_omp_take_line(all[(size_t)i]->get_pragma_list());
      char *c;
      (void)nfcxx_omp_word(&q);
      (void)nfcxx_omp_word(&q);
      more = nfcxx_omp_cat(more, " ", (c = nfcxx_omp_iteration(q)) != NULL ? c : q, (char *)NULL);      /* NULL: `task` refuses the clause */
    }
  if (bad || body < 0 || body >= (int)all.length()) { rescan_cached_tokens(&all); return 0; }
  nfcxx_omp_put(&out, open, &pos);
  part.a = 0;
  part.b = body;
  nfcxx_omp_put(&out, all, part);
  at_body = out.length();
  nfcxx_omp_put(&out, "{", &pos);
  for (i = body; i < (int)all.length(); i++) {
    if (all[(size_t)i]->is_pragma() && all[(size_t)i]->get_pragma_list()->is_empty()) continue;
    part.a = i;
    part.b = i + 1;
    nfcxx_omp_put(&out, all, part);
  }
  nfcxx_omp_put(&out, "} }", &pos);
  {
    a_shared_pending_pragma line(pragma_description_for_pragma_kind[(int)pk_unrecognized]);
    line->id_position = line->pragma_position = loop->id_position;
    line->is_function_style_pragma = TRUE;
    line->pragma_text = nfcxx_omp_cat("omp task", task, more, " firstprivate(", vars, ")", (char *)NULL);
    nfcxx_omp_note(line->id_position.seq, line->id_position.column, line->pragma_text)->text = (char *)line->pragma_text;
    inner->push_back(line);
  }
  if ((m1 = (nfcxx_omp_move *)calloc(1, sizeof *m1)) == NULL || (m2 = (nfcxx_omp_move *)calloc(1, sizeof *m2)) == NULL) abort();
  if (!nogroup) {
    a_shared_pending_pragma line(pragma_description_for_pragma_kind[(int)pk_unrecognized]);
    line->id_position = line->pragma_position = loop->id_position;
    line->is_function_style_pragma = TRUE;
    line->pragma_text = nfcxx_omp_cat("omp taskgroup", group, (char *)NULL);
    outer->push_back(line);
  }
  m1->at = out[0]->get_starting_seq_number();      /* the block: a variable of its own is private in what is around */
  m1->list = outer;
  m2->at = out[at_body]->get_starting_seq_number();
  m2->list = inner;
  m1->fresh = m2->fresh = 1;
  m2->next = nfcxx_omp_moved;
  m1->next = m2;
  nfcxx_omp_moved = m1;
  rescan_cached_tokens(&out);
  return 1;
}

static void nfcxx_omp_prepare(void);
static void nfcxx_omp_prepare(void)
{
  a_pending_pragma_list **list = &scope_stack[depth_scope_stack].curr_construct_pragmas, *kept = *list;
  int depth = depth_scope_stack;
  int again = 0;
  nfcxx_omp_move **m;
  if (!nfcxx_openmp_on() || scope_stack_top().in_disambiguation) return;
  if (*nfcxx_omp_varieds() != NULL && depth_innermost_function_scope != NO_SCOPE_NUMBER) {
    a_pending_pragma_list *mine = *list;
    *list = NULL;
    nfcxx_omp_name_variants();
    *list = mine;
  }
  for (m = &nfcxx_omp_moved; *m != NULL; m = &(*m)->next)
    if ((*m)->at == curr_token_sequence_number) { kept = (*m)->list; again = !(*m)->fresh; *m = (*m)->next; break; }
  if (kept == NULL || kept->is_empty()) return;
  *list = NULL;
  if (!again)
    for (a_shared_pending_pragma &spp : *kept) {
      const char *p = spp->pragma_text;
      if (spp->descr_ptr->kind != (a_pragma_kind)pk_unrecognized || p == NULL || strcmp(nfcxx_omp_word(&p), "omp") != 0) continue;
      {
        const char *q = p;
        if (strcmp(nfcxx_omp_word(&q), "begin") == 0 && strcmp(nfcxx_omp_word(&q), "metadirective") == 0 && nfcxx_omp_rewrite_begin(kept, spp.ptr(), q)) { nfcxx_omp_prepare(); return; }
      }
      if (strcmp(nfcxx_omp_word(&p), "metadirective") == 0) {
        nfcxx_omp_chain chain;
        char *chosen = nfcxx_omp_choose(p, &chain);
        if (chosen == NULL && chain.n > 0 && nfcxx_omp_rewrite_meta(kept, spp.ptr(), &chain)) return;
        if (chosen != NULL) {
          nfcxx_omp_text *t = nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, chosen);
          t->text = chosen;
          spp->pragma_text = chosen;
        }
      }
      (void)nfcxx_omp_error(spp->pragma_text, &spp->id_position);
    }
  if (!C_mode() && !again) nfcxx_omp_declaration_block(kept);
  if (!again)
    for (a_shared_pending_pragma &spp : *kept)
      if (spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized && spp->pragma_text != NULL) nfcxx_omp_declare_block(spp->pragma_text);
  if (!again) {
    int iterates = nfcxx_omp_has_iteration(kept);
    nfcxx_omp_split(kept, iterates);
    if (iterates && nfcxx_omp_rewrite_iteration(kept)) { nfcxx_omp_prepare(); return; }
  }
  if (!again)
    for (a_shared_pending_pragma &spp : *kept) {
      const char *p = spp->pragma_text;
      char *n;
      if (spp->descr_ptr->kind != (a_pragma_kind)pk_unrecognized || p == NULL || strcmp(nfcxx_omp_word(&p), "omp") != 0 || (n = nfcxx_omp_plainer(spp->pragma_text)) == NULL) continue;
      nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, n)->text = n;
      spp->pragma_text = n;
    }
  if (!again && nfcxx_omp_rewrite_induction(kept)) { nfcxx_omp_prepare(); return; }
  if (!again && curr_token == tok_for)
    for (a_shared_pending_pragma &spp : *kept) {
      const char *p = spp->pragma_text;
      if (spp->descr_ptr->kind != (a_pragma_kind)pk_unrecognized || p == NULL || strcmp(nfcxx_omp_word(&p), "omp") != 0 || (p = strstr(p, "inscan")) == NULL) continue;
      nfcxx_omp_part_scan();
      break;
    }
  if (!C_mode() && !again && nfcxx_omp_rewrite_loop(kept)) return;
  if (curr_token != tok_rbrace)
    for (a_shared_pending_pragma &spp : *kept)
      if (spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized && spp->pragma_text != NULL && strstr(spp->pragma_text, "default") != NULL) {
        nfcxx_omp_defaults(spp.ptr(), 0);
        if (strstr(spp->pragma_text, "defaultmap") != NULL) nfcxx_omp_defaults(spp.ptr(), 1);
      }
  for (a_shared_pending_pragma &spp : *kept)
    if (spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized && spp->pragma_text != NULL) nfcxx_omp_clauses(spp->pragma_text, nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, spp->pragma_text));
  {
    int task = 0, region = 0, target = 0;
    for (a_shared_pending_pragma &spp : *kept) {
      const char *p = spp->pragma_text;
      if (spp->descr_ptr->kind != (a_pragma_kind)pk_unrecognized || p == NULL || strcmp(nfcxx_omp_word(&p), "omp") != 0) continue;
      for (;;) {
        char *w = nfcxx_omp_word(&p);
        if (strcmp(w, "parallel") == 0 || strcmp(w, "teams") == 0) region = 1;
        else if (strcmp(w, "task") == 0 || strcmp(w, "taskloop") == 0) task = 1;
        else if (strcmp(w, "target") == 0) target = 1;
        else if (!nfcxx_omp_in(w, "|master|masked|single|for|simd|distribute|sections|")) break;
        if (p[strspn(p, " \t")] == '(') break;
      }
    }
    if (task && curr_token != tok_rbrace) nfcxx_omp_implicit(kept, region, 0);
    if (target && !C_mode() && curr_token != tok_rbrace) nfcxx_omp_implicit(kept, 0, 1);
    if (region) { nfcxx_omp_region = pos_curr_token; nfcxx_omp_region_scope = (long)scope_stack[depth].number; }
  }
  for (a_shared_pending_pragma &spp : *kept) {       /* the constructs that the statement is in */
    const char *p = spp->pragma_text;
    if (spp->descr_ptr->kind != (a_pragma_kind)pk_unrecognized || p == NULL || strcmp(nfcxx_omp_word(&p), "omp") != 0) continue;
    for (;;) {
      char *w = nfcxx_omp_word(&p);
      if (w[0] == '\0' || p[strspn(p, " \t")] == '(') break;
      if (nfcxx_omp_in(w, "|target|teams|parallel|for|simd|dispatch|")) {
        nfcxx_omp_traits = nfcxx_omp_cat(nfcxx_omp_constructs(), w, "|", (char *)NULL);
        nfcxx_omp_traits_routine = current_routine_entry();
      }
    }
  }
  /* The stand-alone directives first in the list get a statement of their own: the one that follows can be taken apart by the front end's
     lowering (`return x;` with destructors to run), which leaves the directives at its last part. */
  {
    a_pending_pragma_list *first = NULL, *rest = NULL;
    for (a_shared_pending_pragma &spp : *kept) {
      if (rest == NULL && spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized && nfcxx_omp_alone(spp->pragma_text)) {
        if (first == NULL) first = new a_pending_pragma_list();
        first->push_back(spp);
      } else {
        if (rest == NULL) rest = new a_pending_pragma_list();
        rest->push_back(spp);
      }
    }
    if (first != NULL) {
      a_statement_ptr esp = add_statement_at_stmt_pos(stmk_empty, &pos_curr_token, /*compiler_generated=*/TRUE);
      scope_stack[depth].curr_construct_pragmas = first;
      process_curr_construct_pragmas((a_symbol_ptr)NULL, esp);
      kept = rest;
    }
  }
  scope_stack[depth].curr_construct_pragmas = kept;
}
/* Called where the pragmas before the current token have no statement of their own to bind to: before `}`, before an empty
   statement's `;`, before a declaration. A stand-alone directive (barrier, taskwait, ...) is allowed there: it is
   bound to an empty statement made for it. Other pragmas get the usual diagnostic. */
/* The attributes before a statement, `#pragma omp parallel` `[[likely]] x++;`: the directives before them stay for the statement. */
static an_attribute_ptr nfcxx_omp_statement_attributes(void)
{
  a_pending_pragma_list mine, others;
  an_attribute_ptr found;
  if (nfcxx_openmp_on()) {
    for (a_shared_pending_pragma &spp : *curr_token_pragmas)
      if (spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized) mine.push_back(spp); else others.push_back(spp);
    if (!mine.is_empty()) { curr_token_pragmas->clear(); for (a_shared_pending_pragma &spp : others) curr_token_pragmas->push_back(spp); }
  }
  found = scan_attributes(al_prefix);
  if (!mine.is_empty()) {
    for (a_shared_pending_pragma &spp : *curr_token_pragmas) mine.push_back(spp);
    curr_token_pragmas->clear();
    add_to_curr_token_pragma_list(mine);
    any_initial_get_token_tests_needed = TRUE;
  }
  return found;
}

static void statement(a_boolean is_dependent_statement, a_boolean marked_as_gnu_extension);
static void nfcxx_omp_bind_stand_alone(a_boolean diagnose)
{
  int end = curr_token == tok_rbrace;
  a_pending_pragma_list **list = &scope_stack[depth_scope_stack].curr_construct_pragmas;
  a_pending_pragma_list variants;
  int omp = 0;
  if (nfcxx_openmp_on() && *list != NULL) {
    a_pending_pragma_list all(**list);
    if (!diagnose && !scope_stack_top().in_disambiguation) (*list)->clear();
    for (a_shared_pending_pragma &spp : all) {
      const char *p = spp->pragma_text;
      int ours = spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized;
      if (!diagnose && ours && p != NULL && strcmp(nfcxx_omp_word(&p), "omp") == 0 && strcmp(nfcxx_omp_word(&p), "declare") == 0 && strcmp(nfcxx_omp_word(&p), "variant") == 0) {
        variants.push_back(spp);      /* the function that the declaration declares */
        continue;
      }
      omp |= ours;
      if (!diagnose && !scope_stack_top().in_disambiguation) (*list)->push_back(spp);
    }
  }
  if (omp && !scope_stack_top().in_disambiguation) {
    nfcxx_omp_prepare();
    if (end && curr_token != tok_rbrace) {      /* a metadirective has become an `if` */
      statement(/*is_dependent_statement=*/FALSE, /*marked_as_gnu_extension=*/FALSE);
      return;
    }
    if (!diagnose && *list != NULL) {      /* before a declaration */
      a_pending_pragma_list all(**list);
      (*list)->clear();
      for (a_shared_pending_pragma &spp : all)
        if (spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized && nfcxx_omp_has_statement(spp->pragma_text)) nfcxx_omp_note(spp->id_position.seq, spp->id_position.column, spp->pragma_text)->passed = 1;
        else (*list)->push_back(spp);
    }
    a_statement_ptr esp = add_statement_at_stmt_pos(stmk_empty, &pos_curr_token, /*compiler_generated=*/TRUE);
    process_curr_construct_pragmas((a_symbol_ptr)NULL, esp);
  } else if (diagnose) {
    cannot_bind_to_curr_construct();
  }
  if (!variants.is_empty() && !scope_stack_top().in_disambiguation) {
    if (*list == NULL) *list = new a_pending_pragma_list();
    for (a_shared_pending_pragma &spp : variants) (*list)->push_back(spp);
  }
}
END_EDG_NAMESPACE
#endif

#ifdef NFCXX_OMP_TEMPLATES
BEGIN_EDG_NAMESPACE
/* The variant called name for r, in the scope that is open: x->to. The tokens go before the current one. */
static void nfcxx_omp_find_to(nfcxx_omp_varied *x, a_routine_ptr r, char *name)
{
  a_type_ptr type;
  a_constant_ptr c;
  const char *m;
  char *traits;
  long score;
  x->settled = nfcxx_omp_settled(x->text, nfcxx_omp_file_number);
  m = strstr(x->settled, "match");
  m = m != NULL ? strchr(m, '(') : NULL;
  if (m != NULL && nfcxx_omp_matches(nfcxx_omp_trim(m + 1, nfcxx_omp_upto(m + 1, "", 0)), &traits, &score, NULL, nfcxx_omp_any_construct, NULL) != 0) {
    type = make_pointer_type(r->type);
    if (r->source_corresp.is_class_member) {
      a_type_ptr cls = parent_class_of(r);
      if (r->type->variant.routine.extra_info->this_class != NULL) type = ptr_to_member_type(r->type, cls, cls);
      if (strstr(name, "::") == NULL) name = nfcxx_omp_cat(cls->source_corresp.name, "::", name, (char *)NULL);
    }
    insert_string_into_token_stream(nfcxx_omp_cat("&", name, " __nfcxx_omp_end", (char *)NULL), /*insert_after=*/FALSE, /*p_expand_macros=*/FALSE, /*suspend_caching=*/TRUE, pos_curr_token);
    c = fs_constant((a_constant_repr_kind)ck_error);
    scan_template_argument_constant_expression(type, c);
    while (curr_token != tok_end_of_source && (curr_token != tok_identifier || strcmp(locator_for_curr_id.symbol_header->identifier, "__nfcxx_omp_end") != 0)) (void)get_token();
    if (curr_token != tok_end_of_source) (void)get_token();
    if (c->kind == (a_constant_repr_kind)ck_address && c->variant.address.kind == (an_address_base_kind)abk_routine) x->to = (void *)c->variant.address.variant.routine;
    else if (c->kind == (a_constant_repr_kind)ck_ptr_to_member && c->variant.ptr_to_member.is_function_ptr) x->to = (void *)c->variant.ptr_to_member.variant.routine;
    if (x->to != NULL) mark_routine_referenced((a_routine_ptr)x->to);
  }
}

/* After `template int f<1>(int)`: the variants of the lines before it are looked up here, in the scope of f, and not where the
   template is, as with gcc. */
extern a_pending_pragma_list *nfcxx_omp_instance_lines;
void nfcxx_omp_instance_variants(void)
{
  nfcxx_omp_varied *x;
  if (nfcxx_omp_instance_lines == NULL) return;
  for (a_shared_pending_pragma &spp : *nfcxx_omp_instance_lines)
    for (x = *nfcxx_omp_varieds(); x != NULL; x = x->next) {
      const char *p, *e;
      if (x->seq != spp->id_position.seq || x->done || (p = strstr(x->text, "variant")) == NULL || (p = strchr(p, '(')) == NULL || *(e = nfcxx_omp_upto(p + 1, "", 0)) != ')') continue;
      a_routine_ptr r = (a_routine_ptr)x->routine;
      a_scope_ptr in = r->source_corresp.parent_scope;
      a_type_ptr cls = r->source_corresp.is_class_member ? parent_class_of(r) : NULL;
      a_namespace_ptr nsp = cls == NULL && in != NULL && in->kind == (a_scope_kind)sck_namespace ? in->variant.assoc_namespace : NULL;
      x->done = 1;
      if (cls != NULL) push_class_reactivation_scope(cls, /*extend_namespace=*/FALSE);
      if (nsp != NULL) push_namespace_reactivation_scope(nsp);
      nfcxx_omp_find_to(x, r, nfcxx_omp_trim(p + 1, e));
      if (nsp != NULL) pop_namespace_reactivation_scope();
      if (cls != NULL) pop_class_reactivation_scope();
    }
  nfcxx_omp_instance_lines->clear();
}

/* Are two instances of templates that have the same type? */
static int nfcxx_omp_same_template(a_symbol_ptr x, a_symbol_ptr y)
{
  a_template_instance_ptr i = x != NULL && is_simple_function_symbol(x) ? x->variant.routine.instance_ptr : NULL;
  a_template_instance_ptr j = is_simple_function_symbol(y) ? y->variant.routine.instance_ptr : NULL;
  if (i != NULL && j != NULL && !symbol_is(i->template_sym, sk_function_template) && !symbol_is(j->template_sym, sk_function_template)) return 1;      /* members of one instance of a class */
  if (i == NULL || j == NULL || !symbol_is(i->template_sym, sk_function_template) || !symbol_is(j->template_sym, sk_function_template)) return 0;
  return identical_types(i->template_sym->variant.template_info->variant.function.routine->type, j->template_sym->variant.template_info->variant.function.routine->type);
}

/* The instances in scope of the templates that the template b is a variant of, each with the instance of b that has its type. 1 when there is
   a new one. */
static int nfcxx_omp_between_instances(nfcxx_omp_between *b, a_scope_ptr scope)
{
  a_routine_ptr r;
  a_namespace_ptr ns;
  a_type_ptr t;
  int some = 0;
  if (scope == NULL) return 0;
  for (r = scope->routines; r != NULL; r = r->next) {
    const char *w = r->source_corresp.name_has_been_mangled ? r->source_corresp.unmangled_name_or_mangled_encoding : r->source_corresp.name;
    nfcxx_omp_pair *p;
    a_symbol_locator loc;
    a_symbol_ptr sym;
    a_type_ptr type, cls = r->source_corresp.is_class_member ? parent_class_of(r) : NULL;
    a_boolean dependent = FALSE, ambiguous = FALSE;
    an_arg_match_level level;
    if ((!r->is_template_function && !b->friendly) || r->is_specialized || r->is_prototype_instantiation || !r->source_corresp.referenced || w == NULL || strcmp(w, b->base) != 0 || is_template_dependent_type(r->type)) continue;
    for (p = b->pairs; p != NULL && p->base != (void *)r; p = p->next) ;
    if (p != NULL) continue;
    if ((p = (nfcxx_omp_pair *)calloc(1, sizeof *p)) == NULL) abort();
    p->base = (void *)r;
    p->next = b->pairs;
    b->pairs = p;
    if (b->friendly) {      /* no lookup finds a friend that only its class declares */
      a_routine_ptr f;
      for (f = scope->routines; f != NULL; f = f->next) {
        const char *fw = f->source_corresp.name_has_been_mangled ? f->source_corresp.unmangled_name_or_mangled_encoding : f->source_corresp.name;
        if (fw == NULL || strcmp(fw, b->fresh) != 0 || f->is_prototype_instantiation || !identical_types(f->type, r->type)) continue;
        p->to = (void *)f;
        mark_routine_referenced(f);
        some = 1;
        break;
      }
      continue;
    }
    clear_locator(&loc, &null_source_position);
    (void)find_symbol(b->fresh, strlen(b->fresh), &loc);
    if (cls != NULL) sym = class_qualified_id_lookup(&loc, cls, IDL_NO_OPTIONS);
    else if (scope->kind == (a_scope_kind)sck_namespace) sym = namespace_qualified_id_lookup(&loc, scope->variant.assoc_namespace, IDL_NO_OPTIONS);
    else sym = file_scope_id_lookup(scope, &loc, IDL_NO_OPTIONS);
    if (sym == NULL) continue;
    if (symbol_is(sym, sk_function_template)) {      /* the same arguments, whether the parameters tell them or not: f<1>(int) */
      a_template_instance_ptr i = symbol_for(r) != NULL ? symbol_for(r)->variant.routine.instance_ptr : NULL;
      a_template_arg_ptr args;
      if (i == NULL || !symbol_is(i->template_sym, sk_function_template) ||
          !identical_types(i->template_sym->variant.template_info->variant.function.routine->type, sym->variant.template_info->variant.function.routine->type)) continue;
      args = copy_template_arg_list(r->template_arg_list);
      sym = find_template_function(sym, &args, /*explicit_arg_list_present=*/TRUE, &null_source_position);
      if (sym == NULL) continue;
      reduce_projection_symbol_to_fundamental_symbol(sym);
      if (sym->variant.routine.ptr == NULL || !identical_types(r->type, sym->variant.routine.ptr->type)) continue;
      p->to = (void *)sym->variant.routine.ptr;
      mark_routine_referenced((a_routine_ptr)p->to);
      some = 1;
      continue;
    }
    type = cls != NULL && r->type->variant.routine.extra_info->this_class != NULL ? ptr_to_member_type(r->type, cls, cls) : make_pointer_type(r->type);
    sym = find_addr_of_overloaded_function_match(sym, /*is_template_id=*/FALSE, (a_template_arg_ptr)NULL, /*source_is_lvalue=*/FALSE, type, /*is_cast=*/FALSE, /*is_static_cast=*/FALSE,
                                                 &level, (a_std_conv_descr *)NULL, (a_boolean *)NULL, &dependent, &ambiguous);
    if (sym == NULL) continue;
    reduce_projection_symbol_to_fundamental_symbol(sym);
    if (!nfcxx_omp_same_template(symbol_for(r), sym)) continue;      /* f(T) for an instance of f(T *) */
    p->to = (void *)sym->variant.routine.ptr;
    mark_routine_referenced((a_routine_ptr)p->to);
    some = 1;
  }
  for (ns = scope->namespaces; ns != NULL; ns = ns->next) if (!ns->is_namespace_alias) some |= nfcxx_omp_between_instances(b, ns->variant.assoc_scope);
  for (t = scope->types; t != NULL; t = t->next)
    if (skip_typerefs(t) == t && is_class_struct_union_type(t) && t->variant.class_struct_union.extra_info != NULL && !is_template_dependent_type(t))
      some |= nfcxx_omp_between_instances(b, t->variant.class_struct_union.extra_info->assoc_scope);
  return some;
}

/* After the instantiations: the variants of the instances that are called and in which nfcxx_omp_name_variants has not named them (no body, or a
   parameter without a name), as
   the arguments of the instance make them. The scope is the one in which an exception specification of the instance would be read. 1 when
   something was named: it may have to be instantiated. */
static int nfcxx_omp_undefined_variants(void)
{
  nfcxx_omp_varied *x, **at;
  nfcxx_omp_between *b;
  int some = 0;
  if (!nfcxx_openmp_on()) return 0;
  for (b = *nfcxx_omp_betweens(); b != NULL; b = b->next) if (b->generic) some |= nfcxx_omp_between_instances(b, il_header.primary_scope);
  for (at = nfcxx_omp_varieds(); (x = *at) != NULL;) if (nfcxx_omp_inherited(x)) *at = x->next; else at = &x->next;
  for (x = *nfcxx_omp_varieds(); x != NULL; x = x->next) {
    a_routine_ptr r = (a_routine_ptr)x->routine;
    a_symbol_ptr sym = symbol_for(r), tmpl;
    a_template_instance_ptr tip = sym != NULL && is_simple_function_symbol(sym) ? sym->variant.routine.instance_ptr : NULL;
    a_template_cache_ptr cache;
    const char *p, *e;
    char *name;
    if (x->done || tip == NULL || r->is_prototype_instantiation || !r->source_corresp.referenced || is_template_dependent_type(r->type)) continue;
    x->done = 1;
    if ((p = strstr(x->text, "variant")) == NULL || (p = strchr(p, '(')) == NULL || *(e = nfcxx_omp_upto(p + 1, "", 0)) != ')') continue;
    name = nfcxx_omp_trim(p + 1, e);
    tmpl = tip->template_sym;
    if (symbol_is(tmpl, sk_function_template)) tmpl = prototype_template_of(tmpl);
    cache = symbol_is(tmpl, sk_function_template) ? decl_cache_for_template(tmpl) : cache_for_template(template_supplement_for_symbol(tmpl));
    if (cache == NULL || cache->decl_info == NULL) continue;      /* the lowering refuses a call that needs the variant */
    some = 1;
    (void)push_template_instantiation_scope(cache->decl_info, (a_type_ptr)NULL, r, sym, tip->template_sym, r->template_arg_list, /*push_lex_state=*/TRUE, PS_EXCEPTION_SPEC);
    (void)push_scope((a_scope_kind)sck_func_prototype, NO_SCOPE_NUMBER, r->type, (a_routine_ptr)NULL);
    nfcxx_omp_find_to(x, r, name);
    pop_scope();
    pop_template_instantiation_scope();
  }
  return some;
}
END_EDG_NAMESPACE
#endif
