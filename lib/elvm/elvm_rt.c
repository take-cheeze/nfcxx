/* The C library subset of the ELVM target (scripts/pathb-eir-emit.rb, docs/notes/elvm.md): lowered to Path B IR
 * (scripts/pathb-dump.rb --ir -std=c11) and linked by the emitter with the program's IR. No header is included: the
 * declarations here are the ones the program's own headers make, and the emitter links by name.
 *
 * The emitter provides the built-ins __elvm_putc, __elvm_getc (0 at the end of the input, as ELVM's getc),
 * __elvm_exit (ELVM's exit; it has no status), __elvm_heap_base (the first cell after the static data),
 * __elvm_print_exit (1 under --print-exit) and __elvm_dtors (the program's destructor functions). The entry calls
 * __elvm_finish with main's result.
 *
 * Memory is one cell per byte; malloc is a bump allocator with a first-fit free list, free returns a block to the
 * list. printf knows %d %i %u %x %X %o %c %s %p %% with the flags '-', '0', a width and the length modifiers l, ll,
 * h, hh, z, j and t; floating point conversions print "?". stdout and stderr are the same stream.
 *
 * C++: operator new and delete, the RTTI classes' vtables (objects only: typeinfo is compared by address), guards of
 * function-local statics, and exceptions as far as ELVM can go: there is no unwinding, so a throw prints
 * "trap: exception" and stops the program (a try block that throws nothing runs as written). */

typedef unsigned long size_t;
typedef long ssize_t;
typedef __builtin_va_list va_list;

extern void __elvm_putc(int c);
extern int __elvm_getc(void);
extern void __elvm_exit(void);
extern char *__elvm_heap_base(void);
extern int __elvm_print_exit(void);
extern void __elvm_dtors(void);

typedef struct _IO_FILE { int unused; } FILE;
static FILE elvm_out, elvm_in;
FILE *stdout = &elvm_out;
FILE *stderr = &elvm_out;
FILE *stdin = &elvm_in;

/* ---------------------------------------------------------------- exit */

#define ELVM_ATEXIT_MAX 64
static struct { void (*fn)(void *); void *arg; int plain; } elvm_atexit_list[ELVM_ATEXIT_MAX];
static int elvm_atexit_n;

int __cxa_atexit(void (*fn)(void *), void *arg, void *dso) {
  (void)dso;
  if (elvm_atexit_n == ELVM_ATEXIT_MAX) return -1;
  elvm_atexit_list[elvm_atexit_n].fn = fn;
  elvm_atexit_list[elvm_atexit_n].arg = arg;
  elvm_atexit_list[elvm_atexit_n].plain = 0;
  elvm_atexit_n++;
  return 0;
}

int atexit(void (*fn)(void)) {
  if (elvm_atexit_n == ELVM_ATEXIT_MAX) return -1;
  elvm_atexit_list[elvm_atexit_n].fn = (void (*)(void *))fn;
  elvm_atexit_list[elvm_atexit_n].arg = 0;
  elvm_atexit_list[elvm_atexit_n].plain = 1;
  elvm_atexit_n++;
  return 0;
}

void *__dso_handle = 0;

static void elvm_put_dec(long v);

void __elvm_finish(int code) {
  while (elvm_atexit_n > 0) {
    elvm_atexit_n--;
    if (elvm_atexit_list[elvm_atexit_n].plain)
      ((void (*)(void))elvm_atexit_list[elvm_atexit_n].fn)();
    else
      elvm_atexit_list[elvm_atexit_n].fn(elvm_atexit_list[elvm_atexit_n].arg);
  }
  __elvm_dtors();
  if (__elvm_print_exit()) {
    const char *s = "exit ";
    while (*s) __elvm_putc(*s++);
    elvm_put_dec(code);
    __elvm_putc('\n');
  }
  __elvm_exit();
}

void exit(int code) { __elvm_finish(code); }
void _Exit(int code) {
  __elvm_finish(code);
  for (;;) {}
}

void abort(void) {
  const char *s = "abort\n";
  while (*s) __elvm_putc(*s++);
  __elvm_exit();
}

void __assert_fail(const char *expr, const char *file, unsigned int line, const char *fn) {
  const char *s = "assertion failed: ";
  (void)file; (void)line; (void)fn;
  while (*s) __elvm_putc(*s++);
  while (*expr) __elvm_putc(*expr++);
  __elvm_putc('\n');
  __elvm_exit();
}

/* ---------------------------------------------------------------- memory */

void *memcpy(void *dst, const void *src, size_t n) {
  char *d = (char *)dst;
  const char *s = (const char *)src;
  while (n--) *d++ = *s++;
  return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
  char *d = (char *)dst;
  const char *s = (const char *)src;
  if (d < s) {
    while (n--) *d++ = *s++;
  } else {
    d += n;
    s += n;
    while (n--) *--d = *--s;
  }
  return dst;
}

void *memset(void *dst, int c, size_t n) {
  char *d = (char *)dst;
  while (n--) *d++ = (char)c;
  return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
  const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
  for (; n; n--, x++, y++)
    if (*x != *y) return *x < *y ? -1 : 1;
  return 0;
}

size_t strlen(const char *s) {
  size_t n = 0;
  while (s[n]) n++;
  return n;
}

int strcmp(const char *a, const char *b) {
  while (*a && *a == *b) a++, b++;
  return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
  for (; n; n--, a++, b++) {
    if (*a != *b) return (unsigned char)*a - (unsigned char)*b;
    if (!*a) return 0;
  }
  return 0;
}

char *strcpy(char *dst, const char *src) {
  char *d = dst;
  while ((*d++ = *src++)) {}
  return dst;
}

char *strchr(const char *s, int c) {
  for (;; s++) {
    if (*s == (char)c) return (char *)s;
    if (!*s) return 0;
  }
}

/* A block is 16-aligned and preceded by its size (in the 16 bytes before it); a free block keeps the next free
 * block's address in its first bytes. */
static char *elvm_brk;
static char *elvm_free_list;

void *malloc(size_t n) {
  char **link = &elvm_free_list;
  n = (n + 15) & ~(size_t)15;
  if (n == 0) n = 16;
  while (*link) {
    char *b = *link;
    if (*(size_t *)(b - 8) >= n) {
      *link = *(char **)b;
      return b;
    }
    link = (char **)b;
  }
  if (!elvm_brk) elvm_brk = (char *)(((unsigned long)__elvm_heap_base() + 15) & ~15ul);
  char *b = elvm_brk + 16;
  *(size_t *)(b - 8) = n;
  elvm_brk = b + n;
  return b;
}

void free(void *p) {
  if (!p) return;
  *(char **)p = elvm_free_list;
  elvm_free_list = (char *)p;
}

void *calloc(size_t n, size_t m) {
  void *p = malloc(n * m);
  return memset(p, 0, n * m);
}

void *realloc(void *p, size_t n) {
  if (!p) return malloc(n);
  size_t old = *(size_t *)((char *)p - 8);
  if (old >= n) return p;
  void *q = malloc(n);
  memcpy(q, p, old);
  free(p);
  return q;
}

/* C++ allocation */
void *_Znwm(size_t n) { return malloc(n); }
void *_Znam(size_t n) { return malloc(n); }
void _ZdlPv(void *p) { free(p); }
void _ZdaPv(void *p) { free(p); }
void _ZdlPvm(void *p, size_t n) { (void)n; free(p); }
void _ZdaPvm(void *p, size_t n) { (void)n; free(p); }
void *_ZnwmSt11align_val_t(size_t n, size_t a) { (void)a; return malloc(n); }
void *_ZnamSt11align_val_t(size_t n, size_t a) { (void)a; return malloc(n); }
void _ZdlPvSt11align_val_t(void *p, size_t a) { (void)a; free(p); }
void _ZdaPvSt11align_val_t(void *p, size_t a) { (void)a; free(p); }
void _ZdlPvmSt11align_val_t(void *p, size_t n, size_t a) { (void)n; (void)a; free(p); }
void _ZdaPvmSt11align_val_t(void *p, size_t n, size_t a) { (void)n; (void)a; free(p); }
void __cxa_pure_virtual(void) { abort(); }
void __cxa_deleted_virtual(void) { abort(); }
int __cxa_guard_acquire(long long *g) { return *(char *)g == 0; }
void __cxa_guard_release(long long *g) { *(char *)g = 1; }
void __cxa_guard_abort(long long *g) { (void)g; }

/* the vtables of the RTTI classes: a typeinfo object's first word points into one; nothing calls through them */
void *_ZTVN10__cxxabiv117__class_type_infoE[8];
void *_ZTVN10__cxxabiv120__si_class_type_infoE[8];
void *_ZTVN10__cxxabiv121__vmi_class_type_infoE[8];
void *_ZTVN10__cxxabiv119__pointer_type_infoE[8];
void *_ZTVN10__cxxabiv120__function_type_infoE[8];
void *_ZTVN10__cxxabiv116__enum_type_infoE[8];
void *_ZTVN10__cxxabiv123__fundamental_type_infoE[8];

void *__cxa_allocate_exception(size_t n) { return malloc(n); }

void __cxa_throw(void *obj, void *type, void (*dtor)(void *)) {
  const char *s = "trap: exception\n";
  (void)obj; (void)type; (void)dtor;
  while (*s) __elvm_putc(*s++);
  __elvm_exit();
}

void __cxa_rethrow(void) { __cxa_throw(0, 0, 0); }
void __cxa_throw_bad_array_new_length(void) { __cxa_throw(0, 0, 0); }
void _ZSt17__throw_bad_allocv(void) { __cxa_throw(0, 0, 0); }
void _ZSt28__throw_bad_array_new_lengthv(void) { __cxa_throw(0, 0, 0); }
/* a handler is reached only from a landing pad, which never runs: these complete the link */
void *__cxa_begin_catch(void *exc) { return exc; }
void __cxa_end_catch(void) {}
void __cxa_free_exception(void *p) { free(p); }
void _Unwind_Resume(void *exc) { (void)exc; __cxa_throw(0, 0, 0); }
void _ZNSt9exceptionD2Ev(void *self) { (void)self; }
void _ZNSt9exceptionD1Ev(void *self) { (void)self; }
void _ZSt9terminatev(void) { __cxa_throw(0, 0, 0); }

/* EDG's VLA runtime (lowered VLAs): the storage of each array on the heap, freed at the end of its scope */
void __vla_alloc(void *ptr, size_t n) { *(void **)ptr = malloc(n); }
void __vla_dealloc(void *ptr) {
  free(*(void **)ptr);
  *(void **)ptr = 0;
}
void __vla_dealloc_eh(void *ptr) { free(ptr); }

/* ---------------------------------------------------------------- output */

int putchar(int c) {
  __elvm_putc(c);
  return (unsigned char)c;
}

int fputc(int c, FILE *f) {
  (void)f;
  return putchar(c);
}

int putc(int c, FILE *f) { return fputc(c, f); }

int puts(const char *s) {
  while (*s) __elvm_putc(*s++);
  __elvm_putc('\n');
  return 0;
}

int fputs(const char *s, FILE *f) {
  (void)f;
  while (*s) __elvm_putc(*s++);
  return 0;
}

size_t fwrite(const void *p, size_t size, size_t n, FILE *f) {
  const char *s = (const char *)p;
  size_t total = size * n;
  (void)f;
  for (size_t i = 0; i < total; i++) __elvm_putc(s[i]);
  return n;
}

int fflush(FILE *f) {
  (void)f;
  return 0;
}

int getchar(void) {
  int c = __elvm_getc();
  return c == 0 ? -1 : c;
}

int fgetc(FILE *f) {
  (void)f;
  return getchar();
}

int getc(FILE *f) { return fgetc(f); }

static void elvm_put_dec(long v) {
  char buf[24];
  int n = 0;
  unsigned long u = v < 0 ? 0 - (unsigned long)v : (unsigned long)v;
  if (v < 0) __elvm_putc('-');
  do {
    buf[n++] = (char)('0' + u % 10);
    u /= 10;
  } while (u);
  while (n) __elvm_putc(buf[--n]);
}

/* the formatter writes through a sink: the output stream, or a buffer */
typedef struct { char *buf; size_t cap; size_t n; } Sink;

static void sink_put(Sink *s, char c) {
  if (!s->buf)
    __elvm_putc(c);
  else if (s->n + 1 < s->cap)
    s->buf[s->n] = c;
  s->n++;
}

static void sink_pad(Sink *s, char c, int n) {
  while (n-- > 0) sink_put(s, c);
}

static int elvm_vformat(Sink *s, const char *fmt, va_list ap) {
  for (; *fmt; fmt++) {
    if (*fmt != '%') {
      sink_put(s, *fmt);
      continue;
    }
    fmt++;
    int left = 0, zero = 0, plus = 0, space = 0, alt = 0;
    for (;; fmt++) {
      if (*fmt == '-') left = 1;
      else if (*fmt == '0') zero = 1;
      else if (*fmt == '+') plus = 1;
      else if (*fmt == ' ') space = 1;
      else if (*fmt == '#') alt = 1;
      else break;
    }
    int width = 0;
    if (*fmt == '*') {
      width = __builtin_va_arg(ap, int);
      if (width < 0) left = 1, width = -width;
      fmt++;
    }
    while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
    int prec = -1;
    if (*fmt == '.') {
      fmt++;
      prec = 0;
      if (*fmt == '*') {
        prec = __builtin_va_arg(ap, int);
        fmt++;
      }
      while (*fmt >= '0' && *fmt <= '9') prec = prec * 10 + (*fmt++ - '0');
    }
    int lng = 0; /* 0 int, 1 long, -1 short, -2 char */
    for (;; fmt++) {
      if (*fmt == 'l' || *fmt == 'z' || *fmt == 'j' || *fmt == 't') lng = 1;
      else if (*fmt == 'h') lng = lng < 0 ? -2 : -1;
      else break;
    }
    char c = *fmt;
    if (!c) break;
    char tmp[32];
    int n = 0;
    const char *str = tmp;
    int len;
    const char *prefix = "";
    if (c == 'd' || c == 'i' || c == 'u' || c == 'x' || c == 'X' || c == 'o' || c == 'p') {
      unsigned long u;
      int neg = 0;
      if (c == 'p') {
        u = (unsigned long)__builtin_va_arg(ap, void *);
        prefix = "0x";
      } else if (c == 'd' || c == 'i') {
        long v = lng == 1 ? __builtin_va_arg(ap, long) : (long)__builtin_va_arg(ap, int);
        if (lng == -1) v = (short)v;
        if (lng == -2) v = (signed char)v;
        if (v < 0) neg = 1, u = 0 - (unsigned long)v;
        else u = (unsigned long)v;
        prefix = neg ? "-" : plus ? "+" : space ? " " : "";
      } else {
        u = lng == 1 ? __builtin_va_arg(ap, unsigned long) : (unsigned long)__builtin_va_arg(ap, unsigned int);
        if (lng == -1) u = (unsigned short)u;
        if (lng == -2) u = (unsigned char)u;
        if (alt && u && (c == 'x' || c == 'X')) prefix = c == 'x' ? "0x" : "0X";
        if (alt && c == 'o') prefix = "0";
      }
      unsigned base = (c == 'x' || c == 'X' || c == 'p') ? 16 : c == 'o' ? 8 : 10;
      const char *digits = c == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
      char rev[32];
      int m = 0;
      do {
        rev[m++] = digits[u % base];
        u /= base;
      } while (u);
      if (prec == 0 && m == 1 && rev[0] == '0') m = 0;
      while (m < prec) rev[m++] = '0';
      while (m) tmp[n++] = rev[--m];
      len = n;
    } else if (c == 'c') {
      tmp[0] = (char)__builtin_va_arg(ap, int);
      len = 1;
    } else if (c == 's') {
      str = __builtin_va_arg(ap, const char *);
      if (!str) str = "(null)";
      len = 0;
      while (str[len] && (prec < 0 || len < prec)) len++;
    } else if (c == 'f' || c == 'e' || c == 'g' || c == 'a' || c == 'F' || c == 'E' || c == 'G' || c == 'A') {
      /* a double argument takes 8 cells like any other; it is skipped */
      (void)__builtin_va_arg(ap, long);
      tmp[0] = '?';
      len = 1;
    } else if (c == '%') {
      tmp[0] = '%';
      len = 1;
    } else {
      tmp[0] = '%';
      tmp[1] = c;
      len = 2;
    }
    int plen = (int)strlen(prefix);
    int pad = width - len - plen;
    if (!left && !(zero && prec < 0 && c != 's' && c != 'c')) sink_pad(s, ' ', pad);
    for (int i = 0; i < plen; i++) sink_put(s, prefix[i]);
    if (!left && zero && prec < 0 && c != 's' && c != 'c') sink_pad(s, '0', pad);
    for (int i = 0; i < len; i++) sink_put(s, str[i]);
    if (left) sink_pad(s, ' ', pad);
  }
  if (s->buf && s->cap) s->buf[s->n < s->cap ? s->n : s->cap - 1] = 0;
  return (int)s->n;
}

int vprintf(const char *fmt, va_list ap) {
  Sink s = {0, 0, 0};
  return elvm_vformat(&s, fmt, ap);
}

int printf(const char *fmt, ...) {
  va_list ap;
  __builtin_va_start(ap, fmt);
  Sink s = {0, 0, 0};
  int r = elvm_vformat(&s, fmt, ap);
  __builtin_va_end(ap);
  return r;
}

int fprintf(FILE *f, const char *fmt, ...) {
  va_list ap;
  (void)f;
  __builtin_va_start(ap, fmt);
  Sink s = {0, 0, 0};
  int r = elvm_vformat(&s, fmt, ap);
  __builtin_va_end(ap);
  return r;
}

int vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap) {
  Sink s = {buf, cap, 0};
  return elvm_vformat(&s, fmt, ap);
}

int snprintf(char *buf, size_t cap, const char *fmt, ...) {
  va_list ap;
  __builtin_va_start(ap, fmt);
  Sink s = {buf, cap, 0};
  int r = elvm_vformat(&s, fmt, ap);
  __builtin_va_end(ap);
  return r;
}

int sprintf(char *buf, const char *fmt, ...) {
  va_list ap;
  __builtin_va_start(ap, fmt);
  Sink s = {buf, (size_t)-1, 0};
  int r = elvm_vformat(&s, fmt, ap);
  __builtin_va_end(ap);
  return r;
}

/* ---------------------------------------------------------------- atomics: one thread, so plain accesses */

#define ELVM_ATOMICS(N, T) \
  T __atomic_load_##N(const volatile void *p, int m) { (void)m; return *(const volatile T *)p; } \
  void __atomic_store_##N(volatile void *p, T v, int m) { (void)m; *(volatile T *)p = v; } \
  T __atomic_exchange_##N(volatile void *p, T v, int m) { (void)m; T o = *(volatile T *)p; *(volatile T *)p = v; return o; } \
  _Bool __atomic_compare_exchange_##N(volatile void *p, void *exp, T des, _Bool weak, int s, int f) { \
    (void)weak; (void)s; (void)f; \
    if (*(volatile T *)p == *(T *)exp) { *(volatile T *)p = des; return 1; } \
    *(T *)exp = *(volatile T *)p; return 0; } \
  T __atomic_fetch_add_##N(volatile void *p, T v, int m) { (void)m; T o = *(volatile T *)p; *(volatile T *)p = o + v; return o; } \
  T __atomic_fetch_sub_##N(volatile void *p, T v, int m) { (void)m; T o = *(volatile T *)p; *(volatile T *)p = o - v; return o; } \
  T __atomic_fetch_and_##N(volatile void *p, T v, int m) { (void)m; T o = *(volatile T *)p; *(volatile T *)p = o & v; return o; } \
  T __atomic_fetch_or_##N(volatile void *p, T v, int m) { (void)m; T o = *(volatile T *)p; *(volatile T *)p = o | v; return o; } \
  T __atomic_fetch_xor_##N(volatile void *p, T v, int m) { (void)m; T o = *(volatile T *)p; *(volatile T *)p = o ^ v; return o; } \
  T __atomic_add_fetch_##N(volatile void *p, T v, int m) { (void)m; return *(volatile T *)p += v; } \
  T __atomic_sub_fetch_##N(volatile void *p, T v, int m) { (void)m; return *(volatile T *)p -= v; } \
  T __atomic_and_fetch_##N(volatile void *p, T v, int m) { (void)m; return *(volatile T *)p &= v; } \
  T __atomic_or_fetch_##N(volatile void *p, T v, int m) { (void)m; return *(volatile T *)p |= v; } \
  T __atomic_xor_fetch_##N(volatile void *p, T v, int m) { (void)m; return *(volatile T *)p ^= v; }
ELVM_ATOMICS(1, unsigned char)
ELVM_ATOMICS(2, unsigned short)
ELVM_ATOMICS(4, unsigned int)
ELVM_ATOMICS(8, unsigned long)

/* ---------------------------------------------------------------- numbers */

int abs(int v) { return v < 0 ? -v : v; }
long labs(long v) { return v < 0 ? -v : v; }

long strtol(const char *s, char **end, int base) {
  long v = 0;
  int neg = 0;
  while (*s == ' ' || *s == '\t' || *s == '\n') s++;
  if (*s == '-' || *s == '+') neg = *s++ == '-';
  if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2, base = 16;
  if (base == 0) base = *s == '0' ? 8 : 10;
  for (;; s++) {
    int d;
    if (*s >= '0' && *s <= '9') d = *s - '0';
    else if (*s >= 'a' && *s <= 'z') d = *s - 'a' + 10;
    else if (*s >= 'A' && *s <= 'Z') d = *s - 'A' + 10;
    else break;
    if (d >= base) break;
    v = v * base + d;
  }
  if (end) *end = (char *)s;
  return neg ? -v : v;
}

int atoi(const char *s) { return (int)strtol(s, 0, 10); }
long atol(const char *s) { return strtol(s, 0, 10); }
