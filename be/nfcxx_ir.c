/*
nfcxx_ir.c -- Path B stage 2: lowers the lowered EDG IL to the nfcxx mid-level IR and prints it.
The spec is docs/notes/pathb-stage2.md, which also describes the text form.

back_end() (nfcxx_be.c) calls nfcxx_ir_back_end() when NFCXX_PATHB_MODE=ir (scripts/pathb-dump.rb --ir).
The IR is built in one pass from the in-memory lowered IL. Expression lowering prints the instructions
it needs before the statement that uses their results, so the printed order is the evaluation order.

Conventions when reading the output:
  %N          register: declared by (let %N TYPE RVALUE), reassigned by (set %N OPERAND)
  $"x"        address of a stack slot (locals, temporaries, parameter copies)
  @"x"        address of static storage (globals, static locals, string literals)
  &"f"        address of a function
  (const T V) and (null PTR) are constants
A value of aggregate type (struct, class, union, array) is represented by the address of an object that
holds it. Aggregates are never SSA values; they are copied with (copy BYTES DST SRC).
Anything not lowered prints an (unsupported KIND NAME) marker, counted by NFCXX_PATHB_STATS.
*/

#include "basic_hdrs.h"
#include "fe_common.h"
#include "il.h"
#include "types.h"
#include "const_ints.h"
#include "float_pt.h"
#include "il_to_str.h"
#include "il_walk.h"
#include "nfcxx_omp_fe.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if !defined(_WIN32)
#include <sys/types.h>
#endif
#ifdef IR_TEXT_CHECK
#include <sys/mman.h>
#endif

USING_NAMESPACE_EDG

#include "nfcxx_repro.h"
#include "nfcxx_be_int.h"
#include "nfcxx_names.h"
#include "nfcxx_nested.h"

/* ================================================================ text buffers */

/* A growable text buffer. While it is begun, nf_out points at it. Buffers nest: begin saves the
   previous nf_out and end restores it. A buffer is in memory, or (ir_buf_open_file) in an unlinked temporary file. */
struct ir_buf {
  FILE *f;
  char *data;
  size_t len;
  FILE *saved;
  int in_file;
};

/* A failed write: a memory stream that could not grow (malloc failed), a full disk, or a closed output. The IR would be
   cut short, so the front end stops with an error instead of printing what it has. */
static void ir_write_failed(void)
{
  fprintf(stderr, "nfcxx_ir: writing the IR failed (out of memory, or the output could not be written)\n");
  exit(EXIT_FAILURE);
}

static void ir_buf_open(ir_buf *b)
{
  b->f = open_memstream(&b->data, &b->len);
  if (b->f == NULL) {
    fprintf(stderr, "nfcxx_ir: open_memstream failed\n");
    abort();
  }
  b->saved = NULL;
  b->in_file = 0;
}

static char *ir_fmt(const char *fmt, ...);

/* A buffer for text too large to keep in memory (the module's functions: hundreds of MB for a large CUDA unit, on top
   of the front end's own memory). The file is in $TMPDIR (else /tmp), unlinked once open. Not tmpfile(): glibc's always
   uses /tmp, which is often a tmpfs, so the text would still take memory, and outside the process's own limit. */
static void ir_buf_open_file(ir_buf *b)
{
  const char *dir = getenv("TMPDIR");
  char *path;
  int fd;
  if (dir == NULL || dir[0] == 0) dir = "/tmp";
  path = ir_fmt("%s/nfcxx_ir.XXXXXX", dir);
  fd = mkstemp(path);
  if (fd < 0) {
    fprintf(stderr, "nfcxx_ir: cannot create a temporary file in %s\n", dir);
    exit(EXIT_FAILURE);
  }
  unlink(path);
  free(path);
  b->f = fdopen(fd, "w+");
  if (b->f == NULL) {
    fprintf(stderr, "nfcxx_ir: fdopen failed\n");
    abort();
  }
  b->data = NULL;
  b->len = 0;
  b->saved = NULL;
  b->in_file = 1;
}

static void ir_buf_begin(ir_buf *b)
{
  b->saved = nf_out;
  nf_out = b->f;
}

static void ir_buf_end(ir_buf *b)
{
  if (fflush(b->f) != 0 || ferror(b->f)) ir_write_failed();
  nf_out = b->saved;
}

/* Write the buffered text to out. */
static void ir_buf_write(ir_buf *b, FILE *out)
{
  if (fflush(b->f) != 0 || ferror(b->f)) ir_write_failed();
  if (b->in_file) {
    char chunk[65536];
    size_t n;
    if (fseek(b->f, 0, SEEK_SET) != 0) ir_write_failed();
    while ((n = fread(chunk, 1, sizeof chunk, b->f)) > 0) fwrite(chunk, 1, n, out);
    if (ferror(b->f) || fseek(b->f, 0, SEEK_END) != 0) ir_write_failed();
  } else if (b->len > 0) {
    fwrite(b->data, 1, b->len, out);
  }
  if (ferror(out)) ir_write_failed();
}

/* The text goes with the buffer: a function has several of them, and a unit up to a hundred thousand functions. */
static void ir_buf_close(ir_buf *b)
{
  if (b->f != NULL) fclose(b->f);
  b->f = NULL;
  if (!b->in_file) free(b->data);
  b->data = NULL;
}

/* The memory of one function's text. A function is printed by way of many small strings (each operand and each line is one),
   which nothing uses after it: they were kept to the end of the unit, which took gigabytes for a unit with 80,000 functions,
   on top of the front end's own memory. While ir_text_on is set, ir_text_alloc takes them from here, and ir_text_end drops
   them all. What has to live longer (a name in a table of the module) is copied by ir_keep.
   IR_TEXT_CHECK: a test build in which a use of a dropped string crashes. */
#define IR_TEXT_CHUNK ((size_t)1 << 20)
typedef struct ir_text_chunk {
  struct ir_text_chunk *next;
  size_t size, used;              /* the bytes after the header (IR_TEXT_HEAD) */
} ir_text_chunk;
#define IR_TEXT_HEAD ((sizeof(ir_text_chunk) + 15) & ~(size_t)15)
static ir_text_chunk *ir_text;    /* the chunk in use first */
static int ir_text_on;

static void *ir_text_alloc(size_t n)
{
  char *p;
  if (!ir_text_on) {
    p = (char *)malloc(n);
    if (p == NULL) abort();
    return p;
  }
  n = (n + 15) & ~(size_t)15;
  if (ir_text == NULL || ir_text->size - ir_text->used < n) {
    size_t size = n > IR_TEXT_CHUNK - IR_TEXT_HEAD ? n : IR_TEXT_CHUNK - IR_TEXT_HEAD;
#ifdef IR_TEXT_CHECK
    ir_text_chunk *c = (ir_text_chunk *)mmap(NULL, IR_TEXT_HEAD + size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (c == (ir_text_chunk *)MAP_FAILED) abort();
#else
    ir_text_chunk *c = (ir_text_chunk *)malloc(IR_TEXT_HEAD + size);
    if (c == NULL) abort();
#endif
    c->size = size;
    c->used = 0;
    c->next = ir_text;
    ir_text = c;
  }
  p = (char *)ir_text + IR_TEXT_HEAD + ir_text->used;
  ir_text->used += n;
  return p;
}

/* The function is printed: its strings go, but for one chunk of memory, which the next function uses. */
static void ir_text_end(void)
{
#ifdef IR_TEXT_CHECK
  while (ir_text != NULL) {
    ir_text_chunk *next = ir_text->next;
    if (mprotect(ir_text, IR_TEXT_HEAD + ir_text->size, PROT_NONE) != 0) abort();
    ir_text = next;
  }
#else
  while (ir_text != NULL && (ir_text->next != NULL || ir_text->size > IR_TEXT_CHUNK)) {
    ir_text_chunk *next = ir_text->next;
    free(ir_text);
    ir_text = next;
  }
  if (ir_text != NULL) ir_text->used = 0;
#endif
}

/* A new string that lives until it is freed. */
static char *ir_dup(const char *s)
{
  size_t n = strlen(s) + 1;
  char *p = (char *)malloc(n);
  if (p == NULL) abort();
  memcpy(p, s, n);
  return p;
}

/* A string of the function's text (ir_fmt and the captures make those), for the rest of the unit. */
static char *ir_keep(char *s)
{
  return ir_text_on ? ir_dup(s) : s;
}

/* printf into a new string, which lives as long as the text of the function that is being printed (ir_text_alloc). Outside of the
   functions, strings are not freed: the back end runs once per process. */
static char *ir_fmt(const char *fmt, ...)
{
  char buf[512];
  va_list ap;
  int n;
  char *out;
  va_start(ap, fmt);
  n = vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  if (n < 0) abort();
  out = (char *)ir_text_alloc((size_t)n + 1);
  if ((size_t)n < sizeof buf) {
    memcpy(out, buf, (size_t)n + 1);
    return out;
  }
  va_start(ap, fmt);
  (void)vsnprintf(out, (size_t)n + 1, fmt, ap);
  va_end(ap);
  return out;
}

/* ================================================================ type text */

/* IR text of a value type: unqualified, with pointer and aggregate pointees printed as in stage 1. */
/* The captures of a short text (a type, a constant): a unit has hundreds of thousands, and each new memory stream clears a buffer
   of 8 KB. So the streams are kept open and written again from their start, one for each depth of captures within captures. */
#define IR_CAPTURES 4
static ir_buf ir_captures[IR_CAPTURES];
static int ir_capture_depth;

static ir_buf *ir_capture_begin(void)
{
  ir_buf *b;
  if (ir_capture_depth < IR_CAPTURES) {
    b = &ir_captures[ir_capture_depth];
    if (b->f == NULL) ir_buf_open(b);
    else if (fseek(b->f, 0, SEEK_SET) != 0) ir_write_failed();
  } else {
    b = (ir_buf *)malloc(sizeof *b);
    if (b == NULL) abort();
    ir_buf_open(b);
  }
  ir_capture_depth++;
  ir_buf_begin(b);
  return b;
}

/* The captured text, a new string. (The stream's own size may count what an earlier capture left after the position.) */
static char *ir_capture_end(ir_buf *b)
{
  long n;
  char *text;
  ir_buf_end(b);
  ir_capture_depth--;
  n = ftell(b->f);
  if (n < 0) ir_write_failed();
  text = (char *)ir_text_alloc((size_t)n + 1);
  memcpy(text, b->data, (size_t)n);
  text[n] = 0;
  if (ir_capture_depth >= IR_CAPTURES) {
    ir_buf_close(b);
    free(b);
  }
  return text;
}

static char *ir_capture_type(a_type_ptr t, int unqualified)
{
  ir_buf *b = ir_capture_begin();
  if (unqualified) nf_put_unqualified_type(skip_typerefs(t));
  else nf_put_type(t);
  return ir_capture_end(b);
}

static char *ir_capture_constant(a_constant_ptr c)
{
  ir_buf *b = ir_capture_begin();
  nf_put_constant(c);
  return ir_capture_end(b);
}

static int ir_is_aggregate(a_type_ptr t)
{
  a_type_ptr s;
  if (t == NULL) return 0;
  s = skip_typerefs(t);
  return s->kind == tk_class || s->kind == tk_struct || s->kind == tk_union || s->kind == tk_array;
}

/* Windows x64 (pathb-dump --target=mingw64, docs/notes/pathb-windows.md): LLP64. The program's `long` prints as `int` (nf_put_unqualified_type
   in be/nfcxx_be.c), so the `long` this file writes is a 64-bit integer there as on the LP64 targets. */
static int ir_asm_riscv(void);
static const char *ir_s64(void);
static const char *ir_u64(void);
static int ir_win64(void)
{
  return targ_sizeof_long == 4 && targ_sizeof_pointer == 8;
}

/* The type of a 64-bit integer (of the size of a register): `long`, or `long long` on Windows x64. */
static a_type_ptr ir_i64_type(int is_unsigned)
{
  if (ir_win64()) return integer_type(is_unsigned ? ik_unsigned_long_long : ik_long_long);
  return integer_type(is_unsigned ? ik_unsigned_long : ik_long);
}

static int ir_is_void(a_type_ptr t)
{
  return t != NULL && skip_typerefs(t)->kind == tk_void;
}

static int ir_is_pointer(a_type_ptr t)
{
  return t != NULL && skip_typerefs(t)->kind == tk_pointer;
}

/* long double (docs/notes/pathb-longdouble.md): QBE has no 80-bit type, so the IR holds one in a 16-byte object and the
   value of an expression of that type is the address of such an object, like an aggregate's. Every operation is a call
   of a helper in be/nfcxx_ldrt.c. ir_is_float is false for it, so no code path meant for float and double takes it.
   Where long double has double's format (targ_ldbl_mant_dig 53: macOS on arm64) it is a double, here and in the IR. */
static int ir_is_x87(a_type_ptr t)
{
  a_type_ptr s;
  if (t == NULL) return 0;
  s = skip_typerefs(t);
  return s->kind == tk_float && s->variant.float_kind == fk_long_double && targ_ldbl_mant_dig != 53;
}

/* _Float128 and std::float128_t (docs/notes/pathb-float128.md): a 16-byte object of IEEE binary128 bits, operated on by the
   helpers of be/nfcxx_ldrt.c like a long double. Passed in memory and returned through (sret ...) between Path B routines;
   a routine defined elsewhere is called through its __nfcxx_f128w_ wrapper (ir_f128_wrapped). */
static int ir_is_f128(a_type_ptr t)
{
  a_type_ptr s;
  if (t == NULL) return 0;
  s = skip_typerefs(t);
  return s->kind == tk_float && (s->variant.float_kind == fk_float128 || s->variant.float_kind == fk_std_float128);
}

static int ir_float_kind_is(a_type_ptr t, a_float_kind kind)
{
  a_type_ptr s;
  if (t == NULL) return 0;
  s = skip_typerefs(t);
  return s->kind == tk_float && s->variant.float_kind == kind;
}
static int ir_is_bf16(a_type_ptr t) { return ir_float_kind_is(t, fk_std_bfloat16); }

/* _Float16 and std::float16_t: QBE has no half type, so the SSA route's QBE emitter (scripts/pathb-ssa-qbe.rb) keeps one as its
   binary16 pattern in a w register and calls the __nfcxx_f16_* helpers of be/nfcxx_ldrt.c for every operation. The IR carries it as the
   floating type `std::float16_t` (ir_is_float holds): the places below that choose a helper by the size of the operand (4 float, else
   double) convert through double first, which is exact for a half. std::bfloat16_t is carried so too, as `std::bfloat16_t`, with
   the __nfcxx_bf16_* helpers. */
static int ir_is_f16(a_type_ptr t)
{
  return ir_float_kind_is(t, fk_float16) || ir_float_kind_is(t, fk_std_float16) || ir_is_bf16(t);
}

/* A 16-byte floating object with its own helpers: long double or _Float128. */
static int ir_is_fobj(a_type_ptr t)
{
  return ir_is_x87(t) || ir_is_f128(t);
}

/* The helper-name prefix of a floating object: __nfcxx_ld_ or __nfcxx_f128_ (docs/notes/pathb-float128.md). */
static const char *ir_fobj_prefix(a_type_ptr t)
{
  return ir_is_f128(t) ? "__nfcxx_f128_" : "__nfcxx_ld_";
}

static int ir_is_float(a_type_ptr t)
{
  return t != NULL && skip_typerefs(t)->kind == tk_float && !ir_is_x87(t) && !ir_is_f128(t);
}

/* A struct of 16 bytes whose only member is a long double (or such a struct): class X87 of the System V ABI, which
   is passed in memory and returned in st(0), exactly as a long double is. Defined with the class members below. */
static int ir_is_x87_agg(a_type_ptr t);

/* A value of x87 class in the calling convention: a long double or an X87-class struct (see ir_is_x87_agg). */
static int ir_x87_mem(a_type_ptr t)
{
  return ir_is_x87(t) || ir_is_x87_agg(t);
}

/* EDG lowers `_Complex long double` to a struct of this name. It is class COMPLEX_X87 of the System V ABI: passed in
   memory (like any 32-byte struct), but returned in st(0) and st(1), so a function returning one has the x87 result
   kind 2 (see ir_x87_kind and the thunks below). */
static int ir_is_complex_x87(a_type_ptr t)
{
  a_type_ptr s;
  if (t == NULL) return 0;
  s = skip_typerefs(t);
  return (s->kind == tk_struct || s->kind == tk_class) && s->source_corresp.name != NULL &&
         strcmp(s->source_corresp.name, "_Complex_long_double") == 0 && targ_ldbl_mant_dig != 53;
}

/* Targets whose C convention treats a long double as any 16-byte struct: Windows x64, and RV32, where gcc passes the
   binary128 value by address and returns it through a hidden pointer. */
static int ir_ld_is_struct(void)
{
  return ir_win64() || ir_asm_riscv();
}

/* The kind of x87 result of a function returning t: 1 for a long double (st(0)), 2 for a _Complex long double (st(0) and
   st(1)), 0 for any other type. */
static int ir_x87_kind(a_type_ptr t)
{
  /* Windows x64 and RV32 (ILP32): a result of 16 or 32 bytes goes through the hidden pointer, like any struct */
  if (ir_ld_is_struct()) return 0;
  return ir_x87_mem(t) ? 1 : ir_is_complex_x87(t) ? 2 : 0;
}

/* __int128 and unsigned __int128 (docs/notes/pathb-int128.md): like a long double, a 16-byte object in the IR, whose
   operations are calls of the helpers in be/nfcxx_ldrt.c. Passed and returned in the integer registers like any
   16-byte struct of two 8-byte integers (the System V class of the type), so its ABI shape is an (abi-type) with two
   l leaves, and a bit-field of this type is extracted by a helper too. */
static int ir_is_i128(a_type_ptr t)
{
  a_type_ptr s;
  if (t == NULL) return 0;
  s = skip_typerefs(t);
  return s->kind == tk_integer && !is_bool_type(s) && f_size_of_type(s) == 16;
}

/* A GNU vector (docs/notes/pathb-vectors.md): an object of its size in the IR, whose value is its address, like a _Float128.
   Every operation on one is a call of a helper that gcc compiles (ir_vec_helper); between Path B routines it is passed in
   memory and returned through a hidden pointer. */
static int ir_is_vec(a_type_ptr t)
{
  if (t == NULL) return 0;
  return skip_typerefs(t)->kind == tk_vector;
}

/* An object of the IR that is not an aggregate (its value is the address of an object that is copied): a 16-byte number
   or a vector. */
static int ir_is_obj16(a_type_ptr t)
{
  return ir_is_x87(t) || ir_is_i128(t) || ir_is_f128(t) || ir_is_vec(t);
}

/* A value passed in memory and returned through (sret ...) between Path B routines, with an SSE class in the C convention:
   _Float128 or a vector. */
static int ir_is_sseobj(a_type_ptr t)
{
  return ir_is_f128(t) || ir_is_vec(t);
}

/* A value that is the address of its object: an aggregate, a long double, a _Float128 or a 128-bit integer. */
static int ir_is_memval(a_type_ptr t)
{
  return ir_is_aggregate(t) || ir_is_x87(t) || ir_is_i128(t) || ir_is_f128(t) || ir_is_vec(t);
}

/* A value that the C calling convention returns as a struct (in registers or through a hidden pointer): an
   aggregate or a 128-bit integer. Not a long double (its result goes through the x87 thunks), except on Windows x64 and RV32. */
static int ir_is_cabi_agg(a_type_ptr t)
{
  return ir_is_aggregate(t) || ir_is_i128(t) || (ir_ld_is_struct() && ir_is_x87(t));
}

static int ir_is_integer(a_type_ptr t)
{
  return t != NULL && skip_typerefs(t)->kind == tk_integer;
}

static int ir_is_bool(a_type_ptr t)
{
  return ir_is_integer(t) && is_bool_type(skip_typerefs(t));
}

static int ir_is_signed(a_type_ptr t)
{
  return ir_is_integer(t) && !ir_is_bool(t) && is_signed_integral_type(skip_typerefs(t));
}

static int ir_is_volatile(a_type_ptr t)
{
  return t != NULL && (get_type_qualifiers(t) & TQ_VOLATILE) != 0;
}

/* Is the object that a pointer or array type designates volatile? EDG strips cv-qualifiers from the node type of
   an rvalue use (the lvalue-to-rvalue conversion), so a read of `*p` for `volatile int *p` has the type `int`.
   The qualifier has to be taken from the operand's type instead. */
static int ir_pointee_is_volatile(a_type_ptr t)
{
  if (t == NULL) return 0;
  t = skip_typerefs(t);
  if (t->kind == tk_pointer) return ir_is_volatile(t->variant.pointer.type);
  if (t->kind == tk_array) return ir_is_volatile(t->variant.array.element_type);
  return 0;
}

/* Is T a restrict-qualified pointer to a const object (`const float *__restrict__ x`)? Nothing writes that object while the
   pointer is live, which for a kernel's parameter is the whole launch: nvcc reads it through the non-coherent (read-only
   data) cache, ld.global.nc, and so does the PTX emitter for a parameter the IR marks (noalias-ro). */
static int ir_is_restrict_ro(a_type_ptr t)
{
  a_type_ptr s;
  if (t == NULL || (get_type_qualifiers(t) & TQ_RESTRICT) == 0) return 0;
  s = skip_typerefs(t);
  if (s->kind != tk_pointer) return 0;
  return (get_type_qualifiers(s->variant.pointer.type) & (TQ_CONST | TQ_VOLATILE)) == TQ_CONST;
}

/* The size of a va_list object of class type (or an array of one): the System V tag, or the 32-byte AAPCS64 std::__va_list on arm64
   Linux, which EDG has as its own type (NFCXX_IR_VA_LIST, scripts/setup-pathb.sh). */
#if defined(__aarch64__)
#define IR_VA_LIST_SIZE 32ULL
#else
#define IR_VA_LIST_SIZE 24ULL
#endif

static unsigned long long ir_size_of(a_type_ptr t)
{
  a_type_ptr s = skip_typerefs(t);
  if (s->kind == tk_array && !s->variant.array.is_variable_size_array) {
    a_type_ptr e = skip_typerefs(s->variant.array.element_type);
    if (e->kind == tk_class || e->kind == tk_struct) {
      if (class_type_supp(e)->is_va_list_tag)
        return (unsigned long long)s->variant.array.variant.number_of_elements * IR_VA_LIST_SIZE;
    }
  }
  if ((s->kind == tk_class || s->kind == tk_struct) && class_type_supp(s)->is_va_list_tag)
    return IR_VA_LIST_SIZE;
  return (unsigned long long)f_size_of_type(s);
}

/* Alignment in bytes of an object type (EDG's layout). Printed next to sizes of slots and globals. */
static unsigned long long ir_align_of(a_type_ptr t)
{
  return (unsigned long long)f_alignment_of_type(skip_typerefs(t));
}

/* IR text of an object type as a value: unqualified scalar, or the address for aggregates. */
static char *ir_valtext(a_type_ptr t)
{
  if (ir_is_memval(t)) return ir_fmt("(ptr %s)", ir_capture_type(t, 0));
  return ir_capture_type(t, 1);
}

/* IR text of the address of an object of type t. */
static char *ir_ptext(a_type_ptr t)
{
  return ir_fmt("(ptr %s)", ir_capture_type(t, 0));
}

/* 1 when signed + - * and unary - trap on overflow. Default 0: they wrap (see docs/notes/pathb-stage2.md).
   NFCXX_IR_OVERFLOW=trap selects the checked forms. */
static int ir_trap_overflow;

/* 1 when signed + - * that C++ leaves undefined on overflow are marked (NFCXX_IR_NSW=1, pathb-dump --nsw; the CUDA device
   pass sets it, scripts/nfcxx-cuda-device.rb, NFCXX_CUDA_NSW=0 turns it off): (nadd T A B), (nsub ...) and (nmul ...) say
   what wadd, wsub and wmul say, and that the exact result fits T (else the program had undefined behavior), so a
   consumer may compute it in a wider type (pathb-ptx-emit's 64-bit address chains). A consumer that does not use the
   promise treats them as the wrapping forms. Marked: an operation whose type, after the usual arithmetic conversions,
   is a signed integer type of at least int's width (int, long, long long: no integer promotion follows, so the
   operation itself overflows), and none of whose operands is a conversion from an unsigned type at least as wide (a value
   the program wrapped on purpose, `(int)(u * k) + 1`, stays wrapping). Never unsigned arithmetic, a narrower type's
   (a short's ++ is an int add the conversion back wraps), pointer arithmetic or the checked forms of trap mode. */
static int ir_nsw;

/* 1 when the checks report themselves (-fsanitize=undefined, docs/notes/ubsan.md): NFCXX_IR_SANITIZE is a comma list
   of check names. The lowering then prints a (loc "FILE" LINE) statement whenever the source line changes, so that the
   emitter can name the place of a failing check, and (unreachable missing-return) for a function that is left without a
   value. Without it the output is as before. ir_loc_file/ir_loc_line: the last location printed in this function. */
static int ir_ubsan;
/* 1 when only the (loc "FILE" LINE) statements are wanted, with no change to the checks: NFCXX_IR_LOC=1 (the wasm
   explorer, so that a refusal of the emitter names a source line). NFCXX_IR_SANITIZE implies it. */
static int ir_loc;
static char *ir_loc_file;
static unsigned long long ir_loc_line;

/* ================================================================ names and tables */

struct ir_ent {
  const void *key; /* entity pointer; NULL for entries made without one */
  char *raw;       /* name used for uniqueness; NULL for explicit mappings */
  char *op;        /* printed form: sigil"name", or an explicit operand */
  int last;        /* the names raw.1 to raw.LAST are taken: the next search starts after them */
};

/* The entries live in a growing array. Two open-addressing hash indexes (by entity, by raw name) make lookups
   O(1): a hosted program has tens of thousands of module-level names. The indexes are built lazily from the
   entries (ir_tab_sync), so code that resets a table with `t.n = 0` or appends an entry directly stays valid. */
struct ir_tab {
  ir_ent *e;
  int n, cap;
  int *hkey, *hraw; /* entry index + 1; 0 is empty */
  int hcap;         /* power of two, at least twice the entries */
  int hn;           /* entries already in the indexes */
};

static unsigned long long ir_hash_ptr(const void *p)
{
  unsigned long long x = (unsigned long long)(size_t)p;
  x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
  return x;
}

static unsigned long long ir_hash_str(const char *s)
{
  unsigned long long h = 1469598103934665603ULL;
  for (; *s != '\0'; s++) h = (h ^ (unsigned char)*s) * 1099511628211ULL;
  return h;
}

/* Bring the indexes up to date with the entries: clear them when the table was reset, grow them, add the new
   entries. The first entry for a key or a name wins (as the linear scans it replaces). */
static void ir_tab_sync(ir_tab *t)
{
  int i;
  if (t->n < t->hn) {
    if (t->hkey != NULL) memset(t->hkey, 0, (size_t)t->hcap * sizeof(int));
    if (t->hraw != NULL) memset(t->hraw, 0, (size_t)t->hcap * sizeof(int));
    t->hn = 0;
  }
  if (t->hcap < 2 * (t->n + 1)) {
    int cap = t->hcap > 0 ? t->hcap : 1024;
    while (cap < 2 * (t->n + 1)) cap *= 2;
    free(t->hkey); free(t->hraw);
    t->hkey = (int *)calloc((size_t)cap, sizeof(int));
    t->hraw = (int *)calloc((size_t)cap, sizeof(int));
    if (t->hkey == NULL || t->hraw == NULL) abort();
    t->hcap = cap;
    t->hn = 0;
  }
  for (i = t->hn; i < t->n; i++) {
    unsigned long long m = (unsigned long long)t->hcap - 1, h;
    if (t->e[i].key != NULL) {
      for (h = ir_hash_ptr(t->e[i].key) & m; t->hkey[h] != 0 && t->e[t->hkey[h] - 1].key != t->e[i].key; h = (h + 1) & m) {}
      if (t->hkey[h] == 0) t->hkey[h] = i + 1;
    }
    if (t->e[i].raw != NULL) {
      for (h = ir_hash_str(t->e[i].raw) & m; t->hraw[h] != 0 && strcmp(t->e[t->hraw[h] - 1].raw, t->e[i].raw) != 0; h = (h + 1) & m) {}
      if (t->hraw[h] == 0) t->hraw[h] = i + 1;
    }
  }
  t->hn = t->n;
}

static ir_ent *ir_tab_push(ir_tab *t)
{
  ir_tab_sync(t); /* notices a reset (n = 0) before an entry is added over the old ones */
  if (t->n >= t->cap) {
    t->cap = t->cap > 0 ? 2 * t->cap : 1024;
    t->e = (ir_ent *)realloc(t->e, (size_t)t->cap * sizeof(ir_ent));
    if (t->e == NULL) abort();
  }
  t->e[t->n].last = 0;
  return &t->e[t->n++];
}

/* Per function: stack slots and labels. Per module: globals, static objects and string data. */
static ir_tab ir_slots;
static ir_tab ir_labels;
static ir_tab ir_mod;

/* A string of an entry of t: a function's tables end with its text. */
static char *ir_tab_str(ir_tab *t, const char *s)
{
  char *p;
  size_t n = strlen(s) + 1;
  if (t != &ir_slots && t != &ir_labels) return ir_dup(s);
  p = (char *)ir_text_alloc(n);
  memcpy(p, s, n);
  return p;
}

/* The entry of a name, NULL if it is free */
static ir_ent *ir_raw_used(ir_tab *t, const char *raw)
{
  unsigned long long m, h;
  ir_tab_sync(t);
  m = (unsigned long long)t->hcap - 1;
  for (h = ir_hash_str(raw) & m; t->hraw[h] != 0; h = (h + 1) & m) {
    if (strcmp(t->e[t->hraw[h] - 1].raw, raw) == 0) return &t->e[t->hraw[h] - 1];
  }
  return NULL;
}

/* Add an entry with a new name. Names are unique within the table: a clash gets a .N suffix. */
static const char *ir_tab_add(ir_tab *t, const void *key, const char *base, const char *sigil)
{
  /* The candidate is as long as the name needs: a template's mangled name is longer than a fixed buffer, and a truncated
     "NAME.N" is the same string for every N, so a second name with the same first 299 bytes made the loop below spin forever. */
  size_t cap;
  char *cand;
  int k = 0;
  ir_ent *en;
  if (base == NULL || base[0] == '\0') base = "tmp";
  cap = strlen(base) + 24;
  cand = (char *)malloc(cap);
  if (cand == NULL) abort();
  (void)snprintf(cand, cap, "%s", base);
  if ((en = ir_raw_used(t, cand)) != NULL) {
    /* not from 1 each time: a table of 100,000 strings asks for 100,000 names of the same base */
    k = en->last;
    do (void)snprintf(cand, cap, "%s.%d", base, ++k);
    while (ir_raw_used(t, cand) != NULL);
    en->last = k;
  }
  en = ir_tab_push(t);
  en->key = key;
  en->raw = ir_tab_str(t, cand);
  en->op = ir_fmt("%s\"%s\"", sigil, cand);
  if (t != &ir_slots && t != &ir_labels) en->op = ir_keep(en->op);
  free(cand);
  return en->op;
}

static const char *ir_tab_find(ir_tab *t, const void *key)
{
  unsigned long long m, h;
  if (key == NULL) {
    int i;
    for (i = 0; i < t->n; i++) if (t->e[i].key == NULL) return t->e[i].op;
    return NULL;
  }
  ir_tab_sync(t);
  m = (unsigned long long)t->hcap - 1;
  for (h = ir_hash_ptr(key) & m; t->hkey[h] != 0; h = (h + 1) & m) {
    if (t->e[t->hkey[h] - 1].key == key) return t->e[t->hkey[h] - 1].op;
  }
  return NULL;
}

/* The operand for an entity, created on first use. */
static const char *ir_tab_get(ir_tab *t, const void *key, const char *base, const char *sigil)
{
  const char *op = ir_tab_find(t, key);
  if (op != NULL) return op;
  return ir_tab_add(t, key, base, sigil);
}

/* An explicit operand for an entity (a parameter used in place). */
static void ir_tab_put(ir_tab *t, const void *key, const char *op)
{
  ir_ent *en = ir_tab_push(t);
  en->key = key;
  en->raw = NULL;
  en->op = ir_tab_str(t, op);
}

static const char *ir_name_or(const char *name, const char *fallback)
{
  return (name != NULL && name[0] != '\0') ? name : fallback;
}

/* Routine names. A routine's symbol is its name; the lowering also makes routines that have none (the helper that
   destroys an array with static storage, registered with __cxa_atexit). Those get a unique module-level name on first
   use, and every named routine's name is reserved up front (ir_reserve_routine_names), so that no static object or
   unnamed routine takes it. */
static void ir_reserve_name(const char *name)
{
  ir_ent *en;
  if (name == NULL || name[0] == '\0' || ir_raw_used(&ir_mod, name)) return;
  en = ir_tab_push(&ir_mod);
  en->key = NULL;
  en->raw = ir_dup(name);
  en->op = ir_keep(ir_fmt("&\"%s\"", name));
}

/* The symbol of a routine: its GNU asm label (`int f() __asm__("g")`, which glibc's string.h gives the C++ overloads
   of strchr and friends so that they are the C functions) if it has one, else its name. */
/* An asm label as the IR names the symbol. On a Darwin host the C library's labels are the Darwin symbols (__DARWIN_ALIAS
   is __asm("_" name)): the IR names a C symbol by its C name, and the emitter adds the one leading underscore of Mach-O
   itself, so the label's underscore is taken off here. Elsewhere the label is the name. */
static const char *ir_asm_label_sym(const char *label)
{
#ifdef __APPLE__
  if (label[0] == '_')
    return label + 1;
#endif
  return label;
}

static const char *ir_rout_sym(a_routine_ptr r)
{
  if (has_gnu_routine_supp(r) && gnu_routine_supp(r)->asm_name != NULL && gnu_routine_supp(r)->asm_name[0] != '\0')
    return ir_asm_label_sym(gnu_routine_supp(r)->asm_name);
  return r->source_corresp.name;
}

static void ir_weak_decl(a_routine_ptr r);

/* Does the routine return a long double? Such a routine is defined and called with the result written through a
   trailing pointer parameter, under the name __nfcxx_ldr_<symbol> (the real symbol is a thunk that returns the value in
   st(0); docs/notes/pathb-longdouble.md, "Calling convention"). */
/* The x87 result kind of routine r (ir_x87_kind of its return type). EDG's own runtime (libC.a, the __c99_complex_*
   and __nfcxx_complex_* routines it lowers complex arithmetic to) returns a _Complex long double through a hidden pointer like any struct, so
   for those the kind is 0 and the call is an ordinary (sret ...) call. */
static int ir_x87_rout_kind(a_routine_ptr r)
{
  a_type_ptr ft = skip_typerefs(r->type);
  int k;
  if (ft->kind != tk_routine || ft->variant.routine.return_type == NULL) return 0;
  k = ir_x87_kind(ft->variant.routine.return_type);
  if (k == 2 && r->source_corresp.name != NULL &&
      (strncmp(r->source_corresp.name, "__c99_", 6) == 0 || strncmp(r->source_corresp.name, "__nfcxx_complex_", 16) == 0) &&
      r->function_def_number == NULL_function_def_number)
    return 0;
  return k;
}

/* ---- Linux aarch64: the long double calling convention (AAPCS64; docs/notes/pathb-longdouble.md, "Linux aarch64")

   Path B passes a long double (and a _Complex long double, a struct of one long double) to QBE as a 16-byte aggregate, a
   register pair of the integer registers. The C convention passes it in a SIMD&FP register (a quad), and a _Complex long
   double in two of them, so a routine with such a parameter or result is reached through the thunks of
   scripts/pathb-a64-thunks.rb, which read the class letters written here (the C view):
     i integer, pointer, reference, or an aggregate of more than 16 bytes (its address)   d double   f float
     L long double or an X87-class struct   C _Complex long double   T __int128
   A result is v (no value, or a scalar in x0/d0), L or C. Only Linux: the Darwin arm64 ABI differs. */
#if defined(__aarch64__) && defined(__linux__)
#define IR_A64_ABI 1
#else
#define IR_A64_ABI 0
#endif

/* The thunk-based AArch64 convention, on by default: EDG's long double is binary128 on this host (scripts/setup-pathb.sh). With
   NFCXX_LONG_DOUBLE_ABI=off a program that needs it is refused by name, and the driver builds it with gcc. */
static int ir_a64_on(void)
{
  const char *e = getenv("NFCXX_LONG_DOUBLE_ABI");
  return IR_A64_ABI && targ_ldbl_mant_dig == 113 && !(e != NULL && strcmp(e, "off") == 0); /* not for --target=linux_x86_64 */
}

static int ir_a64_small_int(a_type_ptr t);
static int ir_makes_first_arg_def(a_type_ptr ft);

/* The class letter of a parameter of type t (C view). 0 for a type the thunks do not describe (_Float128, a floating
   aggregate of at most 16 bytes, an aggregate with alignment above 8: its registers depend on its members). */
static int ir_a64_letter(a_type_ptr t, char *c)
{
  a_type_ptr s;
  if (t == NULL) { *c = 'i'; return 1; }
  s = skip_typerefs(t);
  if (ir_is_f128(s)) return 0;
  if (ir_x87_mem(s)) { *c = 'L'; return 1; }
  if (ir_is_complex_x87(s)) { *c = 'C'; return 1; }
  if (ir_is_i128(s)) { *c = 'T'; return 1; }
  if (s->kind == tk_integer || s->kind == tk_pointer || s->kind == tk_nullptr) { *c = 'i'; return 1; }
  if (s->kind == tk_float) { *c = ir_size_of(s) == 4 ? 'f' : 'd'; return 1; }
  if (s->kind == tk_class || s->kind == tk_struct || s->kind == tk_union) {
    /* by address above 16 bytes; an integer aggregate of at most 16 bytes in one or two general registers (S, U) */
    if (ir_size_of(s) > 16) { *c = 'i'; return 1; }
    if (ir_size_of(s) == 0 || !ir_a64_small_int(s)) return 0;
    *c = ir_size_of(s) <= 8 ? 'S' : 'U';
    return 1;
  }
  return 0;
}

/* The result letter of type t: v for void and for a scalar, L and C for the long double results. 0 for the others. */
static int ir_a64_res_letter(a_type_ptr t, char *c)
{
  a_type_ptr s;
  if (t == NULL || ir_is_void(t)) { *c = 'v'; return 1; }
  if (ir_x87_mem(t)) { *c = 'L'; return 1; }
  if (ir_is_complex_x87(t)) { *c = 'C'; return 1; }
  s = skip_typerefs(t);
  if (ir_is_f128(s)) return 0;
  /* any other result is left where the callee put it (x0, x1, d0, v0, the x8 buffer of a memory-class result): the thunk
     moves only the parameters and never touches those registers, so it passes the result through */
  *c = 'v';
  return 1;
}

/* The class string of the parameters of routine type ft (cls, cap bytes) and its result letter. 0 when one is not described. */
static int ir_a64_sig_ft(a_type_ptr ft, char *cls, size_t cap, char *res)
{
  a_param_type_ptr p;
  size_t n = 0;
  char c;
  if (ft == NULL || ft->kind != tk_routine) return 0;
  if (!ir_a64_res_letter(ft->variant.routine.return_type, res)) return 0;
  cls[0] = '\0';
  if (ft->variant.routine.extra_info != NULL) {
    p = ft->variant.routine.extra_info->param_type_list;
    if (p != NULL && ir_makes_first_arg_def(ft)) p = p->next; /* the result's address, in x8: no argument */
    for (; p != NULL; p = p->next) {
      if (n + 1 >= cap || !ir_a64_letter(p->type, &c)) return 0;
      cls[n++] = c;
      cls[n] = '\0';
    }
  }
  return 1;
}

/* Does a routine of type ft use a long double in the C convention (an L or C parameter, or an L or C result)? Variadic
   routines are excluded: their named parameters are described by ir_function, their calls by ir_call. */
static int ir_a64_needs(a_type_ptr ft)
{
  a_param_type_ptr p;
  char c;
  if (!ir_a64_on() || ft == NULL || ft->kind != tk_routine) return 0;
  if (ft->variant.routine.extra_info != NULL && ft->variant.routine.extra_info->has_ellipsis) return 0;
  if (ir_x87_kind(ft->variant.routine.return_type)) return 1;
  if (ft->variant.routine.extra_info == NULL) return 0;
  for (p = ft->variant.routine.extra_info->param_type_list; p != NULL; p = p->next)
    if (ir_a64_letter(p->type, &c) && (c == 'L' || c == 'C')) return 1;
  return 0;
}

/* With the AArch64 convention off (ir_a64_on), a signature that uses a long double in the C convention is refused by name:
   the program is built with gcc. Variadic signatures included: their named long double is not in the C convention either. */
static int ir_a64_refuse_sig(a_type_ptr ft)
{
  a_param_type_ptr p;
  char c;
  if (!IR_A64_ABI || ft == NULL || ft->kind != tk_routine) return 0;
  if (ir_x87_kind(ft->variant.routine.return_type)) return 1;
  if (ft->variant.routine.extra_info == NULL) return 0;
  for (p = ft->variant.routine.extra_info->param_type_list; p != NULL; p = p->next)
    if (ir_a64_letter(p->type, &c) && (c == 'L' || c == 'C')) return 1;
  return 0;
}

/* The routine r is reached through the AArch64 thunks: it is defined under __nfcxx_ldr_NAME, or called through
   __nfcxx_x87c_NAME when defined elsewhere (see ir_rout_name). */
static int ir_a64_rout(a_routine_ptr r)
{
  a_type_ptr ft;
  if (!ir_a64_on()) return 0;
  ft = skip_typerefs(r->type);
  if (ft == NULL || ft->kind != tk_routine) return 0;
  /* EDG's own runtime (__c99_complex_long_double_*, libC.a) is ordinary C on this target: its _Complex_long_double is two
     quads in registers, as gcc passes it (the x86 hidden-pointer rule of ir_x87_rout_kind does not apply) */
  if (ft->variant.routine.extra_info != NULL && ft->variant.routine.extra_info->has_ellipsis)
    return r->function_def_number != NULL_function_def_number && ir_a64_refuse_sig(ft); /* ir_a64_va_def */
  return ir_a64_needs(ft);
}

static int ir_x87_ret_rout(a_routine_ptr r)
{
  return ir_x87_rout_kind(r) != 0 || ir_a64_rout(r);
}

static void ir_x87_note_extern(a_routine_ptr r, const char *n);
static const char *ir_rout_addr(a_routine_ptr r, const char **why);
static nfcxx_nested *ir_nest_of(a_routine_ptr r);
static char *ir_nest_env_of(nfcxx_nested *n);
static void ir_nest_fill(a_scope_ptr scope, int d);
static void ir_nest_block(a_statement_ptr s, int d);

/* The name a routine is defined, called and addressed under. A routine returning long double that is defined here is
   __nfcxx_ldr_<symbol>; one defined elsewhere is reached through the call thunk __nfcxx_x87c_<symbol>, which has the
   same trailing-pointer signature and calls the C-convention symbol. */
/* An always_inline gnu_inline function that is one of gcc's intrinsics (`_lzcnt_u32` of <immintrin.h>, _Z10_lzcnt_u32j in C++)
   only exists as this body, which gcc always inlines. Path B has no inliner, so one that an emitted body
   refers to is emitted (weak) after the unit's own routines; the rest of <immintrin.h>, whose bodies only refer to one
   another, is not. (One such as glibc's _FORTIFY_SOURCE wrapper of read has the library's definition
   behind it and its body calls that one by the same name: it stays skipped.) In C and for extern "C" an intrinsic is told from those by
   its name (`_mm_loadu_si128`) or by its header, one of the compiler's own (`vaddq_s8` of <arm_neon.h>). */
static int ir_intr_only(a_routine_ptr r)
{
  const char *n = r->source_corresp.name, *fname = NULL, *full = NULL;
  a_line_number line;
  a_boolean at_end;
  if (!r->suppress_inline_body || !r->definition_for_inlining_only || !r->always_inline || n == NULL) return 0;
  if (strncmp(n, "_Z", 2) == 0 || strncmp(n, "_mm", 3) == 0) return 1;
  if (conv_seq_to_file_and_line(r->source_corresp.decl_position.seq, &fname, &full, &line, &at_end) == NULL || fname == NULL) return 0;
  return strstr(fname, "/gcc/") != NULL && strstr(fname, "/include/") != NULL;
}
/* An inline definition of C99 (`inline` and no `extern`, SQLite's `__attribute__((always_inline)) inline u64 f(...)`): the unit may use it, and has
   no external definition. gcc inlines the calls, and refers to a definition elsewhere for the others. Here one still referred to after inlining
   is a weak copy, which the external definition, where there is one, replaces. (Not a gnu_inline function: see above;
   and without always_inline the reference stays undefined, as gcc's.) */
static int ir_c99_inline_only(a_routine_ptr r)
{
  return C_mode() && c99_mode && r->is_inline && r->suppress_inline_body && r->definition_for_inlining_only && r->always_inline &&
         !r->gnu_c89_inline &&
         r->storage_class != sc_static && !ir_intr_only(r);
}
static a_routine_ptr *ir_intr_q; /* the intrinsic bodies referred to, in the order they were first referred to */
static size_t ir_intr_n, ir_intr_cap;
static int ir_intr_draining;     /* ir_function emits an intrinsic body only while the queue is emitted */
static void ir_intr_want(a_routine_ptr r)
{
  size_t i;
  for (i = 0; i < ir_intr_n; i++) if (ir_intr_q[i] == r) return;
  if (ir_intr_n == ir_intr_cap) {
    ir_intr_cap = ir_intr_cap ? ir_intr_cap * 2 : 16;
    ir_intr_q = (a_routine_ptr *)realloc(ir_intr_q, ir_intr_cap * sizeof *ir_intr_q);
  }
  ir_intr_q[ir_intr_n++] = r;
}

static const char *ir_vec_name(const char *n);
static const char *ir_rout_name(a_routine_ptr r)
{
  const char *n = ir_rout_sym(r);
  const char *op;
  char *s;
  if (ir_intr_only(r) || ir_c99_inline_only(r)) ir_intr_want(r);
  /* __attribute__((weakref("target"))): the routine is a local name for a weak reference to target (an undefined
     target reads as a null address); every reference goes to the target's symbol, declared weak. */
  if (r->is_weakref && has_gnu_routine_supp(r) && gnu_routine_supp(r)->aliased_routine != NULL) {
    a_routine_ptr t = gnu_routine_supp(r)->aliased_routine;
    ir_weak_decl(t);
    return ir_rout_sym(t);
  }
  if (n != NULL && n[0] != '\0') {
    if (r->is_weak) ir_weak_decl(r);
    n = ir_vec_name(n);
    if (ir_x87_ret_rout(r)) {
      if (r->function_def_number != NULL_function_def_number) return ir_fmt("__nfcxx_ldr_%s", n);
      ir_x87_note_extern(r, n);
      return ir_fmt("__nfcxx_x87c_%s", n);
    }
    return n;
  }
  op = ir_tab_get(&ir_mod, r, "__unnamed_fn", "&");
  s = ir_dup(op + 2);
  s[strlen(s) - 1] = '\0';
  return s;
}

/* ================================================================ statistics */

/* Node occurrences that were lowered (ok) and that were not (gap), per node class:
   0 operator, 1 statement, 2 expression node, 3 constant, 4 dynamic init. NFCXX_PATHB_STATS=1 prints them. */
#define IR_STAT_N 512
static unsigned long long ir_stat_ok[5][IR_STAT_N];
static unsigned long long ir_stat_gap[5][IR_STAT_N];

static void ir_note(int cls, int kind, int ok)
{
  if (cls < 0 || cls > 4 || kind < 0 || kind >= IR_STAT_N) return;
  if (ok) ir_stat_ok[cls][kind]++;
  else ir_stat_gap[cls][kind]++;
}

static const char *ir_kind_name(int cls, int kind)
{
  switch (cls) {
    case 0: return kind < (int)eok_last ? nfcxx_eok_name((an_expr_operator_kind)kind) : NULL;
    case 1: return nfcxx_stmk_name((a_statement_kind)kind);
    case 2: return nfcxx_enk_name((an_expr_node_kind)kind);
    case 3: return nfcxx_ck_name((a_constant_repr_kind)kind);
    case 4: return nfcxx_dik_name((a_dynamic_init_kind)kind);
    default: return NULL;
  }
}

static void ir_print_stats(void)
{
  static const char *cls_name[5] = { "op", "stmt", "node", "const", "init" };
  unsigned long long ok_total = 0, gap_total = 0;
  int cls, k;
  for (cls = 0; cls < 5; cls++) {
    for (k = 0; k < IR_STAT_N; k++) {
      const char *nm;
      if (ir_stat_ok[cls][k] == 0 && ir_stat_gap[cls][k] == 0) continue;
      nm = ir_kind_name(cls, k);
      fprintf(stderr, "ir-stat %s %s lowered %llu unsupported %llu\n", cls_name[cls],
              nm != NULL ? nm : "?", ir_stat_ok[cls][k], ir_stat_gap[cls][k]);
      ok_total += ir_stat_ok[cls][k];
      gap_total += ir_stat_gap[cls][k];
    }
  }
  fprintf(stderr, "ir-stat total lowered %llu unsupported %llu\n", ok_total, gap_total);
}

/* ================================================================ values and emission */

/* A lowered value. s is the operand; t the EDG type (object type for addresses, NULL for bools);
   ty the IR type text of the operand; vol set for volatile lvalues. */
struct ir_val {
  char *s;
  a_type_ptr t;
  char *ty;
  int vol;
  /* A bit-field lvalue: s is the address of the storage unit (bf_unit bytes), the field occupies bf_width bits
     from bit bf_boff of the unit, t is the declared type. bf_unit == 0: not a bit-field. */
  unsigned bf_unit, bf_boff, bf_width;
  char *bf_ty; /* IR type text of the field value: the declared type with the field's own signedness */
  int bf_sign; /* a 128-bit bit-field (bf_unit 16): 1 when the field is signed (docs/notes/pathb-int128.md) */
};

static ir_val ir_mk_value(char *s, a_type_ptr t)
{
  ir_val v;
  v.s = s;
  v.t = t;
  v.ty = ir_valtext(t);
  v.vol = 0;
  v.bf_unit = v.bf_boff = v.bf_width = 0;
  v.bf_ty = NULL;
  v.bf_sign = 0;
  return v;
}

static ir_val ir_mk_addr(char *s, a_type_ptr t, int vol)
{
  ir_val v;
  v.s = s;
  v.t = t;
  v.ty = ir_ptext(t);
  v.vol = vol;
  v.bf_unit = v.bf_boff = v.bf_width = 0;
  v.bf_ty = NULL;
  v.bf_sign = 0;
  return v;
}

static ir_val ir_mk_bool(char *s)
{
  ir_val v;
  v.s = s;
  v.t = NULL;
  v.ty = (char *)"bool";
  v.vol = 0;
  v.bf_unit = v.bf_boff = v.bf_width = 0;
  v.bf_ty = NULL;
  v.bf_sign = 0;
  return v;
}

static ir_val ir_mk_void(void)
{
  ir_val v;
  v.s = NULL;
  v.t = NULL;
  v.ty = (char *)"void";
  v.vol = 0;
  v.bf_unit = v.bf_boff = v.bf_width = 0;
  v.bf_ty = NULL;
  v.bf_sign = 0;
  return v;
}

/* Per function: next register number, and the operand of the hidden result pointer (NULL if none). */
static int ir_nreg;
static char *ir_sret;
static a_type_ptr ir_ret_type;
static int ir_in_main;   /* the routine being lowered is main */
static a_routine_ptr ir_cur_rout;   /* the routine being lowered (thunks: enk_result_of_overriding_function) */

/* Indentation of the next expression-level line. Statement lowering sets it before lowering. */
static int ir_depth;

/* Module output (globals, data, functions) and per-function output (slots). */
static ir_buf ir_out_globals;
static ir_buf ir_out_types;   /* (abi-type ...) forms: the C ABI shape of aggregates passed or returned by value */
static ir_buf ir_out_data;
static ir_buf ir_out_funcs;
static ir_buf ir_slot_buf;

/* A routine declared __attribute__((weak)) and not defined in this translation unit is a weak reference: the symbol
   may be absent at link time and then reads as a null address. It is carried through as a top-level
   (declare "NAME" (weak)), printed once, when the module first refers to the routine. A defined weak routine
   instead has the marker (weak attr) on its (function ...). A weakref names another symbol: ir_rout_name sends
   every reference to the target, which is then declared here. */
#define IR_WEAK_DECL_MAX 1024
static a_routine_ptr ir_weak_decls[IR_WEAK_DECL_MAX];
static int ir_weak_decl_n;
static void nf_put_quoted_name(const char *name);
/* macOS (NFCXX_IR_TLS_WRAPPERS): 1 when r is the wrapper `_ZTW<name>` of a thread_local variable. The unit that defines the
   variable defines the wrapper for all units, whether the initialization is dynamic or not, as clang does; a unit that only
   declares the variable calls it. EDG gives each unit a wrapper that tests a weak `_ZTH<name>`: ld64 links no such undefined
   symbol. */
static int ir_tls_wrapper(a_routine_ptr r)
{
  static int on = -1;
  if (on < 0) on = getenv("NFCXX_IR_TLS_WRAPPERS") != NULL;
  return on && r->is_weak && r->source_corresp.name != NULL && strncmp(r->source_corresp.name, "_ZTW", 4) == 0;
}
static void ir_weak_decl(a_routine_ptr r)
{
  int i;
  ir_buf g;
  if (r->is_tls_init_alias && r->storage_class != sc_extern) return; /* defined here by ir_tls_init_alias */
  if (ir_tls_wrapper(r)) return; /* an ordinary symbol of the unit that defines the variable */
  if (r->function_def_number != NULL_function_def_number || r->is_weakref || ir_weak_decl_n >= IR_WEAK_DECL_MAX) return;
  for (i = 0; i < ir_weak_decl_n; i++)
    if (ir_weak_decls[i] == r) return;
  ir_weak_decls[ir_weak_decl_n++] = r;
  ir_buf_open(&g);
  ir_buf_begin(&g);
  fputs("(declare ", nf_out);
  nf_put_quoted_name(r->source_corresp.name);
  fputs(" (weak))\n", nf_out);
  ir_buf_end(&g);
  ir_buf_write(&g, ir_out_globals.f);
  ir_buf_close(&g);
}

/* Set while the zeroing of a declared object is lowered (ir_decl_zero): with the borrow facts its lines are marked \007, so
   ir_implicit_regs does not take the zero stores for the object's construction (see there). ir_tmp_write drops the mark. */
static int ir_zero_marking;

static void ir_line(int d, const char *text)
{
  int i;
  fputc('\n', nf_out);
  for (i = 0; i < d; i++) fputs("  ", nf_out);
  if (ir_zero_marking) fputc('\007', nf_out);
  fputs(text, nf_out);
}

static void ir_emit(const char *text)
{
  ir_line(ir_depth, text);
}

static void ir_close(int n)
{
  while (n-- > 0) fputc(')', nf_out);
}

static char *ir_newreg(void)
{
  return ir_fmt("%%%d", ir_nreg++);
}

/* (let %N TY RHS) at ir_depth. Returns the register. */
static char *ir_let(const char *ty, const char *rhs)
{
  char *r = ir_newreg();
  ir_emit(ir_fmt("(let %s %s %s)", r, ty, rhs));
  return r;
}

/* The operand of "zero" for type t: a null pointer for an object value (the address of no object: a ternary's
   register starts there, and every use of it that reads the value is a helper's or a store's, never this). */
static char *ir_zero(a_type_ptr t)
{
  if (ir_is_pointer(t) || ir_is_obj16(t)) return ir_fmt("(null %s)", ir_valtext(t));
  if (ir_is_float(t)) return ir_fmt("(const %s 0.0)", ir_valtext(t));
  return ir_fmt("(const %s 0)", ir_valtext(t));
}

static char *ir_fo_ret(a_type_ptr t, const char *rty, const char *name, const char *args);
static char *ir_i128_ret(const char *rty, const char *name, const char *args);
static void ir_i128_call(const char *name, const char *args);

/* A bool operand for any scalar value (a pointer or float compares with its zero). */
static char *ir_to_bool(ir_val v)
{
  if (v.t == NULL) return v.s; /* already a bool */
  if (ir_is_bool(v.t)) return v.s;
  if (ir_is_fobj(v.t)) return ir_let("bool", ir_fmt("(ne int %s (const int 0))", ir_fo_ret(v.t, "int", "nz", v.s)));
  if (ir_is_i128(v.t)) return ir_let("bool", ir_fmt("(ne int %s (const int 0))", ir_i128_ret("int", "nz", v.s)));
  return ir_let("bool", ir_fmt("(ne %s %s %s)", v.ty, v.s, ir_zero(v.t)));
}

static void ir_copy(a_type_ptr t, const char *dst, const char *src);

static void ir_store(a_type_ptr t, const char *addr, const char *val, int vol)
{
  if (ir_is_obj16(t)) { /* a long double or 128-bit value is the address of an object: store = copy (a volatile one is not special) */
    ir_copy(t, addr, val);
    return;
  }
  ir_emit(ir_fmt("(store%s %s %s %s)", vol ? ".v" : "", ir_valtext(t), addr, val));
}

/* (copy BYTES DST SRC ALIGN): the aggregate's alignment is the last item, so a reader can move the words of an object
   of that type (both sides are objects of the type) instead of the bytes. */
static void ir_copy(a_type_ptr t, const char *dst, const char *src)
{
  ir_emit(ir_fmt("(copy %llu %s %s %llu)", ir_size_of(t), dst, src, ir_align_of(t)));
}

/* A scalar loaded from an address. An aggregate is already its address. */
static ir_val ir_temp(a_type_ptr t);

/* The device unit of a .cu file (NFCXX_IR_DEVICE, scripts/pathb-dump.rb): the PTX emitter has no bit-field forms, so an
   access is a load of the storage unit, shifts and masks, and a store. The arithmetic is in 32 bits when the unit and the
   declared type fit, else in 64. */
static int ir_bf_split(ir_val a)
{
  static int device = -1;
  if (device < 0) device = getenv("NFCXX_IR_DEVICE") != NULL;
  return device && a.bf_unit <= 8 && a.bf_boff + a.bf_width <= 8 * a.bf_unit;
}

static const char *ir_bf_unit_type(unsigned unit)
{
  return unit == 1 ? "unsigned_char" : unit == 2 ? "unsigned_short" : unit == 4 ? "unsigned_int" : "unsigned_long";
}

static char *ir_bf_unit(ir_val a, const char *w)
{
  const char *u = ir_bf_unit_type(a.bf_unit);
  char *r = ir_let(u, ir_fmt("(load%s %s %s)", a.vol ? ".v" : "", u, a.s));
  return strcmp(u, w) == 0 ? r : ir_let(w, ir_fmt("(iconv %s %s)", w, r));
}

static char *ir_bf_load(ir_val a)
{
  const int wide = a.bf_unit == 8;
  const unsigned bits = wide ? 64 : 32;
  const char *w = wide ? "unsigned_long" : "unsigned_int";
  const int sign = strncmp(a.bf_ty, "unsigned", 8) != 0 && strcmp(a.bf_ty, "bool") != 0;
  const char *s = sign ? (wide ? "long" : "int") : w;
  char *r = ir_bf_unit(a, w);
  if (bits != a.bf_boff + a.bf_width) r = ir_let(w, ir_fmt("(cshl %s %s (const int %u))", w, r, bits - a.bf_boff - a.bf_width));
  if (s != w) r = ir_let(s, ir_fmt("(iconv %s %s)", s, r));
  if (bits != a.bf_width) r = ir_let(s, ir_fmt("(cshr %s %s (const int %u))", s, r, bits - a.bf_width));
  if (strcmp(a.bf_ty, "bool") == 0) return ir_let("bool", ir_fmt("(ne %s %s (const %s 0))", s, r, s));
  return strcmp(a.bf_ty, s) == 0 ? r : ir_let(a.bf_ty, ir_fmt("(iconv %s %s)", a.bf_ty, r));
}

static void ir_bf_store(ir_val a, const char *val)
{
  const char *u = ir_bf_unit_type(a.bf_unit), *w = a.bf_unit == 8 ? "unsigned_long" : "unsigned_int";
  const unsigned long long ones = a.bf_width >= 64 ? ~0ULL : (1ULL << a.bf_width) - 1;
  const unsigned long long all = a.bf_unit == 8 ? ~0ULL : 0xffffffffULL;
  char *old = ir_bf_unit(a, w);
  char *v = strcmp(a.bf_ty, w) == 0 ? (char *)val : ir_let(w, ir_fmt("(iconv %s %s)", w, val));
  v = ir_let(w, ir_fmt("(and %s %s (const %s %llu))", w, v, w, ones));
  if (a.bf_boff != 0) v = ir_let(w, ir_fmt("(cshl %s %s (const int %u))", w, v, a.bf_boff));
  old = ir_let(w, ir_fmt("(and %s %s (const %s %llu))", w, old, w, ~(ones << a.bf_boff) & all));
  v = ir_let(w, ir_fmt("(or %s %s %s)", w, old, v));
  if (strcmp(u, w) != 0) v = ir_let(u, ir_fmt("(iconv %s %s)", u, v));
  ir_emit(ir_fmt("(store%s %s %s %s)", a.vol ? ".v" : "", u, a.s, v));
}

static ir_val ir_load(ir_val a)
{
  char *r;
  if (a.bf_unit != 0 && ir_is_i128(a.t)) { /* a 128-bit bit-field: a helper extracts it into a fresh object */
    ir_val t = ir_temp(a.t);
    ir_i128_call("bfget", ir_fmt("%s %s (const unsigned_long %u) (const int %u) (const int %d)", t.s, a.s, a.bf_boff,
                                 a.bf_width, a.bf_sign));
    return ir_mk_value(t.s, a.t);
  }
  if (a.bf_unit != 0 && ir_bf_split(a)) return ir_mk_value(ir_bf_load(a), a.t);
  if (a.bf_unit != 0) { /* bit-field: read the storage unit and extract the field */
    r = ir_let(a.bf_ty, ir_fmt("(bfload%s %s %u %s %u %u)", a.vol ? ".v" : "", a.bf_ty, a.bf_unit, a.s, a.bf_boff,
                               a.bf_width));
    return ir_mk_value(r, a.t);
  }
  if (ir_is_aggregate(a.t)) return ir_mk_value(a.s, a.t);
  if (ir_is_obj16(a.t)) { /* reading a long double or 128-bit value copies it: the object may change before the value is used */
    ir_val t = ir_temp(a.t);
    ir_copy(a.t, t.s, a.s);
    return ir_mk_value(t.s, a.t);
  }
  /* A function lvalue (`*fp`, a reference to a function): its value is its address, nothing is read. */
  if (a.t != NULL && skip_typerefs(a.t)->kind == tk_routine) return ir_mk_addr(a.s, a.t, 0);
  r = ir_let(ir_valtext(a.t), ir_fmt("(load%s %s %s)", a.vol ? ".v" : "", ir_valtext(a.t), a.s));
  return ir_mk_value(r, a.t);
}

/* The same address viewed as an address of type to (a bitcast when the IR types differ). */
static ir_val ir_retype_addr(ir_val a, a_type_ptr to, int vol)
{
  char *want = ir_ptext(to);
  if (strcmp(want, a.ty) == 0) return ir_mk_addr(a.s, to, vol);
  return ir_mk_addr(ir_let(want, ir_fmt("(bitcast %s %s)", want, a.s)), to, vol);
}

/* A strict-alignment target (NFCXX_IR_STRICT_ALIGN: csky) traps on a load or store off the access's size: the address
   of a member that a packed struct (or anything less aligned than the member) holds is wrapped, so the back end accesses
   it byte by byte. size is what an access moves at once. */
static int ir_strict_align = -1;
static ir_val ir_unaligned(ir_val a, unsigned long long holds, unsigned long long off, unsigned long long size)
{
  unsigned long long need = size > 4 ? 4 : size;
  if (ir_strict_align < 0) ir_strict_align = getenv("NFCXX_IR_STRICT_ALIGN") != NULL;
  if (!ir_strict_align || need < 2 || (holds >= need && off % need == 0)) return a;
  a.s = ir_let(a.ty, ir_fmt("(unaligned-ptr %s %s)", a.ty, a.s));
  return a;
}

/* The member at offset off (type t) of an object of type parent. */
static ir_val ir_packed_member(ir_val a, a_type_ptr parent, unsigned long long off, a_type_ptr t)
{
  unsigned long long holds;
  if (ir_is_aggregate(t) || skip_typerefs(t)->kind == tk_array) return a;
  holds = ir_align_of(parent);
  return ir_unaligned(a, holds, off, ir_size_of(t));
}

/* Address of the subobject at byte offset off of base (an address operand), of type t. */
static ir_val ir_subobject(const char *base, unsigned long long off, a_type_ptr t, int vol)
{
  ir_val a;
  if (off == 0) return ir_mk_addr((char *)base, t, vol);
  a = ir_mk_addr(ir_let(ir_ptext(t), ir_fmt("(offset %s %llu)", base, off)), t, vol);
  /* an initializer of a packed object writes its members at their offsets */
  if (off % 2 != 0 || (off % 4 != 0 && !ir_is_aggregate(t) && ir_size_of(t) >= 4)) {
    if (!ir_is_aggregate(t) && skip_typerefs(t)->kind != tk_array) a = ir_unaligned(a, 4, off, ir_size_of(t));
  }
  return a;
}

static char *ir_size_text(a_type_ptr t);

/* Address of element idx of an array whose element type is elem. */
static ir_val ir_elem_addr(const char *base, const char *idx, a_type_ptr elem, int vol)
{
  char *sz = ir_size_text(elem);
  return ir_mk_addr(ir_let(ir_ptext(elem), ir_fmt("(index %s %s %s)", base, idx, sz)), elem, vol);
}

/* Pointer value base + idx * sizeof(elem), of pointer type ptr_t. */
static ir_val ir_ptr_add(const char *base, const char *idx, a_type_ptr ptr_t, a_type_ptr elem)
{
  char *sz = ir_size_text(elem);
  char *r = ir_let(ir_valtext(ptr_t), ir_fmt("(index %s %s %s)", base, idx, sz));
  return ir_mk_value(r, ptr_t);
}

/* The index of `p - n`: -n. An unsigned count narrower than 64 bits is widened (zero-extended) before it is negated: negating an
   unsigned int in its own type gives 2^32 - n, which the index then takes as a large positive count. A signed count is
   sign-extended by the index itself, so it is negated as it is. */
static char *ir_cv(const char *ty, const char *a);
static char *ir_neg_index(ir_val i)
{
  const char *ty = i.ty;
  char *s = i.s;
  if (i.t == NULL || (!ir_is_signed(i.t) && ir_size_of(i.t) < 8)) {
    ty = "long";
    s = ir_cv("long", s);
  }
  return ir_let(ty, ir_fmt("(wneg %s %s)", ty, s));
}

static void ir_global_print(a_variable_ptr var, const char *name);

/* Thread storage duration: thread_local sets is_thread_local; the GNU __thread only sets DM_THREAD in decl_modifiers
   (il_def.h: "Not used for variables declared with __thread"). */
static int ir_var_is_thread(a_variable_ptr var)
{
  return (var->is_thread_local || (var->decl_modifiers & DM_THREAD) != 0) &&
         var_has_static_or_thread_storage_duration(var);
}

/* The symbol of a static object: its GNU asm label (`extern int x __asm__("y")`) if it has one, else its name. */
static const char *ir_var_sym(a_variable_ptr var)
{
  if (var->asm_name_is_valid && var->asm_name_or_reg.name != NULL && var->asm_name_or_reg.name[0] != '\0')
    return ir_asm_label_sym(var->asm_name_or_reg.name);
  return var->source_corresp.name;
}

/* A GNU global register variable (`register unsigned long current_stack_pointer asm("rsp")`, the kernel's ASM_CALL_CONSTRAINT):
   EDG keeps the register in asm_name_or_reg.reg and leaves asm_name_is_valid clear. The variable IS the machine register, so it has
   no storage and no symbol. ir_var_is_reg is 1 for such a variable bound to any register, ir_var_is_sp for the one that is lowered,
   the stack pointer: a read is (sp), and an asm operand on it ("+r"(current_stack_pointer) only orders the asm after the frame
   setup) is a temporary that takes the value and is dropped. Another register has no lowering and is refused where it is read. */
static int ir_var_is_reg(a_variable_ptr var)
{
  return var_has_static_or_thread_storage_duration(var) && !var->asm_name_is_valid && var->asm_name_or_reg.reg != anr_invalid &&
         var->asm_name_or_reg.reg != anr_memory;
}

static int ir_var_is_sp(a_variable_ptr var)
{
  return ir_var_is_reg(var) && var->asm_name_or_reg.reg == anr_sp;
}

/* The register variable e names, or NULL. */
static a_variable_ptr ir_expr_reg_var(an_expr_node_ptr e)
{
  if (e != NULL && e->kind == enk_variable && ir_var_is_reg(e->variant.variable.ptr)) return e->variant.variable.ptr;
  return NULL;
}

/* The variables of the unit with external linkage, by symbol. Two entities can be one object: `extern "C" { extern int x; }` in
   two namespaces, or a declaration with the asm label of another name. The entry is the definition, if the unit has it, or the
   first declaration, and every reference goes to it (a second name would be made unique with a .N, which no object has). */
static ir_tab ir_ext_vars;
static int ir_var_is_decl(a_variable_ptr var)
{
  an_init_kind kind;
  an_initializer_ptr ini;
  if (var->storage_class != sc_extern || (var->is_gnu_alias && var->aliased_variable != NULL)) return 0;
  get_variable_initializer(var, NULL, &kind, &ini);
  return kind == (an_init_kind)initk_none;
}

static a_variable_ptr ir_var_object(a_variable_ptr var)
{
  const char *sym = ir_var_sym(var);
  a_variable_ptr first;
  ir_ent *en;
  if (var->storage_class == sc_static || sym == NULL || sym[0] == '\0' || ir_var_is_reg(var)) return var;
  if ((en = ir_raw_used(&ir_ext_vars, sym)) == NULL) {
    en = ir_tab_push(&ir_ext_vars);
    en->key = var;
    en->raw = ir_dup(sym);
    en->op = NULL;
    return var;
  }
  first = (a_variable_ptr)en->key;
  if (first == var) return var;
  if (ir_var_is_decl(first) && !ir_var_is_decl(var) && ir_tab_find(&ir_mod, first) == NULL) {
    if (first->is_weak) var->is_weak = TRUE;
    en->key = var;
    return var;
  }
  if (!ir_var_is_decl(var)) return var;
  if (var->is_weak) first->is_weak = TRUE;
  return first;
}

/* Static object (global, static local, or string data) operand; the module entry is printed on first use. */
static int ir_force_weak; /* ir_global_print: the declaration being printed is the target of a weakref */
static const char *ir_global_op(a_variable_ptr var)
{
  int fresh;
  const char *op;
  /* __attribute__((weakref("target"))) on an object: a local name for a weak reference to the target. */
  if (var->is_weakref && var->aliased_variable != NULL) {
    a_variable_ptr t = var->aliased_variable;
    if (ir_tab_find(&ir_mod, t) == NULL && t->storage_class == sc_extern) ir_force_weak = 1;
    op = ir_global_op(t);
    ir_force_weak = 0;
    return op;
  }
  var = ir_var_object(var);
  fresh = ir_tab_find(&ir_mod, var) == NULL;
  op = ir_tab_get(&ir_mod, var, ir_name_or(ir_var_sym(var), "tmp"), "@");
  if (fresh) ir_global_print(var, op + 1);
  return op;
}

static void ir_layout_note(a_type_ptr t);

/* Stack slot operand for an object of the current function, created on first use. */
/* al: the object's own alignment (alignas / aligned attribute included), or 0 for the type's. */
static const char *ir_slot_op(const void *key, const char *base, a_type_ptr t, unsigned long long al)
{
  int fresh = ir_tab_find(&ir_slots, key) == NULL;
  const char *op = ir_tab_get(&ir_slots, key, base, "$");
  if (fresh) {
    ir_buf_begin(&ir_slot_buf);
    fprintf(nf_out, "\n  (slot %s ", op + 1);
    nf_put_type(t);
    fprintf(nf_out, " %llu %llu)", ir_size_of(t), al != 0 ? al : ir_align_of(t));
    ir_buf_end(&ir_slot_buf);
    ir_layout_note(t);
  }
  return op;
}

static void ir_tmp_note(const char *op);
static void ir_tmp_zeroed(const char *op);
static int ir_loop_seq = 0, ir_loop_cur = 0; /* the innermost loop that is being lowered (0: none), a number of its own */
/* The temporary whose declaration or initialization is lowered as a statement of its own, just before the full expression it is
   of: the constant part of `{n, 2}`. That is no use of it by another expression: its storage starts there, and ends with the
   full expression. */
static a_variable_ptr ir_tmp_init_var = NULL;
static int ir_fact_var(a_variable_ptr var);
static int ir_fact_is_open(a_variable_ptr var);
static void ir_fact_first_use(a_variable_ptr var, const char *op);
static void ir_cl_use(a_variable_ptr var, const char *op);

/* A fresh anonymous stack slot for an aggregate temporary. */
static ir_val ir_temp(a_type_ptr t)
{
  const char *op = ir_tab_add(&ir_slots, NULL, "tmp", "$");
  ir_buf_begin(&ir_slot_buf);
  fprintf(nf_out, "\n  (slot %s ", op + 1);
  nf_put_type(t);
  fprintf(nf_out, " %llu %llu)", ir_size_of(t), ir_align_of(t));
  ir_buf_end(&ir_slot_buf);
  ir_layout_note(t);
  ir_tmp_note(op);
  return ir_mk_addr((char *)op, t, 0);
}

/* Address of a variable: the operand bound to it (a parameter), else its slot or static object. */
static ir_val ir_vla_addr(a_variable_ptr var, a_type_ptr t, int vol);
static int ir_nest_address(a_routine_ptr r, a_type_ptr t, ir_val *out);
static int ir_nest_is_outer(a_variable_ptr var);
static ir_val ir_nest_var(a_variable_ptr var, a_type_ptr t, int vol);

static ir_val ir_var_addr(a_variable_ptr var, a_type_ptr t, int vol)
{
  const char *op;
#if !LOWER_VARIABLE_LENGTH_ARRAYS
  if (var->is_vla) return ir_vla_addr(var, t, vol); /* else the lowered VLA variable is an ordinary pointer */
#endif
  op = ir_tab_find(&ir_slots, var);
  if (op == NULL && var_has_static_or_thread_storage_duration(var)) {
    return ir_mk_addr((char *)ir_global_op(var), t, vol);
  }
  if (op == NULL && ir_nest_is_outer(var)) return ir_nest_var(var, t, vol);
  if (op == NULL) op = ir_slot_op(var, ir_name_or(var->source_corresp.name, "tmp"), var->type, (unsigned long long)alignment_of_variable(var));
  /* a temporary: made by the lowering, or an unnamed object of the front end's (a range-based for's range and iterators) */
  if ((var->lowering_generated || var->source_corresp.name == NULL) && ir_fact_var(var) && !ir_fact_is_open(var)) {
    if (var == ir_tmp_init_var) ir_tmp_zeroed(op);
    else ir_tmp_note(op);
    if (var->lowering_generated) ir_cl_use(var, op);
  } else {
    ir_fact_first_use(var, op);
  }
  return ir_mk_addr((char *)op, t, vol);
}

/* ================================================================ borrow facts (NFCXX_PATHB_BORROW=1)
   Tier 0 of docs/notes/borrowck-plan.md (section 1.3). With the flag unset nothing here prints, and no slot or
   other state is created, so the default output is unchanged. */

static int ir_borrow = 0;               /* NFCXX_PATHB_BORROW=1: print the (decl), (scope-end), (rref-arg) and drop facts */
static int ir_restrict_attr = 0;       /* NFCXX_IR_RESTRICT=1 (CUDA device units): a `const T *__restrict__` parameter is marked (noalias-ro) */
static int ir_noinline_attr = 0;       /* NFCXX_IR_NOINLINE=1: a function with __attribute__((noinline)) has a (noinline) head, which the inliner respects */
static int ir_valist_ptr = 0;         /* NFCXX_IR_VALIST_PTR=1 (pathb-dump --target=linux_i686 or mingw64): va_list is `char *`, the pointer to the next argument (i386, Windows x64), not the System V tag */
static int ir_proof = 0;              /* NFCXX_IR_PROOF=1 (pathb-dump --proof): proof annotations, noexcept, ref params */

static a_routine_ptr *ir_proof_decls = NULL;
static size_t ir_proof_decls_n = 0;
static size_t ir_proof_decls_cap = 0;

static int ir_proof_is_noexcept(a_routine_ptr r)
{
  a_type_ptr t;
  an_exception_specification_ptr es;
  if (r == NULL || r->type == NULL) return 0;
  t = skip_typerefs(r->type);
  if (t == NULL || t->kind != tk_routine || t->variant.routine.extra_info == NULL) return 0;
  es = t->variant.routine.extra_info->exception_specification;
  if (es == NULL || es->throw_any || es->arg_cached || es->copy_from_prototype) return 0;
  return es->is_noexcept || es->variant.exception_specification_type_list == NULL;
}

static int ir_proof_has_annotate(an_attribute_ptr ap)
{
  for (; ap != NULL; ap = ap->next) {
    if (ap->name != NULL && strcmp(ap->name, "annotate") == 0) return 1;
  }
  return 0;
}

static void ir_proof_emit_annotates(an_attribute_ptr ap, FILE *f, const char *prefix)
{
  for (; ap != NULL; ap = ap->next) {
    an_attribute_arg_ptr aap;
    if (ap->name == NULL || strcmp(ap->name, "annotate") != 0) continue;
    for (aap = ap->arguments; aap != NULL; aap = aap->next) {
      if (aap->kind == (an_attribute_arg_kind)aak_constant && aap->variant.constant != NULL &&
          aap->variant.constant->kind == ck_string) {
        fputs(prefix, f);
        fputs("(annotate ", f);
        nf_put_quoted_name(aap->variant.constant->variant.string.value);
        fputc(')', f);
      } else if ((aap->kind == (an_attribute_arg_kind)aak_token || aap->kind == (an_attribute_arg_kind)aak_raw_token) &&
                 aap->variant.token != NULL && aap->variant.token[0] == '"') {
        size_t len = strlen(aap->variant.token);
        if (len >= 2) {
          char *tmp = (char *)malloc(len - 1);
          memcpy(tmp, aap->variant.token + 1, len - 2);
          tmp[len - 2] = '\0';
          fputs(prefix, f);
          fputs("(annotate ", f);
          nf_put_quoted_name(tmp);
          fputc(')', f);
          free(tmp);
        }
      }
    }
  }
}

static void ir_proof_record_rout(a_routine_ptr r)
{
  size_t i;
  if (!ir_proof || r == NULL || r->function_def_number != NULL_function_def_number) return;
  if (!ir_proof_has_annotate(r->source_corresp.attributes) && !ir_proof_is_noexcept(r)) return;
  for (i = 0; i < ir_proof_decls_n; i++) {
    if (ir_proof_decls[i] == r) return;
  }
  if (ir_proof_decls_n == ir_proof_decls_cap) {
    ir_proof_decls_cap = ir_proof_decls_cap ? ir_proof_decls_cap * 2 : 32;
    ir_proof_decls = (a_routine_ptr *)realloc(ir_proof_decls, ir_proof_decls_cap * sizeof(a_routine_ptr));
  }
  ir_proof_decls[ir_proof_decls_n++] = r;
}
static int ir_auto_zero = 0;            /* NFCXX_IR_AUTO_INIT=zero: -ftrivial-auto-var-init=zero, see ir_decl_zero */
static int ir_auto_pattern = 0;         /* NFCXX_IR_AUTO_INIT=pattern: every byte 0xFE, as gcc's */
static int ir_scopes = 0;               /* NFCXX_IR_SCOPES=1: print only (decl $"x" val|ref) at a local's declaration and (scope-end $"x") where its
                                           scope ends (block end, return, a jump out of it), for AddressSanitizer's use after scope */
#define IR_SCOPE_FACTS() (ir_borrow || ir_scopes)

/* (borrow-layout (struct "N") SIZE ALIGN (field "F" OFF TYPE)...): which bytes of a struct are fields, so a borrow of
   the whole struct does not require its padding initialized (docs/notes/pathb-borrowck.md, "Semantic struct layouts").
   Printed at the end of the module for each struct a slot holds or points to or a function's result points to, and for the structs among its fields. A
   struct with a field the checker does not describe (a virtual base, a _Float16, ...) gets no
   record, and the checker then requires all of its bytes, as for any struct without one. Direct bases and union members
   are described as ir_layout_record says: a union is a (union-of ...) field, whose bytes are padding to the checker. */
static ir_tab ir_layout_tab;

typedef struct ir_layout_rec {
  char *name;  /* the type text, (struct "N") */
  char *text;  /* the whole record */
  char **deps; /* the type texts of the structs held by value */
  int ndeps;
  int skip;    /* 1: a copy of an earlier record, 2: not printed */
} ir_layout_rec;
static ir_layout_rec *ir_layout_recs;
static int ir_layout_n, ir_layout_cap;

static const char *ir_layout_prims[] = {"bool", "char", "signed_char", "unsigned_char", "short", "unsigned_short", "int",
                                        "unsigned_int", "long", "unsigned_long", "long_long", "unsigned_long_long",
                                        "float", "double", NULL};

static int ir_layout_struct(a_type_ptr t);

/* The field type text of t, or NULL when the checker would not accept it. */
static char *ir_layout_field_type(a_type_ptr t)
{
  a_type_ptr s = skip_typerefs(t);
  char *txt;
  int i;
  if (s->kind == tk_pointer) return ir_capture_type(s, 1);
  if (s->kind == tk_class || s->kind == tk_struct) return ir_layout_struct(s) ? ir_capture_type(s, 1) : NULL;
  if (s->kind == tk_array) {
    /* (array N ELEM): a fixed-size array of a supported element, at most 4096 bytes in all */
    unsigned long cnt = (unsigned long)s->variant.array.variant.number_of_elements;
    char *et;
    if (s->variant.array.is_variable_size_array || cnt == 0 || ir_size_of(s) > 4096) return NULL;
    et = ir_layout_field_type(s->variant.array.element_type);
    return et == NULL ? NULL : ir_fmt("(array %lu %s)", cnt, et);
  }
  if (s->kind == tk_union) {
    /* (union-of SIZE ALIGN ALT...): the members' types, overlapping at the union's offset. The checker requires none
       of its bytes (the active member is not known statically), but each member's subobjects may be borrowed there.
       A member the checker does not describe (a bit-field, a _Float16, a struct without a record) is left out: an
       alternative only permits borrows of its subobjects, so a borrow of that member is refused, not accepted. */
    unsigned long long usz = ir_size_of(s), ual = ir_align_of(s);
    a_field_ptr m;
    char *alts = (char *)"";
    if (usz == 0 || usz > 4096 || ual == 0 || usz % ual != 0) return NULL;
    for (m = s->variant.class_struct_union.field_list; m != NULL; m = m->next) {
      char *mt;
      if (m->offset != 0) return NULL;
      if (m->is_bit_field || m->is_optimized_empty_class) continue;
      if ((mt = ir_layout_field_type(m->type)) == NULL) continue;
      alts = ir_fmt("%s %s", alts, mt);
    }
    return ir_fmt("(union-of %llu %llu%s)", usz, ual, alts);
  }
  if (s->kind != tk_integer && s->kind != tk_float) return NULL;
  txt = ir_capture_type(s, 1);
  /* A scalar the IR holds as an object of 16 bytes (an __int128, an x87 long double, a _Float128: docs/notes/pathb-int128.md,
     pathb-longdouble.md, pathb-float128.md) is the field (array 16 unsigned_char), the type every slot and copy of it has.
     Each store of one is a copy of the 16 bytes (the helpers zero a long double's six bytes of padding), so the checker
     requires them all, and no pointer field lies in them, as in a `long`. */
  if (strcmp(txt, "(array 16 unsigned_char)") == 0 && ir_size_of(s) == 16) return txt;
  for (i = 0; ir_layout_prims[i] != NULL; i++)
    if (strcmp(txt, ir_layout_prims[i]) == 0) return txt;
  return NULL;
}

/* The element type of a (possibly multidimensional) array, or the type itself. */
static a_type_ptr ir_layout_base(a_type_ptr t)
{
  a_type_ptr s = skip_typerefs(t);
  while (s->kind == tk_array) s = skip_typerefs(s->variant.array.element_type);
  return s;
}

/* Add the structs t holds by value (directly, as array elements, or as union members, at any depth) to deps: each must
   have its own record first. 0 when there are more than deps holds. */
static int ir_layout_deps(a_type_ptr t, char **deps, int *ndeps)
{
  a_type_ptr s = ir_layout_base(t);
  a_field_ptr m;
  if (s->kind == tk_class || s->kind == tk_struct) {
    if (*ndeps >= 256) return 0;
    deps[(*ndeps)++] = ir_capture_type(s, 1);
  } else if (s->kind == tk_union) {
    /* only the members its (union-of ...) lists */
    for (m = s->variant.class_struct_union.field_list; m != NULL; m = m->next)
      if (!m->is_bit_field && !m->is_optimized_empty_class && ir_layout_field_type(m->type) != NULL &&
          !ir_layout_deps(m->type, deps, ndeps))
        return 0;
  }
  return 1;
}

/* One field of a record being built: its offset, size and alignment, its name and type text. A bit-field has bits != 0:
   its bits are [bit, bit + bits) counted from the start of the struct, off and size are the bytes that hold them. */
typedef struct ir_layout_ent {
  unsigned long long off, size, align, bit, bits, data; /* data: a base's size without its tail padding, or 0 for any other field */
  const char *name;
  char *type;
} ir_layout_ent;

static int ir_is_base_storage(a_class_type_supplement_ptr extra, a_field_ptr f);

/* The marks the borrow checker reads beside a record (docs/notes/pathb-borrowck.md, "External fields" and "Reference
   members"): (borrow-external (struct "N") OFF) for a pointer field marked [[nfcxx::external]], also as a member of a
   union field (whose members lie at its offset), and (borrow-held (struct "N") OFF) for a reference member. */
static char *ir_layout_marks(const char *name, a_type_ptr ft, unsigned long long off, int external, char *marks)
{
  a_type_ptr s = skip_typerefs(ft);
  if (s->kind == tk_pointer) {
    if (s->variant.pointer.is_reference) return ir_fmt("%s(borrow-held %s %llu)\n", marks, name, off);
    if (external) return ir_fmt("%s(borrow-external %s %llu)\n", marks, name, off);
    return marks;
  }
  if (s->kind == tk_union) {
    a_field_ptr m;
    for (m = s->variant.class_struct_union.field_list; m != NULL; m = m->next)
      if (!m->is_bit_field) marks = ir_layout_marks(name, m->type, off + (unsigned long long)m->offset, m->nfcxx_external, marks);
  }
  return marks;
}

/* Add the record of struct s, or return 0 when it has none. A non-virtual direct base that takes bytes is a field named
   <baseN> at its offset, with its own record, as any struct field; an empty base takes no bytes and is not listed. A
   union is a (union-of ...) field (ir_layout_field_type), named <unionN> when it is anonymous: the checker requires
   none of its bytes, as for padding, since the active member is not known statically, and a member's subobjects may be
   borrowed at the union's offset (a member the checker does not describe is left out of it). A flexible array member is
   not listed (it has no byte in the object). A named bit-field is a
   field of type (bits BIT WIDTH) at the byte that holds its first bit (BIT is 0 to 7, the least significant bit first):
   its own bits, whatever storage unit an access reads and writes around them; an unnamed one is padding and is not
   listed. A base whose tail padding a later field reuses (the Itanium ABI places a derived member in the padding of a
   non-POD base) is the five-element (field "<baseN>" OFF (struct "B") DATA): the base's own type, of which this object
   holds the first DATA bytes only, the size of EDG's copy of the base without its tail padding. Refused: a virtual base,
   a bit-field of more than 64 bits or of a 128-bit type (not read with bfload) or in a base's tail padding, another
   member without a name, and any other overlap (a [[no_unique_address]] member's padding). */
static int ir_layout_record(a_type_ptr s);

static int ir_bf_layout(a_field_ptr f, unsigned long long parent_size, unsigned long long *uoff, unsigned *unit, unsigned *boff);
static char *ir_bf_type(a_type_ptr t, int want_signed);

/* 1 when class s has a virtual base, directly or through a base. */
static int ir_layout_has_virtual_base(a_type_ptr s)
{
  a_class_type_supplement_ptr extra = s->variant.class_struct_union.extra_info;
  a_base_class_ptr b;
  if (extra == NULL) return 0;
  for (b = extra->direct_base_classes; b != NULL; b = b->next_direct)
    if (b->is_virtual || ir_layout_has_virtual_base(skip_typerefs(b->type))) return 1;
  return 0;
}

/* The record of a class from a system header that has a virtual base (std::ostream, std::ostringstream): its complete
   object as one opaque field of bytes, which the checker requires initialized all through, as it does a struct without
   a record. It lets a contract of a library function name the class (scripts/pathb-stdio.effects); first-party classes
   with a virtual base still get no record. */
static int ir_layout_opaque(a_type_ptr s, char *name, unsigned long long size, unsigned long long align)
{
  ir_layout_rec *r;
  if (s->source_corresp.decl_position.seq == 0 || !seq_is_in_system_header(s->source_corresp.decl_position.seq) ||
      !ir_layout_has_virtual_base(s))
    return 0;
  if (ir_layout_n >= ir_layout_cap) {
    ir_layout_cap = ir_layout_cap ? ir_layout_cap * 2 : 64;
    ir_layout_recs = (ir_layout_rec *)realloc(ir_layout_recs, (size_t)ir_layout_cap * sizeof *ir_layout_recs);
    if (ir_layout_recs == NULL) abort();
  }
  r = &ir_layout_recs[ir_layout_n++];
  r->name = name;
  r->text = ir_fmt("(borrow-layout %s %llu %llu (field \"<bytes>\" 0 (array %llu unsigned_char)))\n", name, size, align, size);
  r->ndeps = 0;
  r->deps = (char **)malloc(sizeof *r->deps);
  if (r->deps == NULL) abort();
  r->skip = 0;
  return 1;
}

#define IR_NO(l) (getenv("NFCXX_LAYOUT_DEBUG") ? (fprintf(stderr, "layout-reject %s line %d\n", name, (l)), 0) : 0)
static int ir_layout_record(a_type_ptr s)
{
  a_class_type_supplement_ptr extra = s->variant.class_struct_union.extra_info;
  char *name = ir_capture_type(s, 1), *fields = (char *)"", *ft, *marks = (char *)"";
  char *deps[256];
  ir_layout_ent ents[256];
  int ndeps = 0, nents = 0, nbase = 0, nunion = 0, this_cap = 0, i, j;
  unsigned long long size = ir_size_of(s), align = ir_align_of(s), end = 0, bitend = 0;
  a_field_ptr f;
  ir_layout_rec *r;
  if (s->kind == tk_union) {
    /* A union object (a slot's type, or what a parameter points to: std::function's _Any_data): one field, the
       (union-of ...) that a union member of a struct is. The checker reads (union "N") as a struct of that name. */
    if (strncmp(name, "(union \"", 8) != 0 || (ft = ir_layout_field_type(s)) == NULL) return IR_NO(__LINE__);
    if (!ir_layout_deps(s, deps, &ndeps)) return IR_NO(__LINE__);
    marks = ir_layout_marks(name, s, 0, 0, marks);
    if (ir_layout_n >= ir_layout_cap) {
      ir_layout_cap = ir_layout_cap ? ir_layout_cap * 2 : 64;
      ir_layout_recs = (ir_layout_rec *)realloc(ir_layout_recs, (size_t)ir_layout_cap * sizeof *ir_layout_recs);
      if (ir_layout_recs == NULL) abort();
    }
    r = &ir_layout_recs[ir_layout_n++];
    r->name = name;
    r->text = ir_fmt("(borrow-layout %s %llu %llu (field \"<union0>\" 0 %s))\n%s", name, size, align, ft, marks);
    r->ndeps = ndeps;
    r->deps = (char **)malloc((size_t)(ndeps ? ndeps : 1) * sizeof *r->deps);
    if (r->deps == NULL) abort();
    memcpy(r->deps, deps, (size_t)ndeps * sizeof *deps);
    r->skip = 0;
    return 1;
  }
  if (strncmp(name, "(struct \"", 9) != 0 || size == 0 || size > 4096 || align == 0 || size % align != 0) {
    /* NFCXX_LAYOUT_DEBUG also says the size: 0 is a class that is only declared in this file (a pimpl's Impl, sqlite3), which
       is far more often the reason than a class of over 4096 bytes */
    if (getenv("NFCXX_LAYOUT_DEBUG")) fprintf(stderr, "layout-size %s size %llu align %llu\n", name, size, align);
    return IR_NO(__LINE__);
  }
  if (extra != NULL) {
    a_base_class_ptr b;
    for (b = extra->direct_base_classes; b != NULL; b = b->next_direct)
      if (b->is_virtual) return ir_layout_opaque(s, name, size, align);
  }
  if (ir_layout_has_virtual_base(s)) return ir_layout_opaque(s, name, size, align);
  for (f = s->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    unsigned long long off = (unsigned long long)f->offset, fa, fsz, data = 0;
    a_type_ptr fs = skip_typerefs(f->type);
    const char *fname;
    a_type_ptr ftype = f->type;
    int is_this = 0;
    if (f->is_bit_field) {
      /* The bits a bfload or bfstore of this member names (ir_bf_lval), which must be ones it can form. */
      unsigned long long start = off * 8ULL + (unsigned long long)f->offset_bit_remainder, w = (unsigned long long)f->bit_size, uoff = 0;
      unsigned unit = 0, boff = 0;
      if (f->source_corresp.name == NULL || f->source_corresp.name[0] == '\0' || w == 0) continue; /* padding */
      if (ir_is_i128(f->type) || ir_bf_type(f->type, f->bit_field_is_signed != 0) == NULL) return IR_NO(__LINE__);
      if (!ir_bf_layout(f, size, &uoff, &unit, &boff) || uoff * 8ULL + boff != start || start + w > size * 8ULL) return IR_NO(__LINE__);
      for (i = 0; i < nents; i++)
        if (strcmp(ents[i].name, f->source_corresp.name) == 0) return IR_NO(__LINE__);
      if (nents >= 256) return IR_NO(__LINE__);
      ents[nents].off = start / 8ULL;
      ents[nents].size = (start + w + 7ULL) / 8ULL - start / 8ULL;
      ents[nents].align = 1;
      ents[nents].bit = start;
      ents[nents].bits = w;
      ents[nents].data = 0;
      ents[nents].name = f->source_corresp.name;
      ents[nents].type = ir_fmt("(bits %llu %llu)", start % 8ULL, w);
      nents++;
      continue;
    }
    if (f->is_optimized_empty_class) continue;
    /* A flexible array member (`T v[];`, `T v[0]`, the last member) takes no byte of the object: the record is of the members
       before it, and what the checker knows of the struct is those sizeof bytes. An access to an element lies outside them,
       which the checker refuses for a place it tracks, so only functions that keep to the header get a summary. */
    if (fs->kind == tk_array && f->next == NULL && ir_size_of(fs) == 0 && f->source_corresp.name != NULL && f->source_corresp.name[0] != '\0') continue;
    if (ir_is_base_storage(extra, f)) {
      a_base_class_ptr b;
      a_type_ptr real = NULL;
      for (b = extra->direct_base_classes; b != NULL; b = b->next_direct)
        if (!b->is_virtual && b->offset == f->offset && real == NULL) {
          if (skip_typerefs(b->type) == fs) {
            real = fs;
          } else if (ir_size_of(fs) < ir_size_of(b->type)) {
            /* EDG's copy of a non-POD base "without its tail padding" (__b_N). The base's own object is described, as
               it is the same storage; if a later field reuses the padding, the field says how many bytes are the
               base's (below). */
            real = skip_typerefs(b->type);
            data = ir_size_of(fs);
          }
        }
      if (real == NULL) return IR_NO(__LINE__);
      ftype = real;
      fname = ir_fmt("<base%d>", nbase++);
    } else if (f->source_corresp.name == NULL || f->source_corresp.name[0] == '\0') {
      if (fs->kind == tk_pointer && !fs->variant.pointer.is_reference && extra != NULL && extra->is_lambda_closure_class && !this_cap++) {
        /* The unnamed pointer field of a closure is the captured this: it is held as a reference member is (the object
           outlives the closure's uses by the same rule), see "Captured this" in docs/notes/pathb-borrowck.md. */
        fname = "<this>";
        is_this = 1;
      } else {
        if (fs->kind != tk_union) return IR_NO(__LINE__);
        fname = ir_fmt("<union%d>", nunion++);
      }
    } else {
      fname = f->source_corresp.name;
    }
    /* the members of a lambda's captured pack share one name */
    for (i = 0; i < nents; i++)
      if (strcmp(ents[i].name, fname) == 0) return IR_NO(__LINE__);
    if (nents >= 256) return IR_NO(__LINE__);
    if ((ft = ir_layout_field_type(ftype)) == NULL) {
      /* NFCXX_LAYOUT_DEBUG also names the field and the type that is not described (the element type of an array) */
      if (getenv("NFCXX_LAYOUT_DEBUG"))
        fprintf(stderr, "layout-field %s field \"%s\" size %llu type %s\n", name, fname, (unsigned long long)ir_size_of(ftype),
                ir_capture_type(ir_layout_base(ftype), 1));
      return IR_NO(__LINE__);
    }
    fa = ir_align_of(ftype);
    fsz = ir_size_of(ftype);
    ents[nents].off = off;
    ents[nents].size = fsz;
    ents[nents].align = fa;
    ents[nents].bit = off * 8ULL;
    ents[nents].bits = 0;
    ents[nents].data = data;
    ents[nents].name = fname;
    ents[nents].type = ft;
    nents++;
    if (is_this) marks = ir_fmt("%s(borrow-held %s %llu)\n", marks, name, off);
    else if (!ir_is_base_storage(extra, f)) marks = ir_layout_marks(name, f->type, off, f->nfcxx_external, marks);
    if (!ir_layout_deps(ftype, deps, &ndeps)) return IR_NO(__LINE__);
  }
  /* Base storage comes out of declaration order: the fields are listed by offset. */
  for (i = 1; i < nents; i++)
    for (j = i; j > 0 && ents[j - 1].bit > ents[j].bit; j--) {
      ir_layout_ent t = ents[j];
      ents[j] = ents[j - 1];
      ents[j - 1] = t;
    }
  /* No two fields share a byte, but bit-fields, which share no bit (bitend: where the bits of the last one end). */
  for (i = 0; i < nents; i++) {
    unsigned long long off = ents[i].off, fa = ents[i].align;
    unsigned long long fsz = ents[i].size;
    if (ents[i].bits != 0) {
      if (off < end || ents[i].bit < bitend || off + ents[i].size > size) return IR_NO(__LINE__);
      bitend = ents[i].bit + ents[i].bits;
      fields = ir_fmt("%s (field \"%s\" %llu %s)", fields, ents[i].name, off, ents[i].type);
      continue;
    }
    if (off < end || off < (bitend + 7ULL) / 8ULL || off % fa != 0 || align < fa || off + fsz > size) return IR_NO(__LINE__);
    /* The next field lies in this base's tail padding: the base takes its data size here (a bit-field there stays refused). */
    if (i + 1 < nents && ents[i + 1].off < off + fsz && ents[i + 1].bits == 0 && ents[i].data > 0 && ents[i].data < fsz &&
        ents[i + 1].off >= off + ents[i].data) {
      fsz = ents[i].data;
      fields = ir_fmt("%s (field \"%s\" %llu %s %llu)", fields, ents[i].name, off, ents[i].type, fsz);
    } else {
      fields = ir_fmt("%s (field \"%s\" %llu %s)", fields, ents[i].name, off, ents[i].type);
    }
    end = off + fsz;
  }
  if (ir_layout_n >= ir_layout_cap) {
    ir_layout_cap = ir_layout_cap ? ir_layout_cap * 2 : 64;
    ir_layout_recs = (ir_layout_rec *)realloc(ir_layout_recs, (size_t)ir_layout_cap * sizeof *ir_layout_recs);
    if (ir_layout_recs == NULL) abort();
  }
  r = &ir_layout_recs[ir_layout_n++];
  r->name = name;
  r->text = ir_fmt("(borrow-layout %s %llu %llu%s)\n%s", name, size, align, fields, marks);
  r->ndeps = ndeps;
  r->deps = (char **)malloc((size_t)(ndeps ? ndeps : 1) * sizeof *r->deps);
  if (r->deps == NULL) abort();
  memcpy(r->deps, deps, (size_t)ndeps * sizeof *deps);
  r->skip = 0;
  return 1;
}

/* 1 when struct t has a record. A struct holds no struct by value that holds it, so the records of its fields are
   added before its own. */
static int ir_layout_struct(a_type_ptr t)
{
  a_type_ptr s = skip_typerefs(t);
  const char *seen = ir_tab_find(&ir_layout_tab, s);
  int ok;
  if (seen != NULL) return seen[0] == '1';
  ok = ir_layout_record(s);
  ir_tab_put(&ir_layout_tab, s, ok ? "1" : "0");
  return ok;
}

/* 1 when no printed record is named n. */
static int ir_layout_dropped(const char *n)
{
  int i;
  for (i = 0; i < ir_layout_n; i++)
    if (ir_layout_recs[i].skip == 2 && strcmp(ir_layout_recs[i].name, n) == 0) return 1;
  return 0;
}

/* Print the records into the types section. Distinct types can print with one name (a local struct of each instance of
   a function template): their records are printed once when they agree, else none is, and then no record of a struct
   holding one either. */
static void ir_layout_flush(void)
{
  int i, j, changed = 1;
  for (i = 0; i < ir_layout_n; i++) {
    for (j = 0; j < i; j++) {
      if (strcmp(ir_layout_recs[i].name, ir_layout_recs[j].name) != 0) continue;
      if (strcmp(ir_layout_recs[i].text, ir_layout_recs[j].text) == 0) {
        if (ir_layout_recs[i].skip == 0) ir_layout_recs[i].skip = 1;
      } else {
        ir_layout_recs[i].skip = ir_layout_recs[j].skip = 2;
      }
    }
  }
  while (changed) {
    changed = 0;
    for (i = 0; i < ir_layout_n; i++) {
      if (ir_layout_recs[i].skip == 2) continue;
      for (j = 0; j < ir_layout_recs[i].ndeps; j++) {
        if (ir_layout_dropped(ir_layout_recs[i].deps[j])) {
          ir_layout_recs[i].skip = 2;
          changed = 1;
          break;
        }
      }
    }
  }
  ir_buf_begin(&ir_out_types);
  for (i = 0; i < ir_layout_n; i++) {
    /* a copy of a record whose name another record dropped is dropped too */
    if (ir_layout_recs[i].skip == 0 && !ir_layout_dropped(ir_layout_recs[i].name)) fputs(ir_layout_recs[i].text, nf_out);
  }
  ir_buf_end(&ir_out_types);
}

/* Note the layout of a slot's type t: a struct, or a pointer to one. */
static void ir_layout_note(a_type_ptr t)
{
  a_type_ptr s;
  if (!ir_borrow || t == NULL) return;
  s = skip_typerefs(t);
  if (s->kind == tk_pointer) s = skip_typerefs(s->variant.pointer.type);
  if (s->kind == tk_class || s->kind == tk_struct || s->kind == tk_union) (void)ir_layout_struct(s);
}

/* The locals declared so far and still open, most recent first. A block end closes the ones declared inside it; a return
   closes all of them. Only declared variables are closed, so a local declared after a return is not named before its decl. */
typedef struct ir_decl_rec {
  a_variable_ptr var;
  struct ir_decl_rec *prev;
  int lazy; /* opened at its first use while the body is lowered (ir_fact_first_use): no declaration statement, so ir_scan_labels cannot have counted it */
} ir_decl_rec;
static int ir_labels_scanned = 0; /* 1 once ir_scan_labels has run for the function: a local opened after that is not in any label's depth */
static ir_decl_rec *ir_decl_top = NULL;
static int ir_decl_n;                   /* the length of ir_decl_top */
static ir_decl_rec *ir_decl_seen = NULL; /* every local opened in the function so far, closed or not */

/* The open-local count at each label of the function, filled by ir_scan_labels before the body is lowered (flag only). A
   jump (goto, continue, and a break, which is a goto to the label after the loop) leaves the locals above its target's count. */
typedef struct ir_lbl_depth {
  void *lbl;
  int depth;
  struct ir_lbl_depth *next;
} ir_lbl_depth;
static ir_lbl_depth *ir_lbl_list = NULL;
/* cleanup attribute (ir_cu_*, below): the variables in scope that have one, and the label counts */
static int ir_cu_n, ir_cu_cap;
static ir_lbl_depth *ir_cu_labels;
static void ir_cu_close(int mark, int d, int emit);
static void ir_cu_call(a_variable_ptr v, int d);
static void ir_cu_region(unsigned long r);
static void ir_cu_inited(unsigned long r);
static void ir_cu_after(a_statement_ptr s);

/* A C++ reference (lvalue or rvalue, the (ptr T) type with is_reference set), and an rvalue reference (also is_reference). */
static int ir_is_ref_type(a_type_ptr t)
{
  a_type_ptr s = t == NULL ? NULL : skip_typerefs(t);
  return s != NULL && s->kind == tk_pointer && s->variant.pointer.is_reference;
}
static int ir_is_rref_type(a_type_ptr t)
{
  a_type_ptr s = t == NULL ? NULL : skip_typerefs(t);
  return s != NULL && s->kind == tk_pointer && s->variant.pointer.is_rvalue_reference;
}

static a_type_ptr ir_callee_fn_type(an_expr_node_ptr f);

/* The declared type of the parameter that argument idx of a call with nargs arguments binds to (flag only), or NULL when
   the callee's parameter list does not say: no prototype, a variadic callee, or a count that is not the parameter count,
   with or without a `this` argument (the one extra argument of a member call). */
static a_type_ptr ir_arg_param_type(an_expr_node_ptr f, int idx, int nargs)
{
  a_type_ptr ft = ir_callee_fn_type(f);
  a_param_type_ptr p;
  int np = 0, off, i;
  if (ft == NULL || ft->variant.routine.extra_info == NULL) return NULL;
  if (!ft->variant.routine.extra_info->prototyped || ft->variant.routine.extra_info->has_ellipsis) return NULL;
  for (p = ft->variant.routine.extra_info->param_type_list; p != NULL; p = p->next) np++;
  off = nargs - np;
  if ((off != 0 && off != 1) || idx < off) return NULL;
  p = ft->variant.routine.extra_info->param_type_list;
  for (i = 0; i < idx - off && p != NULL; i++) p = p->next;
  return p != NULL ? p->type : NULL;
}

/* A nonstatic object of the function that has an ordinary slot (no template-dependent or ignored object, and no VLA
   unless the lowering made it the ordinary pointer to its storage). */
static int ir_fact_var(a_variable_ptr var)
{
#if !LOWER_VARIABLE_LENGTH_ARRAYS
  if (var->is_vla) return 0;
#endif
  if (ignore_variable_in_back_end(var) || is_template_dependent_type(var->type)) return 0;
  return !var_has_static_or_thread_storage_duration(var);
}

/* The reference members of the class objects declared in the function ((decl OP val)): the slot and the member's offset. */
typedef struct ir_ref_member {
  char *op;
  unsigned long long off;
  struct ir_ref_member *next;
} ir_ref_member;
static ir_ref_member *ir_ref_members = NULL;

static void ir_ref_members_note(const char *op, a_type_ptr type, unsigned long long off)
{
  a_type_ptr t = skip_typerefs(type);
  a_field_ptr f;
  if (!ir_borrow) return;
  if (t->kind == tk_pointer && t->variant.pointer.is_reference) {
    ir_ref_member *m = (ir_ref_member *)malloc(sizeof *m);
    if (m == NULL) abort();
    m->op = ir_dup(op);
    m->off = off;
    m->next = ir_ref_members;
    ir_ref_members = m;
  }
  if (t->kind != tk_struct && t->kind != tk_class) return;
  for (f = t->variant.class_struct_union.field_list; f != NULL; f = f->next)
    if (!f->is_bit_field) ir_ref_members_note(op, f->type, off + (unsigned long long)f->offset);
}

/* The variable is now declared and open. */
static void ir_fact_open(a_variable_ptr var)
{
  ir_decl_rec *r;
  if (!IR_SCOPE_FACTS() || !ir_fact_var(var)) return;
  r = (ir_decl_rec *)malloc(sizeof *r);
  if (r == NULL) abort();
  r->var = var;
  r->prev = ir_decl_top;
  r->lazy = 0;
  ir_decl_top = r;
  ir_decl_n++;
  r = (ir_decl_rec *)malloc(sizeof *r);
  if (r == NULL) abort();
  r->var = var;
  r->prev = ir_decl_seen;
  ir_decl_seen = r;
}

/* A named local used before any declaration of it in the function: the variable of a range-based for, which the
   lowering initializes by an assignment and no stmk_decl declares. It is declared at its first use, and ends with the
   block it is used in, as a block's own locals do. A local whose scope has ended is not declared again. */
static void ir_obl_live(a_variable_ptr var, const char *op, int d);

static void ir_fact_first_use(a_variable_ptr var, const char *op)
{
  ir_decl_rec *r;
  if (!IR_SCOPE_FACTS() || !ir_fact_var(var) || var->source_corresp.name == NULL) return;
  for (r = ir_decl_seen; r != NULL; r = r->prev)
    if (r->var == var) return;
  ir_line(ir_depth, ir_fmt("(decl %s %s)", op, ir_is_ref_type(var->type) ? "ref" : "val"));
  ir_ref_members_note(op, var->type, 0);
  ir_obl_live(var, op, ir_depth);
  ir_fact_open(var);
  if (ir_decl_top != NULL && ir_decl_top->var == var) ir_decl_top->lazy = ir_labels_scanned;
}

/* A local with no initializer that no stmk_decl of its block declares: the declaration in `if (long v; f() && (v = g()) != 0)`. Its
   first use may be on one path only, so it is declared where its block starts. */
static void ir_fact_block_vars(a_statement_ptr blk, int d)
{
  a_variable_ptr var;
  if (!IR_SCOPE_FACTS() || blk->variant.block.extra_info == NULL || blk->variant.block.extra_info->assoc_scope == NULL) return;
  for (var = blk->variant.block.extra_info->assoc_scope->nonstatic_variables; var != NULL; var = var->next) {
    a_statement_ptr s;
    int declared = 0;
    if (!ir_fact_var(var) || var->source_corresp.name == NULL || var->init_kind != initk_none || ir_is_ref_type(var->type)) continue;
    for (s = blk->variant.block.statements; s != NULL && !declared; s = s->next) {
      an_il_entity_list_entry_ptr entry;
      if (s->kind != stmk_decl) continue;
      for (entry = s->variant.decl.entities; entry != NULL; entry = entry->next)
        if (entry->entity.kind == iek_variable && (a_variable_ptr)entry->entity.ptr == var) declared = 1;
    }
    if (declared) continue;
    ir_depth = d;
    (void)ir_var_addr(var, var->type, 0); /* (ir_fact_first_use) */
  }
}

/* AddressSanitizer's use after scope (NFCXX_IR_SCOPES=1 without the borrow facts): a compound literal, `(int[]){...}`, lives as long as
   the block that holds it, as a local does. The front end lowers it to a compiler temporary: an unnamed lowering-generated variable
   on the variable list of the scope of the block (the one a C back end declares it in, at the top of that block). Nothing a back end
   can see tells it from the lowering's other temporaries, so each temporary of an aggregate type without a destructor whose scope
   is a block being lowered is a candidate: (decl OP temp) where it is first used (not at the top of its block, which a jump into
   the block, a case label, would skip), and (scope-end OP) where its block ends, or at a return. The facts are printed marked, as
   \006OP\002FACT\002, and ir_cl_write keeps them at the end of the function only where they are safe (see there). A jump (break,
   continue, goto) leaves the temporary open, like a lazily opened local: its scope end is the block's, so a pointer kept past
   the jump is not reported.
   With the borrow facts the storage of temporaries has facts of its own (ir_tmp_write), and only the end of the block is noted here,
   for a temporary of any aggregate type, as \010OP\002(block-end "NAME")\002: ir_tmp_write keeps those of compound literals. */
typedef struct ir_cl_frame {
  a_scope_ptr scope;
  struct ir_cl_frame *prev;
} ir_cl_frame;
static ir_cl_frame *ir_cl_frames = NULL; /* the scopes of the blocks being lowered, innermost first */

typedef struct ir_cl_rec {
  a_variable_ptr var;
  a_scope_ptr scope; /* its owner: the block whose end closes it */
  char *op;
  int open;
  struct ir_cl_rec *next; /* every candidate seen in the function, most recent first */
} ir_cl_rec;
static ir_cl_rec *ir_cl_recs = NULL;

static int ir_cl_candidate(a_variable_ptr var)
{
  a_type_ptr t = skip_typerefs(var->type);
  int is_array = t->kind == tk_array;
  if (ir_borrow) return var->lowering_generated && var->source_corresp.name == NULL && ir_fact_var(var) && ir_is_aggregate(var->type);
  if (!var->lowering_generated || !ir_fact_var(var) || var->source_corresp.name != NULL || ir_is_ref_type(var->type)) return 0;
  while (t->kind == tk_array) t = skip_typerefs(t->variant.array.element_type);
  if (t->kind == tk_struct || t->kind == tk_union || t->kind == tk_class) {
    /* C has no destructors; for C++ the front end's query takes only a class of the program (it crashes on the structs the
       lowering makes, the EH entry), so a C++ class is not a candidate */
    return C_mode();
  }
  return is_array && (t->kind == tk_integer || t->kind == tk_float || t->kind == tk_pointer);
}

/* A block with a scope of its own is entered (a block without one, the wrapper of a statement the lowering gave code to, owns no
   temporary). Returns the scope to pass to ir_cl_leave. */
static a_scope_ptr ir_cl_enter(a_scope_ptr scope)
{
  ir_cl_frame *f;
  if ((!ir_scopes && !ir_borrow) || scope == NULL) return NULL;
  f = (ir_cl_frame *)malloc(sizeof *f);
  if (f == NULL) abort();
  f->scope = scope;
  f->prev = ir_cl_frames;
  ir_cl_frames = f;
  return scope;
}

static void ir_cl_end_line(int d, ir_cl_rec *r)
{
  if (ir_borrow) {
    ir_line(d, ir_fmt("\010%s\002(block-end %s)\002", r->op, r->op + 1));
    return;
  }
  ir_line(d, ir_fmt("\006%s\002(scope-end %s)\002", r->op, r->op));
}

/* The block of scope ends: its temporaries are out of scope (marked scope-end, unless emit is 0: the block ends in a return,
   which ended them). */
static void ir_cl_leave(a_scope_ptr scope, int d, int emit)
{
  ir_cl_rec *r;
  ir_cl_frame *f;
  if (scope == NULL) return;
  for (r = ir_cl_recs; r != NULL; r = r->next) {
    if (!r->open || r->scope != scope) continue;
    if (emit) ir_cl_end_line(d, r);
    r->open = 0;
  }
  f = ir_cl_frames;
  if (f != NULL && f->scope == scope) {
    ir_cl_frames = f->prev;
    free(f);
  }
}

/* A return leaves every block: the open temporaries end (they stay open: the code after the return is still lowered). */
static void ir_cl_end_all(int d)
{
  ir_cl_rec *r;
  if (ir_borrow) return;
  for (r = ir_cl_recs; r != NULL; r = r->next)
    if (r->open) ir_cl_end_line(d, r);
}

/* The temporary var, slot op, is used: the first time, it is opened if its scope is one of the blocks being lowered. */
static void ir_cl_use(a_variable_ptr var, const char *op)
{
  ir_cl_rec *r;
  ir_cl_frame *f;
  a_variable_ptr v;
  if (!ir_scopes && !ir_borrow) return;
  for (r = ir_cl_recs; r != NULL; r = r->next)
    if (r->var == var) return;
  r = (ir_cl_rec *)malloc(sizeof *r);
  if (r == NULL) abort();
  r->var = var;
  r->scope = NULL;
  r->op = ir_dup(op);
  r->open = 0;
  r->next = ir_cl_recs;
  ir_cl_recs = r;
  if (!ir_cl_candidate(var)) return;
  for (f = ir_cl_frames; f != NULL && r->scope == NULL; f = f->prev)
    for (v = f->scope->nonstatic_variables; v != NULL; v = v->next)
      if (v == var) {
        r->scope = f->scope;
        break;
      }
  if (r->scope == NULL) return;
  r->open = 1;
  if (!ir_borrow) ir_line(ir_depth, ir_fmt("\006%s\002(decl %s temp)\002", op, op));
}

/* Forget the locals of the function (at its end). */
static void ir_fact_forget(void)
{
  ir_labels_scanned = 0;
  while (ir_cl_recs != NULL) {
    ir_cl_rec *r = ir_cl_recs;
    ir_cl_recs = r->next;
    free(r->op);
    free(r);
  }
  while (ir_cl_frames != NULL) {
    ir_cl_frame *f = ir_cl_frames;
    ir_cl_frames = f->prev;
    free(f);
  }
  while (ir_decl_seen != NULL) {
    ir_decl_rec *r = ir_decl_seen;
    ir_decl_seen = r->prev;
    free(r);
  }
}

/* The variable was declared by a stmk_decl and is still open: its facts are the declaration's, not a temporary's. */
static int ir_fact_is_open(a_variable_ptr var)
{
  ir_decl_rec *r;
  for (r = ir_decl_top; r != NULL; r = r->prev)
    if (r->var == var) return 1;
  return 0;
}

/* C++ objects with a destructor (flag only; docs/notes/pathb-borrowck.md, "C++ destructors"). A local whose
   complete-object destructor the lowering calls gets (drop-obligation "S" object $"S"), and each such call is followed by
   (drop-state "S"). The object is registered by (drop-live "S"): a declared local right after its (decl), a temporary
   right before the complete-object constructor, or the call returning a class through its first parameter, that makes
   it. Whether a slot gets a destructor call is known only at the end of the function, so the registrations are printed
   marked, as \005OP\002FACT\002, and ir_tmp_write keeps those of the slots in ir_obl. */
static char **ir_obl;  /* the slot operands, $"S", of the function's objects that a destructor call ends */
static int ir_obl_n, ir_obl_cap;

static int ir_obl_has(const char *op)
{
  int i;
  for (i = 0; i < ir_obl_n; i++)
    if (strcmp(ir_obl[i], op) == 0) return 1;
  return 0;
}

static void ir_obl_add(const char *op)
{
  if (ir_obl_has(op)) return;
  if (ir_obl_n == ir_obl_cap) {
    ir_obl_cap = ir_obl_cap == 0 ? 8 : ir_obl_cap * 2;
    ir_obl = (char **)realloc(ir_obl, (size_t)ir_obl_cap * sizeof *ir_obl);
    if (ir_obl == NULL) abort();
  }
  ir_obl[ir_obl_n++] = ir_dup(op);
}

static int ir_is_class_type(a_type_ptr t)
{
  a_type_ptr s = t == NULL ? NULL : skip_typerefs(t);
  return s != NULL && (s->kind == tk_class || s->kind == tk_struct);
}

/* The registration of local var, marked (see above), when it is an object of class type. */
static void ir_obl_live(a_variable_ptr var, const char *op, int d)
{
  if (ir_borrow && ir_is_class_type(var->type) && op[0] == '$') ir_line(d, ir_fmt("\005%s\002(drop-live %s)\002", op, op + 1));
}

/* The local whose whole object a call's first argument arg addresses (&V, V of the class arg points to), or NULL. */
static a_variable_ptr ir_obj_arg(an_expr_node_ptr arg)
{
  an_expr_node_ptr v;
  a_type_ptr pt;
  a_variable_ptr var;
  if (arg == NULL || arg->kind != enk_operation || arg->variant.operation.kind != eok_address_of) return NULL;
  v = arg->variant.operation.operands;
  if (v == NULL || v->kind != enk_variable) return NULL;
  var = v->variant.variable.ptr;
  pt = skip_typerefs(arg->type);
  if (!ir_fact_var(var) || pt->kind != tk_pointer || !ir_is_class_type(var->type)) return NULL;
  return skip_typerefs(pt->variant.pointer.type) == skip_typerefs(var->type) ? var : NULL;
}

/* The variable node of ir_obj_arg where a cast takes the const off a const temporary's address or off the temporary itself, NULL
   otherwise: the facts below, and the landing pads' calls, name the object's slot, not a register with its address. */
static an_expr_node_ptr ir_obj_arg_uncast(an_expr_node_ptr arg)
{
  an_expr_node_ptr v = arg;
  int casts = 0;
  a_type_ptr pt;
  for (; v != NULL && v->kind == enk_operation; v = v->variant.operation.operands) {
    if (v->variant.operation.kind == eok_cast || v->variant.operation.kind == eok_lvalue_cast ||
        v->variant.operation.kind == eok_lvalue_adjust) casts++;
    else if (v->variant.operation.kind != eok_address_of) return NULL;
  }
  if (casts == 0 || v == NULL || v->kind != enk_variable) return NULL;
  pt = skip_typerefs(arg->type);
  if (!ir_fact_var(v->variant.variable.ptr) || pt->kind != tk_pointer || !ir_is_class_type(v->variant.variable.ptr->type)) return NULL;
  return skip_typerefs(pt->variant.pointer.type) == skip_typerefs(v->variant.variable.ptr->type) ? v : NULL;
}

/* 1 for a call of a complete-object destructor (dtor) or constructor of the class of its first argument. */
static int ir_is_cdtor_call(an_expr_node_ptr f, int dtor)
{
  a_routine_ptr r;
  if (f == NULL || f->kind != enk_routine) return 0;
  r = f->variant.routine.ptr;
  return r->special_kind == (dtor ? sfk_destructor : sfk_constructor) && r->ctor_dtor_kind == cdk_complete;
}

/* 1 for a definition whose first parameter is the hidden result pointer (see ir_makes_first_arg for the calls). */
static int ir_makes_first_arg_def(a_type_ptr fn_type)
{
  return fn_type->variant.routine.extra_info != NULL && fn_type->variant.routine.extra_info->value_returned_as_parameter &&
         !fn_type->variant.routine.extra_info->return_value_parameter_follows_this;
}

/* 1 for a call that makes the object its first argument addresses: a complete-object constructor, or a function
   that returns a class through a first parameter (the lowering's, for a class with a non-trivial destructor). */
static int ir_makes_first_arg(an_expr_node_ptr f)
{
  a_type_ptr ft = ir_callee_fn_type(f);
  if (ir_is_cdtor_call(f, 0)) return 1;
  return ft != NULL && ft->variant.routine.extra_info != NULL && ft->variant.routine.extra_info->value_returned_as_parameter &&
         !ft->variant.routine.extra_info->return_value_parameter_follows_this;
}

/* 1 when var was declared (or declared at its first use) in the function: it is registered at its (decl). */
static int ir_fact_seen(a_variable_ptr var)
{
  ir_decl_rec *r;
  for (r = ir_decl_seen; r != NULL; r = r->prev)
    if (r->var == var) return 1;
  return 0;
}

/* (decl OP KIND) at a declaration point: KIND is ref for a reference, val for an object. */
static void ir_fact_decl(a_statement_ptr s, int d)
{
  an_il_entity_list_entry_ptr entry;
  if (!IR_SCOPE_FACTS()) return;
  for (entry = s->variant.decl.entities; entry != NULL; entry = entry->next) {
    a_variable_ptr var;
    const char *op;
    if (entry->entity.kind != iek_variable) continue;
    var = (a_variable_ptr)entry->entity.ptr;
    if (!ir_fact_var(var)) continue;
    ir_fact_open(var); /* first: naming its slot below is not a use before its declaration */
    op = ir_var_addr(var, var->type, 0).s;
    ir_line(d, ir_fmt("(decl %s %s)", op, ir_is_ref_type(var->type) ? "ref" : "val"));
    ir_ref_members_note(op, var->type, 0);
    ir_obl_live(var, op, d);
  }
}

/* (scope-end OP) for the locals opened after mark, most recent first, and forget them. A block end passes its mark;
   emit is 0 when the block ends in a return, after which the locals were closed already. */
static void ir_fact_close_to(ir_decl_rec *mark, int d, int emit)
{
  while (ir_decl_top != mark && ir_decl_top != NULL) {
    ir_decl_rec *r = ir_decl_top;
    if (emit && IR_SCOPE_FACTS()) ir_line(d, ir_fmt("(scope-end %s)", ir_var_addr(r->var, r->var->type, 0).s));
    ir_decl_top = r->prev;
    ir_decl_n--;
  }
}

/* A return leaves every open scope of the function: close all, but keep the list (the code after it is still lowered). */
static void ir_tmp_mark(int d, int entry);

static void ir_fact_close_all(int d)
{
  ir_decl_rec *r;
  if (!IR_SCOPE_FACTS()) return;
  for (r = ir_decl_top; r != NULL; r = r->prev)
    ir_line(d, ir_fmt("(scope-end %s)", ir_var_addr(r->var, r->var->type, 0).s));
  ir_cl_end_all(d);
  if (ir_borrow) ir_tmp_mark(d, 0);
}

/* The labels of a function, with the open-local count at each (flag only). A block restores the count at its end, as
   ir_fact_close_to does when lowering it. A label inside an expression (a statement expression) is not seen: its jumps
   close nothing, as before. */
/* A block the lowering made without a scope of its own (lower_il.c puts the dynamic initialization of an if or switch
   init-statement in one) leaves its locals to the enclosing block, the condition's scope: they live through the condition
   and both branches. */
static int ir_block_leaves_locals(a_statement_ptr s)
{
  return s->compiler_generated && (s->variant.block.extra_info == NULL || s->variant.block.extra_info->assoc_scope == NULL);
}

static void ir_lbl_add(void *lbl, int depth)
{
  ir_lbl_depth *r = (ir_lbl_depth *)malloc(sizeof *r);
  if (r == NULL) abort();
  r->lbl = lbl;
  r->depth = depth;
  r->next = ir_lbl_list;
  ir_lbl_list = r;
}
static void ir_lbl_free(void)
{
  while (ir_lbl_list != NULL) {
    ir_lbl_depth *r = ir_lbl_list;
    ir_lbl_list = r->next;
    free(r);
  }
}
static void ir_scan_labels(a_statement_ptr s, int *n)
{
  a_statement_ptr t;
  an_il_entity_list_entry_ptr entry;
  if (s == NULL) return;
  switch (s->kind) {
    case stmk_block: {
      int saved = *n;
      for (t = s->variant.block.statements; t != NULL; t = t->next) ir_scan_labels(t, n);
      if (!ir_block_leaves_locals(s)) *n = saved;
      return;
    }
    case stmk_decl:
      for (entry = s->variant.decl.entities; entry != NULL; entry = entry->next)
        if (entry->entity.kind == iek_variable && ir_fact_var((a_variable_ptr)entry->entity.ptr)) (*n)++;
      return;
    case stmk_label:
      ir_lbl_add((void *)s->variant.label.ptr, *n);
      return;
    case stmk_if:
    case stmk_if_consteval:
    case stmk_if_not_consteval:
      ir_scan_labels(s->variant.if_stmt.then_statement, n);
      ir_scan_labels(s->variant.if_stmt.else_statement, n);
      return;
    case stmk_while:
    case stmk_end_test_while:
      ir_scan_labels(s->variant.loop_statement, n);
      return;
    case stmk_for:
      if (s->variant.for_loop.extra_info != NULL) ir_scan_labels(s->variant.for_loop.extra_info->initialization, n);
      ir_scan_labels(s->variant.for_loop.statement, n);
      return;
    case stmk_switch:
      ir_scan_labels(s->variant.switch_stmt.body_statement, n);
      return;
    default:
      return;
  }
}

/* A jump to label lbl leaves the open locals above the label's count: (scope-end) for each, most recent first. As for a
   return, the list is kept, since the code after the jump is still lowered. */
static void ir_fact_jump(void *lbl, int d)
{
  ir_lbl_depth *l;
  ir_decl_rec *r;
  int n = 0;
  if (!IR_SCOPE_FACTS()) return;
  for (l = ir_lbl_list; l != NULL && l->lbl != lbl; l = l->next) ;
  if (l == NULL) return;
  /* The label's depth (ir_scan_labels) counts the locals that a declaration statement opens. A local opened at its first use (the
     variable of a range-based for) is not in it: counting it here closed one local too many, the last one declared, before a break
     out of a switch inside its block, and its destructor then read it after its scope ended. Such a local is left open by a jump:
     its scope ends with its block (ir_fact_close_to). */
  for (r = ir_decl_top; r != NULL; r = r->prev) if (!r->lazy) n++;
  for (r = ir_decl_top; r != NULL && n > l->depth; r = r->prev) {
    if (r->lazy) continue;
    ir_line(d, ir_fmt("(scope-end %s)", ir_var_addr(r->var, r->var->type, 0).s));
    n--;
  }
}

/* Temporaries (flag only): the lowering's own (make_local_temporary reuses one from a full expression to the next) and
   this printer's aggregate temporaries (ir_temp). No stmk_decl names them. The code of each full expression is buffered
   while the temporaries it touches are noted, then (decl OP temp) is printed before the code, so that every path through
   it starts with live storage, and (scope-end OP) after the value's last use. A temporary's storage thus ends with its
   full expression, and a pointer to it cannot outlive it unnoticed.
   Some temporaries carry a value from one statement to the next (a returned aggregate, the range and iterators of a
   range-based for, the exception-handling stack entry). Whether a temporary is one of them is known only at the end of
   the function, so the per-expression facts are printed marked, as \001OP\002FACT\002, and so are the function's exits,
   as \003, and its entry, as \004. ir_tmp_write keeps the facts of a temporary used in exactly one full expression, and
   gives every other temporary one (decl) at the entry and a (scope-end) at each exit instead. */
typedef struct ir_tmp_scope {
  char **ops;
  int n, cap;
  int active;
  ir_buf buf;
  struct ir_tmp_scope *outer;
} ir_tmp_scope;
static ir_tmp_scope *ir_tmp_cur = NULL;

/* The temporaries of the function, in first-use order, and how many full expressions use each (-1: one is used outside
   a buffered full expression, or in more than one). */
typedef struct ir_tmp_use {
  char *op;
  int uses;
  char *ref; /* the local reference that is bound to it (ir_tmp_extend), or NULL */
  int zeroed; /* its declaration zeroes it before its full expression (ir_tmp_zeroed) */
  int loop;   /* the loop that this is in (ir_loop_cur) */
  int literal; /* a compound literal whose address is stored (ir_tmp_bind): it lives as long as its block */
  int ix;      /* its place in the list */
  struct ir_tmp_use *next;
} ir_tmp_use;
static ir_tmp_use *ir_tmp_uses = NULL, **ir_tmp_uses_end = &ir_tmp_uses;

/* Hash tables by text. A large function has tens of thousands of temporaries and a body of megabytes: what ir_tmp_write and
   the functions below ask of each temporary, object or line is looked up, not searched for. */
typedef struct ir_map_ent {
  const char *key; /* not owned: it outlives the table */
  size_t n;
  void *val;
} ir_map_ent;
typedef struct ir_map {
  ir_map_ent *e;
  size_t cap, n;
} ir_map;

static ir_map_ent *ir_map_find(const ir_map *m, const char *key, size_t n)
{
  size_t h = 14695981039346656037ULL, k;
  for (k = 0; k < n; k++) h = (h ^ (unsigned char)key[k]) * 1099511628211ULL;
  for (k = h & (m->cap - 1);; k = (k + 1) & (m->cap - 1))
    if (m->e[k].key == NULL || (m->e[k].n == n && memcmp(m->e[k].key, key, n) == 0)) return &m->e[k];
}

static void *ir_map_get(const ir_map *m, const char *key, size_t n)
{
  return m->cap == 0 ? NULL : ir_map_find(m, key, n)->val;
}

/* Where KEY's value is kept, NULL until it is set. */
static void **ir_map_slot(ir_map *m, const char *key, size_t n)
{
  ir_map_ent *f;
  if (2 * (m->n + 1) > m->cap) {
    ir_map old = *m;
    size_t k;
    m->cap = old.cap == 0 ? 64 : old.cap * 2;
    m->e = (ir_map_ent *)calloc(m->cap, sizeof *m->e);
    if (m->e == NULL) abort();
    for (k = 0; k < old.cap; k++)
      if (old.e[k].key != NULL) *ir_map_find(m, old.e[k].key, old.e[k].n) = old.e[k];
    free(old.e);
  }
  f = ir_map_find(m, key, n);
  if (f->key == NULL) {
    f->key = key;
    f->n = n;
    m->n++;
  }
  return &f->val;
}

static void ir_map_free(ir_map *m)
{
  free(m->e);
  memset(m, 0, sizeof *m);
}

static ir_map ir_tmp_map;    /* the temporaries by name */
static int ir_tmp_count = 0; /* how many there are */
static int ir_tmp_odd = 0;   /* one is no slot, $"NAME": ir_tmp_named searches them all */

/* The next slot operand, $"NAME", of DATA from *P to END, at *AT and *N bytes long; 0 when there is none. Every string is
   read whole, so that a quote in one does not start another. */
static int ir_next_slot(const char *data, size_t *p, size_t end, size_t *at, size_t *n)
{
  size_t start = *p, i = start, q;
  while (i < end) {
    if (data[i] != '"') {
      i++;
      continue;
    }
    for (q = i + 1; q < end && data[q] != '"'; q++)
      if (data[q] == '\\') q++;
    if (q >= end) break;
    if (i > start && data[i - 1] == '$') {
      *at = i - 1;
      *n = q + 2 - i;
      *p = q + 1;
      return 1;
    }
    i = q + 1;
  }
  *p = end;
  return 0;
}

static ir_tmp_use *ir_tmp_use_of(const char *op)
{
  ir_tmp_use *u = (ir_tmp_use *)ir_map_get(&ir_tmp_map, op, strlen(op));
  if (u != NULL) return u;
  u = (ir_tmp_use *)malloc(sizeof *u);
  if (u == NULL) abort();
  u->op = ir_dup(op);
  u->uses = 0;
  u->ref = NULL;
  u->zeroed = 0;
  u->loop = 0;
  u->literal = 0;
  u->next = NULL;
  u->ix = ir_tmp_count++;
  if (strncmp(op, "$\"", 2) != 0) ir_tmp_odd = 1;
  *ir_map_slot(&ir_tmp_map, u->op, strlen(u->op)) = u;
  *ir_tmp_uses_end = u;
  ir_tmp_uses_end = &u->next;
  return u;
}

static void ir_tmp_zeroed(const char *op)
{
  ir_tmp_use *u;
  int marking = ir_zero_marking;
  if (!ir_borrow) return;
  u = ir_tmp_use_of(op);
  if (u->zeroed) return;
  u->zeroed = 1;
  u->loop = ir_loop_cur;
  ir_zero_marking = 0;
  ir_line(2, ir_fmt("\001%s\002(decl %s temp)\002", u->op, u->op));
  ir_zero_marking = marking;
}

static void ir_tmp_note(const char *op)
{
  int i;
  ir_tmp_scope *t = ir_tmp_cur;
  ir_tmp_use *u;
  if (!ir_borrow) return;
  u = ir_tmp_use_of(op);
  /* (what OpenMP collapses is zeroed before the loops and used inside: it is not made again in each round) */
  if (t == NULL || (u->zeroed && u->loop != ir_loop_cur)) {
    u->uses = -1;
    return;
  }
  for (i = 0; i < t->n; i++)
    if (strcmp(t->ops[i], op) == 0) return;
  u->uses = u->uses == 0 ? 1 : -1;
  if (t->n == t->cap) {
    t->cap = t->cap == 0 ? 4 : t->cap * 2;
    t->ops = (char **)realloc(t->ops, (size_t)t->cap * sizeof *t->ops);
    if (t->ops == NULL) abort();
  }
  t->ops[t->n++] = ir_dup(op);
}

/* Start buffering a full expression. Nested full expressions (in a statement expression) have their own scope. */
static void ir_tmp_begin(ir_tmp_scope *t)
{
  t->ops = NULL;
  t->n = t->cap = 0;
  t->active = ir_borrow;
  if (!t->active) return;
  t->outer = ir_tmp_cur;
  ir_tmp_cur = t;
  ir_buf_open(&t->buf);
  ir_buf_begin(&t->buf);
}

/* The full expression's code is done: print the marked (decl) facts at depth d, then the code. */
static void ir_tmp_flush(ir_tmp_scope *t, int d)
{
  int i;
  if (!t->active) return;
  ir_buf_end(&t->buf);
  ir_tmp_cur = t->outer;
  for (i = 0; i < t->n; i++)
    if (!ir_tmp_use_of(t->ops[i])->zeroed) ir_line(d, ir_fmt("\001%s\002(decl %s temp)\002", t->ops[i], t->ops[i]));
  ir_buf_write(&t->buf, nf_out);
  ir_buf_close(&t->buf);
}

/* The value of the full expression has been used: end the temporaries, most recent first (marked). */
static void ir_tmp_end(ir_tmp_scope *t, int d)
{
  int i;
  if (!t->active) return;
  for (i = t->n - 1; i >= 0; i--) {
    ir_line(d, ir_fmt("\001%s\002(scope-end %s)\002", t->ops[i], t->ops[i]));
    free(t->ops[i]);
  }
  free(t->ops);
  t->active = 0;
}

/* A function exit (\003) or the entry (\004), resolved by ir_tmp_write. */
static void ir_tmp_mark(int d, int entry)
{
  if (ir_borrow) ir_line(d, entry ? "\004" : "\003");
}

static int ir_line_mentions(const char *data, size_t p, size_t eol, const char *op)
{
  size_t n = strlen(op), k;
  for (k = p; k + n <= eol; k++)
    if (memcmp(data + k, op, n) == 0) return 1;
  return 0;
}

/* The definition of a pointer register before P, (let REG (ptr ...) ...), or NULL. */
static char *ir_tmp_let(const char *data, size_t len, size_t p, const char *reg)
{
  char *let = ir_fmt("(let %s (ptr ", reg);
  size_t n = strlen(let), k, eol;
  for (k = p; k > 0; k--)
    if (data[k] == '(' && strncmp(data + k, let, n) == 0) break;
  if (k == 0) return NULL;
  for (eol = k; eol < len && data[eol] != '\n';) eol++;
  return ir_fmt("%.*s", (int)(eol - k), data + k);
}

/* A call of std::initializer_list's constructor on an array: (eval (call void &"_ZNSt16initializer_listI...EC1EPK..." LIST ARRAY LENGTH)) */
static int ir_tmp_ilist(const char *data, size_t p, size_t eol)
{
  return eol - p >= 44 && strncmp(data + p, "(eval (call void &\"_ZNSt16initializer_listI", 43) == 0 && ir_line_mentions(data, p, eol, "EC1EPK");
}

/* The end of ARRAY in such a line, which is before the length, "(const unsigned_long N)". */
static size_t ir_tmp_ilist_end(const char *data, size_t p, size_t eol)
{
  while (eol > p && data[eol - 1] != '(') eol--;
  return eol > p + 2 ? eol - 2 : p;
}

/* The lowering splits one C++ full expression into statements linked by pointer temporaries: `return {j + 1, gt};` stores the
   address of the materialized `j + 1` in a pointer temporary, in a full expression of its own, and passes the pointer to the
   constructor in the next. The C++ temporary lives to the end of the whole full expression, so a temporary whose address is
   stored in a temporary kept for the function (uses -1) is kept for the function too (to a fixed point).
   So is the array behind an initializer_list that is kept (`for (int x : {n, 4})`), or copied to one that is (the argument of
   `std::vector<int> v{n, 4};`). */
static void ir_tmp_widen(const char *data, size_t len)
{
  int changed = 1;
  while (changed) {
    size_t i = 0;
    changed = 0;
    while (i < len) {
      size_t eol = i, p, e, vb, db;
      int ilist;
      while (eol < len && data[eol] != '\n') eol++;
      p = i;
      while (p < eol && data[p] == ' ') p++;
      i = eol + 1;
      /* (store (ptr ...) DEST VALUE): VALUE and DEST are the last two tokens */
      ilist = ir_tmp_ilist(data, p, eol);
      if (ilist) {
        e = ir_tmp_ilist_end(data, p, eol);
      } else if (eol - p > 9 && strncmp(data + p, "(copy 16 ", 9) == 0) { /* (copy 16 DEST LIST 8): a list that is passed on */
        e = eol;
        while (e > p && data[e - 1] != ' ') e--;
        e--;
      } else {
        if (eol - p < 12 || strncmp(data + p, "(store (ptr ", 12) != 0 || data[eol - 1] != ')') continue;
        e = eol - 1;
      }
      vb = e;
      while (vb > p && data[vb - 1] != ' ') vb--;
      if (vb <= p + 1) continue;
      db = vb - 1;
      while (db > p && data[db - 1] != ' ') db--;
      {
        ir_tmp_use *val = NULL, *dst = NULL, *u;
        char *value = ir_fmt("%.*s", (int)(e - vb), data + vb), *def;
        int casts = 0;
        while (value[0] == '%' && casts++ < 4 && (def = ir_tmp_let(data, len, p, value)) != NULL && strstr(def, ") (bitcast (ptr ") != NULL) {
          char *at = strrchr(def, ' ') + 1;
          value = ir_fmt("%.*s", (int)strcspn(at, ")"), at);
        }
        for (u = ir_tmp_uses; u != NULL; u = u->next) {
          size_t n = strlen(u->op);
          if (strcmp(value, u->op) == 0) val = u;
          if (n == vb - 1 - db && strncmp(data + db, u->op, n) == 0) dst = u;
        }
        if (val != NULL && dst != NULL && dst->uses == -1 && val->uses != -1) {
          val->uses = -1;
          changed = 1;
        }
      }
    }
  }
}

/* The temporary whose address, or that of a member of it, VALUE is (a temporary or a register set before P), or NULL. *LITERAL is
   cleared when it is not the address of a compound literal as it is (ir_tmp_extend). */
static ir_tmp_use *ir_tmp_named(const char *data, size_t len, size_t p, const char *value, int *literal)
{
  ir_tmp_use *u, *val = NULL;
  char *def;
  int casts = 0;
  size_t k;
  if (value[0] != '%') return (ir_tmp_use *)ir_map_get(&ir_tmp_map, value, strlen(value));
  def = ir_tmp_let(data, len, p, value); /* the register's definition, which comes before */
  /* a cast of a cast: `const int *p = (int[]){1, 2};` */
  while (def != NULL && casts++ < 4 && strstr(def, ") (bitcast (ptr ") != NULL && strrchr(def, '%') != NULL && strrchr(def, '%') > strstr(def, "(bitcast"))
    def = ir_tmp_let(data, len, p, ir_fmt("%.*s", (int)strcspn(strrchr(def, '%'), " )"), strrchr(def, '%')));
  if (def == NULL) return NULL;
  k = strlen(def);
  if (!ir_line_mentions(def, 0, k, ") (bitcast (ptr ") && !ir_line_mentions(def, 0, k, ") (offset $\"")) return NULL;
  if (ir_line_mentions(def, 0, k, ") (bitcast (ptr (const ") || !ir_line_mentions(def, 0, k, ") (bitcast (ptr ")) *literal = 0;
  if (ir_tmp_odd) {
    for (u = ir_tmp_uses; u != NULL; u = u->next)
      if (ir_line_mentions(def, 0, k, ir_fmt(" %s)", u->op)) || ir_line_mentions(def, 0, k, ir_fmt("(offset %s ", u->op))) val = u;
  } else { /* the last in the list of those that DEF names, as ` OP)` or `(offset OP ` */
    size_t q = 0, at, n;
    while (ir_next_slot(def, &q, k, &at, &n)) {
      if (at + n >= k) continue;
      if (!(def[at + n] == ')' && at > 0 && def[at - 1] == ' ') &&
          !(def[at + n] == ' ' && at >= 8 && strncmp(def + at - 8, "(offset ", 8) == 0))
        continue;
      u = (ir_tmp_use *)ir_map_get(&ir_tmp_map, def + at, n);
      if (u != NULL && (val == NULL || u->ix > val->ix)) val = u;
    }
  }
  return val;
}

/* Whether the temporary in slot OP is an array. */
static int ir_cl_is_array(const char *op)
{
  ir_cl_rec *r;
  for (r = ir_cl_recs; r != NULL; r = r->next)
    if (strcmp(r->op, op) == 0) return skip_typerefs(r->var->type)->kind == tk_array;
  return 0;
}

/* The slots that the function body declares: (decl OP val) and (decl OP ref). */
static ir_map ir_decls_val, ir_decls_ref;

static void ir_body_decls(const char *data, size_t len)
{
  const char *p = data, *end = data + len;
  while (p < end && (p = (const char *)memchr(p, '(', (size_t)(end - p))) != NULL) {
    if (end - p > 8 && strncmp(p, "(decl $\"", 8) == 0) {
      size_t q = (size_t)(p - data) + 6, at, n;
      if (ir_next_slot(data, &q, len, &at, &n) && len - at - n >= 5) {
        if (strncmp(data + at + n, " val)", 5) == 0) *ir_map_slot(&ir_decls_val, data + at, n) = (void *)data;
        if (strncmp(data + at + n, " ref)", 5) == 0) *ir_map_slot(&ir_decls_ref, data + at, n) = (void *)data;
      }
    }
    p++;
  }
}

/* Bind the temporary that VALUE names to the scope of DEST, if DEST extends it. */
static void ir_tmp_bind(const char *data, size_t len, size_t p, const char *value, const char *dest, unsigned long long off, int literal, int ilist)
{
  ir_ref_member *m;
  ir_tmp_use *val = ir_tmp_named(data, len, p, value, &literal);
  int bound;
  if (val == NULL || val->uses != 1 || val->ref != NULL) return;
  if (literal && !ilist) val->literal = 1;
  bound = (literal || ilist) && ir_map_get(&ir_decls_val, dest, strlen(dest)) != NULL;
  for (m = ir_ref_members; m != NULL && !bound; m = m->next) bound = m->off == off && strcmp(m->op, dest) == 0;
  if (bound || (off == 0 && ir_map_get(&ir_decls_ref, dest, strlen(dest)) != NULL)) val->ref = ir_dup(dest);
}

/* `const int &i = n + 1;`: the temporary lives as long as the reference bound to it. Its address, or that of a member of it, is
   stored in the slot of a reference ((decl DEST ref)) as it is, not as the result of a call or of a load; the store is
     (store (ptr T) DEST TMP), or the same with a register, (let %N (ptr T) (bitcast (ptr T) TMP)) or (offset TMP OFF), before it.
   The scope of such a temporary of one full expression ends where the reference's does (ir_tmp_write). So does that of one bound to
   a reference member of a local class object: a store in this function that sets such a member is aggregate initialization's,
   `W w{n + 1};` (a constructor's is in the constructor, and extends nothing).
   A pointer is not enough: what it is set to dies with the full expression (`const char *p = string("x").c_str();`). The exception is a
   GNU compound literal, `int *p = (int[]){1, 2};`, to which this compiler gives the lifetime of its block (as in C, and as the
   AddressSanitizer facts above have it). It is told by its address, a pointer to non-const that is stored as it is: C++ takes the
   address of no other temporary, and the array behind a std::initializer_list is const. `c ? (int[]){n, 1} : (int[]){2, n}` stores a
   register that each arm sets, (let %N (ptr T) (null (ptr T))) and (set %N VALUE): each is such a value.
   The array behind a std::initializer_list lives as long as the list that is made of it: a call of the list's constructor on a
   declared local, or on a reference member of one. `l = {n, 2};` makes a temporary list, and extends nothing. */
static void ir_tmp_extend(const char *data, size_t len)
{
  size_t i = 0;
  while (i < len) {
    size_t eol = i, p, vb, db, k;
    char *dest, *value, *def = NULL;
    unsigned long long off = 0;
    int literal, ilist;
    while (eol < len && data[eol] != '\n') eol++;
    p = i;
    while (p < eol && data[p] == ' ') p++;
    i = eol + 1;
    ilist = ir_tmp_ilist(data, p, eol);
    if (!ilist && (eol - p < 12 || strncmp(data + p, "(store (ptr ", 12) != 0)) continue;
    /* (closing parentheses of the block around the statement may follow it) */
    while (eol > p && data[eol - 1] == ')') eol--;
    if (ilist) { /* ... LIST ARRAY (const unsigned_long N): what is before the length */
      eol = ir_tmp_ilist_end(data, p, eol);
      if (eol == p) continue;
    }
    vb = eol;
    while (vb > p && data[vb - 1] != ' ') vb--;
    if (vb <= p + 1) continue;
    db = vb - 1;
    while (db > p && data[db - 1] != ' ') db--;
    if (!ilist && (data[db] == '@' || data[db] == '%')) {
      /* a compound literal's address in a global, a member or behind a pointer (`s.p = (int[]){n, 2};`): it lives on in its block, but
         no declaration in this function says for how long, so the storage ends with the function, and the literal with its block. */
      int whole = 1;
      ir_tmp_use *val = ir_tmp_named(data, len, p, ir_fmt("%.*s", (int)(eol - vb), data + vb), &whole);
      if (val != NULL && whole && val->uses == 1 && val->ref == NULL && ir_cl_is_array(val->op)) {
        val->uses = -1;
        val->literal = 1;
        continue;
      }
    }
    if (data[db] != '$' && data[db] != '%') continue;
    dest = ir_fmt("%.*s", (int)(vb - 1 - db), data + db);
    value = ir_fmt("%.*s", (int)(eol - vb), data + vb);
    literal = value[0] == '%' || strncmp(data + p + 12, "(const ", 7) != 0; /* (a register's own type decides, below) */
    if (dest[0] == '%') { /* a member: (let %N (ptr T) (offset $"w" 8)) */
      char *at;
      def = ir_tmp_let(data, len, p, dest);
      at = def == NULL ? NULL : strstr(def, ") (offset $\"");
      if (at == NULL || strchr(at + 11, ' ') == NULL) continue;
      off = strtoull(strchr(at + 11, ' '), NULL, 10);
      dest = ir_fmt("%.*s", (int)(strchr(at + 11, ' ') - (at + 10)), at + 10);
      literal = 0;
    }
    def = value[0] == '%' ? ir_tmp_let(data, len, p, value) : NULL;
    if (def != NULL && strstr(def, ") (null (ptr ") != NULL) { /* a conditional: what each arm sets */
      char *set = ir_fmt("(set %s ", value);
      size_t n = strlen(set);
      for (k = 0; k + n < p; k++)
        if (data[k] == '(' && strncmp(data + k, set, n) == 0)
          ir_tmp_bind(data, len, k, ir_fmt("%.*s", (int)strcspn(data + k + n, " )\n"), data + k + n), dest, off, literal, ilist);
      continue;
    }
    ir_tmp_bind(data, len, p, value, dest, off, literal, ilist);
  }
}

/* Write the function body text with its temporary facts resolved (above), and forget the function's temporaries. Text
   that followed a dropped line on the same line (a closing parenthesis) is kept, joined to the line before. */
static void ir_tmp_widen(const char *data, size_t len);

/* An object no call registers (a temporary whose constructor makes no code: the empty allocator() of a default argument,
   `const _Alloc& __a = _Alloc()`) is registered before its first use after each of its destructions, in the order of the
   text: at its first use, and again in each loop iteration that destroys it. The landing pads only destroy objects that
   are live, so a use there registers nothing; they follow the body, and the scan stops at the first. The zeroing of a
   declared temporary (ir_decl_zero, lines marked \007) is not a use: EDG zero-initializes a temporary whose
   initializer is all zero (`std::vector<int64_t>{}`) at the declaration, before the full expression, and calls no
   constructor; a conditional temporary of ?: is destroyed only under its guard flag, so registering it at the zeroing
   would leave it live on the path that never made it (a missing-drop that is not one). It is registered at the first
   real use, in the arm that makes it. */
typedef struct ir_reg_at {
  size_t at;
  const char *op;
  int j; /* the object's place in ir_obl */
} ir_reg_at;

/* The destination slots of the whole-object copies of a constant image, `(copy N $"S" @...)`, in the text: spans of it, found in
   one pass (a function of a megabyte has thousands of objects). */
typedef struct ir_image_dest { const char *op; size_t n; } ir_image_dest;

static ir_image_dest *ir_image_copies(const char *data, size_t len, int *count)
{
  ir_image_dest *out = NULL;
  int n = 0, cap = 0;
  size_t i = 0;
  while (i < len) {
    const char *nl = (const char *)memchr(data + i, '\n', len - i);
    size_t eol = nl != NULL ? (size_t)(nl - data) : len, p = i;
    while (p < eol && data[p] == ' ') p++;
    if (eol - p > 6 && strncmp(data + p, "(copy ", 6) == 0) {
      const char *to = (const char *)memchr(data + p + 6, ' ', eol - p - 6);
      const char *end = to != NULL && to + 1 < data + eol && to[1] == '$' ? (const char *)memchr(to + 1, ' ', (size_t)(data + eol - to - 1)) : NULL;
      if (end != NULL && end + 1 < data + eol && end[1] == '@') {
        if (n == cap) {
          cap = cap == 0 ? 4 : cap * 2;
          out = (ir_image_dest *)realloc(out, (size_t)cap * sizeof *out);
          if (out == NULL) abort();
        }
        out[n].op = to + 1;
        out[n].n = (size_t)(end - to - 1);
        n++;
      }
    }
    i = eol + 1;
  }
  *count = n;
  return out;
}

typedef struct ir_reg_obl {
  const char *op;
  int j, image, live;
  size_t dropped; /* 1 + where the last line that destroys it starts */
} ir_reg_obl;

static int ir_reg_cmp(const void *a, const void *b)
{
  const ir_reg_at *x = (const ir_reg_at *)a, *y = (const ir_reg_at *)b;
  if (x->at != y->at) return x->at < y->at ? -1 : 1;
  return x->j < y->j ? -1 : x->j > y->j;
}

/* The registrations, in the order of the text and, within a line, of the objects. */
static ir_reg_at *ir_implicit_regs(const char *data, size_t len, int *count)
{
  ir_reg_at *regs = NULL;
  ir_reg_obl *obls;
  ir_map by_slot = {0}, by_name = {0}, marked = {0}, copied = {0};
  int n = 0, cap = 0, j, nimages = 0, k;
  ir_image_dest *images;
  const char *m, *end = data + len;
  size_t i = 0;
  *count = 0;
  if (!ir_borrow || ir_obl_n == 0) return NULL;
  images = ir_image_copies(data, len, &nimages);
  for (k = 0; k < nimages; k++) *ir_map_slot(&copied, images[k].op, images[k].n) = (void *)data;
  for (m = data; m < end && (m = (const char *)memchr(m, '\005', (size_t)(end - m))) != NULL; m++) { /* \005OP\002 */
    const char *stop = (const char *)memchr(m + 1, '\002', (size_t)(end - m - 1));
    if (stop != NULL) *ir_map_slot(&marked, m + 1, (size_t)(stop - m - 1)) = (void *)data;
  }
  obls = (ir_reg_obl *)calloc((size_t)ir_obl_n, sizeof *obls);
  if (obls == NULL) abort();
  for (j = 0; j < ir_obl_n; j++) {
    const char *op = ir_obl[j];
    size_t ol = strlen(op);
    ir_reg_obl *o = &obls[j];
    o->op = op;
    o->j = j;
    if (ir_map_get(&marked, op, ol) != NULL) { /* registered by a constructor call or a declaration */
      /* ... but `c ? T{} : f()` can make a temporary by a copy of a constant image too */
      o->image = ir_map_get(&copied, op, ol) != NULL;
      if (!o->image || ir_map_get(&ir_decls_val, op, ol) != NULL) continue;
    }
    *ir_map_slot(&by_slot, op, ol) = o;
    *ir_map_slot(&by_name, op + 1, ol - 1) = o;
  }
  while (i < len) {
    const char *nl = (const char *)memchr(data + i, '\n', len - i);
    size_t eol = nl != NULL ? (size_t)(nl - data) : len, p = i, q, at, sn;
    int uses;
    ir_reg_obl *o;
    while (p < eol && data[p] == ' ') p++;
    if (eol - p >= 8 && strncmp(data + p, "(eh-pad ", 8) == 0) break;
    for (q = p; q + 13 <= eol; q++) { /* (drop-state "NAME") */
      size_t e;
      if (data[q] != '(' || strncmp(data + q, "(drop-state \"", 13) != 0) continue;
      for (e = q + 13; e < eol && data[e] != '"'; e++)
        if (data[e] == '\\') e++;
      if (e + 1 >= eol || data[e + 1] != ')') continue;
      o = (ir_reg_obl *)ir_map_get(&by_name, data + q + 12, e + 1 - (q + 12));
      if (o != NULL) {
        o->live = 0;
        o->dropped = i + 1;
      }
    }
    uses = p < eol && data[p] != '\001' && data[p] != '\003' && data[p] != '\004' && data[p] != '\007' && data[p] != '\010' &&
           strncmp(data + p, "(decl ", 6) != 0 && strncmp(data + p, "(scope-end ", 11) != 0;
    q = p;
    while (uses && ir_next_slot(data, &q, eol, &at, &sn)) {
      o = (ir_reg_obl *)ir_map_get(&by_slot, data + at, sn);
      if (o == NULL || o->dropped == i + 1) continue;
      if (o->image) { /* at each copy of the image to it */
        const char *to = strncmp(data + p, "(copy ", 6) == 0 ? (const char *)memchr(data + p + 6, ' ', eol - p - 6) : NULL;
        if (to == NULL || to + 1 != data + at || (size_t)(data + eol - to) < sn + 4 || strncmp(to + 1 + sn, " @", 2) != 0) continue;
      } else if (o->live) {
        continue;
      }
      if (n == cap) {
        cap = cap == 0 ? 4 : cap * 2;
        regs = (ir_reg_at *)realloc(regs, (size_t)cap * sizeof *regs);
        if (regs == NULL) abort();
      }
      regs[n].at = i;
      regs[n].op = o->op;
      regs[n].j = o->j;
      n++;
      o->live = o->image ? 0 : 1;
    }
    i = eol + 1;
  }
  if (n > 1) qsort(regs, (size_t)n, sizeof *regs, ir_reg_cmp);
  ir_map_free(&by_slot);
  ir_map_free(&by_name);
  ir_map_free(&marked);
  ir_map_free(&copied);
  free(obls);
  free(images);
  *count = n;
  return regs;
}

static void ir_tmp_write(const char *data, size_t len, FILE *out)
{
  size_t i = 0;
  ir_tmp_use *u, *v;
  int nregs, r = 0, k;
  ir_reg_at *regs;
  ir_tmp_use **kept = NULL, **bound = NULL; /* those of more than one full expression, and those that a reference extends */
  int nkept = 0, nbound = 0, seen = -1;
  ir_map obls = {0};
  ir_tmp_widen(data, len);
  ir_body_decls(data, len);
  ir_tmp_extend(data, len);
  regs = ir_implicit_regs(data, len, &nregs);
  for (k = 0; k < ir_obl_n; k++) *ir_map_slot(&obls, ir_obl[k], strlen(ir_obl[k])) = (void *)data;
  while (i < len) {
    size_t eol = i, p, rest;
    while (eol < len && data[eol] != '\n') eol++;
    p = i;
    while (r < nregs && regs[r].at < i) r++;
    for (; r < nregs && regs[r].at == i; r++) {
      size_t sp;
      fputc('\n', out);
      for (sp = i; sp < len && data[sp] == ' '; sp++) fputc(' ', out);
      fprintf(out, "(drop-live %s)", regs[r].op + 1);
    }
    /* (a (block-end) can name a temporary that nothing noted, which the list then gains) */
    if (seen != ir_tmp_count) {
      seen = ir_tmp_count;
      kept = (ir_tmp_use **)realloc(kept, (size_t)(seen + 1) * sizeof *kept);
      bound = (ir_tmp_use **)realloc(bound, (size_t)(seen + 1) * sizeof *bound);
      if (kept == NULL || bound == NULL) abort();
      nkept = nbound = 0;
      for (u = ir_tmp_uses; u != NULL; u = u->next) {
        if (u->uses != 1) kept[nkept++] = u;
        else if (u->ref != NULL) bound[nbound++] = u;
      }
    }
    while (p < eol && data[p] == ' ') p++;
    if (p < eol && data[p] == '\001') {
      size_t op = p + 1, fact, end;
      fact = op;
      while (fact < eol && data[fact] != '\002') fact++;
      end = fact + 1;
      while (end < eol && data[end] != '\002') end++;
      u = ir_tmp_use_of(ir_fmt("%.*s", (int)(fact - op), data + op));
      if (u->uses == 1 && !(u->ref != NULL && data[fact + 2] == 's')) { /* (an extended one's (scope-end) is the reference's) */
        fputc('\n', out);
        fwrite(data + i, 1, p - i, out);
        fwrite(data + fact + 1, 1, end - fact - 1, out);
      }
      rest = end + 1;
    } else if (p < eol && data[p] == '\010') { /* the end of a temporary's block (ir_cl_end_line) */
      size_t op = p + 1, fact, end;
      fact = op;
      while (fact < eol && data[fact] != '\002') fact++;
      end = fact + 1;
      while (end < eol && data[end] != '\002') end++;
      u = ir_tmp_use_of(ir_fmt("%.*s", (int)(fact - op), data + op));
      if (u->uses != 0 && u->literal) {
        fputc('\n', out);
        fwrite(data + i, 1, p - i, out);
        fwrite(data + fact + 1, 1, end - fact - 1, out);
      }
      rest = end + 1;
    } else if (p < eol && data[p] == '\005') {
      /* a C++ object's registration: kept when a destructor call ends the object */
      size_t op = p + 1, fact, end;
      fact = op;
      while (fact < eol && data[fact] != '\002') fact++;
      end = fact + 1;
      while (end < eol && data[end] != '\002') end++;
      if (ir_map_get(&obls, data + op, fact - op) != NULL) {
        fputc('\n', out);
        fwrite(data + i, 1, p - i, out);
        fwrite(data + fact + 1, 1, end - fact - 1, out);
      }
      rest = end + 1;
    } else if (p < eol && (data[p] == '\003' || data[p] == '\004')) {
      int entry = data[p] == '\004';
      /* the exit ends them most recent first */
      for (k = 0; k < nkept; k++) {
        u = kept[entry ? k : nkept - 1 - k];
        fputc('\n', out);
        fwrite(data + i, 1, p - i, out);
        fputs(ir_fmt(entry ? "(decl %s temp)" : "(scope-end %s)", u->op), out);
      }
      rest = p + 1;
    } else if (p < eol && data[p] == '\007') { /* a declaration's zeroing: the line itself */
      if (i > 0) fputc('\n', out);
      fwrite(data + i, 1, p - i, out);
      fwrite(data + p + 1, 1, eol - p - 1, out);
      i = eol + 1;
      continue;
    } else {
      if (i > 0) fputc('\n', out);
      if (eol - p >= 12 && strncmp(data + p, "(scope-end $", 12) == 0) {
        /* the reference's scope ends: the temporary's before it, on lines of their own */
        for (k = 0; k < nbound; k++)
          if (u = bound[k], ir_line_mentions(data, p, eol, ir_fmt("(scope-end %s)", u->ref))) {
            fwrite(data + i, 1, p - i, out);
            fprintf(out, "(scope-end %s)\n", u->op);
          }
      }
      fwrite(data + i, 1, eol - i, out);
      i = eol + 1;
      continue;
    }
    fwrite(data + rest, 1, eol - rest, out);
    i = eol + 1;
  }
  if (len > 0 && data[len - 1] == '\n') fputc('\n', out);
  free(kept);
  free(bound);
  ir_map_free(&obls);
  ir_map_free(&ir_decls_val);
  ir_map_free(&ir_decls_ref);
  ir_map_free(&ir_tmp_map);
  ir_tmp_count = ir_tmp_odd = 0;
  for (u = ir_tmp_uses; u != NULL; u = v) {
    v = u->next;
    free(u->op);
    free(u->ref);
    free(u);
  }
  ir_tmp_uses = NULL;
  ir_tmp_uses_end = &ir_tmp_uses;
  while (ir_ref_members != NULL) {
    ir_ref_member *m = ir_ref_members;
    ir_ref_members = m->next;
    free(m->op);
    free(m);
  }
  free(regs);
}

/* The function body with the marked temporary facts of ir_cl_use resolved (NFCXX_IR_SCOPES=1 without the borrow facts). A
   temporary's facts are kept only when
   - its slot is named on no line before its decl or after its last scope-end;
   - the lines from its decl to its last use are straight-line code (a store, a load, a call, a block, the facts): no branch, loop,
     label, jump or return between, so every path that reaches a use passed the decl (a decl that only some paths pass would leave
     the slot poisoned on the others, after the block ran before);
   - the function has no exception-handling frame (the front end's EH entry and its jump buffer are temporaries too, and the
     runtime reads them while a callee unwinds).
   Text after a dropped fact on its line (closing parentheses) is joined to the line before. */
typedef struct ir_cl_op {
  char *op;
  size_t len;
  long first, last, lastuse;
  int bad;
} ir_cl_op;

static int ir_cl_straight(const char *l, size_t n)
{
  static const char *const ok[] = {"(let ", "(store ", "(copy ", "(zero-fill ", "(eval ", "(nonnull ", "(bounds ", "(loc ", "(block", "(decl ", "(scope-end ",
                                   "(bfstore ", "(volatile-store ", "(volatile-copy "};
  static const char *const branch[] = {"(and ", "(or ", "(if ", "(set ", "(call-indirect-eh", "(label", "(goto", "(loop", "(switch", "(return"};
  size_t i, k;
  int good = 0;
  while (n > 0 && *l == ' ') {
    l++;
    n--;
  }
  if (n == 0) return 1;
  if (*l == ')') return 1; /* only closing parentheses */
  for (i = 0; i < sizeof ok / sizeof *ok; i++) {
    size_t m = strlen(ok[i]);
    if (n >= m && memcmp(l, ok[i], m) == 0) good = 1;
  }
  if (!good) return 0;
  for (i = 0; i < sizeof branch / sizeof *branch; i++) {
    size_t m = strlen(branch[i]);
    for (k = 0; k + m <= n; k++)
      if (memcmp(l + k, branch[i], m) == 0) return 0;
  }
  return 1;
}

static void ir_cl_write(const char *data, size_t len, FILE *out)
{
  ir_cl_op *ops = NULL;
  size_t *ls = NULL;
  long nlines = 0, line;
  int nops = 0, capops = 0, i, eh = 0;
  size_t p = 0, cap = 0;
  if (len == 0 || memchr(data, '\006', len) == NULL) {
    fwrite(data, 1, len, out);
    return;
  }
  for (p = 0; p + 21 <= len; p++)
    if (data[p] == '_' && memcmp(data + p, "__curr_eh_stack_entry", 21) == 0) {
      eh = 1;
      break;
    }
  /* the start of each line (a line ends at '\n'; the one after the last has no text) */
  for (p = 0; p <= len;) {
    size_t eol = p;
    if ((size_t)nlines == cap) {
      cap = cap == 0 ? 256 : cap * 2;
      ls = (size_t *)realloc(ls, cap * sizeof *ls);
      if (ls == NULL) abort();
    }
    ls[nlines++] = p;
    while (eol < len && data[eol] != '\n') eol++;
    p = eol + 1;
  }
#define IR_CL_EOL(L) ((size_t)(L) + 1 < (size_t)nlines ? ls[(L) + 1] - 1 : len)
  /* the operands of the marked facts, and the lines they are on */
  for (line = 0; line < nlines; line++) {
    size_t q = ls[line], eol = IR_CL_EOL(line);
    while (q < eol && data[q] == ' ') q++;
    if (q < eol && data[q] == '\006') {
      size_t e = q + 1;
      while (e < eol && data[e] != '\002') e++;
      for (i = 0; i < nops; i++)
        if (ops[i].len == e - q - 1 && memcmp(ops[i].op, data + q + 1, e - q - 1) == 0) break;
      if (i == nops) {
        if (nops == capops) {
          capops = capops == 0 ? 8 : capops * 2;
          ops = (ir_cl_op *)realloc(ops, (size_t)capops * sizeof *ops);
          if (ops == NULL) abort();
        }
        ops[nops].op = (char *)malloc(e - q);
        if (ops[nops].op == NULL) abort();
        memcpy(ops[nops].op, data + q + 1, e - q - 1);
        ops[nops].len = e - q - 1;
        ops[nops].first = line;
        ops[nops].lastuse = -1;
        ops[nops].bad = eh;
        nops++;
      }
      ops[i].last = line;
    }
  }
  /* the other lines that name the slot: inside the range, and the last of them */
  for (line = 0; line < nlines; line++) {
    size_t q = ls[line], eol = IR_CL_EOL(line), k;
    while (q < eol && data[q] == ' ') q++;
    if (q < eol && data[q] == '\006') continue;
    for (i = 0; i < nops; i++) {
      int hit = 0;
      for (k = ls[line]; k + ops[i].len <= eol; k++)
        if (memcmp(data + k, ops[i].op, ops[i].len) == 0) {
          hit = 1;
          break;
        }
      if (!hit) continue;
      if (line < ops[i].first || line > ops[i].last) ops[i].bad = 1;
      else if (line > ops[i].lastuse) ops[i].lastuse = line;
    }
  }
  /* straight-line from the decl to the last use */
  for (i = 0; i < nops; i++) {
    for (line = ops[i].first + 1; !ops[i].bad && line < ops[i].lastuse; line++)
      if (!ir_cl_straight(data + ls[line], IR_CL_EOL(line) - ls[line])) ops[i].bad = 1;
  }
  /* write */
  for (line = 0; line < nlines; line++) {
    size_t p0 = ls[line], eol = IR_CL_EOL(line), q = p0, rest, fact, end;
    while (q < eol && data[q] == ' ') q++;
    if (q < eol && data[q] == '\006') {
      int keep = 0;
      fact = q + 1;
      while (fact < eol && data[fact] != '\002') fact++;
      for (i = 0; i < nops; i++)
        if (ops[i].len == fact - q - 1 && memcmp(ops[i].op, data + q + 1, fact - q - 1) == 0) keep = !ops[i].bad;
      end = fact + 1;
      while (end < eol && data[end] != '\002') end++;
      if (keep) {
        if (line > 0) fputc('\n', out);
        fwrite(data + p0, 1, q - p0, out);
        fwrite(data + fact + 1, 1, end - fact - 1, out);
      }
      rest = end + 1;
      if (rest < eol) fwrite(data + rest, 1, eol - rest, out);
    } else {
      if (line > 0) fputc('\n', out);
      fwrite(data + p0, 1, eol - p0, out);
    }
  }
#undef IR_CL_EOL
  for (i = 0; i < nops; i++) free(ops[i].op);
  free(ops);
  free(ls);
}

/* Marker for a node that is not lowered. The value of the marker has the type t (void: a statement). */
static ir_val ir_gap(a_type_ptr t, const char *what, int cls, int kind)
{
  ir_note(cls, kind, 0);
  if (t == NULL || ir_is_void(t)) {
    ir_emit(ir_fmt("(unsupported %s)", what));
    return ir_mk_void();
  }
  return ir_mk_value(ir_let(ir_valtext(t), ir_fmt("(unsupported %s)", what)), t);
}

/* ================================================================ variable-length arrays and bit-fields */

static void ir_stmt(a_statement_ptr s, int d);
static void ir_stmt_init(a_statement_ptr s, int d);
static int ir_ends_in_return(a_statement_ptr body);
static ir_val ir_rval(an_expr_node_ptr e);

/* OpenMP (nfcxx_omp.h): an expression node that stands for a value computed before, or for an object at another address */
static int ir_omp_nsub, ir_omp_nobj;
static int ir_omp_sub_of(an_expr_node_ptr e, int addr, ir_val *v);

/* The function scope being lowered (its vla_dimensions list finds the dimension variable of a VLA type). */
static a_scope_ptr ir_cur_scope;

/* 1 when the array type t, or an array it is made of, has a run-time bound. */
static int ir_type_is_variable(a_type_ptr t)
{
  a_type_ptr s = skip_typerefs(t);
  while (s->kind == tk_array) {
    if (s->variant.array.is_vla || s->variant.array.is_variable_size_array) return 1;
    s = skip_typerefs(s->variant.array.element_type);
  }
  return 0;
}

/* The a_vla_dimension of a VLA array type (the original one for a compiler-generated copy), or NULL. */
static a_vla_dimension_ptr ir_find_vla_dim(a_type_ptr s)
{
  a_vla_dimension_ptr d;
  if (ir_cur_scope == NULL) return NULL;
  for (d = ir_cur_scope->vla_dimensions; d != NULL; d = d->next) {
    if (d->type == s) return d->original_dimension != NULL ? d->original_dimension : d;
  }
  return NULL;
}

/* Operand (a register or a constant) of type unsigned_long holding sizeof(t). A VLA type computes
   count * sizeof(element) from the dimension variables that the stmk_set_vla_size statements set. */
static char *ir_size_operand(a_type_ptr t)
{
  a_type_ptr s = skip_typerefs(t);
  char *esz, *cnt;
  if (!ir_type_is_variable(t)) return ir_fmt("(const unsigned_long %llu)", ir_size_of(t));
  esz = ir_size_operand(s->variant.array.element_type);
  if (s->variant.array.is_vla) {
#if LOWER_VARIABLE_LENGTH_ARRAYS
    /* The front end lowers VLA types (setup-pathb.sh sets the macro), so none reaches the IR. */
    ir_note(2, enk_sizeof, 0);
    return ir_let("unsigned_long", "(unsupported vla-dimension)");
#else
    a_vla_dimension_ptr d = ir_find_vla_dim(s);
    ir_val dv;
    if (d == NULL || d->dimension_variable == NULL) {
      ir_note(2, enk_sizeof, 0);
      return ir_let("unsigned_long", "(unsupported vla-dimension)");
    }
    dv = ir_load(ir_var_addr(d->dimension_variable, d->dimension_variable->type, 0));
    cnt = ir_let("unsigned_long", ir_fmt("(iconv unsigned_long %s)", dv.s));
#endif
  } else if (!s->variant.array.is_variable_size_array) {
    cnt = ir_fmt("(const unsigned_long %llu)", (unsigned long long)s->variant.array.variant.number_of_elements);
  } else {
    ir_note(2, enk_sizeof, 0);
    return ir_let("unsigned_long", "(unsupported vla-bound)");
  }
  return ir_let("unsigned_long", ir_fmt("(wmul unsigned_long %s %s)", cnt, esz));
}

/* The SIZE field of index and pdiff: a number, or a register when the element type is a VLA type. */
static char *ir_size_text(a_type_ptr t)
{
  if (ir_is_void(t) || skip_typerefs(t)->kind == tk_routine) return ir_dup("1");      /* GNU arithmetic on such pointers */
  if (!ir_type_is_variable(t)) return ir_fmt("%llu", ir_size_of(t));
  return ir_size_operand(t);
}

/* The slot that holds the address of a VLA variable's storage (see vlaalloc). Created on first use. */
static const char *ir_vla_slot(a_variable_ptr var)
{
  const void *key = (const char *)var + 1; /* a key of its own: the variable itself may be bound elsewhere */
  int fresh = ir_tab_find(&ir_slots, key) == NULL;
  const char *op = ir_tab_get(&ir_slots, key, ir_name_or(var->source_corresp.name, "vla"), "$");
  if (fresh) {
    ir_buf_begin(&ir_slot_buf);
    fprintf(nf_out, "\n  (slot %s (ptr ", op + 1);
    nf_put_type(var->type);
    fputs(") 8 8)", nf_out);
    ir_buf_end(&ir_slot_buf);
  }
  return op;
}

/* The address of a VLA's storage: loaded from its slot. */
static ir_val ir_vla_addr(a_variable_ptr var, a_type_ptr t, int vol)
{
  const char *slot = ir_vla_slot(var);
  char *pt = ir_ptext(t);
  return ir_mk_addr(ir_let(pt, ir_fmt("(load %s %s)", pt, slot)), t, vol);
}

/* stmk_vla_decl of a VLA variable: allocate count * sizeof(base element) bytes of dynamic stack storage.
   The count is the variable that EDG's lowering assigned just before this statement. */
static void ir_vla_alloc(a_variable_ptr var)
{
  a_variable_ptr cv = var->vla_element_count_variable;
  a_type_ptr base = skip_typerefs(var->type);
  const char *slot;
  ir_val c;
  char *n, *b;
  if (cv == NULL) {
    ir_note(1, stmk_vla_decl, 0);
    ir_emit("(unsupported stmt vla_decl)");
    return;
  }
  while (base->kind == tk_array) base = skip_typerefs(base->variant.array.element_type);
  slot = ir_vla_slot(var);
  c = ir_load(ir_var_addr(cv, cv->type, 0));
  n = ir_let("unsigned_long", ir_fmt("(iconv unsigned_long %s)", c.s));
  b = ir_let("unsigned_long", ir_fmt("(wmul unsigned_long %s (const unsigned_long %llu))", n, ir_size_of(base)));
  ir_emit(ir_fmt("(vlaalloc %s %s)", slot, b));
  ir_note(1, stmk_vla_decl, 1);
}

/* Storage unit of the bit-field f inside a parent object of parent_size bytes. The unit is the declared type's
   size when the field fits in the aligned unit of that size inside the parent (the usual case), else the smallest
   power of two (1, 2, 4, 8 bytes) at an aligned or end-of-parent position that holds the field. 0: no unit. */
static int ir_bf_layout(a_field_ptr f, unsigned long long parent_size, unsigned long long *uoff, unsigned *unit, unsigned *boff)
{
  unsigned long long start = (unsigned long long)f->offset * 8ULL + (unsigned long long)f->offset_bit_remainder;
  unsigned long long w = (unsigned long long)f->bit_size;
  unsigned long long cand[5], u, base;
  int n = 0, i;
  if (w == 0 || w > 64) return 0;
  cand[n++] = ir_size_of(f->type);
  cand[n++] = 1;
  cand[n++] = 2;
  cand[n++] = 4;
  cand[n++] = 8;
  for (i = 0; i < n; i++) {
    u = cand[i];
    if ((u != 1 && u != 2 && u != 4 && u != 8) || u * 8 < w) continue;
    base = start / (8 * u) * u;
    if (start + w > (base + u) * 8 || base + u > parent_size) {
      if (parent_size < u) continue;
      base = parent_size - u; /* slide the window to the end of the parent */
      if (base * 8 > start || start + w > (base + u) * 8) continue;
    }
    *uoff = base;
    *unit = (unsigned)u;
    *boff = (unsigned)(start - base * 8);
    return 1;
  }
  return 0;
}

/* The IR type text of a bit-field value: t's own text, or its counterpart of the other signedness when the field
   differs (an enumeration whose bit-field is unsigned is printed as int). NULL when there is no such type. */
static char *ir_bf_type(a_type_ptr t, int want_signed)
{
  char *txt = ir_valtext(t);
  const char *base = txt;
  if (!ir_is_integer(t) || ir_is_bool(t)) return want_signed ? NULL : txt;
  if (ir_is_signed(t) == want_signed) return txt;
  if (strncmp(base, "unsigned_", 9) == 0) base += 9;
  else if (strncmp(base, "signed_", 7) == 0) base += 7;
  if (!want_signed) return ir_fmt("unsigned_%s", base);
  return strcmp(base, "char") == 0 ? ir_dup("signed_char") : ir_dup(base);
}

/* Lvalue of the bit-field f of the object at base (type parent), declared type t. */
static ir_val ir_bf_lval(const char *base, a_field_ptr f, a_type_ptr parent, a_type_ptr t, int vol)
{
  unsigned long long uoff = 0;
  unsigned unit = 0, boff = 0;
  ir_val a;
  char *bty;
  if (ir_is_i128(t)) {
    /* A 128-bit field (docs/notes/pathb-int128.md): the bits are read and written by helpers, from the object at base.
       bf_unit 16 marks it; bf_boff is the bit offset from base. */
    a = ir_mk_addr((char *)base, t, vol);
    a.bf_unit = 16;
    a.bf_boff = (unsigned)((unsigned long long)f->offset * 8ULL + (unsigned long long)f->offset_bit_remainder);
    a.bf_width = (unsigned)f->bit_size;
    a.bf_sign = f->bit_field_is_signed != 0;
    return a;
  }
  bty = ir_bf_type(t, f->bit_field_is_signed != 0);
  if (bty == NULL || !ir_bf_layout(f, ir_size_of(parent), &uoff, &unit, &boff)) {
    /* EDG truncates a width larger than the declared type (with a warning), so only a 128-bit declared type
       (unsigned __int128 f : 100) can be wider than 64 bits; the emitter has no 128-bit type either way. */
    ir_val v = ir_gap(t, f->bit_size > 64 ? "bit-field-wider-than-64-bits" : "bit-field-layout", 0, (int)eok_dot_field);
    return ir_mk_addr(v.s, t, vol);
  }
  a = ir_unaligned(ir_subobject(base, uoff, t, vol), ir_align_of(parent), uoff, unit);
  a.bf_unit = unit;
  a.bf_boff = boff;
  a.bf_width = (unsigned)f->bit_size;
  a.bf_ty = bty;
  return a;
}

/* Store val into the lvalue lhs: a plain store, or a read-modify-write of the bit-field's storage unit. */
static void ir_store_lv(ir_val lhs, const char *val)
{
  if (lhs.bf_unit != 0 && ir_is_i128(lhs.t)) {
    ir_i128_call("bfset", ir_fmt("%s (const unsigned_long %u) (const int %u) %s", lhs.s, lhs.bf_boff, lhs.bf_width, val));
    return;
  }
  if (lhs.bf_unit != 0 && ir_bf_split(lhs)) {
    ir_bf_store(lhs, val);
    return;
  }
  if (lhs.bf_unit != 0) {
    ir_emit(ir_fmt("(bfstore%s %s %u %s %u %u %s)", lhs.vol ? ".v" : "", lhs.bf_ty, lhs.bf_unit, lhs.s,
                   lhs.bf_boff, lhs.bf_width, val));
    return;
  }
  ir_store(lhs.t, lhs.s, val, lhs.vol);
}

/* The value of an assignment-like expression on the lvalue lhs whose new value is nv: a bit-field stores only
   its low bits (and sign-extends on reading), so a used result is read back. */
static ir_val ir_assign_result(an_expr_node_ptr e, ir_val lhs, ir_val nv)
{
  if (lhs.bf_unit != 0 && !e->result_is_not_used) return ir_load(lhs);
  return nv;
}

/* GNU statement expression ({ ... }): the statements run inline, and the value is that of the last one when
   it is an expression statement (otherwise the expression is void). */
static ir_val ir_stmt_expr(an_expr_node_ptr e)
{
  a_statement_ptr blk = e->variant.statement, s, res = NULL;
  int d = ir_depth;
  ir_val v = ir_mk_void();
  ir_decl_rec *mark = ir_decl_top;
  int cu_mark = ir_cu_n;
  a_scope_ptr cl_scope = NULL;
  ir_note(2, enk_statement, 1);
  if (blk == NULL) return v;
  if (blk->kind != stmk_block) {
    ir_stmt(blk, d);
    ir_depth = d;
    return v;
  }
  if (blk->variant.block.extra_info != NULL) cl_scope = ir_cl_enter(blk->variant.block.extra_info->assoc_scope);
  ir_nest_block(blk, d);
  /* The statement that produces the value: normally the last one. A class result that IL lowering copies out of the
     block with a copy constructor is a nested statement expression in an ordinary expression statement, followed by
     the destructor calls of the block's locals, so the value statement is then the last class-typed one. */
  for (s = blk->variant.block.statements; s != NULL; s = s->next) {
    if ((s->kind == stmk_stmt_expr_result || s->kind == stmk_expr) && s->expr != NULL && !ir_is_void(s->expr->type) &&
        (s->next == NULL || (ir_is_aggregate(e->type) && s->expr->kind == enk_statement))) {
      res = s;
    }
  }
  for (s = blk->variant.block.statements; s != NULL; s = s->next) {
    if (s == res) {
      ir_note(1, (int)s->kind, 1);
      ir_depth = d;
      v = ir_rval(s->expr);
    } else {
      ir_stmt(s, d);
    }
    ir_cu_after(s);
  }
  ir_cu_close(cu_mark, d, !ir_ends_in_return(blk));
  /* A class value is a place, the block's local itself (`({ P q; q; })`), which is copied after this: for the borrow checker the
     block's locals then end with the enclosing block. */
  if (!ir_borrow || v.s == NULL || !ir_is_aggregate(e->type)) ir_fact_close_to(mark, d, !ir_ends_in_return(blk));
  ir_cl_leave(cl_scope, d, !ir_borrow && !ir_ends_in_return(blk));
  ir_depth = d;
  if (v.s == NULL && !ir_is_void(e->type)) return ir_gap(e->type, "statement-expression-value", 2, (int)enk_statement);
  return v;
}

/* ================================================================ constants */

/* The 16 bytes of a long double constant: EDG keeps the value in the host's format (the x87 extended format, little
   endian, in the low 10 bytes); the rest is zero. */
static void ir_x87_bytes(a_constant_ptr c, unsigned long long *lo, unsigned long long *hi)
{
  unsigned char b[16];
  unsigned long long w[2];
  memset(b, 0, sizeof b);
  /* a _Float128 constant is EDG's __float128 host value: the 16 bytes of the IEEE binary128 format. A long double is the
     80-bit x87 value in the low 10 bytes, or binary128 where the target's is (targ_ldbl_mant_dig: Linux aarch64) */
  memcpy(b, c->variant.float_value.bytes, ir_is_f128(c->type) || targ_ldbl_mant_dig == 113 ? 16 : 10);
  memcpy(w, b, sizeof w);
  if (IR_A64_ABI && targ_ldbl_mant_dig == 64 && !ir_is_f128(c->type)) {
    /* x87 -> binary128: the same sign and exponent (bias 16383), the explicit integer bit dropped, and the 63-bit fraction
       placed in the 112-bit one (the bits above the 15 that go to the high word shift down by 15) */
    unsigned long long frac = w[0] & 0x7FFFFFFFFFFFFFFFULL;
    unsigned long long se = w[1] & 0xFFFF;
    w[0] = (frac & 0x7FFF) << 49;
    w[1] = (se << 48) | (frac >> 15);
  }
  *lo = w[0];
  *hi = w[1];
}

/* A long double constant: a temporary object that two 64-bit stores fill. */
static ir_val ir_x87_const(a_constant_ptr c, a_type_ptr t)
{
  unsigned long long lo, hi;
  ir_val tmp = ir_temp(t);
  ir_val up = ir_subobject(tmp.s, 8, targ_sizeof_long == 8 ? ir_i64_type(1) : integer_type(ik_unsigned_long_long), 0);
  ir_x87_bytes(c, &lo, &hi);
  ir_emit(ir_fmt("(store %s %s (const %s %llu))", ir_u64(), tmp.s, ir_u64(), lo));
  ir_emit(ir_fmt("(store %s %s (const %s %llu))", ir_u64(), up.s, ir_u64(), hi));
  return ir_mk_value(tmp.s, t);
}

/* A scalar constant operand of type t. */
/* GNU label addresses (docs/notes/pathb-computed-goto.md). `&&label` is not a code address: QBE has no label values, so the
   address of a label is a small nonzero integer, its id, typed as the pointer. `goto *p` is then a switch over the ids of the
   function's address-taken labels, each case a plain goto (ir_assigned_goto). Ids are module-wide and stable, so a static table
   of `&&label` is data of integers, and an id survives being stored, copied and compared like any pointer. */
static void **ir_lad_tab;
static int ir_lad_n, ir_lad_cap;
static int ir_label_id(void *lbl)
{
  int i;
  for (i = 0; i < ir_lad_n; i++)
    if (ir_lad_tab[i] == lbl) return i + 1;
  if (ir_lad_n == ir_lad_cap) {
    ir_lad_cap = ir_lad_cap == 0 ? 64 : ir_lad_cap * 2;
    ir_lad_tab = (void **)realloc(ir_lad_tab, (size_t)ir_lad_cap * sizeof *ir_lad_tab);
    if (ir_lad_tab == NULL) abort();
  }
  ir_lad_tab[ir_lad_n++] = lbl;
  return ir_lad_n;
}

/* A NaN is written NaN, which is the positive quiet one without a payload. The integer type and the bits of any other (signaling_NaN(),
   nan("5"), its negation), NULL if it is that one, no NaN or of a type of another size than theirs and _Float16's. */
static const char *ir_nan_bits(a_constant_ptr c, a_type_ptr t, unsigned long long *bits)
{
  unsigned long long size, exp, quiet;
  if (c->kind != ck_float || ir_is_fobj(t) || ir_is_fobj(c->type) || skip_typerefs(t)->kind != tk_float) return NULL;
  size = ir_size_of(t);
  if (size != ir_size_of(c->type) || (size != 2 && size != 4 && size != 8)) return NULL;
  *bits = 0;
  memcpy(bits, c->variant.float_value.bytes, (size_t)size);
  exp = size == 8 ? 0x7ff0000000000000ULL : 0x7f800000ULL;
  quiet = size == 8 ? 0x7ff8000000000000ULL : 0x7fc00000ULL;
  if (size == 2) {
    if (ir_is_bf16(t)) {   /* (the front end keeps it as a float) */
      memcpy(bits, c->variant.float_value.bytes, 4);
      *bits >>= 16;
    }
    exp = ir_is_bf16(t) ? 0x7f80 : 0x7c00;
    quiet = ir_is_bf16(t) ? 0x7fc0 : 0x7e00;
    return (*bits & exp) != exp || (*bits & 0x7fff) == exp || *bits == quiet ? NULL : "unsigned_short";
  }
  if ((*bits & exp) != exp) return NULL;
  if ((*bits & (size == 8 ? 0x7fffffffffffffffULL : 0x7fffffffULL)) == exp || *bits == quiet) return NULL;   /* an infinity, or that NaN */
  return size == 8 ? "unsigned_long" : "unsigned_int";
}

static ir_val ir_const_value(a_constant_ptr c, a_type_ptr t)
{
  /* An integer constant of pointer type is a null pointer only when it is zero: (void *) 0x1000 is an address. */
  if (c->kind == ck_integer && ir_is_pointer(t) && strcmp(ir_capture_constant(c), "0") == 0) return ir_mk_value(ir_zero(t), t);
  return ir_mk_value(ir_fmt("(const %s %s)", ir_valtext(t), ir_capture_constant(c)), t);
}

/* Static storage for a string literal, emitted on first use. */
static const char *ir_string_data(a_constant_ptr c)
{
  int fresh = ir_tab_find(&ir_mod, c) == NULL;
  const char *op = ir_tab_get(&ir_mod, c, "const", "@");
  if (fresh) {
    ir_buf_begin(&ir_out_data);
    fprintf(nf_out, "(data %s ", op + 1);
    nf_put_type(c->type);
    fputc(' ', nf_out);
    nf_put_constant(c);
    fputs(")\n", nf_out);
    ir_buf_end(&ir_out_data);
  }
  return op;
}

/* The address of an object of static storage in the code of a function: its own, or where an OpenMP construct has a copy of it
   (`&g[2]` is a constant of the front end's, which names the object). */
static const char *ir_static_op(a_variable_ptr v)
{
  const char *op = ir_tab_find(&ir_slots, v);
  return op != NULL ? op : ir_global_op(v);
}

/* An address constant of type t. */
static ir_val ir_address_const(a_constant_ptr c, a_type_ptr t)
{
  const char *base = NULL;
  unsigned long long off = (unsigned long long)c->variant.address.offset;
  if (c->variant.address.kind == abk_label && off == 0) { /* &&label: its id (ir_label_id) */
    ir_note(3, ck_address, 1);
    return ir_mk_value(ir_fmt("(const %s %d)", ir_valtext(t), ir_label_id((void *)c->variant.address.variant.label)), t);
  }
  switch (c->variant.address.kind) {
    case abk_routine: {
      /* The function's address, plus a byte offset when it has one (`(char *)f + 64`, a bound on a code address). */
      const char *why = NULL, *sym;
      ir_val nested;
      if (off == 0 && ir_nest_address(c->variant.address.variant.routine, t, &nested)) return nested;
      sym = ir_rout_addr(c->variant.address.variant.routine, &why);
      if (sym == NULL) return ir_gap(t, why, 3, ck_address);
      ir_note(3, ck_address, 1);
      base = ir_fmt("&\"%s\"", sym);
      break;
    }
    case abk_variable:
      base = ir_static_op(c->variant.address.variant.variable);
      break;
    case abk_constant:
      if (c->variant.address.variant.constant->kind == ck_string) {
        base = ir_string_data(c->variant.address.variant.constant);
      }
      break;
    default:
      break;
  }
  if (base == NULL) {
    return ir_gap(t, ir_fmt("op-address %d", (int)c->variant.address.kind), 3, ck_address);
  }
  ir_note(3, ck_address, 1);
  if (off == 0) return ir_mk_value((char *)base, t);
  return ir_mk_value(ir_let(ir_valtext(t), ir_fmt("(offset %s %llu)", base, off)), t);
}

static ir_val ir_i128_const(a_constant_ptr c, a_type_ptr t);
static void ir_gi_items(unsigned long long off, a_constant_ptr c, a_type_ptr t);
static void ir_init_constant(ir_val dst, a_constant_ptr c, a_type_ptr t);

/* A constant of type t (an expression constant or an initializer element). */
static ir_val ir_constant(a_constant_ptr c, a_type_ptr t)
{
  switch (c->kind) {
    case ck_integer:
      if (ir_is_fobj(t)) return ir_gap(t, "integer constant of a floating object type", 3, ck_integer);
      ir_note(3, ck_integer, 1);
      if (ir_is_i128(t)) return ir_i128_const(c, t);
      return ir_const_value(c, t);
    case ck_float:
      if (ir_is_fobj(t)) {
        if (ir_is_f128(t) != ir_is_f128(c->type) || !ir_is_fobj(c->type)) return ir_gap(t, "floating constant of another floating type", 3, ck_float);
        ir_note(3, ck_float, 1);
        return ir_x87_const(c, t);
      }
      ir_note(3, ck_float, 1);
      {
        unsigned long long bits;
        const char *as = ir_nan_bits(c, t, &bits);
        if (as != NULL) {
          ir_val tmp = ir_temp(t);
          ir_emit(ir_fmt("(store %s %s (const %s %llu))", as, tmp.s, as, bits));
          return ir_mk_value(ir_let(ir_valtext(t), ir_fmt("(load %s %s)", ir_valtext(t), tmp.s)), t);
        }
      }
      return ir_const_value(c, t);
    case ck_address:
      return ir_address_const(c, t);
    case ck_string:
      ir_note(3, ck_string, 1);
      return ir_mk_addr((char *)ir_string_data(c), t, 0);
    case ck_void: /* `(void)0` as a constant expression: no value */
      ir_note(3, ck_void, 1);
      return ir_mk_void();
    case ck_reflection:
      /* a std::meta::info value at run time (-freflection: a constexpr local of it, or an object holding one such as
         std::meta::access_context): consteval-only, so it has no run-time meaning; a null pointer, as EDG's lowering makes it
         (its type is lowered to void *; lower_init.c) */
      ir_note(3, ck_reflection, 1);
      return ir_mk_value(ir_zero(t), t);
    case ck_aggregate:
      /* An aggregate-valued constant (`({ struct E c = {}; c; })`, folded by the front end): an object of its type, set by
         the same member-wise store as an initializer; the value is its address. */
      if (ir_is_aggregate(t)) {
        ir_val tmp = ir_temp(t);
        ir_init_constant(tmp, c, t);
        return tmp;
      }
      /* fall through */
    default:
      return ir_gap(t, ir_fmt("const %s", nfcxx_ck_name(c->kind) != NULL ? nfcxx_ck_name(c->kind) : "?"), 3,
                    (int)c->kind);
  }
}

/* ================================================================ expressions */

static an_expr_node_ptr ir_operand(an_expr_node_ptr e, int i)
{
  an_expr_node_ptr p = e->variant.operation.operands;
  while (p != NULL && i > 0) {
    p = p->next;
    i--;
  }
  return p;
}

static ir_val ir_rval(an_expr_node_ptr e);
static ir_val ir_lval(an_expr_node_ptr e);
static ir_val ir_rval_op(an_expr_node_ptr e);
static ir_val ir_vec_builtin_op(an_expr_node_ptr e);
static ir_val ir_vaarg_aggregate(an_expr_node_ptr e, const char *ap);
/* arm64 Linux: the parameter of a variadic function with a long double in its signature that holds the address of the va_list its entry
   thunk made (ir_function); NULL elsewhere. */
static char *ir_va_init = NULL;
#if defined(__aarch64__) && defined(__linux__)
static ir_val ir_vaarg_aggregate_a64(an_expr_node_ptr e, const char *ap);
#endif
#if defined(__aarch64__) && defined(__APPLE__)
static ir_val ir_vaarg_aggregate_apple(an_expr_node_ptr e, const char *ap);
#endif
static ir_val ir_lval_op(an_expr_node_ptr e);
static ir_val ir_roof(an_expr_node_ptr e);

/* Set by the address-of operator while it lowers its operand when that is `p->field` or `*p`: the address of a
   member or of an object through a pointer reads no memory, so a null p is not a trap. EDG lowers the conversion of
   a pointer to a derived class to a pointer to its base as `&p->__b_N`, and that has to give a null base pointer
   for a null p (std::map's node pointers are null all the time). ir_lval_op reads and clears it on entry, so the
   operands of the operand are checked as usual. */
static int ir_addr_only;

static char *ir_valist_addr(an_expr_node_ptr n);

/* Is N a `p->field` or `*p` operation, possibly under lvalue adjustments (a qualifier change: the address is the operand's)
   and members of it (`(*p).a.b`)? Then the address of N reads no memory. EDG lowers the conversion to a base two or more
   levels up, whose intermediate bases are at offset 0, as `&(*(Mid *)p).__b_Base`: a member of `*p`, not `p->field`. */
static int ir_is_ptr_member_lval(an_expr_node_ptr n)
{
  while (n != NULL && n->kind == enk_operation &&
         (n->variant.operation.kind == eok_lvalue_adjust || n->variant.operation.kind == eok_dot_field)) {
    n = ir_operand(n, 0);
  }
  return n != NULL && n->kind == enk_operation &&
         (n->variant.operation.kind == eok_points_to_field || n->variant.operation.kind == eok_indirect);
}

/* Pointer that may be null: emit (nonnull P) unless the operand is known to be an address. */
static void ir_nonnull(an_expr_node_ptr src, ir_val p)
{
  if (src != NULL && src->kind == enk_operation &&
      (src->variant.operation.kind == eok_array_to_pointer || src->variant.operation.kind == eok_address_of)) {
    return;
  }
  ir_emit(ir_fmt("(nonnull %s)", p.s));
}

#if BUILTIN_FUNCTIONS_ENABLED
/* The operand a GNU __builtin_choose_expr(COND, A, B) selects: the node keeps its three operands, and the front end has
   decided which one is evaluated (the other is not, and keeps no side effect). NULL when the list is short. */
static an_expr_node_ptr ir_choose_operand(an_expr_node_ptr e)
{
  an_expr_node_ptr c = e->variant.builtin_choose_expr.operands;
  if (c == NULL || c->next == NULL) return NULL;
  return e->variant.builtin_choose_expr.choose_first ? c->next : c->next->next;
}
#endif

#include "nfcxx_ir_eh.h"

static ir_val ir_rval(an_expr_node_ptr e)
{
  ir_val sub;
  if (e == NULL) return ir_mk_void();
  if (ir_omp_nsub + ir_omp_nobj != 0 && ir_omp_sub_of(e, 0, &sub)) return sub;
  switch (e->kind) {
#if BUILTIN_FUNCTIONS_ENABLED
    case enk_builtin_choose_expr: {
      an_expr_node_ptr pick = ir_choose_operand(e);
      if (pick == NULL) return ir_gap(e->type, "node builtin_choose_expr", 2, (int)e->kind);
      ir_note(2, enk_builtin_choose_expr, 1);
      return ir_rval(pick);
    }
#endif
    case enk_constant:
      ir_note(2, enk_constant, 1);
      return ir_constant(e->variant.constant.ptr, e->type);
    case enk_routine:
      {
        const char *why = NULL, *sym;
        ir_val nested;
        if (ir_nest_address(e->variant.routine.ptr, e->type, &nested)) return nested;
        sym = ir_rout_addr(e->variant.routine.ptr, &why);
        if (sym == NULL) return ir_gap(e->type, why, 2, (int)enk_routine);
        ir_note(2, enk_routine, 1);
        return ir_mk_value(ir_fmt("&\"%s\"", sym), e->type);
      }
    case enk_variable:
      if (ir_var_is_reg(e->variant.variable.ptr)) {
        a_variable_ptr rv = e->variant.variable.ptr;
        if (!ir_var_is_sp(rv) || ir_size_of(e->type) != 8 || (!ir_is_integer(e->type) && !ir_is_pointer(e->type)))
          return ir_gap(e->type, "global register variable", 2, (int)enk_variable);
        ir_note(2, enk_variable, 1);
        return ir_mk_value(ir_let(ir_valtext(e->type), "(sp)"), e->type);
      }
      ir_note(2, enk_variable, 1);
      return ir_load(ir_lval(e));
    case enk_object_lifetime:
      ir_note(2, enk_object_lifetime, 1);
      return ir_rval(e->variant.object_lifetime.expr);
    case enk_statement:
      return ir_stmt_expr(e);
    case enk_sizeof: {
      /* sizeof is folded to a constant except for a variable-length array (a type or an expression of VLA type). */
      a_type_ptr st = e->variant.sizeof_info.is_type ? e->variant.sizeof_info.variant.type
                                                     : e->variant.sizeof_info.variant.expr->type;
      char *sz;
      if (st == NULL) return ir_gap(e->type, "sizeof", 2, (int)enk_sizeof);
      if (!ir_type_is_variable(st)) {
        ir_note(2, enk_sizeof, 1);
        return ir_mk_value(ir_fmt("(const %s %llu)", ir_valtext(e->type), ir_size_of(st)), e->type);
      }
      sz = ir_size_operand(st);
      ir_note(2, enk_sizeof, 1);
      if (ir_is_integer(e->type) && ir_size_of(e->type) == 8 && !ir_is_signed(e->type)) return ir_mk_value(sz, e->type);
      return ir_mk_value(ir_let(ir_valtext(e->type), ir_fmt("(iconv %s %s)", ir_valtext(e->type), sz)), e->type);
    }
    case enk_operation:
      return ir_rval_op(e);
    case enk_builtin_operation:
      return ir_vec_builtin_op(e);
    case enk_result_of_overriding_function:
      return ir_roof(e);
#if IR_EH_TABLES
    case enk_lowered_eh_construct:
      return ir_eh_construct(e);
    case enk_throw:
      return ir_eh_throw(e);
#endif
    default:
      return ir_gap(e->type, ir_fmt("node %s", nfcxx_enk_name((an_expr_node_kind)e->kind) != NULL ? nfcxx_enk_name((an_expr_node_kind)e->kind) : "?"),
                    2, (int)e->kind);
  }
}

/* The operand of an aggregate eok_lvalue_adjust, as the adjusted type T. The address is the operand's. When only the
   qualifiers change, so is the type. When the class changes (`k(d)` for `int k(B)` and a variable d of a class derived
   from B, whose B is at offset 0 and as large as the whole object: the front end adjusts the lvalue instead of casting
   to the base), the object named is the T at that address: a by-value argument is then a T, copied and classified
   for the call as the parameter is. Typed as the operand it was passed as the derived class, which the ABI may pass
   in other registers than the base (struct B : A { float f; } with a double in A, and D : B { int y; } in B's tail
   padding: the second eightbyte is SSE for B and INTEGER for D). */
static ir_val ir_adjusted_agg(ir_val base, a_type_ptr t)
{
  if (base.s == NULL || base.t == NULL || t == NULL || base.bf_unit != 0) return base;
  if (skip_typerefs(base.t) == skip_typerefs(t)) return base;
  base.t = t; /* (the operand keeps its IR pointer type, base.ty: a use as another pointer type is cast where it is used, as before) */
  return base;
}

/* The address of an lvalue (or of an aggregate value). */
static ir_val ir_lval(an_expr_node_ptr e)
{
  ir_val sub;
  if (e == NULL) return ir_mk_void();
  if (ir_omp_nsub + ir_omp_nobj != 0 && ir_omp_sub_of(e, 1, &sub)) return sub;
  if (e->kind == enk_variable && ir_var_is_reg(e->variant.variable.ptr))
    return ir_gap(e->type, "address of a global register variable", 2, (int)enk_variable); /* no storage: asm operands use ir_asm_out_lval */
  if (e->kind == enk_variable) {
    ir_note(2, enk_variable, 1);
    return ir_var_addr(e->variant.variable.ptr, e->type,
                       ir_is_volatile(e->type) || ir_is_volatile(e->variant.variable.ptr->type));
  }
  if (e->kind == enk_object_lifetime) return ir_lval(e->variant.object_lifetime.expr);
  if (e->kind == enk_operation) return ir_lval_op(e);
#if BUILTIN_FUNCTIONS_ENABLED
  if (e->kind == enk_builtin_choose_expr) { /* `pick(1) = 40`: the chosen operand keeps its lvalue-ness */
    an_expr_node_ptr pick = ir_choose_operand(e);
    if (pick != NULL) {
      ir_note(2, enk_builtin_choose_expr, 1);
      return ir_lval(pick);
    }
  }
#endif
  if (e->kind == enk_routine) {
    /* A function designator (the operand of & outside a constant expression, for example `throw &f`): its address. */
    ir_note(2, enk_routine, 1);
    ir_proof_record_rout(e->variant.routine.ptr);
    return ir_mk_addr(ir_fmt("&\"%s\"", ir_name_or(ir_rout_sym(e->variant.routine.ptr), "fn")), e->type, 0);
  }
  if (ir_is_memval(e->type)) return ir_rval(e);
  return ir_gap(e->type, "lvalue", 2, (int)e->kind);
}

/* ---- __int128 and unsigned __int128: operations are calls of the helpers in be/nfcxx_ldrt.c
   (docs/notes/pathb-int128.md). A value is the address of a 16-byte object, as for a long double. ---- */

/* (eval (call void &"__nfcxx_i128_NAME" ARGS)): a helper that writes its result through its first argument. */
static void ir_i128_call(const char *name, const char *args)
{
  ir_emit(ir_fmt("(eval (call void &\"__nfcxx_i128_%s\" %s))", name, args));
}

/* (call RTY &"__nfcxx_i128_NAME" ARGS): a helper that returns a scalar. */
static char *ir_i128_ret(const char *rty, const char *name, const char *args)
{
  return ir_let(rty, ir_fmt("(call %s &\"__nfcxx_i128_%s\" %s)", rty, name, args));
}

/* The 128-bit value lo + hi * 2^64 of type t in a fresh object: two 64-bit stores, as for a long double constant. */
static ir_val ir_i128_lit(a_type_ptr t, unsigned long long lo, unsigned long long hi)
{
  ir_val tmp = ir_temp(t);
  ir_val up = ir_subobject(tmp.s, 8, ir_i64_type(1), 0);
  ir_emit(ir_fmt("(store unsigned_long %s (const unsigned_long %llu))", tmp.s, lo));
  ir_emit(ir_fmt("(store unsigned_long %s (const unsigned_long %llu))", up.s, hi));
  return ir_mk_value(tmp.s, t);
}

/* The two 64-bit halves of an integer constant. EDG prints the value in decimal, or in hex ("0x..." for some values), with
   a '-' for a negative one. The value is accumulated in four 32-bit limbs (least significant first), so no 128-bit host
   type is needed. */
static void ir_i128_parts(a_constant_ptr c, unsigned long long *lo, unsigned long long *hi)
{
  const char *s = ir_capture_constant(c);
  unsigned long long limb[4] = { 0, 0, 0, 0 };
  int neg = 0, i, base = 10;
  if (*s == '-') {
    neg = 1;
    s++;
  }
  if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    base = 16;
    s += 2;
  }
  for (;; s++) {
    unsigned long long carry;
    if (*s >= '0' && *s <= '9') carry = (unsigned long long)(*s - '0');
    else if (base == 16 && *s >= 'a' && *s <= 'f') carry = (unsigned long long)(*s - 'a' + 10);
    else if (base == 16 && *s >= 'A' && *s <= 'F') carry = (unsigned long long)(*s - 'A' + 10);
    else break;
    for (i = 0; i < 4; i++) {
      unsigned long long t = limb[i] * (unsigned long long)base + carry;
      limb[i] = t & 0xffffffffULL;
      carry = t >> 32;
    }
  }
  if (neg) { /* two's complement: invert and add one */
    unsigned long long carry = 1;
    for (i = 0; i < 4; i++) {
      unsigned long long t = (~limb[i] & 0xffffffffULL) + carry;
      limb[i] = t & 0xffffffffULL;
      carry = t >> 32;
    }
  }
  *lo = limb[0] | (limb[1] << 32);
  *hi = limb[2] | (limb[3] << 32);
}

static ir_val ir_i128_const(a_constant_ptr c, a_type_ptr t)
{
  unsigned long long lo, hi;
  ir_i128_parts(c, &lo, &hi);
  return ir_i128_lit(t, lo, hi);
}

/* An integer value as a long (a shift count, an index): a 128-bit one through the helper, which gives -1 when the value
   does not fit a long (the shift or bounds check then aborts, as for any other value out of range). */
static char *ir_i128_count(ir_val v)
{
  if (ir_is_i128(v.t)) return ir_i128_ret("long", "count", v.s);
  if (strcmp(v.ty, "long") == 0) return v.s;
  return ir_let("long", ir_fmt("(iconv long %s)", v.s));
}

/* Conversion of a value a (of type a.t; NULL for a bool) to dst, where one of the two is a 128-bit integer. */
static ir_val ir_i128_conv(ir_val a, a_type_ptr dst)
{
  int sg;
  if (ir_is_i128(dst)) {
    ir_val d;
    if (ir_is_i128(a.t)) return ir_mk_value(a.s, dst);
    d = ir_temp(dst);
    if (a.t == NULL || ir_is_integer(a.t)) {
      char *w = a.s;
      sg = a.t != NULL && ir_is_signed(a.t);
      if (a.t == NULL || ir_size_of(a.t) < 8) w = ir_let(sg ? "long" : "unsigned_long", ir_fmt("(iconv %s %s)", sg ? "long" : "unsigned_long", a.s));
      ir_i128_call(sg ? "from_s64" : "from_u64", ir_fmt("%s %s", d.s, w));
    } else if (ir_is_float(a.t)) { /* the destination's signedness picks the range check */
      int dsg = ir_is_signed(dst);
      if (ir_size_of(a.t) == 4) ir_i128_call(dsg ? "from_f32_s" : "from_f32_u", ir_fmt("%s %s", d.s, a.s));
      else if (ir_is_f16(a.t)) ir_i128_call(dsg ? "from_f64_s" : "from_f64_u", ir_fmt("%s %s", d.s, ir_let("double", ir_fmt("(fconv double %s)", a.s))));
      else ir_i128_call(dsg ? "from_f64_s" : "from_f64_u", ir_fmt("%s %s", d.s, a.s));
    } else if (ir_is_x87(a.t)) {
      ir_i128_call(ir_is_signed(dst) ? "from_ld_s" : "from_ld_u", ir_fmt("%s %s", d.s, a.s));
    } else if (ir_is_f128(a.t)) { /* a checked conversion: see __nfcxx_i128_from_f128_s/_u in be/nfcxx_ldrt.c */
      ir_i128_call(ir_is_signed(dst) ? "from_f128_s" : "from_f128_u", ir_fmt("%s %s", d.s, a.s));
    } else if (ir_is_pointer(a.t)) {
      char *n = ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", a.s));
      ir_i128_call("from_u64", ir_fmt("%s %s", d.s, n));
    } else {
      return ir_gap(dst, "conversion to 128-bit integer", 0, (int)eok_cast);
    }
    return ir_mk_value(d.s, dst);
  }
  /* from a 128-bit integer */
  sg = ir_is_signed(a.t);
  if (ir_is_bool(dst)) return ir_mk_bool(ir_to_bool(a));
  if (ir_is_x87(dst)) {
    ir_val d = ir_temp(dst);
    ir_i128_call(sg ? "to_ld_s" : "to_ld_u", ir_fmt("%s %s", d.s, a.s));
    return ir_mk_value(d.s, dst);
  }
  if (ir_is_f128(dst)) {
    ir_val d = ir_temp(dst);
    ir_i128_call(sg ? "to_f128_s" : "to_f128_u", ir_fmt("%s %s", d.s, a.s));
    return ir_mk_value(d.s, dst);
  }
  if (ir_is_integer(dst)) {
    char *lo = ir_i128_ret("unsigned_long", "lo64", a.s);
    if (strcmp(ir_valtext(dst), "unsigned_long") == 0) return ir_mk_value(lo, dst);
    return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(iconv %s %s)", ir_valtext(dst), lo)), dst);
  }
  if (ir_is_f16(dst)) { /* through double: a value that does not fit a double is beyond the half range, and one that does is exact there */
    char *dv = ir_i128_ret("double", sg ? "to_f64_s" : "to_f64_u", a.s);
    return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(fconv %s %s)", ir_valtext(dst), dv)), dst);
  }
  if (ir_is_float(dst)) {
    const char *nm = ir_size_of(dst) == 4 ? (sg ? "to_f32_s" : "to_f32_u") : (sg ? "to_f64_s" : "to_f64_u");
    return ir_mk_value(ir_i128_ret(ir_valtext(dst), nm, a.s), dst);
  }
  if (ir_is_pointer(dst)) {
    char *lo = ir_i128_ret("unsigned_long", "lo64", a.s);
    return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(i2p %s %s)", ir_valtext(dst), lo)), dst);
  }
  return ir_gap(dst, "conversion from 128-bit integer", 0, (int)eok_cast);
}

/* The 128-bit form of v: v itself, or its conversion to t. */
static ir_val ir_as_i128(ir_val v, a_type_ptr t)
{
  if (ir_is_i128(v.t)) return v;
  return ir_i128_conv(v, t);
}

/* Arithmetic of kind k on 128-bit values; rt is the result type (the left operand's type for a shift). *ok is 0 for an
   operator that is not lowered. Division truncates toward zero, and a zero divisor traps in libgcc's __divti3 exactly as
   it does in a program built by gcc (the same helper is called there). */
static ir_val ir_i128_arith(an_expr_operator_kind k, a_type_ptr rt, ir_val a, ir_val b, int *ok)
{
  int sg = ir_is_signed(rt);
  const char *op = NULL;
  ir_val d;
  *ok = 1;
  switch (k) {
    case eok_add: op = "add"; break;
    case eok_subtract: op = "sub"; break;
    case eok_multiply: op = "mul"; break;
    case eok_divide: op = sg ? "div_s" : "div_u"; break;
    case eok_remainder: op = sg ? "rem_s" : "rem_u"; break;
    case eok_and: op = "and"; break;
    case eok_or: op = "or"; break;
    case eok_xor: op = "xor"; break;
    case eok_shiftl: op = "shl"; break;
    case eok_shiftr: op = sg ? "shr_s" : "shr_u"; break;
    default: *ok = 0; return ir_mk_void();
  }
  a = ir_as_i128(a, rt);
  d = ir_temp(rt);
  if (k == eok_shiftl || k == eok_shiftr) {
    ir_i128_call(op, ir_fmt("%s %s %s", d.s, a.s, ir_i128_count(b)));
  } else {
    b = ir_as_i128(b, rt);
    ir_i128_call(op, ir_fmt("%s %s %s", d.s, a.s, b.s));
  }
  return ir_mk_value(d.s, rt);
}

/* Comparison of 128-bit values (one of the operands is one). The helper returns 0 or 1. */
static ir_val ir_i128_compare(an_expr_operator_kind k, ir_val a, ir_val b)
{
  a_type_ptr t = ir_is_i128(a.t) ? a.t : b.t;
  int sg = ir_is_signed(t);
  ir_val x, y;
  const char *nm;
  x = ir_as_i128(a, t);
  y = ir_as_i128(b, t);
  switch (k) {
    case eok_eq: nm = "eq"; break;
    case eok_ne: nm = "ne"; break;
    case eok_lt: nm = sg ? "lt_s" : "lt_u"; break;
    case eok_le: nm = sg ? "le_s" : "le_u"; break;
    case eok_gt: nm = sg ? "lt_s" : "lt_u"; { ir_val s = x; x = y; y = s; } break;
    default: nm = sg ? "le_s" : "le_u"; { ir_val s = x; x = y; y = s; } break; /* eok_ge */
  }
  return ir_mk_bool(ir_let("bool", ir_fmt("(ne int %s (const int 0))", ir_i128_ret("int", nm, ir_fmt("%s %s", x.s, y.s)))));
}

/* Whether an operand of a signed operation leaves it markable (ir_nsw): not a conversion from an unsigned integer type at
   least as wide as the operation's type t (implicit or explicit), which can change the value's sign. */
static int ir_nsw_operand(an_expr_node_ptr e, a_type_ptr t)
{
  an_expr_node_ptr o;
  if (e == NULL || e->kind != enk_operation || e->variant.operation.kind != eok_cast) return 1;
  o = ir_operand(e, 0);
  if (o == NULL || o->type == NULL) return 1;
  return !(ir_is_integer(o->type) && !ir_is_bool(o->type) && !ir_is_signed(o->type) && ir_size_of(o->type) >= ir_size_of(t));
}

/* Whether a + - * on type t whose operands are a and b (NULL: an operand that is no expression, as ++'s 1) is marked as
   not overflowing (ir_nsw above). */
static int ir_nsw_op(a_type_ptr t, an_expr_node_ptr a, an_expr_node_ptr b)
{
  return ir_nsw && !ir_trap_overflow && t != NULL && ir_is_integer(t) && !ir_is_bool(t) && ir_is_signed(t) &&
         !ir_is_i128(t) && ir_size_of(t) >= ir_size_of(integer_type(ik_int)) && ir_nsw_operand(a, t) && ir_nsw_operand(b, t);
}

/* Arithmetic mnemonic for an operator on type t, or NULL when it is not lowered. nsw: the operation is marked as not
   overflowing (ir_nsw_op). */
static const char *ir_arith_name(an_expr_operator_kind k, a_type_ptr t, int nsw)
{
  int fl = ir_is_float(t);
  int checked = ir_is_signed(t) && ir_trap_overflow;
  switch (k) {
    case eok_add: return fl ? "fadd" : checked ? "cadd" : nsw ? "nadd" : "wadd";
    case eok_subtract: return fl ? "fsub" : checked ? "csub" : nsw ? "nsub" : "wsub";
    case eok_multiply: return fl ? "fmul" : checked ? "cmul" : nsw ? "nmul" : "wmul";
    case eok_divide: return fl ? "fdiv" : "cdiv";
    case eok_remainder: return fl ? NULL : "crem";
    case eok_shiftl: return fl ? NULL : "cshl";
    case eok_shiftr: return fl ? NULL : "cshr";
    case eok_and: return fl ? NULL : "and";
    case eok_or: return fl ? NULL : "or";
    case eok_xor: return fl ? NULL : "xor";
    default: return NULL;
  }
}

/* ---- long double and _Float128: operations are calls of the helpers in be/nfcxx_ldrt.c ---- */

/* (eval (call void &"PREFIX_NAME" ARGS)): a helper that writes its result through its first argument. PREFIX is the
   helper family of the object type t (__nfcxx_ld_ or __nfcxx_f128_). */
static void ir_fo_call(a_type_ptr t, const char *name, const char *args)
{
  ir_emit(ir_fmt("(eval (call void &\"%s%s\" %s))", ir_fobj_prefix(t), name, args));
}

/* (call TYPE &"PREFIX_NAME" ARGS): a helper that returns a scalar. */
static char *ir_fo_ret(a_type_ptr t, const char *rty, const char *name, const char *args)
{
  return ir_let(rty, ir_fmt("(call %s &\"%s%s\" %s)", rty, ir_fobj_prefix(t), name, args));
}

/* Result of a binary operation on long doubles or _Float128: a fresh object. NULL when the operator is not lowered. */
static ir_val ir_x87_arith(an_expr_operator_kind k, a_type_ptr rt, ir_val a, ir_val b, int *ok)
{
  const char *op = k == eok_add ? "add" : k == eok_subtract ? "sub" : k == eok_multiply ? "mul" : k == eok_divide ? "div" : NULL;
  ir_val d;
  *ok = op != NULL;
  if (op == NULL) return ir_mk_void();
  d = ir_temp(rt);
  ir_fo_call(rt, op, ir_fmt("%s %s %s", d.s, a.s, b.s));
  return ir_mk_value(d.s, rt);
}

/* Arithmetic of kind k on values a and b; the result has type rt. NULL when not lowered. nsw: a + - * is marked as not
   overflowing (ir_nsw_op decided it). */
static ir_val ir_arith(an_expr_operator_kind k, a_type_ptr rt, ir_val a, ir_val b, int nsw, int *ok)
{
  const char *mn;
  if (ir_is_fobj(rt)) return ir_x87_arith(k, rt, a, b, ok);
  if (ir_is_i128(rt)) return ir_i128_arith(k, rt, a, b, ok);
  if ((k == eok_shiftl || k == eok_shiftr) && ir_is_i128(b.t)) { /* a 128-bit count for a narrower left operand */
    char *cnt = ir_i128_count(b);
    if (strcmp(ir_valtext(rt), "long") != 0) cnt = ir_let(ir_valtext(rt), ir_fmt("(iconv %s %s)", ir_valtext(rt), cnt));
    b = ir_mk_value(cnt, rt);
  }
  mn = ir_arith_name(k, rt, nsw);
  *ok = mn != NULL;
  if (mn == NULL) return ir_mk_void();
  return ir_mk_value(ir_let(ir_valtext(rt), ir_fmt("(%s %s %s %s)", mn, ir_valtext(rt), a.s, b.s)), rt);
}

/* Comparison: eq/ne by operand type; lt/le get a signedness suffix (.s, .u, .f). gt and ge swap operands. */
static ir_val ir_compare(an_expr_operator_kind k, ir_val a, ir_val b)
{
  const char *suffix = "u";
  const char *op;
  ir_val x, y;
  if (a.t == NULL && b.t != NULL) {      /* C: `(i < j) < n` compares two ints, the first of which is a bool here */
    if (strcmp(b.ty, "bool") != 0) a.s = ir_let(b.ty, ir_fmt("(iconv %s %s)", b.ty, a.s));
    a.t = b.t;
    a.ty = b.ty;
  }
  x = a;
  y = b;
  if (ir_is_fobj(a.t)) { /* long double or _Float128: the helper returns 0 or 1 (false for an unordered pair, except !=) */
    const char *nm = k == eok_eq ? "eq" : k == eok_ne ? "ne" : k == eok_lt ? "lt" : k == eok_le ? "le" : k == eok_gt ? "gt" : "ge";
    char *r = ir_fo_ret(a.t, "int", nm, ir_fmt("%s %s", a.s, b.s));
    return ir_mk_bool(ir_let("bool", ir_fmt("(ne int %s (const int 0))", r)));
  }
  if (ir_is_i128(a.t) || ir_is_i128(b.t)) return ir_i128_compare(k, a, b);
  if (ir_is_float(a.t)) suffix = "f";
  else if (ir_is_signed(a.t)) suffix = "s";
  switch (k) {
    case eok_eq: op = "eq"; break;
    case eok_ne: op = "ne"; break;
    case eok_lt: op = "lt"; break;
    case eok_le: op = "le"; break;
    case eok_gt: op = "lt"; x = b; y = a; break;
    default: op = "le"; x = b; y = a; break; /* eok_ge */
  }
  if (k == eok_eq || k == eok_ne) {
    return ir_mk_bool(ir_let("bool", ir_fmt("(%s %s %s %s)", op, a.ty, x.s, y.s)));
  }
  return ir_mk_bool(ir_let("bool", ir_fmt("(%s.%s %s %s %s)", op, suffix, a.ty, x.s, y.s)));
}

static ir_val ir_cast(an_expr_node_ptr e);
static ir_val ir_call(an_expr_node_ptr e);
static ir_val ir_question(an_expr_node_ptr e);
static ir_val ir_logic(an_expr_node_ptr e, int is_and);
static ir_val ir_assign(an_expr_node_ptr e, int want_addr);
static ir_val ir_incr(an_expr_node_ptr e, int pre, int inc);

/* Map a compound assignment to its binary operator. */
static an_expr_operator_kind ir_compound_base(an_expr_operator_kind k, int *ok)
{
  *ok = 1;
  switch (k) {
    case eok_add_assign: return eok_add;
    case eok_subtract_assign: return eok_subtract;
    case eok_multiply_assign: return eok_multiply;
    case eok_divide_assign: return eok_divide;
    case eok_remainder_assign: return eok_remainder;
    case eok_shiftl_assign: return eok_shiftl;
    case eok_shiftr_assign: return eok_shiftr;
    case eok_and_assign: return eok_and;
    case eok_or_assign: return eok_or;
    case eok_xor_assign: return eok_xor;
    case eok_padd_assign: return eok_padd;
    case eok_psubtract_assign: return eok_psubtract;
    default: *ok = 0; return k;
  }
}

/* A subscript of a variable-length array. The front end lowers the array to a pointer `T *a` plus a compiler variable
   that holds the element count, so the subscript is checked like the subscript of a fixed array, (bounds IDX COUNT),
   with the count read at run time. The count is of innermost elements and one index step covers
   sizeof(result)/sizeof(innermost) of them, so the bound is count / step. This needs that step to be a compile-time
   constant (the inner dimensions of a multi-dimensional VLA are fixed); `int m[n][k]` with a run-time k is not
   checked, and neither is a pointer to a VLA row (a parameter). */
static void ir_vla_bounds(an_expr_node_ptr base, a_type_ptr elem, ir_val idx)
{
  an_expr_node_ptr b = base;
  a_variable_ptr v;
  a_type_ptr bt;
  unsigned long long bs, step;
  ir_val cnt;
  char *ix, *n;
  while (b != NULL && b->kind == enk_operation && b->variant.operation.kind == eok_cast) b = ir_operand(b, 0);
  if (b == NULL || b->kind != enk_variable) return;
  v = b->variant.variable.ptr;
  if (!v->is_vla || v->vla_element_count_variable == NULL || !ir_is_pointer(v->type)) return;
  if (idx.t == NULL || ir_type_is_variable(elem)) return;
  bt = skip_typerefs(skip_typerefs(v->type)->variant.pointer.type);
  while (bt->kind == tk_array) bt = skip_typerefs(bt->variant.array.element_type);
  bs = ir_size_of(bt);
  step = ir_size_of(elem);
  if (bs == 0 || step == 0 || step % bs != 0) return;
  cnt = ir_load(ir_var_addr(v->vla_element_count_variable, v->vla_element_count_variable->type, 0));
  n = strcmp(cnt.ty, "unsigned_long") == 0 ? cnt.s : ir_let("unsigned_long", ir_fmt("(iconv unsigned_long %s)", cnt.s));
  if (step / bs != 1) n = ir_let("unsigned_long", ir_fmt("(cdiv unsigned_long %s (const unsigned_long %llu))", n, step / bs));
  ix = strcmp(idx.ty, "unsigned_long") == 0 ? idx.s : ir_let("unsigned_long", ir_fmt("(iconv unsigned_long %s)", idx.s));
  ir_emit(ir_fmt("(bounds %s %s)", ix, n));
}


/* Lvalue-valued operators, as addresses. */
/* e is a member access `s.f` or `p->f` of the last data member of its class (the field has no later sibling). */
static int ir_is_last_member_access(an_expr_node_ptr e)
{
  an_expr_node_ptr fe;
  if (e == NULL || e->kind != enk_operation) return 0;
  if (e->variant.operation.kind != eok_dot_field && e->variant.operation.kind != eok_points_to_field) return 0;
  fe = ir_operand(e, 1);
  return fe != NULL && fe->kind == enk_field && fe->variant.field.ptr->next == NULL && !fe->variant.field.ptr->is_bit_field;
}

static ir_val ir_lval_op(an_expr_node_ptr e)
{
  int addr_only = ir_addr_only;
  an_expr_operator_kind k = e->variant.operation.kind;
  ir_addr_only = 0;
  an_expr_node_ptr a0 = ir_operand(e, 0);
  an_expr_node_ptr a1 = ir_operand(e, 1);
  int vol = ir_is_volatile(e->type);
  switch (k) {
    case eok_dot_field: {
      ir_val base;
      an_expr_node_ptr fe = a1;
      if (fe == NULL || fe->kind != enk_field) break;
      ir_note(0, k, 1);
      if (addr_only && ir_is_ptr_member_lval(a0)) ir_addr_only = 1; /* `&(*p).base`: the base's address, no read */
      base = ir_lval(a0);
      /* a member of a volatile object is volatile, and so is a volatile member */
      vol = vol || base.vol || ir_is_volatile(fe->variant.field.ptr->type);
      if (fe->variant.field.ptr->is_bit_field) return ir_bf_lval(base.s, fe->variant.field.ptr, a0->type, e->type, vol);
      return ir_packed_member(ir_subobject(base.s, (unsigned long long)fe->variant.field.ptr->offset, e->type, vol), a0->type,
                       (unsigned long long)fe->variant.field.ptr->offset, e->type);
    }
    case eok_points_to_field: {
      ir_val p;
      an_expr_node_ptr fe = a1;
      if (fe == NULL || fe->kind != enk_field) break;
      ir_note(0, k, 1);
      p = ir_rval(a0);
      /* An array member of a null pointer constant is the offsetof idiom with an index, `&((T *)0)->a[i]`: an address, not a read. */
      if (!addr_only && !(skip_typerefs(e->type)->kind == tk_array && strncmp(p.s, "(null", 5) == 0)) ir_nonnull(a0, p);
      vol = vol || ir_pointee_is_volatile(a0->type) || ir_is_volatile(fe->variant.field.ptr->type);
      if (fe->variant.field.ptr->is_bit_field) {
        return ir_bf_lval(p.s, fe->variant.field.ptr, skip_typerefs(a0->type)->variant.pointer.type, e->type, vol);
      }
      return ir_packed_member(ir_subobject(p.s, (unsigned long long)fe->variant.field.ptr->offset, e->type, vol),
                       skip_typerefs(a0->type)->variant.pointer.type, (unsigned long long)fe->variant.field.ptr->offset, e->type);
    }
    case eok_vector_subscript: { /* an element of a vector: the vector's address plus the index times the element size */
      ir_val base, idx;
      if (a0 == NULL || a1 == NULL || !ir_is_vec(a0->type)) break;
      ir_note(0, k, 1);
      base = a0->is_lvalue ? ir_lval(a0) : ir_rval(a0);
      idx = ir_rval(a1);
      if (ir_is_i128(idx.t)) idx = ir_mk_value(ir_i128_count(idx), ir_i64_type(0));
      ir_emit(ir_fmt("(bounds %s %llu)", idx.s, ir_size_of(a0->type) / ir_size_of(e->type)));
      return ir_elem_addr(base.s, idx.s, e->type, vol || base.vol);
    }
    case eok_subscript: {
      ir_val base, idx;
      if (a0 == NULL || a1 == NULL) break;
      ir_note(0, k, 1);
      if (ir_is_aggregate(a0->type)) base = ir_lval(a0);
      else base = ir_rval(a0);
      idx = ir_rval(a1);
      if (ir_is_i128(idx.t)) idx = ir_mk_value(ir_i128_count(idx), ir_i64_type(0));
      /* A subscript of array_to_pointer(array N) is checked against N. Pointers carry no length. */
      if (a0->kind == enk_operation && a0->variant.operation.kind == eok_array_to_pointer) {
        an_expr_node_ptr arr = ir_operand(a0, 0);
        if (arr != NULL && arr->type != NULL && skip_typerefs(arr->type)->kind == tk_array &&
            !skip_typerefs(arr->type)->variant.array.is_variable_size_array) {
          unsigned long long n = (unsigned long long)skip_typerefs(arr->type)->variant.array.variant.number_of_elements;
          /* [] and [0] (flexible array member): no bound. Nor has `[1]` as the last member of a struct, the pre-C99 struct hack
             (TinyCC's `char str[1]` of TokenSym, indexed by the name's length): gcc's default -fstrict-flex-arrays=0 and the
             =1 level both take it as flexible. */
          if (n != 0 && !(n == 1 && ir_is_last_member_access(arr))) ir_emit(ir_fmt("(bounds %s %llu)", idx.s, n));
        }
      } else if (ir_is_integer(a1->type)) {
        ir_vla_bounds(a0, e->type, idx);
      }
      vol = vol || (ir_is_aggregate(a0->type) ? base.vol : 0) || ir_pointee_is_volatile(a0->type);
      return ir_elem_addr(base.s, idx.s, e->type, vol);
    }
    case eok_indirect: {
      ir_val p;
      if (a0 == NULL) break;
      ir_note(0, k, 1);
      p = ir_rval(a0);
      if (!addr_only) ir_nonnull(a0, p);
      return ir_mk_addr(p.s, e->type, vol || ir_pointee_is_volatile(a0->type));
    }
    case eok_assign:
    case eok_add_assign:
    case eok_subtract_assign:
    case eok_multiply_assign:
    case eok_divide_assign:
    case eok_remainder_assign:
    case eok_shiftl_assign:
    case eok_shiftr_assign:
    case eok_and_assign:
    case eok_or_assign:
    case eok_xor_assign:
    case eok_padd_assign:
    case eok_psubtract_assign:
      return ir_assign(e, 1);
    case eok_pre_incr:
    case eok_pre_decr:
      return ir_incr(e, 1, k == eok_pre_incr);
    case eok_comma: {
      ir_note(0, k, 1);
      (void)ir_rval(a0);
      return ir_lval(a1);
    }
    case eok_lvalue_adjust:
      /* Only the qualifiers of the lvalue change (a `const int c = f();` initializer writes through the adjusted
         lvalue of c), so the address is the operand's. */
      ir_note(0, k, 1);
      if (addr_only && ir_is_ptr_member_lval(a0)) ir_addr_only = 1; /* `&(adjusted p->base)`: still no read */
      if (ir_is_aggregate(e->type)) return ir_adjusted_agg(ir_lval(a0), e->type);
      {
        ir_val base = ir_lval(a0);
        return ir_mk_addr(base.s, e->type, vol);
      }
    default:
      break;
  }
  if (ir_is_memval(e->type)) return ir_rval(e);
  {
    ir_val v = ir_gap(e->type, ir_fmt("lvalue %s", nfcxx_eok_name(k) != NULL ? nfcxx_eok_name(k) : "?"), 0, (int)k);
    return ir_mk_addr(v.s, e->type, vol);
  }
}

/* ---------------------------------------------------------------- GNU vectors (docs/notes/pathb-vectors.md)

   QBE has no vector registers, so a vector is an object of its size in the IR (ir_is_vec) and every operation that is not a
   copy is a call of a small helper written in GNU C++ and compiled by gcc: `a + b` on two vectors, a comparison, `!`, a fill,
   a `__builtin_ia32_*` call. The front end writes the helpers it needs to the file NFCXX_IR_VEC_HELPERS names, one per
   line (T: a typedef, H: a helper), and pathb-cc compiles them and links them into the object (scripts/pathb-cc.rb,
   vec_helpers). A helper takes a vector by address (`const V *aK`, read as `*aK`) and a scalar by value, writes a vector
   result through its first parameter `V *d`, and returns a scalar result. Its name is a hash of its text, so the same
   helper in two units is one weak symbol. The target options of the routine that contains the operation (its `target`
   attributes and `#pragma GCC target`) are the helper's, so the instruction is the one gcc would use there. */

static FILE *ir_vh_out;
static int ir_vh_failed;
static char **ir_vh_seen;
static int ir_vh_nseen, ir_vh_cap;

/* 1 when s was not written yet (and records it). */
static int ir_vh_first(const char *s)
{
  int i;
  for (i = 0; i < ir_vh_nseen; i++) if (strcmp(ir_vh_seen[i], s) == 0) return 0;
  if (ir_vh_nseen == ir_vh_cap) {
    ir_vh_cap = ir_vh_cap ? ir_vh_cap * 2 : 64;
    ir_vh_seen = (char **)realloc(ir_vh_seen, (size_t)ir_vh_cap * sizeof *ir_vh_seen);
  }
  ir_vh_seen[ir_vh_nseen] = (char *)malloc(strlen(s) + 1);
  strcpy(ir_vh_seen[ir_vh_nseen++], s);
  return 1;
}

static FILE *ir_vh_file(void)
{
  const char *p;
  if (ir_vh_out != NULL || ir_vh_failed) return ir_vh_out;
  p = getenv("NFCXX_IR_VEC_HELPERS");
  if (p == NULL || *p == '\0' || (ir_vh_out = fopen(p, "w")) == NULL) ir_vh_failed = 1;
  return ir_vh_out;
}

/* The C spelling of a scalar or vector type for a helper, or NULL. A vector gets a typedef (nfv_ELEM_SIZE). */
static char *ir_vh_ctype(a_type_ptr t)
{
  a_type_ptr s;
  if (t == NULL) return NULL;
  s = skip_typerefs(t);
  switch (s->kind) {
    case tk_void:
      return (char *)"void";
    case tk_integer: {
      unsigned long long sz = ir_size_of(s);
      int sg = is_signed_integral_type(s);
      if (is_bool_type(s)) return (char *)"bool";
      if (s->variant.integer.int_kind == ik_char) return (char *)"char";
      if (sz == 1) return (char *)(sg ? "signed char" : "unsigned char");
      if (sz == 2) return (char *)(sg ? "short" : "unsigned short");
      if (sz == 4) return (char *)(sg ? "int" : "unsigned int");
      if (sz == 8) {
        if (s->variant.integer.int_kind == ik_long_long) return (char *)"long long";
        if (s->variant.integer.int_kind == ik_unsigned_long_long) return (char *)"unsigned long long";
        return (char *)(sg ? "long" : "unsigned long");
      }
      return NULL;
    }
    case tk_float:
      switch (s->variant.float_kind) {
        case fk_float: case fk_std_float32: return (char *)"float";
        case fk_double: case fk_std_float64: return (char *)"double";
        case fk_float16: case fk_std_float16: return (char *)"_Float16";
        case fk_std_bfloat16: return (char *)"__bf16";
        default: return NULL;
      }
    case tk_pointer: {
      a_type_ptr pt = s->variant.pointer.type;
      char *in = ir_vh_ctype(pt);
      if (in == NULL) return NULL;
      return ir_fmt("%s%s *", (get_type_qualifiers(pt) & TQ_CONST) ? "const " : "", in);
    }
    case tk_vector: {
      char *el = ir_vh_ctype(s->variant.vector.element_type), *nm, *p;
      unsigned long long sz = ir_size_of(s);
      FILE *f;
      if (el == NULL || skip_typerefs(s->variant.vector.element_type)->kind == tk_pointer) return NULL;
      nm = ir_fmt("nfv_%s_%llu", el, sz);
      for (p = nm; *p; p++) if (*p == ' ') *p = '_';
      f = ir_vh_file();
      if (f != NULL && ir_vh_first(nm))
        /* aligned(1): a Path B object is aligned to at most 16 (QBE), so a 32-byte vector must not be read with an aligned load */
        fprintf(f, "T\ttypedef %s __attribute__((vector_size(%llu), aligned(1))) %s;\n", el, sz, nm);
      return nm;
    }
    default:
      return NULL;
  }
}

/* The target options of the routine being lowered: the strings of its target attributes, comma-separated. */
static char *ir_target_of(a_routine_ptr r)
{
  an_attribute_ptr ap;
  char *out = (char *)"";
  if (r == NULL) return out;
  for (ap = r->source_corresp.attributes; ap != NULL; ap = ap->next) {
    an_attribute_arg_ptr aap;
    if (ap->kind != (an_attribute_kind)ak_target) continue;
    for (aap = ap->arguments; aap != NULL; aap = aap->next) {
      if ((aap->kind == (an_attribute_arg_kind)aak_token || aap->kind == (an_attribute_arg_kind)aak_raw_token) &&
          aap->variant.token[0] == '"' && strcmp(aap->variant.token, "\"default\"") != 0)
        out = ir_fmt("%s%s%s", out, *out ? "," : "", aap->variant.token);
    }
  }
  return out;
}

static char *ir_vh_target(void)
{
  return ir_target_of(ir_cur_scope != NULL ? ir_cur_scope->variant.routine.ptr : NULL);
}

static unsigned long long ir_vh_hash(const char *s, unsigned long long h)
{
  for (; *s; s++) { h ^= (unsigned char)*s; h *= 1099511628211ULL; }
  return h;
}

static char *ir_vh_unit_target(void);

/* What the next helper computes, when it is a plain operation on 16-byte vectors of integers: "eq1", "or4", ... (the
   operation and the bytes of a lane). It goes behind the helper's name, where tools/pathb-cg reads it and makes the
   operation an instruction (vval.cpp). The helper is written all the same, for the targets that call it. */
static const char *ir_vh_sem;

/* The bytes of a lane of the 16-byte vector type t of integers (sg: whether they are signed), or 0. */
static int ir_vh_lane(a_type_ptr t, int *sg)
{
  a_type_ptr s = t != NULL ? skip_typerefs(t) : NULL, el;
  if (s == NULL || s->kind != tk_vector || ir_size_of(s) != 16) return 0;
  el = skip_typerefs(s->variant.vector.element_type);
  if (el->kind != tk_integer || is_bool_type(el)) return 0;
  *sg = is_signed_integral_type(el);
  return (int)ir_size_of(el);
}

/* A call of a helper whose body is BODY (a C++ expression over a0..aN-1, with the vector operands written *aK), for the
   operand values ops of the types tys (NULL: the operand's own type), with a result of type rt. Returns the result
   (a fresh vector object, a scalar, or void), or a gap. cst[k], when not NULL, is the text of a constant operand that the
   body has in place of aK (an immediate of a builtin). */
static ir_val ir_vh_call(a_type_ptr rt, const char *body, ir_val *ops, int n, const char *const *cst, const char *why)
{
  FILE *f = ir_vh_file();
  char *params = (char *)"", *args = (char *)"", *rct, *proto, *name, *tgt = ir_vh_unit_target();
  int k, vres = ir_is_vec(rt), vd = rt == NULL || ir_is_void(rt);
  unsigned long long h;
  ir_val d;
  const char *sem = ir_vh_sem;
  ir_vh_sem = NULL;
  if (f == NULL) return ir_gap(rt, ir_fmt("%s (vector helper: no NFCXX_IR_VEC_HELPERS file)", why), 0, (int)eok_call);
  rct = vd ? (char *)"void" : ir_vh_ctype(rt);
  if (rct == NULL) return ir_gap(rt, ir_fmt("%s (vector helper: result type)", why), 0, (int)eok_call);
  if (vres) params = ir_fmt("%s *d", rct);
  for (k = 0; k < n; k++) {
    char *ct;
    if (cst != NULL && cst[k] != NULL) continue;
    ct = ir_vh_ctype(ops[k].t);
    if (ct == NULL || (ir_is_memval(ops[k].t) && !ir_is_vec(ops[k].t)))
      return ir_gap(rt, ir_fmt("%s (vector helper: operand %d type)", why, k), 0, (int)eok_call);
    if (ir_is_vec(ops[k].t)) params = ir_fmt("%s%sconst %s *a%d", params, *params ? ", " : "", ct, k);
    else params = ir_fmt("%s%s%s a%d", params, *params ? ", " : "", ct, k);
    args = ir_fmt("%s %s", args, ops[k].s);
  }
  h = ir_vh_hash(tgt, 1469598103934665603ULL);
  h = ir_vh_hash(rct, h); h = ir_vh_hash(params, h); h = ir_vh_hash(body, h);
  name = ir_fmt("__nfcxx_vh_%016llx%s%s", h, sem != NULL ? "_v16" : "", sem != NULL ? sem : "");
  proto = ir_fmt("%s %s(%s)", vres ? "void" : rct, name, params);
  if (ir_vh_first(name))
    fprintf(f, "H\t%s\t%s\t%s\t%s%s;\n", name, tgt, proto, vres ? "*d = " : vd ? "" : "return ", body);
  if (vres) {
    d = ir_temp(rt);
    ir_emit(ir_fmt("(eval (call void &\"%s\" %s%s))", name, d.s, args));
    return ir_mk_value(d.s, rt);
  }
  if (vd) {
    ir_emit(ir_fmt("(eval (call void &\"%s\"%s))", name, args));
    return ir_mk_void();
  }
  return ir_mk_value(ir_let(ir_valtext(rt), ir_fmt("(call %s &\"%s\"%s)", ir_valtext(rt), name, args)), rt);
}

/* The text of operand k in a helper's body: *aK for a vector, aK for a scalar. */
static char *ir_vh_opnd(ir_val *ops, int k)
{
  return ir_fmt(ir_is_vec(ops[k].t) ? "(*a%d)" : "a%d", k);
}

/* The C++ operator of a vector operation, or NULL. */
static const char *ir_vh_opname(an_expr_operator_kind k, int *unary)
{
  *unary = 0;
  switch (k) {
    case eok_negate: *unary = 1; return "-";
    case eok_unary_plus: *unary = 1; return "+";
    case eok_complement: *unary = 1; return "~";
    case eok_vector_not: *unary = 1; return "!";
    case eok_add: return "+";
    case eok_subtract: return "-";
    case eok_multiply: return "*";
    case eok_divide: return "/";
    case eok_remainder: return "%";
    case eok_shiftl: return "<<";
    case eok_shiftr: return ">>";
    case eok_and: return "&";
    case eok_or: return "|";
    case eok_xor: return "^";
    case eok_vector_eq: return "==";
    case eok_vector_ne: return "!=";
    case eok_vector_gt: return ">";
    case eok_vector_lt: return "<";
    case eok_vector_ge: return ">=";
    case eok_vector_le: return "<=";
    case eok_vector_land: return "&&";
    case eok_vector_lor: return "||";
    default: return NULL;
  }
}

/* A unary or binary operator on vectors (rt: the result type) for the operand values a and b (b unused for unary). */
static ir_val ir_vec_arith(an_expr_operator_kind k, a_type_ptr rt, ir_val a, ir_val b)
{
  ir_val ops[2];
  int unary;
  const char *op = ir_vh_opname(k, &unary);
  ops[0] = a;
  ops[1] = b;
  if (op == NULL) return ir_gap(rt, ir_fmt("vector op %s", nfcxx_eok_name(k) != NULL ? nfcxx_eok_name(k) : "?"), 0, (int)k);
  {
    const char *sem = NULL;
    int sa = 0, sb = 0, sr = 0, la = ir_vh_lane(a.t, &sa), lb = unary ? la : ir_vh_lane(b.t, &sb), lr = ir_vh_lane(rt, &sr);
    switch (k) {
      case eok_add: sem = "add"; break;
      case eok_subtract: sem = "sub"; break;
      case eok_and: sem = "and"; break;
      case eok_or: sem = "or"; break;
      case eok_xor: sem = "xor"; break;
      case eok_complement: sem = "not"; break;
      case eok_negate: sem = "neg"; break;
      case eok_vector_eq: sem = "eq"; break;
      case eok_vector_ne: sem = "ne"; break;
      case eok_vector_gt: if (sa && sb) sem = "gt"; break;
      case eok_vector_lt: if (sa && sb) sem = "lt"; break;
      case eok_vector_ge: if (sa && sb) sem = "ge"; break;
      case eok_vector_le: if (sa && sb) sem = "le"; break;
      default: break;
    }
    ir_vh_sem = sem != NULL && la != 0 && la == lb && la == lr ? ir_fmt("%s%d", sem, la) : NULL;
  }
  if (unary) return ir_vh_call(rt, ir_fmt("%s%s", op, ir_vh_opnd(ops, 0)), ops, 1, NULL, "vector op");
  return ir_vh_call(rt, ir_fmt("%s %s %s", ir_vh_opnd(ops, 0), op, ir_vh_opnd(ops, 1)), ops, 2, NULL, "vector op");
}

/* Does the operation e work on vectors (its type or its first operand's is one)? Only the kinds lowered by ir_vec_op. */
static int ir_vec_op_applies(an_expr_node_ptr e)
{
  an_expr_operator_kind k = e->variant.operation.kind;
  an_expr_node_ptr a0 = ir_operand(e, 0);
  int unary;
  if (!(ir_is_vec(e->type) || (a0 != NULL && ir_is_vec(a0->type)))) return 0;
  return ir_vh_opname(k, &unary) != NULL || k == eok_vector_fill || k == eok_vector_question || k == eok_vector_subscript;
}

static ir_val ir_vec_op(an_expr_node_ptr e)
{
  an_expr_operator_kind k = e->variant.operation.kind;
  an_expr_node_ptr a0 = ir_operand(e, 0), a1 = ir_operand(e, 1), a2 = a1 != NULL ? a1->next : NULL;
  ir_val ops[3];
  int unary;
  if (k == eok_vector_subscript) { /* an element: read through its address (ir_lval_op) */
    ir_val a = ir_lval_op(e);
    if (a.s == NULL) return a;
    return ir_load(a);
  }
  if (k == eok_vector_fill) { /* every element is the scalar, converted to the element type */
    char *el;
    ops[0] = ir_rval(a0);
    el = ir_vh_ctype(skip_typerefs(e->type)->variant.vector.element_type);
    if (el == NULL) return ir_gap(e->type, "vector fill (element type)", 0, (int)k);
    ir_note(0, k, 1);
    return ir_vh_call(e->type, ir_fmt("%s{} + (%s)%s", ir_vh_ctype(e->type), el, ir_vh_opnd(ops, 0)), ops, 1, NULL, "vector fill");
  }
  if (k == eok_vector_question) {
    if (a0 == NULL || a1 == NULL || a2 == NULL) return ir_gap(e->type, "vector ?:", 0, (int)k);
    ops[0] = ir_rval(a0); ops[1] = ir_rval(a1); ops[2] = ir_rval(a2);
    ir_note(0, k, 1);
    return ir_vh_call(e->type, ir_fmt("%s ? %s : %s", ir_vh_opnd(ops, 0), ir_vh_opnd(ops, 1), ir_vh_opnd(ops, 2)), ops, 3, NULL, "vector ?:");
  }
  (void)ir_vh_opname(k, &unary);
  ops[0] = ir_rval(a0);
  if (!unary) ops[1] = ir_rval(a1);
  else ops[1] = ops[0];
  ir_note(0, k, 1);
  return ir_vec_arith(k, e->type, ops[0], ops[1]);
}

/* __builtin_shuffle, __builtin_shufflevector and __builtin_convertvector: a helper with the same built-in. The index list of
   __builtin_shufflevector is constants (written into the body), the type operand of __builtin_convertvector is the result
   type. */
static ir_val ir_vec_builtin_op(an_expr_node_ptr e)
{
  a_builtin_operation_kind bk = e->variant.builtin_operation.kind;
  const char *nm = bk == bok_builtin_shuffle ? "shuffle" : bk == bok_builtin_shufflevector ? "shufflevector"
                 : bk == bok_builtin_convertvector ? "convertvector" : NULL;
  an_expr_node_ptr op;
  ir_val ops[16];
  const char *cst[16];
  char *body;
  int n = 0;
  if (nm == NULL) return ir_gap(e->type, "node builtin_operation", 2, (int)e->kind);
  body = ir_fmt("__builtin_%s(", nm);
  for (op = e->variant.builtin_operation.operands; op != NULL; op = op->next) {
    if (n == 16) return ir_gap(e->type, ir_fmt("__builtin_%s (operands)", nm), 2, (int)e->kind);
    cst[n] = NULL;
    if (op->kind == enk_type_operand) { /* __builtin_convertvector(V, T): T is the result type */
      char *ct = ir_vh_ctype(e->type);
      if (ct == NULL) return ir_gap(e->type, ir_fmt("__builtin_%s (type)", nm), 2, (int)e->kind);
      ops[n] = ir_mk_void();
      cst[n] = ct;
    } else {
      ops[n] = ir_rval(op);
      if (ir_is_integer(ops[n].t) && strncmp(ops[n].s, "(const ", 7) == 0) {
        const char *v = strrchr(ops[n].s, ' ');
        cst[n] = ir_fmt("%.*s", (int)strlen(v + 1) - 1, v + 1);
      } else if (bk == bok_builtin_shufflevector && n >= 2) {
        return ir_gap(e->type, "__builtin_shufflevector (index not constant)", 2, (int)e->kind);
      }
    }
    body = ir_fmt("%s%s%s", body, n ? ", " : "", cst[n] != NULL ? cst[n] : ir_vh_opnd(ops, n));
    n++;
  }
  ir_note(2, enk_builtin_operation, 1);
  return ir_vh_call(e->type, ir_fmt("%s)", body), ops, n, cst, ir_fmt("__builtin_%s", nm));
}

/* Value-valued operators. */
static ir_val ir_rval_op(an_expr_node_ptr e)
{
  an_expr_operator_kind k = e->variant.operation.kind;
  an_expr_node_ptr a0 = ir_operand(e, 0);
  an_expr_node_ptr a1 = ir_operand(e, 1);
  const char *mn;
  int ok = 1;

  if (ir_vec_op_applies(e)) return ir_vec_op(e);
  switch (k) {
    case eok_dot_field:
    case eok_points_to_field:
    case eok_subscript:
    case eok_indirect: {
      ir_val a;
      /* `*__f` of a reference to a function (a pointer to the function in the lowered IL) whose result type is already
         the decayed pointer type: the function-to-pointer conversion, the value is the operand's. Nothing is read. */
      if (k == eok_indirect && a0 != NULL && a0->type != NULL && e->type != NULL && skip_typerefs(e->type)->kind == tk_pointer &&
          skip_typerefs(a0->type)->kind == tk_pointer && skip_typerefs(skip_typerefs(a0->type)->variant.pointer.type)->kind == tk_routine) {
        ir_val p = ir_rval(a0);
        ir_note(0, k, 1);
        return ir_mk_value(p.s, e->type);
      }
      a = ir_lval_op(e);
      if (a.s == NULL) return a;
      ir_note(0, k, 1);
      return ir_load(a);
    }
    case eok_lvalue_adjust: {
      if (ir_is_aggregate(e->type)) {
        ir_note(0, k, 1);
        return ir_adjusted_agg(ir_lval(a0), e->type);
      }
      ir_note(0, k, 1);
      {
        /* `reinterpret_cast<unsigned&>(f)` (a float): the lvalue is the operand's, read as the adjusted type. */
        ir_val base = ir_lval(a0);
        /* `static_cast<Fn&&>(f)` (std::move of a function), whose type is the decayed pointer by now: the value is the function's address, nothing is
           read. `reinterpret_cast<Ptr&>(f)` does read. */
        if (base.t != NULL && skip_typerefs(base.t)->kind == tk_routine && e->type != NULL && skip_typerefs(e->type)->kind == tk_pointer &&
            skip_typerefs(skip_typerefs(e->type)->variant.pointer.type)->kind == tk_routine &&
            (e->orig_lvalue_type == NULL || skip_typerefs(e->orig_lvalue_type)->kind == tk_routine)) {
          return ir_mk_value(base.s, e->type);
        }
        if (base.bf_unit == 0 && e->type != NULL && base.t != NULL && !ir_is_memval(base.t) && !ir_is_memval(e->type) &&
            strcmp(ir_valtext(base.t), ir_valtext(e->type)) != 0) {
          base = ir_mk_addr(base.s, e->type, base.vol);
        }
        return ir_load(base);
      }
    }
    case eok_class_rvalue_adjust:
      ir_note(0, k, 1);
      return ir_rval(a0);
    case eok_array_to_pointer: {
      ir_val a = ir_lval(a0);
      ir_note(0, k, 1);
      return ir_mk_value(ir_retype_addr(a, skip_typerefs(e->type)->variant.pointer.type, 0).s, e->type);
    }
    case eok_address_of: {
      ir_val a;
      if (ir_is_ptr_member_lval(a0)) ir_addr_only = 1;
      a = ir_lval(a0);
      ir_addr_only = 0;
      ir_note(0, k, 1);
      return ir_mk_value(ir_retype_addr(a, skip_typerefs(e->type)->variant.pointer.type, 0).s, e->type);
    }
    case eok_call:
      return ir_call(e);
    /* <stdarg.h>: the System V va_list is the 24-byte __va_list_tag, which QBE's vastart/vaarg fill and read in the
       same layout glibc's v*printf functions use. va_end has nothing to do. An aggregate va_arg is a gap marker. */
    case eok_va_start:
    case eok_va_start_single_operand:
      if (ir_va_init != NULL) ir_emit(ir_fmt("(copy %llu %s %s)", IR_VA_LIST_SIZE, ir_valist_addr(a0), ir_va_init));
      else ir_emit(ir_fmt("(vastart %s)", ir_valist_addr(a0)));
      ir_note(0, k, 1);
      return ir_mk_void();
    case eok_va_end:
      (void)ir_valist_addr(a0);
      ir_note(0, k, 1);
      return ir_mk_void();
    case eok_va_copy: {
      char *dst = ir_valist_addr(a0), *src = ir_valist_addr(a1);
      ir_emit(ir_fmt("(copy %llu %s %s)", ir_valist_ptr ? (unsigned long long)targ_sizeof_pointer : IR_VA_LIST_SIZE, dst, src));
      ir_note(0, k, 1);
      return ir_mk_void();
    }
    case eok_va_arg:
      if (ir_win64() && ir_is_obj16(e->type)) { /* the slot holds the address of the caller's copy, as for a struct of this size */
        ir_val o = ir_vaarg_aggregate(e, ir_valist_addr(a0));
        return ir_mk_value(o.s, e->type);
      }
      if (ir_is_i128(e->type)) return ir_gap(e->type, "op va_arg (__int128)", 0, (int)k);
      if (ir_is_f128(e->type)) return ir_gap(e->type, "op va_arg (_Float128): the argument is an SSE register in the C convention", 0, (int)k);
      if (ir_is_x87(e->type)) { /* 16 bytes in the overflow area: a helper reads them with the C compiler's va_arg */
        ir_val d = ir_temp(e->type);
        ir_note(0, k, 1);
        ir_fo_call(e->type, "vaarg", ir_fmt("%s %s", d.s, ir_valist_addr(a0)));
        return ir_mk_value(d.s, e->type);
      }
#if defined(__aarch64__) && defined(__linux__)
      if (ir_is_aggregate(e->type)) return ir_vaarg_aggregate_a64(e, ir_valist_addr(a0));
#elif defined(__aarch64__) && defined(__APPLE__)
      if (ir_is_aggregate(e->type)) return ir_vaarg_aggregate_apple(e, ir_valist_addr(a0));
#else
      if (ir_is_aggregate(e->type)) return ir_vaarg_aggregate(e, ir_valist_addr(a0));
#endif
      if (ir_is_bool(e->type)) return ir_gap(e->type, "op va_arg (bool)", 0, (int)k);
      {
        char *ap = ir_valist_addr(a0);
        ir_note(0, k, 1);
        return ir_mk_value(ir_let(ir_valtext(e->type), ir_fmt("(vaarg %s %s)", ir_valtext(e->type), ap)), e->type);
      }
    case eok_cast:
      return ir_cast(e);
    case eok_question:
      return ir_question(e);
    case eok_land:
    case eok_lor:
      return ir_logic(e, k == eok_land);
    case eok_comma:
      ir_note(0, k, 1);
      (void)ir_rval(a0);
      return ir_rval(a1);
    case eok_assign:
    case eok_add_assign:
    case eok_subtract_assign:
    case eok_multiply_assign:
    case eok_divide_assign:
    case eok_remainder_assign:
    case eok_shiftl_assign:
    case eok_shiftr_assign:
    case eok_and_assign:
    case eok_or_assign:
    case eok_xor_assign:
    case eok_padd_assign:
    case eok_psubtract_assign:
      return ir_assign(e, 0);
    case eok_bassign: {
      /* Block assignment (IL lowering: a default member initializer of an array member copies a static array). It is a
         memcpy of the source operand's size; the result is void. */
      ir_val dst, src;
      if (a0 == NULL || a1 == NULL) break;
      ir_note(0, k, 1);
      dst = ir_lval(a0);
      src = ir_rval(a1);
      ir_emit(ir_fmt("(copy %llu %s %s)", ir_size_of(a1->type), dst.s, src.s));
      return ir_mk_void();
    }
    case eok_pre_incr:
    case eok_pre_decr:
    case eok_post_incr:
    case eok_post_decr:
      return ir_incr(e, k == eok_pre_incr || k == eok_pre_decr, k == eok_pre_incr || k == eok_post_incr);
    case eok_negate:
    case eok_unary_plus:
    case eok_complement: {
      ir_val a = ir_rval(a0);
      ir_note(0, k, 1);
      if (k == eok_unary_plus) return a;
      if (ir_is_fobj(e->type)) {
        ir_val d = ir_temp(e->type);
        if (k == eok_complement) return ir_gap(e->type, "op complement (floating object)", 0, (int)k);
        ir_fo_call(e->type, "neg", ir_fmt("%s %s", d.s, a.s));
        return ir_mk_value(d.s, e->type);
      }
      if (ir_is_i128(e->type)) {
        ir_val d = ir_temp(e->type);
        ir_i128_call(k == eok_complement ? "not" : "neg", ir_fmt("%s %s", d.s, a.s));
        return ir_mk_value(d.s, e->type);
      }
      if (k == eok_complement) {
        return ir_mk_value(ir_let(ir_valtext(e->type), ir_fmt("(not %s %s)", ir_valtext(e->type), a.s)), e->type);
      }
      if (ir_is_float(e->type)) {
        return ir_mk_value(ir_let(ir_valtext(e->type), ir_fmt("(fneg %s %s)", ir_valtext(e->type), a.s)), e->type);
      }
      mn = (ir_is_signed(e->type) && ir_trap_overflow) ? "cneg" : "wneg";
      return ir_mk_value(ir_let(ir_valtext(e->type), ir_fmt("(%s %s %s)", mn, ir_valtext(e->type), a.s)), e->type);
    }
    case eok_not: {
      ir_val a = ir_rval(a0);
      ir_note(0, k, 1);
      /* A bool operand has no EDG type (a.t is NULL): compare it with false. */
      if (a.t == NULL) return ir_mk_bool(ir_let("bool", ir_fmt("(eq bool %s (const bool 0))", a.s)));
      if (ir_is_fobj(a.t)) return ir_mk_bool(ir_let("bool", ir_fmt("(eq int %s (const int 0))", ir_fo_ret(a.t, "int", "nz", a.s))));
      if (ir_is_i128(a.t)) return ir_mk_bool(ir_let("bool", ir_fmt("(eq int %s (const int 0))", ir_i128_ret("int", "nz", a.s))));
      return ir_mk_bool(ir_let("bool", ir_fmt("(eq %s %s %s)", a.ty, a.s, ir_zero(a.t))));
    }
    case eok_eq:
    case eok_ne:
    case eok_lt:
    case eok_le:
    case eok_gt:
    case eok_ge: {
      ir_val a = ir_rval(a0);
      ir_val b = ir_rval(a1);
      ir_note(0, k, 1);
      return ir_compare(k, a, b);
    }
    case eok_padd:
    case eok_psubtract: {
      ir_val p = ir_rval(a0);
      ir_val i = ir_rval(a1);
      char *idx;
      /* `i + p` and `i[p]` (sqlite's `&((char *)p)[got]`): the integer is the first operand. (index BASE IDX SIZE) takes the pointer
         first; with the two swapped the emitters added the int to a pointer (QBE: "invalid type for first operand in add"). */
      if (k == eok_padd && p.t != NULL && i.t != NULL && !ir_is_pointer(p.t) && ir_is_pointer(i.t)) {
        ir_val t = p;
        p = i;
        i = t;
      }
      if (ir_is_i128(i.t)) i = ir_mk_value(ir_i128_count(i), ir_i64_type(0));
      idx = i.s;
      a_type_ptr elem = skip_typerefs(e->type)->variant.pointer.type;
      ir_note(0, k, 1);
      if (k == eok_psubtract) idx = ir_neg_index(i);
      return ir_ptr_add(p.s, idx, e->type, elem);
    }
    case eok_pdiff: {
      ir_val a = ir_rval(a0);
      ir_val b = ir_rval(a1);
      a_type_ptr elem = skip_typerefs(a0->type)->variant.pointer.type;
      ir_note(0, k, 1);
      {
        char *sz = ir_size_text(elem);
        return ir_mk_value(ir_let(ir_valtext(e->type), ir_fmt("(pdiff %s %s %s)", a.s, b.s, sz)), e->type);
      }
    }
    case eok_add:
    case eok_subtract:
    case eok_multiply:
    case eok_divide:
    case eok_remainder:
    case eok_shiftl:
    case eok_shiftr:
    case eok_and:
    case eok_or:
    case eok_xor: {
      ir_val a = ir_rval(a0);
      ir_val b = ir_rval(a1);
      ir_val r = ir_arith(k, e->type, a, b, ir_nsw_op(e->type, a0, a1), &ok);
      if (!ok) break;
      ir_note(0, k, 1);
      return r;
    }
    default:
      break;
  }
  return ir_gap(e->type, ir_fmt("op %s", nfcxx_eok_name(k) != NULL ? nfcxx_eok_name(k) : "?"), 0, (int)k);
}

/* Conversion between a 16-byte floating object (long double or _Float128) and another arithmetic type (either side), or from
   a bool/int/float value. The value a has the type a.t (NULL: a bool). Integers of any width go through a 64-bit one first.
   Between long double and _Float128 the helper is the one of the _Float128 side (from_ld, to_ld: libgcc's extend and
   truncate routines). */
static ir_val ir_x87_conv(ir_val a, a_type_ptr dst)
{
  if (ir_is_fobj(dst)) {
    ir_val d;
    if (ir_is_fobj(a.t) && ir_is_f128(dst) == ir_is_f128(a.t)) return ir_mk_value(a.s, dst);
    d = ir_temp(dst);
    if (a.t == NULL || ir_is_integer(a.t)) {
      int sg = a.t != NULL && ir_is_signed(a.t);
      char *w = a.s;
      if (a.t == NULL || ir_size_of(a.t) < 8) {
        w = ir_let(sg ? ir_s64() : ir_u64(), ir_fmt("(iconv %s %s)", sg ? ir_s64() : ir_u64(), a.s));
      }
      ir_fo_call(dst, sg ? "from_s64" : "from_u64", ir_fmt("%s %s", d.s, w));
    } else if (ir_is_f16(a.t)) { /* exact through double */
      ir_fo_call(dst, "from_f64", ir_fmt("%s %s", d.s, ir_let("double", ir_fmt("(fconv double %s)", a.s))));
    } else if (ir_is_float(a.t)) {
      ir_fo_call(dst, ir_size_of(a.t) == 4 ? "from_f32" : "from_f64", ir_fmt("%s %s", d.s, a.s));
    } else if (ir_is_f128(dst) && ir_is_x87(a.t)) { /* long double to _Float128 */
      ir_fo_call(dst, "from_ld", ir_fmt("%s %s", d.s, a.s));
    } else if (!ir_is_f128(dst) && ir_is_f128(a.t)) { /* _Float128 to long double: the helper of the source */
      ir_fo_call(a.t, "to_ld", ir_fmt("%s %s", d.s, a.s));
    } else {
      return ir_gap(dst, "conversion to a floating object", 0, (int)eok_cast);
    }
    return ir_mk_value(d.s, dst);
  }
  /* from long double or _Float128 */
  if (ir_is_bool(dst)) return ir_mk_bool(ir_to_bool(a));
  if (ir_is_integer(dst)) {
    int sg = ir_is_signed(dst);
    unsigned long long bits = ir_size_of(dst) * 8;
    char *r = ir_fo_ret(a.t, sg ? ir_s64() : ir_u64(), sg ? "to_s" : "to_u", ir_fmt("%s (const int %llu)", a.s, bits));
    if (ir_size_of(dst) == 8) return ir_mk_value(r, dst);
    return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(iconv %s %s)", ir_valtext(dst), r)), dst);
  }
  if (ir_is_f16(dst)) { /* rounded once from the exact value; the helper returns the _Float16 of the C convention (SSE) */
    return ir_mk_value(ir_fo_ret(a.t, ir_valtext(dst), ir_is_bf16(dst) ? "to_bf16" : "to_f16", a.s), dst);
  }
  if (ir_is_float(dst)) {
    return ir_mk_value(ir_fo_ret(a.t, ir_valtext(dst), ir_size_of(dst) == 4 ? "to_f32" : "to_f64", a.s), dst);
  }
  return ir_gap(dst, "conversion from a 16-byte floating object", 0, (int)eok_cast);
}

/* Assignment (scalar or aggregate, plain or compound). want_addr returns the address of the lhs. */
/* Value a converted to the arithmetic type dst (an integer or floating type). */
static ir_val ir_x87_conv(ir_val a, a_type_ptr dst);

static ir_val ir_conv_num(ir_val a, a_type_ptr dst)
{
  /* the same type: the same object (the 16-byte types print alike, so the kinds are compared as well) */
  if (strcmp(ir_valtext(dst), a.ty) == 0 && ir_is_x87(dst) == ir_is_x87(a.t) && ir_is_f128(dst) == ir_is_f128(a.t) &&
      ir_is_i128(dst) == ir_is_i128(a.t)) return ir_mk_value(a.s, dst);
  if (ir_is_i128(dst) || ir_is_i128(a.t)) return ir_i128_conv(a, dst);
  if (ir_is_fobj(dst) || ir_is_fobj(a.t)) return ir_x87_conv(a, dst);
  if (ir_is_integer(dst)) {
    if (ir_is_float(a.t)) return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(cf2i %s %s)", ir_valtext(dst), a.s)), dst);
    return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(iconv %s %s)", ir_valtext(dst), a.s)), dst);
  }
  if (ir_is_float(a.t)) return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(fconv %s %s)", ir_valtext(dst), a.s)), dst);
  return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(%s %s %s)", ir_is_signed(a.t) ? "i2f" : "u2f", ir_valtext(dst), a.s)), dst);
}

/* The type a compound assignment computes in (C's usual arithmetic conversions of the object and the right-hand
   side), as one of the two operand types, or NULL when that is neither (both narrower than int): the caller then
   computes in the object's type. EDG leaves the operands of `unsigned n; n /= 10UL;` in their own types. */
static a_type_ptr ir_common_type(a_type_ptr a, a_type_ptr b)
{
  if (a == NULL || b == NULL) return NULL;
  if (ir_is_f128(a) || ir_is_f128(b)) return ir_is_f128(a) ? a : b;
  if (ir_is_x87(a) || ir_is_x87(b)) return ir_is_x87(a) ? a : b;
  if (ir_is_float(a) || ir_is_float(b)) {
    if (ir_is_float(a) && ir_is_float(b)) return ir_size_of(a) >= ir_size_of(b) ? a : b;
    return ir_is_float(a) ? a : b;
  }
  if (ir_is_integer(a) && ir_is_integer(b) && !ir_is_bool(a) && !ir_is_bool(b)) {
    unsigned long long sa = ir_size_of(a), sb = ir_size_of(b);
    int ua = !ir_is_signed(a) && sa >= 4, ub = !ir_is_signed(b) && sb >= 4;
    if (sa < 4) sa = 4;
    if (sb < 4) sb = 4;
    if (sa > sb) return ir_size_of(a) == sa ? a : NULL;
    if (sb > sa) return ir_size_of(b) == sb ? b : NULL;
    if (ua || ub) {
      if (ua && ir_size_of(a) == sa) return a;
      if (ub && ir_size_of(b) == sb) return b;
      return NULL;
    }
    return ir_size_of(a) == sa ? a : (ir_size_of(b) == sb ? b : NULL);
  }
  return NULL;
}

static ir_val ir_assign(an_expr_node_ptr e, int want_addr)
{
  an_expr_operator_kind k = e->variant.operation.kind;
  an_expr_node_ptr a0 = ir_operand(e, 0);
  an_expr_node_ptr a1 = ir_operand(e, 1);
  ir_val lhs, rhs, nv;
  int ok = 1;
  if (k == eok_assign) {
    rhs = ir_rval(a1);
    lhs = ir_lval(a0);
    /* `reinterpret_cast<S &>(*p) = s` with p a float *: the left operand arrives with the pointee's type and the right one is
       the class. No assignment of a class to a scalar is left in a valid tree otherwise, so the class is what is copied. */
    if (ir_is_aggregate(rhs.t) && !ir_is_aggregate(lhs.t) && !ir_is_vec(rhs.t)) lhs = ir_mk_addr(lhs.s, rhs.t, lhs.vol);
    if (ir_is_aggregate(lhs.t)) {
      /* A temporary that is made of a constant (`c ? f() : std::vector<int>()`): the copy is what makes the object (see ir_obl). */
      if (ir_borrow && a0->kind == enk_variable && lhs.s[0] == '$' && a0->variant.variable.ptr->source_corresp.name == NULL &&
          ir_fact_var(a0->variant.variable.ptr) && !ir_fact_seen(a0->variant.variable.ptr))
        ir_obl_live(a0->variant.variable.ptr, lhs.s, ir_depth);
      ir_copy(lhs.t, lhs.s, rhs.s);
      ir_note(0, eok_assign, 1);
      return want_addr ? lhs : ir_mk_value(lhs.s, lhs.t);
    }
    ir_store_lv(lhs, rhs.s);
    ir_note(0, eok_assign, 1);
    return want_addr ? lhs : ir_assign_result(e, lhs, rhs);
  }
  {
    an_expr_operator_kind base = ir_compound_base(k, &ok);
    ir_val cur;
    if (!ok) return ir_gap(e->type, "assign-op", 0, (int)k);
    rhs = ir_rval(a1);
    lhs = ir_lval(a0);
    cur = ir_load(lhs);
    if (ir_is_vec(lhs.t)) { /* a vector: the operator's helper, then a copy into the left operand */
      nv = ir_vec_arith(base, lhs.t, cur, rhs);
      if (nv.s == NULL) return nv;
      ir_copy(lhs.t, lhs.s, nv.s);
      ir_note(0, k, 1);
      return want_addr ? lhs : ir_mk_value(lhs.s, lhs.t);
    }
    if ((base == eok_padd || base == eok_psubtract) && ir_is_i128(rhs.t)) rhs = ir_mk_value(ir_i128_count(rhs), ir_i64_type(0));
    if (base == eok_padd && !ir_is_pointer(lhs.t) && ir_is_pointer(rhs.t)) {      /* GNU C: `int += pointer` is the integer of the pointer sum */
      nv = ir_ptr_add(rhs.s, ir_conv_num(cur, ir_i64_type(0)).s, rhs.t, skip_typerefs(rhs.t)->variant.pointer.type);
      nv = ir_is_bool(lhs.t) ? ir_mk_value(ir_to_bool(nv), lhs.t) : ir_conv_num(ir_mk_value(ir_let("long", ir_fmt("(p2i long %s)", nv.s)), ir_i64_type(0)), lhs.t);
    } else if (base == eok_padd || base == eok_psubtract) {
      char *idx = rhs.s;
      a_type_ptr elem = skip_typerefs(lhs.t)->variant.pointer.type;
      if (base == eok_psubtract) idx = ir_neg_index(rhs);
      nv = ir_ptr_add(cur.s, idx, lhs.t, elem);
    } else {
      a_type_ptr ct = NULL;
      if (base != eok_shiftl && base != eok_shiftr && rhs.t != NULL) ct = ir_common_type(lhs.t, rhs.t);
      if (ct != NULL && strcmp(ir_valtext(ct), ir_valtext(lhs.t)) != 0) {
        /* compute in the common type, then convert back for the store (the right operand converted first: the order
           gcc gave the two conversions as arguments, which the expected IR has; see ir_float_builtin) */
        ir_val rc = ir_conv_num(rhs, ct);
        ir_val lc = ir_conv_num(cur, ct);
        nv = ir_arith(base, ct, lc, rc, ir_nsw_op(ct, a0, a1), &ok);
        if (ok) nv = ir_conv_num(nv, lhs.t);
      } else {
        /* (the front end converts the right operand to the left one's type, but not in every body that OpenMP has it
           scan again: `long_bit_field += i` in a loop of a class template's member. An integer of another size is not
           the value that the operation takes) */
        if (ct != NULL && ir_is_integer(lhs.t) && ir_is_integer(rhs.t) && ir_size_of(rhs.t) != ir_size_of(lhs.t)) rhs = ir_conv_num(rhs, lhs.t);
        nv = ir_arith(base, lhs.t, cur, rhs, ir_nsw_op(lhs.t, a0, a1), &ok);
      }
      if (!ok) return ir_gap(e->type, "assign-op", 0, (int)k);
    }
    ir_note(0, k, 1);
    ir_store_lv(lhs, nv.s);
    return want_addr ? lhs : ir_assign_result(e, lhs, nv);
  }
}

/* ++ and --. The value is the new value when pre, the old value otherwise. */
static ir_val ir_incr(an_expr_node_ptr e, int pre, int inc)
{
  an_expr_node_ptr a0 = ir_operand(e, 0);
  ir_val lhs = ir_lval(a0);
  ir_val cur = ir_load(lhs);
  ir_val nv;
  if (ir_is_pointer(lhs.t)) {
    a_type_ptr elem = skip_typerefs(lhs.t)->variant.pointer.type;
    nv = ir_ptr_add(cur.s, inc ? "(const long 1)" : "(const long -1)", lhs.t, elem);
  } else if (ir_is_i128(lhs.t)) {
    int ok = 1;
    ir_val one = ir_i128_lit(lhs.t, 1, 0);
    nv = ir_arith(inc ? eok_add : eok_subtract, lhs.t, cur, one, 0, &ok);
    if (!ok) return ir_gap(e->type, "incr", 0, (int)e->variant.operation.kind);
  } else if (ir_is_integer(lhs.t) && !ir_is_bool(lhs.t)) {
    int ok = 1;
    char *one = ir_fmt("(const %s 1)", ir_valtext(lhs.t));
    nv = ir_arith(inc ? eok_add : eok_subtract, lhs.t, cur, ir_mk_value(one, lhs.t), ir_nsw_op(lhs.t, a0, NULL), &ok);
    if (!ok) return ir_gap(e->type, "incr", 0, (int)e->variant.operation.kind);
  } else if (ir_is_fobj(lhs.t)) {
    int ok = 1;
    ir_val one = ir_x87_conv(ir_mk_value("(const int 1)", integer_type(ik_int)), lhs.t);
    nv = ir_x87_arith(inc ? eok_add : eok_subtract, lhs.t, cur, one, &ok);
  } else if (ir_is_float(lhs.t)) {
    char *one = ir_fmt("(const %s 1.0)", ir_valtext(lhs.t));
    nv = ir_mk_value(ir_let(ir_valtext(lhs.t),
                            ir_fmt("(%s %s %s %s)", inc ? "fadd" : "fsub", ir_valtext(lhs.t), cur.s, one)),
                     lhs.t);
  } else {
    return ir_gap(e->type, "incr", 0, (int)e->variant.operation.kind);
  }
  ir_store_lv(lhs, nv.s);
  ir_note(0, pre ? eok_pre_incr : eok_post_incr, 1);
  return pre ? ir_assign_result(e, lhs, nv) : cur;
}

/* The address of the va_list object an operand of a va_* operation names: an lvalue of the va_list array type (its
   address), or a pointer (a va_list parameter, which decays to a pointer to the tag). */
static char *ir_valist_addr(an_expr_node_ptr n)
{
  if (n != NULL && n->type != NULL && skip_typerefs(n->type)->kind == tk_array) return ir_lval(n).s;
  /* ILP32 (linux_i686): va_list is `char *`, the pointer to the next argument, which vastart, vaarg and va_copy read and write through
     the address of the object that holds it. */
  if (ir_valist_ptr) return ir_lval(n).s;
  /* AAPCS64's struct std::__va_list, an object */
  if (n != NULL && n->type != NULL && ir_is_aggregate(n->type) && n->is_lvalue) return ir_lval(n).s;
  return ir_rval(n).s;
}

/* The function type a call goes through: the routine's own type, or the pointee of a function pointer. */
static a_type_ptr ir_callee_fn_type(an_expr_node_ptr f)
{
  a_type_ptr t = f->kind == enk_routine ? f->variant.routine.ptr->type : f->type;
  if (t == NULL) return NULL;
  t = skip_typerefs(t);
  if (t->kind == tk_pointer) t = skip_typerefs(t->variant.pointer.type);
  return t->kind == tk_routine ? t : NULL;
}

/* GCC built-in functions (`__builtin_NAME`), which libstdc++'s headers call directly. Hint and query built-ins
   become values or markers; the bit operations (popcount, clz, ctz, ffs, parity, clrsb, bswap16/32/64) and the
   overflow-checked arithmetic are expanded inline (straight-line IR, no libgcc call, so a freestanding link works);
   every other built-in that has a C library function (`__builtin_memcpy`, `__builtin_strlen`, `__builtin_fabs`, ...)
   is a call of that function. `__builtin_alloca` is the (alloca N) node. A built-in that has no library function and
   no lowering here (`__builtin_frame_address`, `__builtin_ia32_*`, ...) is an (unsupported builtin NAME) marker, so
   the emitter refuses with the name instead of the program failing to link. docs/notes/pathb-hosted.md lists them. */

/* Small helpers for the expansions: typed constants and two-operand lets on IR type names. */
static int ir_osz_const(an_expr_node_ptr e, long long *v);

static char *ir_k(const char *ty, unsigned long long v)
{
  return ir_fmt("(const %s %llu)", ty, v);
}

static char *ir_o2(const char *op, const char *ty, const char *a, const char *b)
{
  return ir_let(ty, ir_fmt("(%s %s %s %s)", op, ty, a, b));
}

/* x shifted by the constant n (left or right; arithmetic when ty is signed). */
static char *ir_sh(int left, const char *ty, const char *a, int n)
{
  return ir_o2(left ? "cshl" : "cshr", ty, a, ir_fmt("(const int %d)", n));
}

static char *ir_cv(const char *ty, const char *a)
{
  return ir_let(ty, ir_fmt("(iconv %s %s)", ty, a));
}

/* Population count of the unsigned value x (type ut, bits wide): the parallel bit-sum. */
static char *ir_bi_popcount(const char *ut, int bits, const char *x)
{
  unsigned long long m1 = bits == 64 ? 0x5555555555555555ULL : 0x55555555ULL;
  unsigned long long m2 = bits == 64 ? 0x3333333333333333ULL : 0x33333333ULL;
  unsigned long long m4 = bits == 64 ? 0x0f0f0f0f0f0f0f0fULL : 0x0f0f0f0fULL;
  unsigned long long h01 = bits == 64 ? 0x0101010101010101ULL : 0x01010101ULL;
  char *t = ir_o2("and", ut, ir_sh(0, ut, x, 1), ir_k(ut, m1));
  char *x1 = ir_o2("wsub", ut, x, t);
  char *a = ir_o2("and", ut, x1, ir_k(ut, m2));
  char *b = ir_o2("and", ut, ir_sh(0, ut, x1, 2), ir_k(ut, m2));
  char *x2 = ir_o2("wadd", ut, a, b);
  char *c = ir_o2("and", ut, ir_o2("wadd", ut, x2, ir_sh(0, ut, x2, 4)), ir_k(ut, m4));
  return ir_sh(0, ut, ir_o2("wmul", ut, c, ir_k(ut, h01)), bits - 8);
}

/* Number of leading zero bits (bits for x == 0): smear the top bit down, count the zeros. */
static char *ir_bi_clz(const char *ut, int bits, const char *x)
{
  int s;
  char *v = (char *)x;
  for (s = 1; s < bits; s *= 2) v = ir_o2("or", ut, v, ir_sh(0, ut, v, s));
  return ir_o2("wsub", ut, ir_k(ut, (unsigned long long)bits), ir_bi_popcount(ut, bits, v));
}

/* Number of trailing zero bits (bits for x == 0): the bits below the lowest set bit are ~x & (x - 1). */
static char *ir_bi_ctz(const char *ut, int bits, const char *x)
{
  char *nx = ir_let(ut, ir_fmt("(not %s %s)", ut, x));
  char *m = ir_o2("wsub", ut, x, ir_k(ut, 1));
  return ir_bi_popcount(ut, bits, ir_o2("and", ut, nx, m));
}

/* Byte swap of the unsigned value x (type ut) of 2, 4 or 8 bytes: each byte moves to the mirrored position. */
static char *ir_bi_bswap(const char *ut, int bytes, const char *x)
{
  char *r = NULL;
  int i;
  for (i = 0; i < bytes; i++) {
    /* byte i of x (the top byte needs no mask: x has no bits above its width) moves to byte bytes - 1 - i */
    char *b = i == 0 ? (char *)x : ir_sh(0, ut, x, 8 * i);
    char *m;
    if (i != bytes - 1) b = ir_o2("and", ut, b, ir_k(ut, 255));
    m = i == bytes - 1 ? b : ir_sh(1, ut, b, 8 * (bytes - 1 - i));
    r = r == NULL ? m : ir_o2("or", ut, r, m);
  }
  return r;
}

/* The integer built-in NAME (popcount, clz, ctz, ffs, parity, clrsb, with an l or ll suffix) as (kind, bits). kind:
   1 popcount, 2 clz, 3 ctz, 4 ffs, 5 parity, 6 clrsb; 7 bswap16, 8 bswap32, 9 bswap64. 0: not one of them. */
static int ir_bit_name(const char *n, int *bits)
{
  static const struct { const char *base; int kind; } tab[] = {
    { "popcount", 1 }, { "clz", 2 }, { "ctz", 3 }, { "ffs", 4 }, { "parity", 5 }, { "clrsb", 6 },
  };
  size_t i;
  if (strcmp(n, "bswap16") == 0) { *bits = 16; return 7; }
  if (strcmp(n, "bswap32") == 0) { *bits = 32; return 8; }
  if (strcmp(n, "bswap64") == 0) { *bits = 64; return 9; }
  /* The x86 LZCNT and TZCNT instructions of <immintrin.h> (_lzcnt_u32, _tzcnt_u64, ...) and BMI's __tzcnt_u32: clz and ctz
     with the operand's width as the result for 0, which is what ir_bi_clz and ir_bi_ctz give. */
  if (strcmp(n, "ia32_lzcnt_u32") == 0) { *bits = 32; return 2; }
  if (strcmp(n, "ia32_lzcnt_u64") == 0) { *bits = 64; return 2; }
  if (strcmp(n, "ia32_tzcnt_u32") == 0) { *bits = 32; return 3; }
  if (strcmp(n, "ia32_tzcnt_u64") == 0) { *bits = 64; return 3; }
  for (i = 0; i < sizeof tab / sizeof tab[0]; i++) {
    size_t l = strlen(tab[i].base);
    if (strncmp(n, tab[i].base, l) != 0) continue;
    if (n[l] == '\0') { *bits = 32; return tab[i].kind; }
    if (strcmp(n + l, "l") == 0 || strcmp(n + l, "ll") == 0) { *bits = 64; return tab[i].kind; }
  }
  return 0;
}

/* The IR's 64-bit integer types, which long is only on an LP64 target. */
static const char *ir_u64(void) { return targ_sizeof_long == 8 ? "unsigned_long" : "unsigned_long_long"; }
static const char *ir_s64(void) { return targ_sizeof_long == 8 ? "long" : "long_long"; }

static ir_val ir_bit_builtin(an_expr_node_ptr e, int kind, int bits)
{
  an_expr_node_ptr arg = ir_operand(e, 1);
  const char *ut = bits == 64 ? ir_u64() : "unsigned_int";
  const char *st = bits == 64 ? ir_s64() : "int";
  ir_val a;
  char *x, *r = NULL;
  if (arg == NULL || ir_operand(e, 2) != NULL || !ir_is_integer(arg->type) || ir_is_i128(arg->type)) return ir_gap(e->type, "builtin bit operation (arguments)", 0, (int)eok_call);
  a = ir_rval(arg);
  if (kind == 7) ut = "unsigned_int"; /* bswap16 works in 32 bits and narrows at the end */
  x = ir_cv(ut, a.s);
  switch (kind) {
    case 1: r = ir_bi_popcount(ut, bits, x); break;
    case 2: r = ir_bi_clz(ut, bits, x); break;
    case 3: r = ir_bi_ctz(ut, bits, x); break;
    case 4: {
      /* ffs: the index (from 1) of the lowest set bit, 0 for 0. x ^ (x - 1) has the bits up to and including the lowest one. */
      char *pc = ir_bi_popcount(ut, bits, ir_o2("xor", ut, x, ir_o2("wsub", ut, x, ir_k(ut, 1))));
      char *nz = ir_cv(ut, ir_let("bool", ir_fmt("(ne %s %s %s)", ut, x, ir_k(ut, 0))));
      r = ir_o2("wmul", ut, pc, nz);
      break;
    }
    case 5: r = ir_o2("and", ut, ir_bi_popcount(ut, bits, x), ir_k(ut, 1)); break;
    case 6: {
      /* clrsb: the redundant sign bits are the leading zeros of ((x ^ (x >> (bits - 1))) << 1) | 1 (never zero). */
      char *sg = ir_cv(ut, ir_sh(0, st, ir_cv(st, a.s), bits - 1));
      char *y = ir_o2("xor", ut, x, sg);
      r = ir_bi_clz(ut, bits, ir_o2("or", ut, ir_sh(1, ut, y, 1), ir_k(ut, 1)));
      break;
    }
    case 7: r = ir_bi_bswap(ut, 2, ir_o2("and", ut, x, ir_k(ut, 65535))); break;
    case 8: r = ir_bi_bswap(ut, 4, x); break;
    default: r = ir_bi_bswap(ut, 8, x); break;
  }
  ir_note(0, eok_call, 1);
  return ir_mk_value(ir_cv(ir_valtext(e->type), r), e->type);
}

/* GCC 14's type-generic bit built-ins (<bit>'s countl_zero and friends call them): __builtin_clzg(x [, fallback]),
   __builtin_ctzg(x [, fallback]), __builtin_popcountg(x), __builtin_parityg(x). The width is the argument's type; the
   fallback is the result for x == 0 (without one, the value for 0 is unspecified). A narrow type is zero-extended into
   32 bits and its leading zeros are counted from there. Returns 1 when NAME is one of them and its lowering is in *out. */
static int ir_bit_generic(an_expr_node_ptr e, const char *name, ir_val *out)
{
  static const struct { const char *name; int kind; } tab[] = {
    { "clzg", 2 }, { "ctzg", 3 }, { "popcountg", 1 }, { "parityg", 5 }, { "ffsg", 4 }, { "clrsbg", 6 },
  };
  an_expr_node_ptr arg = ir_operand(e, 1), fb = ir_operand(e, 2);
  int kind = 0, bits, w, i;
  const char *ut;
  ir_val a;
  char *x, *r;
  for (i = 0; i < (int)(sizeof tab / sizeof tab[0]); i++) if (strcmp(name, tab[i].name) == 0) kind = tab[i].kind;
  if (kind == 0) return 0;
  /* EDG hands a narrow argument over after the integral promotion; the width that counts is the declared type's. */
  while (arg != NULL && arg->kind == enk_operation && arg->variant.operation.kind == eok_cast && arg->compiler_generated &&
         ir_operand(arg, 0) != NULL && ir_is_integer(ir_operand(arg, 0)->type) && !ir_is_i128(ir_operand(arg, 0)->type) &&
         ir_size_of(ir_operand(arg, 0)->type) < ir_size_of(arg->type))
    arg = ir_operand(arg, 0);
  if (arg == NULL || !ir_is_integer(arg->type)) {
    *out = ir_gap(e->type, "generic bit operation (argument)", 0, (int)eok_call);
    return 1;
  }
  if (ir_is_i128(arg->type) && (kind == 4 || kind == 6)) {
    *out = ir_gap(e->type, "generic bit operation (128-bit ffsg/clrsbg)", 0, (int)eok_call);
    return 1;
  }
  if (ir_is_i128(arg->type)) {
    /* a 128-bit value: the helpers of be/nfcxx_ldrt.c count over both halves; clz and ctz give 128 for 0 */
    ir_val v = ir_rval(arg);
    char *r128;
    if (kind == 1) r128 = ir_i128_ret("int", "popcount", v.s);
    else if (kind == 5) r128 = ir_o2("and", "int", ir_i128_ret("int", "popcount", v.s), ir_k("int", 1));
    else if (kind == 2) r128 = ir_i128_ret("int", "clz", v.s);
    else r128 = ir_i128_ret("int", "ctz", v.s);
    if (fb != NULL && (kind == 2 || kind == 3)) {
      ir_val f = ir_rval(fb);
      char *iszero = ir_o2("xor", "int", ir_i128_ret("int", "nz", v.s), ir_k("int", 1));
      r128 = ir_o2("wadd", "int", r128, ir_o2("wmul", "int", ir_o2("wsub", "int", ir_cv("int", f.s), r128), iszero));
    }
    ir_note(0, eok_call, 1);
    *out = ir_mk_value(ir_cv(ir_valtext(e->type), r128), e->type);
    return 1;
  }
  if (!ir_is_integer(arg->type)) {
    *out = ir_gap(e->type, "generic bit operation (argument)", 0, (int)eok_call);
    return 1;
  }
  bits = (int)(ir_size_of(arg->type) * 8);
  w = bits > 32 ? 64 : 32;
  ut = w == 64 ? ir_u64() : "unsigned_int";
  a = ir_rval(arg);
  x = ir_cv(ut, a.s);
  if (bits < w) x = ir_o2("and", ut, x, ir_k(ut, (1ULL << bits) - 1));
  switch (kind) {
    case 1: r = ir_bi_popcount(ut, w, x); break;
    case 5: r = ir_o2("and", ut, ir_bi_popcount(ut, w, x), ir_k(ut, 1)); break;
    case 2: r = ir_o2("wsub", ut, ir_bi_clz(ut, w, x), ir_k(ut, (unsigned long long)(w - bits))); break;
    case 4: {
      /* ffsg: as ffs, on the zero-extended value */
      char *pc = ir_bi_popcount(ut, w, ir_o2("xor", ut, x, ir_o2("wsub", ut, x, ir_k(ut, 1))));
      char *nz = ir_cv(ut, ir_let("bool", ir_fmt("(ne %s %s %s)", ut, x, ir_k(ut, 0))));
      r = ir_o2("wmul", ut, pc, nz);
      break;
    }
    case 6: {
      /* clrsbg: as clrsb on the value sign-extended from its own width (an unsigned type is read as signed); the
         extension adds w - bits redundant sign bits, which are taken off again */
      const char *st = w == 64 ? ir_s64() : "int";
      char *sx = ir_cv(st, x);
      char *sg, *y;
      if (bits < w) sx = ir_sh(0, st, ir_sh(1, st, sx, w - bits), w - bits);
      sg = ir_cv(ut, ir_sh(0, st, sx, w - 1));
      y = ir_o2("xor", ut, ir_cv(ut, sx), sg);
      r = ir_o2("wsub", ut, ir_bi_clz(ut, w, ir_o2("or", ut, ir_sh(1, ut, y, 1), ir_k(ut, 1))), ir_k(ut, (unsigned long long)(w - bits)));
      break;
    }
    default: r = ir_bi_ctz(ut, w, x); break;
  }
  if (fb != NULL && (kind == 2 || kind == 3)) {
    /* x == 0 gives the fallback: r + (fallback - r) * (x == 0) */
    ir_val f = ir_rval(fb);
    char *fv = ir_cv(ut, f.s);
    char *iszero = ir_o2("xor", ut, ir_cv(ut, ir_let("bool", ir_fmt("(ne %s %s %s)", ut, x, ir_k(ut, 0)))), ir_k(ut, 1));
    r = ir_o2("wadd", ut, r, ir_o2("wmul", ut, ir_o2("wsub", ut, fv, r), iszero));
  }
  ir_note(0, eok_call, 1);
  *out = ir_mk_value(ir_cv(ir_valtext(e->type), r), e->type);
  return 1;
}

/* The libm names of fpclassify and signbit on the argument's type. glibc has the bare names for a double (__fpclassify,
   __signbit) and an f suffix for a float. Apple's libm exports the bare names only for x86_64; on arm64 it has the typed
   __fpclassifyd/__fpclassifyf and __signbitd/__signbitf, so there the double name is suffixed too. */
#ifdef __APPLE__
#define IR_LIBM_TYPED(base, single) ((single) ? base "f" : base "d")
#else
#define IR_LIBM_TYPED(base, single) ((single) ? base "f" : base)
#endif

/* The result of fpclassify: c holds the target libm's FP_* class. The five class arguments (nan, inf, normal, subnormal, zero)
   are the program's own values, so when they are not the C library's, each class maps to its argument. */
static char *ir_fpclass_map(an_expr_node_ptr e, char *c)
{
#ifdef __APPLE__
  static const long long host[5] = { 1, 2, 4, 5, 3 };
#else
  static const long long elf[5] = { 0, 1, 4, 3, 2 };
  static const long long mingw[5] = { 0x100, 0x500, 0x400, 0x4400, 0x4000 };
  const long long *host = ir_win64() ? mingw : elf;
#endif
  const char *it = "int";
  long long cv;
  int same = 1, ci;
  char *sum;
  for (ci = 0; ci < 5; ci++)
    if (!ir_osz_const(ir_operand(e, ci + 1), &cv) || cv != host[ci]) same = 0;
  if (same) return c;
  sum = ir_k(it, 0);
  for (ci = 0; ci < 5; ci++) {
    char *eq = ir_cv(it, ir_let("bool", ir_fmt("(eq %s %s %s)", it, c, ir_k(it, (unsigned long long)host[ci]))));
    sum = ir_o2("wadd", it, sum, ir_o2("wmul", it, eq, ir_rval(ir_operand(e, ci + 1)).s));
  }
  return sum;
}

/* The floating-point classification and comparison built-ins (<cmath>'s isnan, isinf, isfinite, isnormal, signbit, fpclassify,
   isgreater ...): 1 when NAME is one and its lowering is in *out. None of the classifications may raise the invalid exception:
   x - x does for an infinity, and an ordered comparison with a NaN does on arm64 (fcmpe), so they are made of == and !=, which
   are quiet, and isnormal compares only a finite number. The comparisons are the ordered ones QBE has (false when unordered).
   The results are int. */
static int ir_float_builtin(an_expr_node_ptr e, const char *name, ir_val *out)
{
  static const char *const cmp[] = { "isgreater", "isgreaterequal", "isless", "islessequal", "islessgreater", "isunordered" };
  an_expr_node_ptr a1 = ir_operand(e, 1), a2 = ir_operand(e, 2);
  const char *it = ir_valtext(e->type);
  int k = -1, i;
  for (i = 0; i < 6; i++) if (strcmp(name, cmp[i]) == 0) k = i;
  if (k >= 0 && a1 != NULL && a2 != NULL && ir_is_float(a1->type) && ir_is_float(a2->type)) {
    ir_val x = ir_rval(a1), y = ir_rval(a2);
    const char *t = x.ty;
    char *r;
    /* The two tests are emitted in a fixed order, the second first: as arguments of one call their order was the
       compiler's (gcc's, which the expected IR has; a clang-built front end, the browser's, emitted the other). */
    if (k == 5) {
      char *ny = ir_cv(it, ir_let("bool", ir_fmt("(ne %s %s %s)", t, y.s, y.s)));
      char *nx = ir_cv(it, ir_let("bool", ir_fmt("(ne %s %s %s)", t, x.s, x.s)));
      r = ir_o2("or", it, nx, ny);
    } else if (k == 4) {
      char *gt = ir_cv(it, ir_let("bool", ir_fmt("(lt.f %s %s %s)", t, y.s, x.s)));
      char *lt = ir_cv(it, ir_let("bool", ir_fmt("(lt.f %s %s %s)", t, x.s, y.s)));
      r = ir_o2("or", it, lt, gt);
    } else {
      /* isgreater(x, y) is y < x, isgreaterequal y <= x, isless x < y, islessequal x <= y */
      static const char *const op[4] = { "lt.f", "le.f", "lt.f", "le.f" };
      int swap = k < 2;
      r = ir_cv(it, ir_let("bool", ir_fmt("(%s %s %s %s)", op[k], t, swap ? y.s : x.s, swap ? x.s : y.s)));
    }
    ir_note(0, eok_call, 1);
    *out = ir_mk_value(r, e->type);
    return 1;
  }
  if (strcmp(name, "fpclassify") == 0) {
    an_expr_node_ptr xa = ir_operand(e, 6);
    if (xa != NULL && ir_is_f16(xa->type)) {
      ir_val xh = ir_rval(xa);
      ir_note(0, eok_call, 1);
      *out = ir_mk_value(ir_let(it, ir_fmt("(call %s &\"__nfcxx_%s_fpclassify\" %s)", it, ir_is_bf16(xa->type) ? "bf16" : "f16", xh.s)), e->type);
      return 1;
    }
    if (xa != NULL && ir_is_float(xa->type) && ir_size_of(xa->type) <= 8) {
      /* libm's classification returns the FP_* values of the same <math.h> that supplied the five constants */
      ir_val x = ir_rval(xa);
      ir_note(0, eok_call, 1);
      *out = ir_mk_value(ir_fpclass_map(e, ir_let(it, ir_fmt("(call %s &\"%s\" %s)", it, IR_LIBM_TYPED("__fpclassify", ir_size_of(xa->type) == 4), x.s))), e->type);
      return 1;
    }
    return 0;
  }
  if ((strcmp(name, "isnan") == 0 || strcmp(name, "isinf") == 0 || strcmp(name, "isfinite") == 0 || strcmp(name, "isnormal") == 0 ||
       strcmp(name, "isinf_sign") == 0 || strcmp(name, "signbit") == 0) && a1 != NULL && ir_operand(e, 2) == NULL && ir_is_float(a1->type) &&
      ir_size_of(a1->type) <= 8) {
    ir_val x = ir_rval(a1);
    const char *t = x.ty;
    int single = ir_size_of(a1->type) == 4;
    char *r;
    ir_note(0, eok_call, 1);
    if (ir_is_f16(a1->type) && strcmp(name, "signbit") == 0) {
      ir_val xs = ir_rval(a1);
      ir_note(0, eok_call, 1);
      *out = ir_mk_value(ir_let(it, ir_fmt("(call %s &\"__nfcxx_%s_signbit\" %s)", it, ir_is_bf16(a1->type) ? "bf16" : "f16", xs.s)), e->type);
      return 1;
    }
    if (strcmp(name, "signbit") == 0) {
      *out = ir_mk_value(ir_let(it, ir_fmt("(call %s &\"%s\" %s)", it, IR_LIBM_TYPED("__signbit", single), x.s)), e->type);
      return 1;
    }
    {
      char *isnum = NULL, *plus = NULL, *minus = NULL;
      int normal = strcmp(name, "isnormal") == 0;
      if (strcmp(name, "isinf") != 0 && strcmp(name, "isinf_sign") != 0)
        isnum = ir_cv(it, ir_let("bool", ir_fmt("(eq %s %s %s)", t, x.s, x.s)));   /* not a NaN */
      if (strcmp(name, "isnan") != 0) {
        plus = ir_cv(it, ir_let("bool", ir_fmt("(eq %s %s (const %s +Infinity))", t, x.s, t)));
        minus = ir_cv(it, ir_let("bool", ir_fmt("(eq %s %s (const %s -Infinity))", t, x.s, t)));
      }
      if (strcmp(name, "isnan") == 0) {
        r = ir_o2("xor", it, isnum, ir_k(it, 1));
      } else if (strcmp(name, "isinf") == 0) {
        r = ir_o2("or", it, plus, minus);
      } else if (strcmp(name, "isinf_sign") == 0) {
        r = ir_o2("wsub", it, plus, minus);   /* 1, -1 or 0 */
      } else {
        r = ir_o2("and", it, isnum, ir_o2("xor", it, ir_o2("or", it, plus, minus), ir_k(it, 1)));   /* finite */
        if (normal) {
          /* and |x| >= the smallest normal number: compared only when x is finite */
          const char *mn = ir_is_bf16(a1->type) ? "1.17549435082228750797e-38" : ir_is_f16(a1->type) ? "6.103515625e-05" : single ? "1.17549435082228750797e-38" : "2.2250738585072013831e-308";
          int d = ir_depth;
          char *finite = ir_let("bool", ir_fmt("(ne %s %s %s)", it, r, ir_k(it, 0)));
          r = ir_let(it, ir_k(it, 0));
          ir_line(d, ir_fmt("(if %s", finite));
          ir_line(d + 1, "(then");
          ir_depth = d + 2;
          {
            char *big = ir_cv(it, ir_let("bool", ir_fmt("(le.f %s (const %s %s) %s)", t, t, mn, x.s)));
            char *small = ir_cv(it, ir_let("bool", ir_fmt("(le.f %s %s (const %s -%s))", t, x.s, t, mn)));
            ir_emit(ir_fmt("(set %s %s)", r, ir_o2("or", it, big, small)));
          }
          ir_close(1);
          ir_close(1);
          ir_depth = d;
        }
      }
    }
    *out = ir_mk_value(r, e->type);
    return 1;
  }
  return 0;
}

/* [su]?(add|sub|mul)(l|ll)?_overflow and the generic add/sub/mul_overflow[_p]: op 0 add, 1 sub, 2 mul; *pred is 1 for the
   _p predicates (no result pointer, the third argument is only a value of the result type). 1 when NAME is one. */
static int ir_ovf_op(const char *q)
{
  if (strncmp(q, "add", 3) == 0) return 0;
  if (strncmp(q, "sub", 3) == 0) return 1;
  if (strncmp(q, "mul", 3) == 0) return 2;
  return -1;
}

static int ir_ovf_name(const char *n, int *op, int *pred)
{
  const char *q = n;
  int sized = 0, o;
  *pred = 0;
  if ((q[0] == 's' || q[0] == 'u') && ir_ovf_op(q + 1) >= 0) { q++; sized = 1; }
  o = ir_ovf_op(q);
  if (o < 0) return 0;
  q += 3;
  if (sized && q[0] == 'l') { q++; if (q[0] == 'l') q++; } /* the C type of the sized forms: int, long, long long */
  *op = o;
  if (strcmp(q, "_overflow") == 0) return 1;
  if (!sized && strcmp(q, "_overflow_p") == 0) { *pred = 1; return 1; }
  return 0;
}

/* __builtin_add_overflow / sub_overflow / mul_overflow (A, B, &R) with GCC's meaning: R gets the exact result of the
   arithmetic on the mathematical integers A and B converted to R's type (wrapped), the value is whether the exact
   result did not fit R. A, B and R may be any integer types of any signedness and width up to 64 bits. The _p forms and
   the __builtin_[su]{add,sub,mul}{,l,ll}_overflow forms are the same with a value instead of the result pointer / with
   fixed types.
   Two lowerings. The textbook one, when A, B and R are one integer type (not bool): the wrapped result uses the wrapping
   operations (wadd, wsub, wmul) even in trap mode, unsigned add r < a, sub a < b, mul a != 0 && r / a != b, signed
   add ((a ^ r) & (b ^ r)) < 0, sub ((a ^ b) & (a ^ r)) < 0.
   The general one (signed multiply, mixed widths or signs): the operands are extended to 64 bits by their own signedness
   and the exact result is formed as a pair (hi, lo) of 64-bit words (a 128-bit two's complement integer: for add and
   sub the sum of the sign words and the carry or borrow; for multiply the product of the magnitudes, negated when the
   signs differ, with the unsigned 64-bit overflow of the magnitude product caught by a division). R receives lo
   truncated; the result fits R exactly when hi equals the sign extension of lo (all ones or zero for a signed R, zero
   for an unsigned R) and, for R narrower than 64 bits, lo equals its own truncation extended again. */
static ir_val ir_builtin_overflow(an_expr_node_ptr e, int op, int pred)
{
  an_expr_node_ptr n0 = ir_operand(e, 1), n1 = ir_operand(e, 2), n2 = ir_operand(e, 3);
  a_type_ptr rt;
  ir_val x, y, p;
  char *ov;
  int sg;
  const char *U = ir_u64();
  if (n0 == NULL || n1 == NULL || n2 == NULL || ir_operand(e, 4) != NULL) return ir_gap(e->type, "builtin overflow (arguments)", 0, (int)eok_call);
  if (pred) {
    rt = skip_typerefs(n2->type);
  } else {
    if (!ir_is_pointer(n2->type)) return ir_gap(e->type, "builtin overflow (result is not a pointer)", 0, (int)eok_call);
    rt = skip_typerefs(skip_typerefs(n2->type)->variant.pointer.type);
  }
  sg = ir_is_signed(rt);
  if (!ir_is_integer(rt) || ir_is_bool(rt) || !ir_is_integer(n0->type) || !ir_is_integer(n1->type) ||
      ir_size_of(n0->type) > 8 || ir_size_of(n1->type) > 8 || ir_size_of(rt) > 8) {
    return ir_gap(e->type, "builtin overflow (operand types)", 0, (int)eok_call);
  }
  x = ir_rval(n0);
  y = ir_rval(n1);
  p = pred ? ir_mk_void() : ir_rval(n2);
  if (!ir_is_bool(n0->type) && !ir_is_bool(n1->type) && ir_size_of(n0->type) == ir_size_of(rt) &&
      ir_size_of(n1->type) == ir_size_of(rt) && ir_is_signed(n0->type) == sg && ir_is_signed(n1->type) == sg &&
      !(sg && op == 2) && getenv("NFCXX_IR_OVF_GENERAL") == NULL) {
    ir_val r = ir_mk_value(ir_let(ir_valtext(rt), ir_fmt("(%s %s %s %s)", op == 0 ? "wadd" : op == 1 ? "wsub" : "wmul",
                                                          ir_valtext(rt), x.s, y.s)), rt);
    if (!pred) ir_store(rt, p.s, r.s, 0);
    if (!sg) {
      if (op == 0) {
        ov = ir_compare(eok_lt, r, x).s;
      } else if (op == 1) {
        ov = ir_compare(eok_lt, x, y).s;
      } else {
        int d = ir_depth;
        ov = ir_let("bool", "(const bool 0)");
        ir_line(d, ir_fmt("(if %s", ir_compare(eok_ne, x, ir_mk_value(ir_zero(rt), rt)).s));
        ir_line(d + 1, "(then");
        ir_depth = d + 2;
        {
          ir_val q = ir_mk_value(ir_let(ir_valtext(rt), ir_fmt("(cdiv %s %s %s)", ir_valtext(rt), r.s, x.s)), rt);
          ir_emit(ir_fmt("(set %s %s)", ov, ir_compare(eok_ne, q, y).s));
        }
        ir_close(1);
        ir_close(1);
        ir_depth = d;
      }
    } else {
      char *t1, *t2, *t3;
      /* add: (x ^ r) & (y ^ r); sub: (x ^ y) & (x ^ r) */
      if (op == 0) {
        t1 = ir_let(ir_valtext(rt), ir_fmt("(xor %s %s %s)", ir_valtext(rt), x.s, r.s));
        t2 = ir_let(ir_valtext(rt), ir_fmt("(xor %s %s %s)", ir_valtext(rt), y.s, r.s));
      } else {
        t1 = ir_let(ir_valtext(rt), ir_fmt("(xor %s %s %s)", ir_valtext(rt), x.s, y.s));
        t2 = ir_let(ir_valtext(rt), ir_fmt("(xor %s %s %s)", ir_valtext(rt), x.s, r.s));
      }
      t3 = ir_let(ir_valtext(rt), ir_fmt("(and %s %s %s)", ir_valtext(rt), t1, t2));
      ov = ir_compare(eok_lt, ir_mk_value(t3, rt), ir_mk_value(ir_zero(rt), rt)).s;
    }
    ir_note(0, eok_call, 1);
    return ir_mk_bool(ov);
  }
  {
    int sx = ir_is_signed(n0->type), sy = ir_is_signed(n1->type);
    unsigned long long wr = ir_size_of(rt) * 8ULL;
    char *zero = ir_k(U, 0);
    char *X = ir_cv(U, x.s), *Y = ir_cv(U, y.s);
    char *hx = sx ? ir_cv(U, ir_sh(0, ir_s64(), ir_cv(ir_s64(), x.s), 63)) : zero;
    char *hy = sy ? ir_cv(U, ir_sh(0, ir_s64(), ir_cv(ir_s64(), y.s), 63)) : zero;
    char *lo, *hi, *stored, *ext, *t, *ov64 = NULL;
    if (op != 2) {
      char *c;
      if (op == 0) {
        lo = ir_o2("wadd", U, X, Y);
        c = ir_cv(U, ir_let("bool", ir_fmt("(lt.u %s %s %s)", U, lo, X)));
        hi = ir_o2("wadd", U, ir_o2("wadd", U, hx, hy), c);
      } else {
        lo = ir_o2("wsub", U, X, Y);
        c = ir_cv(U, ir_let("bool", ir_fmt("(lt.u %s %s %s)", U, X, Y)));
        hi = ir_o2("wsub", U, ir_o2("wsub", U, hx, hy), c);
      }
    } else {
      /* magnitudes, their 64-bit product, and the sign mask (all ones when the exact product is negative) */
      char *mx = sx ? ir_o2("wsub", U, ir_o2("xor", U, X, hx), hx) : X;
      char *my = sy ? ir_o2("wsub", U, ir_o2("xor", U, Y, hy), hy) : Y;
      char *pr = ir_o2("wmul", U, mx, my);
      char *hn, *nz, *mask;
      int d = ir_depth;
      ov64 = ir_let("bool", "(const bool 0)");
      ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(ne %s %s %s)", U, mx, zero))));
      ir_line(d + 1, "(then");
      ir_depth = d + 2;
      {
        char *q = ir_o2("cdiv", U, pr, mx);
        ir_emit(ir_fmt("(set %s %s)", ov64, ir_let("bool", ir_fmt("(ne %s %s %s)", U, q, my))));
      }
      ir_close(1);
      ir_close(1);
      ir_depth = d;
      hn = ir_o2("xor", U, hx, hy);
      nz = ir_cv(U, ir_let("bool", ir_fmt("(ne %s %s %s)", U, pr, zero)));
      mask = ir_o2("wsub", U, zero, nz);
      hn = ir_o2("and", U, hn, mask);
      lo = ir_o2("wsub", U, ir_o2("xor", U, pr, hn), hn);
      hi = hn;
    }
    stored = ir_cv(ir_valtext(rt), lo);
    if (!pred) ir_store(rt, p.s, stored, 0);
    ext = sg ? ir_cv(U, ir_sh(0, ir_s64(), ir_cv(ir_s64(), lo), 63)) : zero;
    t = ir_o2("xor", U, hi, ext);
    if (wr < 64) t = ir_o2("or", U, t, ir_o2("xor", U, ir_cv(U, stored), lo));
    if (ov64 != NULL) t = ir_o2("or", U, t, ir_cv(U, ov64));
    ov = ir_let("bool", ir_fmt("(ne %s %s %s)", U, t, zero));
    ir_note(0, eok_call, 1);
    return ir_mk_bool(ov);
  }
}

/* __builtin_ia32_addcarryx_u32/u64 (CIN, A, B, &OUT) and __builtin_ia32_sbb_u32/u64: the ADC / SBB of the x86 intrinsics
   _addcarry_u64 and _subborrow_u64 ({fmt}'s uint128_fallback::operator+= uses the first). OUT gets A + B + CIN (A - B - CIN)
   wrapped to the type of *OUT; the value is the carry (borrow) out, 0 or 1, as an unsigned char. With R1 = A + B (A - B) the
   carry out is (R1 < A) | (R1 + CIN < R1), the borrow out (A < B) | (R1 < CIN). Straight-line IR, like the overflow builtins.
   GCC 14's and clang's __builtin_addc, addcl, addcll (A, B, CIN, &COUT) and subc, subcl, subcll are the same with the result as the
   value and the carry in *COUT, all of one unsigned type; the carry in is any value (*generic; {fmt} uses __builtin_addcll). */
static int ir_carry_name(const char *n, int *sub, int *generic)
{
  *generic = 0;
  if (strncmp(n, "addc", 4) == 0 || strncmp(n, "subc", 4) == 0) {
    if (n[4] != 0 && strcmp(n + 4, "l") != 0 && strcmp(n + 4, "ll") != 0) return 0;
    *sub = n[0] == 's';
    *generic = 1;
    return 1;
  }
  /* gcc spells them addcarryx and sbb, clang addcarry and subborrow */
  if (strncmp(n, "ia32_", 5) != 0) return 0;
  n += 5;
  if (strcmp(n, "addcarryx_u32") == 0 || strcmp(n, "addcarryx_u64") == 0 || strcmp(n, "addcarry_u32") == 0 ||
      strcmp(n, "addcarry_u64") == 0) { *sub = 0; return 1; }
  if (strcmp(n, "sbb_u32") == 0 || strcmp(n, "sbb_u64") == 0 || strcmp(n, "subborrow_u32") == 0 ||
      strcmp(n, "subborrow_u64") == 0) { *sub = 1; return 1; }
  return 0;
}

static ir_val ir_builtin_carry(an_expr_node_ptr e, int sub, int generic)
{
  an_expr_node_ptr n0 = ir_operand(e, 1), n1 = ir_operand(e, 2), n2 = ir_operand(e, 3), n3 = ir_operand(e, 4);
  a_type_ptr rt;
  ir_val c, x, y, p;
  const char *T;
  char *cin, *xs, *ys, *r1, *r2, *b1, *b2, *carry;
  if (n0 == NULL || n1 == NULL || n2 == NULL || n3 == NULL || ir_operand(e, 5) != NULL || !ir_is_pointer(n3->type) ||
      !ir_is_integer(n0->type) || !ir_is_integer(n1->type) || !ir_is_integer(n2->type)) {
    return ir_gap(e->type, "builtin addcarry (arguments)", 0, (int)eok_call);
  }
  rt = skip_typerefs(skip_typerefs(n3->type)->variant.pointer.type);
  if (!ir_is_integer(rt) || ir_is_signed(rt) || ir_is_bool(rt) || ir_size_of(rt) > 8) {
    return ir_gap(e->type, "builtin addcarry (result type)", 0, (int)eok_call);
  }
  T = ir_valtext(rt);
  c = ir_rval(n0);
  x = ir_rval(n1);
  y = ir_rval(n2);
  p = ir_rval(n3);
  if (generic) {
    ir_val first = c;
    c = y;
    y = x;
    x = first;
  }
  /* the carry in is any nonzero byte */
  cin = generic ? ir_cv(T, c.s) : ir_cv(T, ir_let("bool", ir_fmt("(ne unsigned_char %s %s)", ir_cv("unsigned_char", c.s), ir_k("unsigned_char", 0))));
  xs = ir_cv(T, x.s);
  ys = ir_cv(T, y.s);
  r1 = ir_o2(sub ? "wsub" : "wadd", T, xs, ys);
  r2 = ir_o2(sub ? "wsub" : "wadd", T, r1, cin);
  if (sub) {
    b1 = ir_let("bool", ir_fmt("(lt.u %s %s %s)", T, xs, ys));
    b2 = ir_let("bool", ir_fmt("(lt.u %s %s %s)", T, r1, cin));
  } else {
    b1 = ir_let("bool", ir_fmt("(lt.u %s %s %s)", T, r1, xs));
    b2 = ir_let("bool", ir_fmt("(lt.u %s %s %s)", T, r2, r1));
  }
  if (!generic) ir_store(rt, p.s, r2, 0);
  /* the two conversions in a fixed order: as arguments of one call their order was the compiler's (gcc's, a clang-built front end's differ) */
  b1 = ir_cv("unsigned_char", b1);
  b2 = ir_cv("unsigned_char", b2);
  carry = ir_o2("or", "unsigned_char", b1, b2);
  ir_note(0, eok_call, 1);
  if (generic) {
    ir_store(rt, p.s, ir_cv(T, carry), 0);
    return ir_mk_value(r2, e->type);
  }
  return ir_mk_value(carry, e->type);
}

/* SYCL kernel attributes: the top-level form (sycl-kernel-attr "NAME" (reqd-sub-group-size N)) after the function NAME, for
   [[sycl::reqd_sub_group_size(N)]] (a form of its own, which the other emitters skip). The attribute of a kernel lambda
   follows its parameters, so it appertains to the call operator's type (al_post_func); on a function it is the routine's.
   EDG knows the attribute only in this harness (scripts/setup-pathb.sh adds it to the attribute table: namespace sycl,
   one integral constant, evaluated in the template instance); the SPIR-V emitter runs the kernel with N-lane sub-groups. */
static void ir_kernel_attrs(a_routine_ptr rout)
{
  an_attribute_ptr lists[3];
  a_type_ptr t = rout->type;
  int k;
  lists[0] = rout->source_corresp.attributes;
  lists[1] = t != NULL ? t->source_corresp.attributes : NULL;
  t = t != NULL ? skip_typerefs(t) : NULL;
  lists[2] = t != NULL && t != rout->type ? t->source_corresp.attributes : NULL;
  for (k = 0; k < 3; k++) {
    an_attribute_ptr ap;
    for (ap = lists[k]; ap != NULL; ap = ap->next) {
      an_attribute_arg_ptr a = ap->arguments;
      if (ap->name == NULL || strcmp(ap->name, "reqd_sub_group_size") != 0) continue;
      if (ap->namespace_name == NULL || strcmp(ap->namespace_name, "sycl") != 0) continue;
      if (a == NULL || a->kind != aak_constant || a->variant.constant == NULL || a->variant.constant->kind != ck_integer) continue;
      fputs("(sycl-kernel-attr ", nf_out);
      nf_put_quoted_name(ir_rout_name(rout));
      fprintf(nf_out, " (reqd-sub-group-size %s))\n", ir_capture_constant(a->variant.constant));
      return;
    }
  }
}

/* The constant integer value of a built-in's argument, or -1 when it is not an integer constant. */
static long long ir_const_arg(an_expr_node_ptr n)
{
  while (n != NULL && n->kind == enk_operation && n->variant.operation.kind == eok_cast) n = ir_operand(n, 0);
  if (n == NULL || n->kind != enk_constant || n->variant.constant.ptr->kind != ck_integer) return -1;
  return atoll(ir_capture_constant(n->variant.constant.ptr));
}

/* Built-ins that no code here lowers and that have no C library function of the same name either: calling
   `__builtin_NAME` as a function would only fail at link time with a symbol nobody can explain. */
/* A built-in that a vector helper calls (docs/notes/pathb-vectors.md): an x86 one (__builtin_ia32_*), or any whose result or
   argument is a vector (__builtin_shuffle, ...). */
static int ir_vh_builtin_applies(an_expr_node_ptr e, const char *name)
{
  an_expr_node_ptr arg;
  if (strncmp(name, "ia32_", 5) == 0 && strcmp(name, "ia32_pause") != 0) return 1;
  if (ir_is_vec(e->type)) return 1;
  for (arg = ir_operand(e, 1); arg != NULL; arg = arg->next) if (ir_is_vec(arg->type)) return 1;
  return 0;
}

/* The call of a built-in in a helper: its arguments are the helper's, but an integer constant (an immediate, which the
   instruction encodes) is written into the body. */
static ir_val ir_vh_builtin(an_expr_node_ptr e, const char *name)
{
  ir_val ops[16];
  const char *cst[16];
  char *body = ir_fmt("__builtin_%s(", name);
  an_expr_node_ptr arg;
  int n = 0;
  for (arg = ir_operand(e, 1); arg != NULL; arg = arg->next, n++) {
    if (n == 16) return ir_gap(e->type, ir_fmt("builtin %s (vector helper: arguments)", name), 0, (int)eok_call);
    ops[n] = ir_rval(arg);
    cst[n] = NULL;
    if (ir_is_integer(ops[n].t) && !ir_is_i128(ops[n].t) && strncmp(ops[n].s, "(const ", 7) == 0) {
      const char *v = strrchr(ops[n].s, ' ');
      char *ct = ir_vh_ctype(ops[n].t);
      if (v != NULL && ct != NULL) cst[n] = ir_fmt("(%s)%.*s", ct, (int)strlen(v + 1) - 1, v + 1);
    }
    body = ir_fmt("%s%s%s", body, n ? ", " : "", cst[n] != NULL ? cst[n] : ir_vh_opnd(ops, n));
  }
  /* An element's number that the vector does not have (xsimd's _mm_extract_epi16(v, 9) behind an `if (9 < size)`) is an error, as with gcc,
     unless the call is dropped as dead: scripts/pathb-ssa-qbe.rb refuses this one. */
  if (n > 1 && (strncmp(name, "ia32_vec_ext_v", 14) == 0 || strncmp(name, "ia32_vec_set_v", 14) == 0) && cst[n - 1] != NULL) {
    long long lanes = atoi(name + 14), at = atoll(strchr(cst[n - 1], ')') + 1);
    if (lanes > 0 && (at < 0 || at >= lanes)) {
      ir_emit(ir_fmt("(eval (call void &\"__nfcxx_bad_selector.%lld\"))", lanes - 1));
      return ir_mk_value(ir_is_vec(e->type) ? ops[0].s : ir_zero(e->type), e->type);
    }
  }
  ir_note(0, eok_call, 1);
  return ir_vh_call(e->type, ir_fmt("%s)", body), ops, n, cst, ir_fmt("builtin %s", name));
}

static int ir_builtin_unlowerable(const char *n)
{
  static const char *const names[] = {
    "frame_address", "return_address", "extract_return_addr", "frob_return_addr", "dwarf_cfa", "unwind_init",
    "apply", "apply_args", "return", "setjmp", "longjmp", "nonlocal_goto", "cpu_is",
    "va_arg_pack", "va_arg_pack_len", "speculation_safe_value", "thread_pointer", "set_thread_pointer",
  };
  size_t i;
  if (strncmp(n, "ia32_", 5) == 0 && strcmp(n, "ia32_pause") != 0) return 1;
  for (i = 0; i < sizeof names / sizeof names[0]; i++) if (strcmp(n, names[i]) == 0) return 1;
  return 0;
}

/* __builtin_object_size(P, TYPE): the bytes from P to the end of the object P points into, when P is the address
   of a known object (a local or global variable, a member, an element at a constant index, a constant offset from
   one of those), otherwise "unknown": (size_t)-1 for TYPE 0 and 1, 0 for 2 and 3. Bit 0 of TYPE selects the closest
   surrounding sub-object (a member) instead of the whole object. As in gcc the pointer is not evaluated. Pointers
   read from variables, parameters, calls and allocations are unknown (gcc's -O0 answer; an optimizing gcc may know
   more, which the specification allows). A past-the-end or negative offset gives 0. */
typedef struct {
  unsigned long long total; /* size of the whole object */
  long long off;            /* offset of the pointer from the start of the object */
  long long lo, hi;         /* the surrounding sub-object, [lo, hi), for TYPE 1 */
  int vague;           /* TYPE 1 needs the member the front end folded away: see ir_osz_member */
  int folded;          /* the address was folded into a constant (EDG's address constant: the variable and an offset) */
  a_type_ptr var;      /* the folded variable's type */
} ir_osz;

static int ir_osz_class(a_type_ptr t)
{
  a_type_ptr s = skip_typerefs(t);
  return s->kind == tk_struct || s->kind == tk_class || s->kind == tk_union;
}

static int ir_osz_const(an_expr_node_ptr e, long long *v)
{
  a_boolean ovf = FALSE;
  if (e == NULL || e->kind != enk_constant || e->variant.constant.ptr->kind != ck_integer) return 0;
  *v = (long long)value_of_integer_constant(e->variant.constant.ptr, &ovf);
  return !ovf;
}

static int ir_osz_lval(an_expr_node_ptr e, ir_osz *o);

/* The address of a known object is the value of the pointer expression e. */
static int ir_osz_ptr(an_expr_node_ptr e, ir_osz *o)
{
  an_expr_operator_kind k;
  an_expr_node_ptr a0, a1;
  /* The front end folds the address of a global (`g`, `&g[2]`, `&gs.b`) into an address constant: the variable and
     a byte offset. The member that the offset names is not recorded, so TYPE 1 is answered only when the
     variable has no structure inside it, or the pointer is the whole object. */
  if (e != NULL && e->kind == enk_constant && e->variant.constant.ptr->kind == ck_address &&
      e->variant.constant.ptr->variant.address.kind == abk_variable) {
    a_variable_ptr var = e->variant.constant.ptr->variant.address.variant.variable;
    a_type_ptr s = skip_typerefs(var->type);
    if (ir_type_is_variable(var->type) || is_incomplete_type(var->type)) return 0;
    o->total = ir_size_of(var->type);
    o->off = (long long)e->variant.constant.ptr->variant.address.offset;
    o->lo = 0;
    o->hi = (long long)o->total;
    while (s->kind == tk_array) s = skip_typerefs(s->variant.array.element_type);
    o->folded = 1;
    o->var = var->type;
    if (ir_osz_class(s) && !(o->off == 0 && e->type != NULL && ir_is_pointer(e->type) &&
                             ir_size_of(skip_typerefs(e->type)->variant.pointer.type) == o->total)) {
      o->vague = 1;
    }
    return 1;
  }
  if (e == NULL || e->kind != enk_operation) return 0;
  k = e->variant.operation.kind;
  a0 = ir_operand(e, 0);
  a1 = ir_operand(e, 1);
  switch (k) {
    case eok_cast: {
      a_type_ptr to, from;
      if (a0 == NULL || a0->type == NULL || e->type == NULL) return 0;
      to = skip_typerefs(e->type);
      from = skip_typerefs(a0->type);
      if (to->kind != tk_pointer || from->kind != tk_pointer) return 0;
      /* a pointer conversion that adds no offset: to void or any non-class type (a conversion to a class type may be
         a derived-to-base conversion, which can add one) */
      if (ir_osz_class(to->variant.pointer.type)) return 0;
      return ir_osz_ptr(a0, o);
    }
    case eok_array_to_pointer:
    case eok_address_of:
      return a0 != NULL && ir_osz_lval(a0, o);
    case eok_padd:
    case eok_psubtract: {
      long long n;
      if (a0 == NULL || !ir_is_pointer(e->type) || !ir_osz_ptr(a0, o) || !ir_osz_const(a1, &n)) return 0;
      n *= (long long)ir_size_of(skip_typerefs(e->type)->variant.pointer.type);
      o->off += k == eok_padd ? n : -n;
      return 1;
    }
    default:
      return 0;
  }
}

/* The lvalue e is (part of) a known object. */
static int ir_osz_lval(an_expr_node_ptr e, ir_osz *o)
{
  if (e == NULL) return 0;
  if (e->kind == enk_variable) {
    a_variable_ptr var = e->variant.variable.ptr;
    a_type_ptr t = var->type;
    if (e->type == NULL || ir_type_is_variable(t) || is_incomplete_type(t) || ir_size_of(t) != ir_size_of(e->type)) return 0;
    if (ir_is_pointer(t) != ir_is_pointer(e->type)) return 0; /* a reference variable */
    o->total = ir_size_of(t);
    o->off = 0;
    o->lo = 0;
    o->hi = (long long)o->total;
    return 1;
  }
  if (e->kind != enk_operation) return 0;
  switch (e->variant.operation.kind) {
    case eok_dot_field:
    case eok_points_to_field: {
      an_expr_node_ptr a0 = ir_operand(e, 0), fe = ir_operand(e, 1);
      a_field_ptr f;
      long long fsz;
      if (a0 == NULL || fe == NULL || fe->kind != enk_field) return 0;
      f = fe->variant.field.ptr;
      if (f->is_bit_field || is_incomplete_type(f->type)) return 0;
      if (e->variant.operation.kind == eok_dot_field ? !ir_osz_lval(a0, o) : !ir_osz_ptr(a0, o)) return 0;
      fsz = (long long)ir_size_of(f->type);
      o->off += (long long)f->offset;
      o->lo = o->off;
      o->hi = o->off + fsz;
      return 1;
    }
    case eok_subscript: {
      an_expr_node_ptr a0 = ir_operand(e, 0), a1 = ir_operand(e, 1);
      long long n;
      if (a0 == NULL || e->type == NULL || !ir_osz_ptr(a0, o) || !ir_osz_const(a1, &n)) return 0;
      o->off += n * (long long)ir_size_of(e->type); /* an element is not a sub-object: lo and hi stay those of the array */
      return 1;
    }
    case eok_indirect:
      return ir_osz_ptr(ir_operand(e, 0), o);
    default:
      return 0;
  }
}

/* TYPE 1 of a folded address (EDG folds `&g.m` into the address of g plus an offset, and the builtin's `const void *`
   parameter erases the pointer's type, so the member the address names is not in the IR). What the offset allows is the
   set of sub-objects that could be the pointed-at object, and the answer is the candidate that all of them agree on:
     - every sub-object that starts at the offset (a member at any depth, an array element of a structure array, the
       whole object at offset 0, an array as a whole): its size;
     - when none starts there, the innermost scalar or array member that contains the offset: its end minus the offset
       (an array of scalars is one sub-object, its elements are not).
   A union, a class with a base class, or a variable-length array is not decided. The answer is sound: an address that is
   the start of two sub-objects of different sizes (`&g` and `&g.a` of a structure whose first member is an int) is unknown.
   Returns 1 with the answer in *out, else 0. */
static int ir_is_base_storage(a_class_type_supplement_ptr extra, a_field_ptr f);

#define IR_OSZ_STARTS 16
typedef struct {
  unsigned long long starts[IR_OSZ_STARTS];
  int nstarts;
  unsigned long long inner; /* the innermost containing scalar or array member, from the offset to its end */
  int has_inner;
  int bad;             /* a shape that is not decided */
} ir_osz_cand;

static void ir_osz_collect(a_type_ptr t, long long base, long long off, ir_osz_cand *c)
{
  a_type_ptr s = skip_typerefs(t);
  unsigned long long sz = ir_size_of(s);
  long long end = base + (long long)sz;
  if (c->bad || off < base || off >= end) return;
  if (base == off) {
    if (c->nstarts >= IR_OSZ_STARTS) {
      c->bad = 1;
      return;
    }
    c->starts[c->nstarts++] = sz;
  }
  switch (s->kind) {
    case tk_struct:
    case tk_class: {
      a_class_type_supplement_ptr extra = s->variant.class_struct_union.extra_info;
      a_field_ptr f;
      if (extra != NULL && extra->direct_base_classes != NULL) {
        c->bad = 1;
        return;
      }
      for (f = s->variant.class_struct_union.field_list; f != NULL; f = f->next) {
        long long fs;
        if (f->is_bit_field || f->is_optimized_empty_class || ir_is_base_storage(extra, f)) continue;
        fs = base + (long long)f->offset;
        if (ir_size_of(f->type) > 0 && off >= fs && off < fs + (long long)ir_size_of(f->type)) ir_osz_collect(f->type, fs, off, c);
      }
      return;
    }
    case tk_array: {
      a_type_ptr el = skip_typerefs(s->variant.array.element_type);
      unsigned long long esz = ir_size_of(el);
      if (s->variant.array.is_variable_size_array || el->kind == tk_union || el->kind == tk_array) {
        c->bad = 1;
        return;
      }
      if (el->kind == tk_struct || el->kind == tk_class) {
        long long i;
        if (esz == 0) {
          c->bad = 1;
          return;
        }
        i = (off - base) / (long long)esz;
        if (i < (long long)s->variant.array.variant.number_of_elements) ir_osz_collect(el, base + i * (long long)esz, off, c);
        return;
      }
      c->inner = (unsigned long long)(end - off);
      c->has_inner = 1;
      return;
    }
    case tk_union:
      c->bad = 1;
      return;
    default: /* a scalar: the innermost object containing the offset, if it is the deepest so far */
      c->inner = (unsigned long long)(end - off);
      c->has_inner = 1;
      return;
  }
}

static int ir_osz_member(a_type_ptr var, long long off, unsigned long long *out)
{
  ir_osz_cand c;
  int i;
  memset(&c, 0, sizeof c);
  if (off < 0) return 0;
  ir_osz_collect(var, 0, off, &c);
  if (c.bad) return 0;
  if (c.nstarts > 0) {
    for (i = 1; i < c.nstarts; i++) if (c.starts[i] != c.starts[0]) return 0;
    *out = c.starts[0];
    return 1;
  }
  if (c.has_inner) {
    *out = c.inner;
    return 1;
  }
  return 0;
}

static unsigned long long ir_object_size(an_expr_node_ptr e)
{
  long long ty = 0;
  ir_osz o;
  unsigned long long unknown;
  if (!ir_osz_const(ir_operand(e, 2), &ty) || ty < 0 || ty > 3) ty = 0;
  unknown = (ty & 2) ? 0ULL : ~0ULL;
  memset(&o, 0, sizeof o);
  if (!ir_osz_ptr(ir_operand(e, 1), &o)) return unknown;
  if ((ty & 1) && o.vague) {
    /* a folded address into a structure: the member the offset names (see ir_osz_member) */
    unsigned long long r;
    if (!o.folded || !ir_osz_member(o.var, o.off, &r)) return unknown;
    return r;
  }
  if (!(ty & 1)) {
    o.lo = 0;
    o.hi = (long long)o.total;
  }
  if (o.off < o.lo || o.off > o.hi) return 0;
  return (unsigned long long)(o.hi - o.off);
}


/* 1 when the call e of the built-in `name` (without the prefix) is lowered here; the value is in *out. */
static int ir_builtin_call(an_expr_node_ptr e, const char *name, ir_val *out)
{
  an_expr_node_ptr arg = ir_operand(e, 1);
  int op, pred, bits, kind, generic;
  if (ir_ovf_name(name, &op, &pred)) {
    *out = ir_builtin_overflow(e, op, pred);
    return 1;
  }
  if (ir_carry_name(name, &op, &generic)) {
    *out = ir_builtin_carry(e, op, generic);
    return 1;
  }
  if ((kind = ir_bit_name(name, &bits)) != 0) {
    *out = ir_bit_builtin(e, kind, bits);
    return 1;
  }
  if (ir_bit_generic(e, name, out)) return 1;
  if (ir_float_builtin(e, name, out)) return 1;
  /* __builtin_isdigit(c) is (unsigned)c - '0' <= 9, as gcc folds it (the kernel's isdigit is this builtin): not a call of the libc
     function, which a freestanding link does not have. */
  if (strcmp(name, "isdigit") == 0 && arg != NULL && ir_is_integer(arg->type) && !ir_is_bool(arg->type)) {
    ir_val a = ir_rval(arg);
    char *x = ir_cv("unsigned_int", a.s);
    char *d = ir_let("unsigned_int", ir_fmt("(wsub unsigned_int %s (const unsigned_int 48))", x));
    char *b = ir_let("bool", ir_fmt("(le.u unsigned_int %s (const unsigned_int 9))", d));
    ir_note(0, eok_call, 1);
    *out = ir_mk_value(ir_cv(ir_valtext(e->type), b), e->type);
    return 1;
  }
  if (strcmp(name, "expect") == 0 || strcmp(name, "expect_with_probability") == 0) {
    ir_val a = ir_rval(arg);
    ir_note(0, eok_call, 1);
    *out = a;
    return 1;
  }
  /* __builtin_clear_padding(&x), which libstdc++'s std::atomic<T> calls so that compare-exchange compares values: the six
     padding bytes of a long double are zeroed; a type with no padding (an integer, float, double, pointer) needs nothing. */
  if (strcmp(name, "clear_padding") == 0 && arg != NULL && ir_is_pointer(arg->type)) {
    a_type_ptr pt = skip_typerefs(skip_typerefs(arg->type)->variant.pointer.type);
    if (ir_is_x87(pt) || pt->kind == tk_integer || pt->kind == tk_float || pt->kind == tk_pointer) {
      ir_val p = ir_rval(arg);
      ir_note(0, eok_call, 1);
      if (ir_is_x87(pt)) {
        ir_val lo = ir_subobject(p.s, 10, integer_type(ik_unsigned_short), 0);
        ir_val hi = ir_subobject(p.s, 12, integer_type(ik_unsigned_int), 0);
        ir_emit(ir_fmt("(store unsigned_short %s (const unsigned_short 0))", lo.s));
        ir_emit(ir_fmt("(store unsigned_int %s (const unsigned_int 0))", hi.s));
      }
      *out = ir_mk_void();
      return 1;
    }
  }
  /* __builtin_is_constant_evaluated(): true only while the compiler evaluates a constant expression; code that runs is not. */
  if (strcmp(name, "is_constant_evaluated") == 0) {
    ir_note(0, eok_call, 1);
    *out = ir_mk_value(ir_fmt("(const %s 0)", ir_valtext(e->type)), e->type);
    return 1;
  }
  if (strcmp(name, "constant_p") == 0) {
    ir_note(0, eok_call, 1);
    *out = ir_mk_value(ir_fmt("(const %s 0)", ir_valtext(e->type)), e->type);
    return 1;
  }
  /* the classification built-ins on a _Float128 argument: helpers that take the object by address (be/nfcxx_ldrt.c). A
     long double argument goes to glibc's __isnanl and friends instead (ir_call). */
  if (arg != NULL && arg->next == NULL && arg->type != NULL && ir_is_f128(arg->type) &&
      (strcmp(name, "isnan") == 0 || strcmp(name, "isinf") == 0 || strcmp(name, "isfinite") == 0 ||
       strcmp(name, "isnormal") == 0 || strcmp(name, "signbit") == 0)) {
    ir_val x = ir_rval(arg);
    ir_note(0, eok_call, 1);
    *out = ir_mk_value(ir_fo_ret(arg->type, "int", name, x.s), e->type);
    return 1;
  }
  /* the classification and comparison built-ins on a long double or _Float128 argument (the last argument for fpclassify) */
  {
    an_expr_node_ptr last = arg;
    while (last != NULL && last->next != NULL) last = last->next;
    if (last != NULL && last->type != NULL && ir_is_fobj(last->type) &&
        (strcmp(name, "fpclassify") == 0 || strcmp(name, "isnormal") == 0)) {
      ir_val x = ir_rval(last);
      ir_note(0, eok_call, 1);
      {
        char *r = ir_fo_ret(last->type, "int", name[0] == 'f' ? "fpclassify" : "isnormal", x.s);
        *out = ir_mk_value(name[0] == 'f' ? ir_fpclass_map(e, r) : r, e->type);
      }
      return 1;
    }
    if (arg != NULL && arg->next != NULL && arg->type != NULL && ir_is_fobj(arg->type) && arg->next->type != NULL &&
        ir_is_fobj(arg->next->type)) {
      const char *h = strcmp(name, "isgreater") == 0 ? "gt" : strcmp(name, "isgreaterequal") == 0 ? "ge" :
                      strcmp(name, "isless") == 0 ? "lt" : strcmp(name, "islessequal") == 0 ? "le" :
                      strcmp(name, "isunordered") == 0 ? "isunordered" : strcmp(name, "islessgreater") == 0 ? "lg" : NULL;
      if (h != NULL) {
        ir_val x = ir_rval(arg);
        ir_val y = ir_rval(arg->next);
        char *r;
        ir_note(0, eok_call, 1);
        if (strcmp(h, "lg") == 0) {
          /* a < b || a > b (false for an unordered pair); a > b is emitted first (see ir_float_builtin) */
          char *gt = ir_fo_ret(arg->type, "int", "gt", ir_fmt("%s %s", x.s, y.s));
          char *lt = ir_fo_ret(arg->type, "int", "lt", ir_fmt("%s %s", x.s, y.s));
          r = ir_let("int", ir_fmt("(or int %s %s)", lt, gt));
        } else {
          r = ir_fo_ret(arg->type, "int", h, ir_fmt("%s %s", x.s, y.s));
        }
        *out = ir_mk_value(r, e->type);
        return 1;
      }
    }
  }
  if (strcmp(name, "object_size") == 0 || strcmp(name, "dynamic_object_size") == 0) {
    ir_note(0, eok_call, 1);
    *out = ir_mk_value(ir_fmt("(const %s %llu)", ir_valtext(e->type), ir_object_size(e)), e->type);
    return 1;
  }
  /* __builtin_trap is the instruction gcc uses (ud2 on x86-64): SIGILL. __builtin_unreachable is undefined
     behaviour when reached, and aborts like the other checked operations (SIGABRT). */
  if (strcmp(name, "unreachable") == 0 || strcmp(name, "trap") == 0) {
    ir_note(0, eok_call, 1);
    ir_emit(name[0] == 't' ? "(trap)" : "(unreachable)");
    *out = ir_is_void(e->type) ? ir_mk_void() : ir_mk_value(ir_zero(e->type), e->type);
    return 1;
  }
  /* __builtin_object_size(P, TYPE) without optimization: (size_t)-1 for types 0 and 1, 0 for types 2 and 3 (what gcc
     -O0 gives). P is not evaluated. */
  if (strcmp(name, "object_size") == 0 || strcmp(name, "dynamic_object_size") == 0) {
    long long t = ir_const_arg(ir_operand(e, 2));
    ir_note(0, eok_call, 1);
    *out = ir_mk_value(ir_k(ir_valtext(e->type), (t == 2 || t == 3) ? 0ULL : ~0ULL), e->type);
    return 1;
  }
  /* __builtin_assume_aligned(P, ALIGN [, OFFSET]) and __builtin_launder(P) are P. */
  if (strcmp(name, "assume_aligned") == 0 || strcmp(name, "launder") == 0) {
    an_expr_node_ptr rest;
    ir_val a = ir_rval(arg);
    for (rest = arg != NULL ? arg->next : NULL; rest != NULL; rest = rest->next) (void)ir_rval(rest);
    ir_note(0, eok_call, 1);
    *out = ir_mk_value(a.s, e->type);
    return 1;
  }
  /* __builtin_prefetch(ADDR [, RW [, LOCALITY]]) is a hint: the arguments are evaluated and nothing else happens. */
  if (strcmp(name, "prefetch") == 0) {
    an_expr_node_ptr a;
    for (a = arg; a != NULL; a = a->next) (void)ir_rval(a);
    ir_note(0, eok_call, 1);
    *out = ir_mk_void();
    return 1;
  }
  /* The x86 `pause` hint does nothing observable; a call of an empty function keeps it where it is (see (barrier)). */
  if (strcmp(name, "ia32_pause") == 0) {
    ir_note(0, eok_call, 1);
    ir_emit("(barrier)");
    *out = ir_mk_void();
    return 1;
  }
  /* __builtin_alloca(N) and the _with_align forms: dynamic stack storage that lives until the function returns. */
  if (strcmp(name, "alloca") == 0 || strcmp(name, "alloca_with_align") == 0 || strcmp(name, "alloca_with_align_and_max") == 0) {
    ir_val n;
    long long al = name[6] == '_' ? ir_const_arg(ir_operand(e, 2)) : 0;
    const char *rty;
    if (arg == NULL || !ir_is_integer(arg->type) || al < 0 || al > 32768 || (al > 0 && (al & (al - 1)) != 0)) {
      *out = ir_gap(e->type, "builtin alloca (alignment argument)", 0, (int)eok_call);
      return 1;
    }
    n = ir_rval(arg);
    /* `alloca` used without <alloca.h> is implicitly declared to return int; the value is still the 64-bit pointer (gcc
       gives the built-in its own type), so the IR value is a 64-bit integer then and a cast to a pointer keeps every bit */
    rty = ir_is_pointer(e->type) ? ir_valtext(e->type) : "unsigned_long";
    ir_note(0, eok_call, 1);
    if (al > 128) {
      /* more than the 16 bytes alloca gives: take A - 1 bytes more and round the address up */
      unsigned long long a = (unsigned long long)al / 8;
      char *sz = ir_o2("wadd", "unsigned_long", ir_cv("unsigned_long", n.s), ir_k("unsigned_long", a));
      char *raw = ir_let(rty, ir_fmt("(alloca %s)", sz));
      char *ad = ir_o2("wadd", "unsigned_long", ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", raw)), ir_k("unsigned_long", a - 1));
      char *rd = ir_o2("and", "unsigned_long", ad, ir_k("unsigned_long", ~(a - 1)));
      *out = ir_mk_value(ir_let(rty, ir_fmt("(i2p %s %s)", rty, rd)), e->type);
      return 1;
    }
    *out = ir_mk_value(ir_let(rty, ir_fmt("(alloca %s)", ir_cv("unsigned_long", n.s))), e->type);
    return 1;
  }
  /* __builtin_return_address(0) and __builtin_frame_address(0) (the kernel's _RET_IP_): QBE has no such operation, but gives
     every function a frame pointer (push %rbp; mov %rsp, %rbp), so a helper the driver appends (scripts/pathb-ssa-build) reads
     the caller's %rbp, or the return address at 8(%rbp). The IR forms are (retaddr) and (frameaddr); the inliner leaves a
     function that has one alone. A level other than 0 walks frames that need not be there: refused. __builtin_extract_return_addr
     and __builtin_frob_return_addr are the identity on x86-64 (no pointer authentication, no mode bit in the address). */
  if (strcmp(name, "return_address") == 0 || strcmp(name, "frame_address") == 0) {
    if (ir_const_arg(arg) != 0) {
      *out = ir_gap(e->type, ir_fmt("builtin %s of a level other than 0", name), 0, (int)eok_call);
      return 1;
    }
    ir_note(0, eok_call, 1);
    *out = ir_mk_value(ir_let(ir_valtext(e->type), name[0] == 'r' ? "(retaddr)" : "(frameaddr)"), e->type);
    return 1;
  }
  if ((strcmp(name, "extract_return_addr") == 0 || strcmp(name, "frob_return_addr") == 0) && arg != NULL) {
    ir_val a = ir_rval(arg);
    ir_note(0, eok_call, 1);
    *out = a;
    return 1;
  }
  /* __builtin_cpu_init() and __builtin_cpu_supports("feature") (x86): gcc reads its libgcc's __cpu_model; here the calls go to the
     helpers of be/nfcxx_ldrt.c, which ask the host compiler's own built-ins. (__builtin_cpu_is stays unlowered: its names move
     from one gcc version to the next.) */
  if (strcmp(name, "cpu_init") == 0) {
    ir_note(0, eok_call, 1);
    ir_emit("(eval (call void &\"__nfcxx_cpu_init\"))");
    *out = ir_mk_void();
    return 1;
  }
  if (strcmp(name, "cpu_supports") == 0 && arg != NULL) {
    ir_val a = ir_rval(arg);
    ir_note(0, eok_call, 1);
    *out = ir_mk_value(ir_let("int", ir_fmt("(call int &\"__nfcxx_cpu_supports\" %s)", a.s)), e->type);
    return 1;
  }
  /* csky (NFCXX_IR_CSKY_BUILTINS): calls QBE's csky back end writes in the calling function, with gcc's __builtin_setjmp
     buffer. The value of __builtin_longjmp is always 1. */
  if (getenv("NFCXX_IR_CSKY_BUILTINS") != NULL) {
    if (strcmp(name, "setjmp") == 0 && arg != NULL) {
      ir_val a = ir_rval(arg);
      ir_note(0, eok_call, 1);
      *out = ir_mk_value(ir_let("int", ir_fmt("(call int &\"__pathb_bsetjmp\" %s)", a.s)), e->type);
      return 1;
    }
    if (strcmp(name, "longjmp") == 0 && arg != NULL) {
      ir_val a = ir_rval(arg);
      ir_note(0, eok_call, 1);
      ir_emit(ir_fmt("(eval (call void &\"__pathb_blongjmp\" %s))", a.s));
      *out = ir_mk_void();
      return 1;
    }
    if (strcmp(name, "unwind_init") == 0) {
      ir_note(0, eok_call, 1);
      ir_emit("(eval (call void &\"__pathb_unwind_init\"))");
      *out = ir_mk_void();
      return 1;
    }
  }
  if (ir_vh_builtin_applies(e, name)) {
    *out = ir_vh_builtin(e, name);
    return 1;
  }
  if (ir_builtin_unlowerable(name)) {
    *out = ir_gap(e->type, ir_fmt("builtin %s (no lowering)", name), 0, (int)eok_call);
    return 1;
  }
  return 0;
}

/* The symbol a built-in's call goes to, or NULL when the name has no prefix. */
static const char *ir_builtin_sym(const char *name)
{
  if (name == NULL || strncmp(name, "__builtin_", 10) != 0) return NULL;
  return name + 10;
}

/* The integer type text of an N-byte atomic operand. */
static const char *ir_uty(int n)
{
  /* 8 bytes: unsigned long long where long is 4 (ILP32) */
  return n == 1 ? "unsigned_char" : n == 2 ? "unsigned_short" : n == 4 ? "unsigned_int"
                : targ_sizeof_long == 8 ? "unsigned_long" : "unsigned_long_long";
}

/* A full memory barrier (seq_cst fence): a locked read-modify-write of a private word through libatomic. On x86 any
   locked instruction is a full barrier; the call is opaque, so the compiler cannot reorder around it either. */
static void ir_full_fence(void)
{
  ir_val t = ir_temp(integer_type(ik_int));
  ir_emit(ir_fmt("(eval (call void &\"__atomic_fetch_or_4\" %s (const int 0) (const int 5)))", t.s));
}

/* Atomic built-ins that EDG leaves as calls of functions nothing exports (the sized `__atomic_{load,store,...}_N` names
   are libatomic's and need no help): __atomic_test_and_set, __atomic_clear, __atomic_thread_fence, __atomic_signal_fence,
   and the legacy `__sync_*` family (EDG calls them `__sync_fetch_and_add_4` ...; GCC expands them inline). They are
   lowered to calls of libatomic's `__atomic_*_N`, always sequentially consistent (stronger than any __sync_ order). */
static int ir_atomic_call(an_expr_node_ptr e, const char *name, ir_val *out)
{
  static const char *const ops[] = { "add", "sub", "or", "and", "xor", "nand" };
  an_expr_node_ptr a[4] = { NULL, NULL, NULL, NULL };
  ir_val v[4];
  int i, n = 0, mode = 0, op = -1, sz = 0;
  /* 1 signal fence, 2 full fence, 3 test_and_set, 4 clear, 5 fetch_OP, 6 OP_fetch, 7 bool cas, 8 val cas, 9 lock_test_and_set, 10 lock_release */
  if (strcmp(name, "__atomic_signal_fence") == 0) mode = 1;
  else if (strcmp(name, "__atomic_thread_fence") == 0 || strcmp(name, "__sync_synchronize") == 0) mode = 2;
  else if (strcmp(name, "__atomic_test_and_set") == 0) mode = 3;
  else if (strcmp(name, "__atomic_clear") == 0) mode = 4;
  else if (strncmp(name, "__sync_", 7) == 0) {
    const char *tail = strrchr(name, '_');
    char base[40];
    size_t bl;
    if (tail == NULL || tail <= name + 7) return 0;
    sz = atoi(tail + 1);
    bl = (size_t)(tail - (name + 7));
    if ((sz != 1 && sz != 2 && sz != 4 && sz != 8) || bl >= sizeof base) return 0;
    memcpy(base, name + 7, bl);
    base[bl] = '\0';
    for (i = 0; i < 6 && mode == 0; i++) {
      char want[40];
      snprintf(want, sizeof want, "fetch_and_%s", ops[i]);
      if (strcmp(base, want) == 0) { mode = 5; op = i; }
      snprintf(want, sizeof want, "%s_and_fetch", ops[i]);
      if (strcmp(base, want) == 0) { mode = 6; op = i; }
    }
    if (strcmp(base, "bool_compare_and_swap") == 0) mode = 7;
    else if (strcmp(base, "val_compare_and_swap") == 0) mode = 8;
    else if (strcmp(base, "lock_test_and_set") == 0) mode = 9;
    else if (strcmp(base, "lock_release") == 0) mode = 10;
  }
  if (mode == 0) return 0;
  for (a[0] = ir_operand(e, 1); a[n] != NULL && n < 3; n++) a[n + 1] = a[n]->next;
  for (i = 0; i < n; i++) v[i] = ir_rval(a[i]);
  if ((mode == 3 || mode == 4 || mode == 10) && n < 1) return 0;
  if ((mode == 5 || mode == 6 || mode == 9) && n < 2) return 0;
  if ((mode == 7 || mode == 8) && n < 3) return 0;
  ir_note(0, eok_call, 1);
  {
    const char *ty = ir_uty(sz), *rt = ir_valtext(e->type);
    switch (mode) {
      case 1:
        ir_emit("(barrier)");
        *out = ir_mk_void();
        return 1;
      case 2:
        ir_full_fence();
        *out = ir_mk_void();
        return 1;
      case 3: {
        char *old = ir_let("unsigned_char", ir_fmt("(call unsigned_char &\"__atomic_exchange_1\" %s (const unsigned_char 1) (const int 5))", v[0].s));
        *out = ir_mk_bool(ir_let("bool", ir_fmt("(ne unsigned_char %s (const unsigned_char 0))", old)));
        return 1;
      }
      case 4:
        ir_emit(ir_fmt("(eval (call void &\"__atomic_store_1\" %s (const unsigned_char 0) (const int 5)))", v[0].s));
        *out = ir_mk_void();
        return 1;
      case 5:
        *out = ir_mk_value(ir_let(rt, ir_fmt("(call %s &\"__atomic_fetch_%s_%d\" %s %s (const int 5))", rt, ops[op], sz, v[0].s, v[1].s)), e->type);
        return 1;
      case 6:
        *out = ir_mk_value(ir_let(rt, ir_fmt("(call %s &\"__atomic_%s_fetch_%d\" %s %s (const int 5))", rt, ops[op], sz, v[0].s, v[1].s)), e->type);
        return 1;
      case 7:
      case 8: {
        /* the expected value lives in a temporary that the exchange updates with the value it found */
        ir_val t = ir_temp(integer_type(sz == 1 ? ik_unsigned_char : sz == 2 ? ik_unsigned_short : sz == 4 ? ik_unsigned_int :
                                       targ_sizeof_long == 8 ? ik_unsigned_long : ik_unsigned_long_long));
        char *ok;
        ir_emit(ir_fmt("(store %s %s %s)", ty, t.s, ir_cv(ty, v[1].s)));
        ok = ir_let("bool", ir_fmt("(call bool &\"__atomic_compare_exchange_%d\" %s %s %s (const int 0) (const int 5) (const int 5))", sz, v[0].s, t.s, ir_cv(ty, v[2].s)));
        if (mode == 7) *out = ir_mk_value(ir_cv(rt, ok), e->type);
        else *out = ir_mk_value(ir_cv(rt, ir_let(ty, ir_fmt("(load %s %s)", ty, t.s))), e->type);
        return 1;
      }
      case 9:
        *out = ir_mk_value(ir_let(rt, ir_fmt("(call %s &\"__atomic_exchange_%d\" %s %s (const int 5))", rt, sz, v[0].s, v[1].s)), e->type);
        return 1;
      default:
        ir_emit(ir_fmt("(eval (call void &\"__atomic_store_%d\" %s (const %s 0) (const int 5)))", sz, v[0].s, ty));
        *out = ir_mk_void();
        return 1;
    }
  }
}

/* 1 when the asm entry is a single `pause` / `rep nop` / `rep; nop` / `nop` with no operands, no labels and at most
   "memory" and "cc" clobbers: an instruction with no effect the program can observe. 2 when it is such an instruction but
   declares a register clobber (the call that replaces it would not clobber that register: refused as asm-clobbers). */
static int ir_asm_is_nop(an_asm_entry_ptr ae)
{
  char norm[16];
  size_t k, m = 0, len;
  const char *t;
  a_named_register_list_ptr cl;
  if (ae == NULL || ae->asm_string == NULL || ae->asm_string->kind != ck_string || ae->is_asm_goto || ae->operands != NULL) return 0;
  t = ae->asm_string->variant.string.value;
  len = (size_t)ae->asm_string->variant.string.length;
  for (k = 0; k < len && t[k] != '\0'; k++) {
    char c = t[k];
    if (c == ' ' || c == '\t' || c == '\n' || c == ';') continue;
    if (m >= sizeof norm - 1) return 0;
    norm[m++] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
  }
  norm[m] = '\0';
  if (strcmp(norm, "pause") != 0 && strcmp(norm, "repnop") != 0 && strcmp(norm, "nop") != 0) return 0;
  for (cl = ae->clobbers; cl != NULL; cl = cl->next) if (cl->reg != anr_memory && cl->reg != anr_flags) return 2;
  return 1;
}

static void ir_abi_note(a_type_ptr t);
/* The type text of an aggregate in a call: `(struct "N")`, unqualified. */
static char *ir_abi_ty(a_type_ptr t)
{
  ir_abi_note(t);
  if (ir_x87_mem(t)) return (char *)"(struct \"__nfcxx_ld\")";
  if (ir_is_i128(t)) return (char *)"(struct \"__nfcxx_i128\")";
  if (ir_is_f128(t)) return (char *)"(struct \"__nfcxx_f128\")";
  if (ir_is_vec(t)) return ir_fmt("(struct \"__nfcxx_vec%llu\")", ir_size_of(t));
  return ir_capture_type(t, 1);
}

/* ---- long double results: the x87 thunks ----

   A function that returns a long double returns it in st(0), which QBE cannot read or write. Path B therefore defines
   such a function F under the name __nfcxx_ldr_F with one more, trailing, pointer parameter that receives the result
   (an ordinary function returning void), and calls through that name when F is defined in the translation unit or the
   call goes through a pointer. Two thunks, assembly generated by the emitter from the forms below, bridge to the C
   convention:
     (x87-thunk entry "F" LINKAGE INTS STACK)  defines F itself: calls __nfcxx_ldr_F with a stack buffer and loads st(0)
     (x87-thunk call "F" INTS STACK)           defines __nfcxx_x87c_F(args..., dst): calls F and stores st(0) at dst
   INTS is the number of integer registers the parameters use and STACK the bytes of stack arguments of F; the thunk
   shifts nothing, it copies the stack arguments (long doubles are passed in memory) and takes the extra pointer from
   the next integer register, or the stack word after the arguments when the six are used. */
#define IR_X87T_MAX 4096
static struct ir_x87t {
  char *sym;
  int entry;
} ir_x87t_tab[IR_X87T_MAX];
static int ir_x87t_n;

static void ir_x87_thunk(const char *sym, int entry, int kind, const char *linkage, int ints, unsigned long long stack)
{
  int i;
  for (i = 0; i < ir_x87t_n; i++)
    if (ir_x87t_tab[i].entry == entry && strcmp(ir_x87t_tab[i].sym, sym) == 0) return;
  if (ir_x87t_n >= IR_X87T_MAX) return;
  ir_x87t_tab[ir_x87t_n].sym = ir_dup(sym);
  ir_x87t_tab[ir_x87t_n].entry = entry;
  ir_x87t_n++;
  ir_buf_begin(&ir_out_types);
  if (entry == 2 || entry == 3) fprintf(nf_out, "(x87-thunk %s \"%s\" %d %llu)\n", entry == 3 ? "icallc" : "icall", sym, ints, stack);
  else if (entry) fprintf(nf_out, "(x87-thunk %s \"%s\" %s %d %llu)\n", kind == 2 ? "entryc" : "entry", sym, linkage, ints, stack);
  else fprintf(nf_out, "(x87-thunk %s \"%s\" %d %llu)\n", kind == 2 ? "callc" : "call", sym, ints, stack);
  ir_buf_end(&ir_out_types);
}

/* A call of a variadic routine defined elsewhere that returns long double: the thunk is specific to the call's shape, since
   the "..." arguments differ from call to call. (x87-thunk callv "F" INTS STACK SSE) defines
   __nfcxx_x87cv_F_I<INTS>S<STACK>V<SSE>(args..., dst) (callvc: _Complex long double): it copies the stack arguments, sets
   %al to SSE (the number of vector registers the arguments use, which a variadic callee reads), calls F and stores st(0)
   at dst. INTS, STACK and SSE count all the arguments, the variadic ones too. */
static char *ir_x87_vthunk(const char *sym, int kind, int ints, unsigned long long stack, int sse)
{
  char *key = ir_fmt("%s_I%dS%lluV%d", sym, ints, stack, sse);
  int i;
  for (i = 0; i < ir_x87t_n; i++)
    if (ir_x87t_tab[i].entry == 4 && strcmp(ir_x87t_tab[i].sym, key) == 0) return ir_fmt("__nfcxx_x87cv_%s", key);
  if (ir_x87t_n >= IR_X87T_MAX) return ir_fmt("__nfcxx_x87cv_%s", key);
  ir_x87t_tab[ir_x87t_n].sym = key;
  ir_x87t_tab[ir_x87t_n].entry = 4;
  ir_x87t_n++;
  ir_buf_begin(&ir_out_types);
  fprintf(nf_out, "(x87-thunk %s \"%s\" %d %llu %d)\n", kind == 2 ? "callvc" : "callv", sym, ints, stack, sse);
  ir_buf_end(&ir_out_types);
  return ir_fmt("__nfcxx_x87cv_%s", key);
}

/* ---- AArch64 thunk forms (scripts/pathb-a64-thunks.rb). The class string and the result letter describe the C view:
     (x87-thunk entry "F" LINKAGE "CLASSES" R)     F itself: C calls it, the thunk calls __nfcxx_ldr_F
     (x87-thunk call "F" "CLASSES" R)              __nfcxx_x87c_F: Path B calls it, the thunk calls F
     (x87-thunk callv "F" "CLASSES" R)             __nfcxx_x87cv_F_A<CLASSES>R<R>: one variadic call shape
     (x87-thunk icall "A<CLASSES>R<R>" "CLASSES" R) __nfcxx_x87i_A<CLASSES>R<R>: a call through a C pointer */
static char **ir_a64_tab;
static int ir_a64_n;

static void ir_a64_form(const char *kind, const char *name, const char *link, const char *cls, char res)
{
  int i;
  char *key = ir_fmt("%s|%s|%s|%s|%c", kind, name, link != NULL ? link : "", cls, res);
  for (i = 0; i < ir_a64_n; i++)
    if (strcmp(ir_a64_tab[i], key) == 0) return;
  if (ir_a64_n >= IR_X87T_MAX) return;
  ir_a64_tab = (char **)realloc(ir_a64_tab, sizeof *ir_a64_tab * (ir_a64_n + 1));
  ir_a64_tab[ir_a64_n++] = ir_keep(key);
  ir_buf_begin(&ir_out_types);
  if (link != NULL) fprintf(nf_out, "(x87-thunk %s \"%s\" %s \"%s\" %c)\n", kind, name, link, cls, res);
  else fprintf(nf_out, "(x87-thunk %s \"%s\" \"%s\" %c)\n", kind, name, cls, res);
  ir_buf_end(&ir_out_types);
}

/* The class string and result letter of a routine defined here (its scope's parameters). 0 when one is not described. */
static int ir_a64_sig_scope(a_scope_ptr scope, a_type_ptr ft, char *cls, size_t cap, char *res)
{
  a_variable_ptr p;
  size_t n = 0;
  char c;
  if (!ir_a64_res_letter(ft->variant.routine.return_type, res)) return 0;
  cls[0] = '\0';
  p = scope->variant.routine.parameters;
  if (p != NULL && ir_makes_first_arg_def(ft)) p = p->next; /* as in ir_a64_sig_ft */
  for (; p != NULL; p = p->next) {
    if (n + 1 >= cap || !ir_a64_letter(p->type, &c)) return 0;
    cls[n++] = c;
    cls[n] = '\0';
  }
  return 1;
}

/* The C-view thunk of a variadic call shape: the arguments of this call (cls, res) are the variadic ones too. */
static char *ir_a64_vthunk(const char *sym, const char *cls, char res)
{
  ir_a64_form("callv", sym, NULL, cls, res);
  return ir_fmt("__nfcxx_x87cv_%s_A%sR%c", sym, cls, res);
}

/* System V classification of one parameter of type t: *ints integer registers used so far, *sse vector registers,
   *stack bytes of stack arguments. 0 for a shape the thunks do not know (an aggregate of at most 16 bytes). */
static int ir_x87_param(a_type_ptr t, int *ints, int *sse, unsigned long long *stack)
{
  unsigned long long sz, al;
  a_type_ptr s;
  if (t == NULL) { /* a bool value */
    if (*ints < 6) (*ints)++; else *stack += 8;
    return 1;
  }
  s = skip_typerefs(t);
  sz = ir_size_of(s);
  al = ir_align_of(s);
  if (ir_is_f128(s)) return 0; /* SSE class in the C convention: no thunk knows it (a routine with one is called through a wrapper) */
  if (ir_x87_mem(s)) {
    *stack = (*stack + 15) / 16 * 16 + 16;
    return 1;
  }
  if (ir_is_i128(s)) { /* two integer registers, or 16 bytes of stack aligned to 16 when fewer than two are left */
    if (*ints + 2 <= 6) *ints += 2;
    else *stack = (*stack + 15) / 16 * 16 + 16;
    return 1;
  }
  if (s->kind == tk_integer || s->kind == tk_pointer || s->kind == tk_nullptr) {
    if (*ints < 6) (*ints)++; else *stack += 8;
    return 1;
  }
  if (s->kind == tk_float) {
    if (*sse < 8) (*sse)++; else *stack += 8;
    return 1;
  }
  if (s->kind == tk_class || s->kind == tk_struct || s->kind == tk_union) {
    if (sz <= 16) return 0;
    if (al < 8) al = 8;
    *stack = (*stack + al - 1) / al * al + (sz + 7) / 8 * 8;
    return 1;
  }
  return 0;
}

/* The address (or a call) of a routine returning long double that is defined elsewhere: the call thunk, classified
   from the routine's declared parameters. A shape the thunk cannot copy leaves the name without a thunk (link error). */
static void ir_x87_note_extern(a_routine_ptr r, const char *n)
{
  a_type_ptr ft = skip_typerefs(r->type);
  a_param_type_ptr p;
  int ints = 0, sse = 0;
  unsigned long long stack = 0;
  int kind = ir_x87_rout_kind(r);
  if (ir_a64_rout(r)) {
    char cls[256], res;
    if (ir_a64_sig_ft(ft, cls, sizeof cls, &res)) ir_a64_form("call", n, NULL, cls, res);
    return;
  }
  if (ft->variant.routine.extra_info == NULL) {
    ir_x87_thunk(n, 0, kind, NULL, 0, 0);
    return;
  }
  if (ft->variant.routine.extra_info->has_ellipsis) return;
  for (p = ft->variant.routine.extra_info->param_type_list; p != NULL; p = p->next)
    if (!ir_x87_param(p->type, &ints, &sse, &stack)) return;
  ir_x87_thunk(n, 0, kind, NULL, ints, stack);
}

/* Why the C-convention entry of routine r, defined here, cannot be made: a variadic routine (nothing can follow its
   "...") or a parameter the thunk cannot copy. NULL when the entry exists (ir_function defines it under the routine's own
   symbol with the same two conditions). */
static const char *ir_x87_entry_why(a_routine_ptr r)
{
  a_type_ptr ft = skip_typerefs(r->type);
  a_scope_ptr scope = scope_for_routine(r);
  a_variable_ptr param;
  int ints = 0, sse = 0;
  unsigned long long stack = 0;
  if (!ir_a64_rout(r) && ft->variant.routine.extra_info != NULL && ft->variant.routine.extra_info->has_ellipsis) return "variadic function returning long double";
  if (scope == NULL) return "long double function without a body";
  if (ir_a64_rout(r)) {
    char cls[256], res;
    return ir_a64_sig_scope(scope, ft, cls, sizeof cls, &res) ? NULL
           : "long double function with a small aggregate parameter";
  }
  for (param = scope->variant.routine.parameters; param != NULL; param = param->next) {
    if (!ir_x87_param(param->type, &ints, &sse, &stack)) return "long double function with a small aggregate parameter";
  }
  return NULL;
}

/* The value of the address of routine r (a function designator, a vtable slot, a static initializer). A routine that
   does not return long double, and a weakref, keep their symbol. A long double routine's address is its C-convention
   symbol: the entry that ir_function defines for it (a static one under its own name, local), or the C function it
   names when it is defined elsewhere. That is what non-Path-B code (C, libstdc++) calls through a pointer. Its trailing
   pointer form __nfcxx_ldr_NAME is for direct calls only. NULL, with the reason in *why, when no C-convention symbol
   exists (a variadic routine defined here). */
static const char *ir_rout_addr(a_routine_ptr r, const char **why)
{
  const char *n;
  *why = NULL;
  if (ir_nest_of(r) != NULL) {
    *why = "the address of a nested function that uses variables of the function around it";
    return NULL;
  }
  if (!ir_x87_ret_rout(r) || (r->is_weakref && has_gnu_routine_supp(r) && gnu_routine_supp(r)->aliased_routine != NULL))
    return ir_rout_name(r);
  n = ir_rout_sym(r);
  if (n == NULL || n[0] == '\0') {
    *why = "address of an unnamed long double function";
    return NULL;
  }
  if (r->is_weak) ir_weak_decl(r);
  if (r->function_def_number != NULL_function_def_number) {
    *why = ir_x87_entry_why(r);
    if (*why != NULL) return NULL;
  }
  return n;
}

/* The indirect call thunk for a call through a pointer to a function of type ft returning long double (complex: _Complex
   long double). Pointers hold the C-convention function (`&F` is F, see ir_rout_addr), so the call goes through
   __nfcxx_x87i_KEY (__nfcxx_x87ic_KEY): it takes the arguments of F, then the result pointer, then the callee, and calls
   the callee with the C convention. KEY names the integer registers and the stack bytes of the parameters (ir_x87_param),
   which the thunk needs to find the result pointer and the callee. Returns the symbol, or NULL with the reason in *why
   for a function type the thunk cannot describe. */
static char *ir_x87_icall(a_type_ptr ft, int complex, const char **why)
{
  int ints = 0, sse = 0;
  unsigned long long stack = 0;
  a_param_type_ptr p;
  char *key;
  if (ft == NULL || ft->kind != tk_routine) {
    *why = "call through a pointer of unknown function type";
    return NULL;
  }
  if (ft->variant.routine.extra_info == NULL) {
    *why = "call through an unprototyped pointer to a long double function";
    return NULL;
  }
  if (ft->variant.routine.extra_info->has_ellipsis) {
    *why = "call through a pointer to a variadic function returning long double";
    return NULL;
  }
  if (ir_a64_on()) {
    char cls[256], res;
    char *k64;
    if (!ir_a64_sig_ft(ft, cls, sizeof cls, &res)) {
      *why = "call through a pointer to a long double function with a small aggregate parameter";
      return NULL;
    }
    k64 = ir_fmt("A%sR%c", cls, res);
    ir_a64_form("icall", k64, NULL, cls, res);
    return ir_fmt("__nfcxx_x87i_%s", k64);
  }
  for (p = ft->variant.routine.extra_info->param_type_list; p != NULL; p = p->next) {
    if (!ir_x87_param(p->type, &ints, &sse, &stack)) {
      *why = "call through a pointer to a long double function with a small aggregate parameter";
      return NULL;
    }
  }
  key = ir_fmt("I%dS%llu", ints, stack);
  ir_x87_thunk(key, complex ? 3 : 2, 0, NULL, ints, stack);
  return ir_fmt("__nfcxx_x87i%s_%s", complex ? "c" : "", key);
}

/* Does a routine type take or return a _Float128? (docs/notes/pathb-float128.md, "Calls of C functions") */
static int ir_sig_has_f128(a_type_ptr ft)
{
  a_param_type_ptr p;
  if (ft == NULL) return 0;
  if (ir_is_f128(ft->variant.routine.return_type)) return 1;
  if (ft->variant.routine.extra_info == NULL) return 0;
  for (p = ft->variant.routine.extra_info->param_type_list; p != NULL; p = p->next)
    if (ir_is_f128(p->type)) return 1;
  return 0;
}

/* Does a routine type take or return a vector? (an SSE register in the C convention: docs/notes/pathb-vectors.md) */
static int ir_is_vec_agg(a_type_ptr t);
static int ir_sig_has_vec(a_type_ptr ft)
{
  a_param_type_ptr p;
  if (ft == NULL) return 0;
  if (ir_is_vec(ft->variant.routine.return_type) || ir_is_vec_agg(ft->variant.routine.return_type)) return 1;
  if (ft->variant.routine.extra_info == NULL) return 0;
  for (p = ft->variant.routine.extra_info->param_type_list; p != NULL; p = p->next)
    if (ir_is_vec(p->type) || ir_is_vec_agg(p->type)) return 1;
  return 0;
}

/* The C symbols (linkage names) that a wrapper in be/nfcxx_ldrt.c serves: __nfcxx_f128w_ + the name. */
static int ir_f128_wrapped(const char *sym)
{
  static const char *const tab[] = {
    "fabsf128",
    "nanf128", "nansf128", "nansq", "huge_valf128",
    "_ZSt8to_charsPcS_DF128_",
    "_ZSt8to_charsPcS_DF128_St12chars_format",
    "_ZSt8to_charsPcS_DF128_St12chars_formati",
    "acosf128", "acoshf128", "asinf128", "asinhf128", "atanf128", "atanhf128",
    "cbrtf128", "ceilf128", "cosf128", "coshf128", "erfcf128", "erff128",
    "exp2f128", "expf128", "expm1f128", "floorf128", "lgammaf128",
    "log10f128", "log1pf128", "log2f128", "logbf128", "logf128",
    "nearbyintf128", "rintf128", "roundf128", "sinf128", "sinhf128",
    "sqrtf128", "tanf128", "tanhf128", "tgammaf128", "truncf128",
    "atan2f128", "copysignf128", "fdimf128", "fmaxf128", "fminf128",
    "fmodf128", "hypotf128", "nextafterf128", "powf128", "remainderf128",
    "fmaf128",
    "ilogbf128",
    "ldexpf128", "scalbnf128", "scalblnf128",
    "frexpf128", "modff128", "remquof128",
    "llrintf128", "llroundf128", "lrintf128", "lroundf128",
    "__iseqsigf128", "__issignalingf128",
  };
  size_t i;
  for (i = 0; i < sizeof tab / sizeof tab[0]; i++) if (strcmp(sym, tab[i]) == 0) return 1;
  return 0;
}

/* Call of a routine or through a function pointer. Aggregate arguments are copied into temporaries and passed as
   (byval TYPE ADDR); an aggregate result is written to a temporary passed as the first argument, (sret TYPE ADDR). The
   emitter turns both into the C calling convention of the target (docs/notes/pathb-hosted.md, "Aggregates by value").
   A long double argument is a (byval (struct "__nfcxx_ld") ADDR) of 16 bytes in memory; a long double result is
   written through a trailing pointer (see the x87 thunks above). */
static ir_val ir_call_to(an_expr_node_ptr e);
static a_routine_ptr ir_omp_variant_of(a_routine_ptr r);
static void ir_intr_target(a_routine_ptr r);
/* A call. With OpenMP's `declare variant`, the function that is called can be another one here (ir_omp_variant_of). */
static ir_val ir_call(an_expr_node_ptr e)
{
  an_expr_node_ptr f = ir_operand(e, 0);
  if (f != NULL && f->kind == enk_routine) {
    a_routine_ptr r = f->variant.routine.ptr, to = ir_omp_variant_of(r);
    if (to != r) {
      ir_val v;
      f->variant.routine.ptr = to;
      v = ir_call_to(e);
      f->variant.routine.ptr = r;
      return v;
    }
    if (r->always_inline) ir_intr_target(r);
  }
  return ir_call_to(e);
}

static int ir_intr_only(a_routine_ptr r);
static char *ir_omp_function_isas(void);
/* A call of an intrinsic whose instruction sets (`target("avx2")`) the function being lowered does not have: gcc's "inlining failed in call to
   'always_inline' ...: target specific option mismatch", which configure checks look for. A call that the passes drop is no error, so the call
   is marked with one of a function of this name, which the emitter refuses (scripts/pathb-ssa-qbe.rb). */
static void ir_intr_target(a_routine_ptr r)
{
  static a_routine_ptr caller;
  static char *has;
  char *p, *e;
  if (ir_cur_scope == NULL || !ir_intr_only(r) || ir_intr_only(ir_cur_scope->variant.routine.ptr)) return;
  p = ir_target_of(r);
  if (*p == '\0') return;
  if (caller != ir_cur_scope->variant.routine.ptr) {
    caller = ir_cur_scope->variant.routine.ptr;
    has = ir_omp_function_isas();
    if (has != NULL) has = strdup(has);
  }
  if (has == NULL || *has == '?') return;
  for (; *p != '\0'; p = e) {
    const char *const *n;
    char *w;
    p += strspn(p, "\", \t");
    e = p + strcspn(p, "\", \t");
    if (e == p) break;
    w = ir_fmt("%.*s", (int)(e - p), p);
    for (n = nfcxx_omp_isa_names(); *n != NULL && strcmp(*n, w) != 0; n++) ;
    if (*n == NULL || strstr(has, ir_fmt("|%s|", w)) != NULL) continue;
    ir_emit(ir_fmt("(eval (call void &\"__nfcxx_target_mismatch.%s\"))", r->source_corresp.name));
    return;
  }
}

static ir_val ir_call_to(an_expr_node_ptr e)
{
  an_expr_node_ptr f = ir_operand(e, 0);
  an_expr_node_ptr arg;
  char *callee;
  char *args = ir_dup("");
  int xk = ir_x87_kind(e->type);
  /* AArch64 (IR_A64_ABI): the routine's thunks (a64_thk: a routine with a long double parameter or result, not variadic);
     a variadic call with a long double argument uses the call thunk of its own shape (a64_ldarg, a64_act: the classes
     of the arguments as the thunk takes them) */
  int a64_thk = ir_a64_on() && f->kind == enk_routine && ir_a64_rout(f->variant.routine.ptr);
  a_type_ptr a64_ft = ir_a64_on() ? ir_callee_fn_type(f) : NULL;
  int a64_var = a64_ft != NULL && a64_ft->kind == tk_routine && a64_ft->variant.routine.extra_info != NULL &&
                a64_ft->variant.routine.extra_info->has_ellipsis;
  int a64_ldarg = 0, a64_bad = 0;
  const char *a64_cname = NULL; /* the C symbol of a routine called directly (its builtin name, when it is one) */
  char a64_act[256];
  size_t a64_n = 0;
  a64_act[0] = '\0';
  int f128w = 0; /* a routine defined elsewhere with a _Float128 in its signature: called through its wrapper */
  if (xk == 2 && !ir_a64_on() && f->kind == enk_routine && ir_x87_rout_kind(f->variant.routine.ptr) == 0) xk = 0; /* EDG runtime: sret */
  int agg_ret = (ir_is_cabi_agg(e->type) || ir_is_sseobj(e->type)) && xk == 0;
  int x87_ret = xk != 0;
  int x87_first = 0; /* variadic callee: the result pointer is the first argument */
  int vthunk = 0;    /* variadic callee defined elsewhere: a call thunk made for the shape of this call */
  const char *thunk_sym = NULL; /* x87 result of a routine defined elsewhere: the C symbol the call thunk calls */
  char *indirect_fp = NULL;     /* a call through a function pointer: its value (the callee of the indirect call thunk) */
  ir_val sret = ir_mk_void();
  ir_val ldres = ir_mk_void();
  const char *obj_op = NULL;       /* the first argument, when it is a whole local object of class type (flag only) */
  a_variable_ptr obj_var = NULL;
  if (IR_A64_ABI && !ir_a64_on() && ir_a64_refuse_sig(ir_callee_fn_type(f)))
    return ir_gap(e->type, "call of a long double function on aarch64 (NFCXX_LONG_DOUBLE_ABI=off)", 0, (int)eok_call);
  if (f->kind == enk_routine) {
    /* a `__builtin_` name the unit defines itself (mrustc's C defines __builtin_ctz64 and __builtin_clz64) is the
       unit's own function, not a built-in */
    const char *bsym = f->variant.routine.ptr->function_def_number == NULL_function_def_number
                           ? ir_builtin_sym(f->variant.routine.ptr->source_corresp.name) : NULL;
    ir_note(2, enk_routine, 1);
    if (bsym != NULL) {
      ir_val bv;
      if (ir_builtin_call(e, f->variant.routine.ptr->source_corresp.name + 10, &bv)) return bv;
    } else if (f->variant.routine.ptr->source_corresp.name != NULL &&
               strcmp(f->variant.routine.ptr->source_corresp.name, "alloca") == 0 &&
               f->variant.routine.ptr->function_def_number == NULL_function_def_number) {
      /* <alloca.h>'s `alloca` declared as a function (EDG does not apply the macro): the same dynamic stack storage */
      ir_val bv;
      if (ir_builtin_call(e, "alloca", &bv)) return bv;
    } else if (f->variant.routine.ptr->source_corresp.name != NULL &&
               (strncmp(f->variant.routine.ptr->source_corresp.name, "__sync_", 7) == 0 ||
                strncmp(f->variant.routine.ptr->source_corresp.name, "__atomic_", 9) == 0)) {
      ir_val bv;
      if (ir_atomic_call(e, f->variant.routine.ptr->source_corresp.name, &bv)) return bv;
    }
    if (bsym != NULL && ir_operand(e, 1) != NULL && ir_operand(e, 1)->type != NULL && ir_is_x87(ir_operand(e, 1)->type)) {
      /* type-generic classification built-ins on a long double: glibc's __isnanl and friends take it in memory */
      static const char *const tab[][2] = { { "isnan", "__isnanl" }, { "isinf", "__isinfl" }, { "isfinite", "__finitel" },
                                            { "signbit", "__signbitl" } };
      size_t i;
      for (i = 0; i < sizeof tab / sizeof tab[0]; i++) if (strcmp(bsym, tab[i][0]) == 0) bsym = tab[i][1];
    }
    a64_cname = bsym != NULL ? bsym : ir_rout_sym(f->variant.routine.ptr);
    if (bsym == NULL && f->variant.routine.ptr->function_def_number == NULL_function_def_number &&
        ir_sig_has_vec(ir_callee_fn_type(f)))
      return ir_gap(e->type, ir_fmt("call of %s (vector in the signature, defined elsewhere)", ir_rout_name(f->variant.routine.ptr)), 0, (int)eok_call);
    if (f->variant.routine.ptr->function_def_number == NULL_function_def_number &&
        ir_sig_has_f128(ir_callee_fn_type(f))) {
      /* a routine defined elsewhere that takes or returns a _Float128 (an SSE register in the C convention), a library
         built-in such as fabsf128 included: its wrapper (be/nfcxx_ldrt.c) takes the operands by address and the result
         through a first pointer, which it returns in rax (the hidden pointer of a memory-class result) */
      a_type_ptr ft = ir_callee_fn_type(f);
      const char *sym = bsym != NULL ? bsym : ir_rout_name(f->variant.routine.ptr);
      if (!ir_f128_wrapped(sym)) return ir_gap(e->type, ir_fmt("call of %s (_Float128 signature, no wrapper)", sym), 0, (int)eok_call);
      if (ft->variant.routine.extra_info != NULL && ft->variant.routine.extra_info->has_ellipsis)
        return ir_gap(e->type, ir_fmt("call of %s (variadic, _Float128)", sym), 0, (int)eok_call);
      f128w = 1;
      callee = ir_fmt("&\"__nfcxx_f128w_%s\"", sym);
    } else if ((x87_ret || a64_thk) && (bsym != NULL || f->variant.routine.ptr->function_def_number == NULL_function_def_number)) {
      thunk_sym = bsym != NULL ? bsym : ir_name_or(ir_rout_sym(f->variant.routine.ptr), "fn");
      callee = ir_fmt("&\"__nfcxx_x87c_%s\"", thunk_sym);
    } else {
      callee = ir_fmt("&\"%s\"", bsym != NULL ? bsym : ir_rout_name(f->variant.routine.ptr));
    }
  } else {
    ir_val fv = ir_rval(f);
    ir_nonnull(f, fv); /* a call through a null function pointer traps (stage 2, gap 9) */
    callee = fv.s;
    indirect_fp = fv.s;
  }
  if (x87_ret) {
    a_type_ptr ft = ir_callee_fn_type(f);
    if (ft != NULL && ft->variant.routine.extra_info != NULL && ft->variant.routine.extra_info->has_ellipsis) {
      /* variadic: the result pointer goes first, like (sret ...), since nothing can follow the "..." arguments; there is
         no C-convention entry for such a function, so one defined elsewhere cannot be called */
      if (thunk_sym != NULL) vthunk = 1; /* the call thunk of this call's shape (ir_x87_vthunk) takes the result pointer last */
      else if (indirect_fp != NULL && ir_a64_on()) vthunk = 1; /* the indirect call thunk of this call's shape */
      else if (indirect_fp != NULL) return ir_gap(e->type, "call through a pointer to a variadic function returning long double", 0, (int)eok_call);
      else if (ir_a64_on() && f->kind == enk_routine) {
        /* AArch64: the C convention has the result in q0, so the call goes through the thunk of its shape, as above */
        thunk_sym = ir_name_or(a64_cname, "fn");
        vthunk = 1;
      }
      else x87_first = 1;
    }
    ldres = ir_temp(e->type);
    if (x87_first) args = ir_fmt("%s %s", args, ldres.s);
  }
  if (agg_ret) {
    sret = ir_temp(e->type);
#if defined(__aarch64__)
    /* A _Float128 result of a wrapper (be/nfcxx_ldrt.c, __nfcxx_f128w_): the wrapper takes the result pointer as its first
       ordinary argument. (sret ...) would pass it in x8, the AArch64 indirect-result register, which the wrapper does not
       read. The call is void (the wrapper's own return value is not used), so nothing else changes. */
    if (f128w) args = ir_fmt("%s %s", args, sret.s);
    else
#endif
    args = ir_fmt("%s (sret %s %s)", args, ir_abi_ty(e->type), sret.s);
  }
  if (f->kind == enk_routine && ir_nest_of(f->variant.routine.ptr) != NULL) {  /* a nested function: its environment first */
    char *env = ir_nest_env_of(ir_nest_of(f->variant.routine.ptr));
    if (env == NULL) return ir_gap(e->type, "the environment of a nested function", 0, (int)eok_call);
    args = ir_fmt("%s %s", args, env);
  }
  int hid_dest = 0; /* the first operand is the destination of a lowered class result (AArch64 only: below) */
#if defined(__aarch64__)
  /* A copy-elided class result that EDG lowered into the first parameter (ir_makes_first_arg): the call says so with
     (hidden-dest T DEST). The SSA route passes DEST as the callee's result pointer in x8 (AAPCS64) through a thunk, so the
     callee builds the object in DEST itself (no copy: a std::string's buffer may point into it). The first operand is
     the destination, not an argument (scripts/pathb-ssa-qbe.rb, call_parts). */
  a_type_ptr hid_ft = ir_callee_fn_type(f);   /* a pointer callee too: a virtual call takes the same convention */
  if (!agg_ret && ir_is_void(e->type) && hid_ft != NULL && hid_ft->variant.routine.extra_info != NULL &&
      hid_ft->variant.routine.extra_info->value_returned_as_parameter &&
      !hid_ft->variant.routine.extra_info->return_value_parameter_follows_this &&
      !ir_is_cdtor_call(f, 0) && !ir_is_cdtor_call(f, 1) && ir_operand(e, 1) != NULL) {
    ir_val d = ir_rval(ir_operand(e, 1));
    a_type_ptr dt = d.t != NULL ? skip_typerefs(d.t) : NULL;
    if (dt != NULL && dt->kind == tk_pointer && ir_is_cabi_agg(dt->variant.pointer.type)) {
      hid_dest = 1;
      args = ir_fmt("%s (hidden-dest %s %s)", args, ir_abi_ty(dt->variant.pointer.type), d.s);
    }
  }
  if (!hid_dest && !agg_ret && ir_is_void(e->type) && hid_ft != NULL && hid_ft->variant.routine.extra_info != NULL &&
      hid_ft->variant.routine.extra_info->value_returned_as_parameter && !ir_is_cdtor_call(f, 0) && !ir_is_cdtor_call(f, 1))
    return ir_gap(e->type, "call of a class-result function without its result object", 0, (int)eok_call);
#endif
  {
    int ints = 0, sse = 0, shape_ok = 1;
    unsigned long long stack = 0;
    const char *rref[32]; /* the operands of the rvalue-reference arguments (flag only) */
    int nrref = 0, k, idx, nargs = 0;
    if (ir_borrow) for (arg = ir_operand(e, 1); arg != NULL; arg = arg->next) nargs++;
    for (arg = ir_operand(e, 1), idx = 0; arg != NULL; arg = arg->next, idx++) {
      if (hid_dest && idx == 0) continue; /* the destination: (sret ...) above */
      an_expr_node_ptr obj = ir_borrow && idx == 0 && !agg_ret && !x87_ret ? ir_obj_arg_uncast(arg) : NULL;
      ir_val a = obj != NULL ? ir_mk_value(ir_lval(obj).s, arg->type) : ir_rval(arg);
      if (ir_borrow && nrref < 32 && ir_is_rref_type(ir_arg_param_type(f, idx, nargs))) rref[nrref++] = a.s;
      if (ir_borrow && idx == 0 && !agg_ret && !x87_ret && a.s[0] == '$' &&
          (obj_var = obj != NULL ? obj->variant.variable.ptr : ir_obj_arg(arg)) != NULL) obj_op = a.s;
      if (ir_a64_on()) {
        char c = 0;
        if (ir_a64_letter(a.t, &c)) {
          if (a64_n + 1 < sizeof a64_act) { a64_act[a64_n++] = c; a64_act[a64_n] = '\0'; }
          if (c == 'L' || c == 'C') a64_ldarg = 1;
        } else {
          a64_bad = 1;
        }
      } else if (thunk_sym != NULL && !ir_x87_param(a.t, &ints, &sse, &stack)) {
        shape_ok = 0;
      }
      if (f128w && ir_is_f128(a.t)) { /* a wrapper takes the _Float128 by address */
        args = ir_fmt("%s %s", args, a.s);
      } else if (ir_is_memval(a.t)) {
        ir_val tmp = ir_temp(a.t);
        ir_copy(a.t, tmp.s, a.s);
        args = ir_fmt("%s (byval %s %s)", args, ir_abi_ty(a.t), tmp.s);
      } else {
        args = ir_fmt("%s %s", args, a.s);
      }
    }
    /* The moves of this call: a (rref-arg OP) right before the call (flag only). */
    for (k = 0; k < nrref; k++) ir_emit(ir_fmt("(rref-arg %s)", rref[k]));
    if (ir_a64_on() && a64_ldarg && a64_var) {
      /* a variadic call with a long double argument: its own call thunk (the C convention of every argument) */
      /* (a function defined here too: QBE's prologue, or the entry thunk of one with a named long double, saves q0 to q7 for va_arg) */
      if (indirect_fp == NULL && thunk_sym == NULL) thunk_sym = ir_name_or(a64_cname, "fn");
      vthunk = 1;
    }
    if (ir_a64_on() && a64_thk && thunk_sym == NULL) {
      /* a routine defined here with a long double in its signature: its definition takes the trailing result pointer only
         when every parameter is described (ir_function), so the call must agree with that */
      char cls[256], res;
      if (!ir_a64_sig_ft(a64_ft, cls, sizeof cls, &res))
        return ir_gap(e->type, "call of a function returning long double with a small aggregate argument", 0, (int)eok_call);
    }
    if (ir_a64_on() && thunk_sym != NULL) {
      char cls[256], res;
      if (a64_bad) return ir_gap(e->type, "call of a function with a long double ABI the thunks do not describe", 0, (int)eok_call);
      if (vthunk) {
        if (!ir_a64_res_letter(e->type, &res)) return ir_gap(e->type, "call of a variadic function with a long double result", 0, (int)eok_call);
        callee = ir_fmt("&\"%s\"", ir_a64_vthunk(thunk_sym, a64_act, res));
      } else {
        if (!ir_a64_sig_ft(a64_ft, cls, sizeof cls, &res)) return ir_gap(e->type, "call of a function returning long double with a small aggregate argument", 0, (int)eok_call);
        ir_a64_form("call", thunk_sym, NULL, cls, res);
      }
    } else if (thunk_sym != NULL) {
      if (!shape_ok) return ir_gap(e->type, "call of a function returning long double with a small aggregate argument", 0, (int)eok_call);
      if (vthunk) callee = ir_fmt("&\"%s\"", ir_x87_vthunk(thunk_sym, xk, ints, stack, sse));
      else ir_x87_thunk(thunk_sym, 0, xk, NULL, ints, stack);
    }
  }
  if (x87_ret && !x87_first) args = ir_fmt("%s %s", args, ldres.s);
  if ((x87_ret || (ir_a64_on() && (vthunk || ir_a64_needs(a64_ft)))) && indirect_fp != NULL) {
    /* A pointer's function is the C-convention function: the indirect call thunk takes the pointer after the result
       pointer and calls it (docs/notes/pathb-longdouble.md, "Calling convention"). */
    const char *why = NULL;
    char *th = NULL;
    if (vthunk) { /* AArch64, variadic: the classes of this call's arguments, as in ir_a64_vthunk */
      char res, *k64;
      if (a64_bad || !ir_a64_res_letter(e->type, &res)) return ir_gap(e->type, "call of a function with a long double ABI the thunks do not describe", 0, (int)eok_call);
      k64 = ir_fmt("A%sR%c", a64_act, res);
      ir_a64_form("icall", k64, NULL, a64_act, res);
      th = ir_fmt("__nfcxx_x87i_%s", k64);
    } else {
      th = ir_x87_icall(ir_callee_fn_type(f), xk == 2, &why);
    }
    if (th == NULL) return ir_gap(e->type, why, 0, (int)eok_call);
    callee = ir_fmt("&\"%s\"", th);
    args = ir_fmt("%s %s", args, indirect_fp);
  }
  /* A variadic callee: (variadic N) gives the number of leading ARGs (the hidden result pointer included)
     that match named parameters; the rest are the "..." arguments. */
  {
    a_type_ptr ft = ir_callee_fn_type(f);
    if (!vthunk && ft != NULL && ft->variant.routine.extra_info != NULL && ft->variant.routine.extra_info->has_ellipsis) {
      a_param_type_ptr p;
      int named = (agg_ret || x87_first) ? 1 : 0;
      if (f->kind == enk_routine && ir_nest_of(f->variant.routine.ptr) != NULL) named++;
      for (p = ft->variant.routine.extra_info->param_type_list; p != NULL; p = p->next) named++;
      callee = ir_fmt("%s (variadic %d)", callee, named);
    }
  }
  /* A temporary of class type is registered when the call that makes it starts (see ir_obl). */
  if (obj_op != NULL && !ir_fact_seen(obj_var) && ir_makes_first_arg(f)) {
    ir_emit(ir_fmt("\005%s\002(drop-live %s)\002", obj_op, obj_op + 1));
  }
  ir_note(0, eok_call, 1);
  if (ir_is_void(e->type) || agg_ret || x87_ret) {
    ir_emit(ir_fmt("(eval (call void %s%s))", callee, args));
    if (obj_op != NULL && ir_is_cdtor_call(f, 1)) { /* the destructor has run: the object's lifetime is over */
      ir_obl_add(obj_op);
      ir_emit(ir_fmt("(drop-state %s)", obj_op + 1));
    }
    if (agg_ret) return ir_mk_addr(sret.s, e->type, 0);
    if (x87_ret) return ir_is_aggregate(e->type) ? ir_mk_addr(ldres.s, e->type, 0) : ir_mk_value(ldres.s, e->type);
    return ir_mk_void();
  }
  return ir_mk_value(ir_let(ir_valtext(e->type), ir_fmt("(call %s %s%s)", ir_valtext(e->type), callee, args)), e->type);
}

/* enk_result_of_overriding_function: the body of an IA-64 this-adjusting thunk (for example the destructor of a
   second base class) or of a covariant-return wrapper calls the underlying function with the thunk's own
   parameters, as c_gen_be.c's dump_result_of_overriding_function writes it. The thunk has already adjusted its
   `this` parameter in its slot. */
static ir_val ir_roof(an_expr_node_ptr e)
{
  a_routine_ptr under = ir_cur_rout != NULL ? ir_cur_rout->overriding_function_for_wrapper : NULL;
  a_scope_ptr scope = ir_cur_rout != NULL ? scope_for_routine(ir_cur_rout) : NULL;
  a_variable_ptr param;
  char *args = ir_dup("");
  int agg_ret = ir_is_cabi_agg(e->type);
  ir_val sret = ir_mk_void();
  char *callee;
  a_type_ptr ft;
  if (under == NULL || scope == NULL) return ir_gap(e->type, "node result_of_overriding_function", 2, (int)e->kind);
  if (ir_x87_kind(e->type) != 0)
    return ir_gap(e->type, "node result_of_overriding_function (long double)", 2, (int)e->kind);
  ft = skip_typerefs(ir_cur_rout->type);
  if (ft->variant.routine.extra_info != NULL && ft->variant.routine.extra_info->has_ellipsis) {
    return ir_gap(e->type, "node result_of_overriding_function (variadic)", 2, (int)e->kind);
  }
  ir_note(2, enk_result_of_overriding_function, 1);
  callee = ir_fmt("&\"%s\"", ir_name_or(ir_rout_sym(under), "fn"));
  if (agg_ret) {
    sret = ir_temp(e->type);
    args = ir_fmt("%s (sret %s %s)", args, ir_abi_ty(e->type), sret.s);
  }
  for (param = scope->variant.routine.parameters; param != NULL; param = param->next) {
    ir_val a = ir_var_addr(param, param->type, 0);
    if (ir_is_memval(param->type)) {
      ir_val tmp = ir_temp(param->type);
      ir_copy(param->type, tmp.s, a.s);
      args = ir_fmt("%s (byval %s %s)", args, ir_abi_ty(param->type), tmp.s);
    } else {
      args = ir_fmt("%s %s", args, ir_load(a).s);
    }
  }
  ir_note(0, eok_call, 1);
  if (ir_is_void(e->type) || agg_ret) {
    ir_emit(ir_fmt("(eval (call void %s%s))", callee, args));
    if (agg_ret) return ir_mk_addr(sret.s, e->type, 0);
    return ir_mk_void();
  }
  return ir_mk_value(ir_let(ir_valtext(e->type), ir_fmt("(call %s %s%s)", ir_valtext(e->type), callee, args)), e->type);
}

/* Conversions. Integer conversions extend by the source signedness and truncate otherwise. */
static ir_val ir_cast(an_expr_node_ptr e)
{
  an_expr_node_ptr a0 = ir_operand(e, 0);
  a_type_ptr dst = e->type;
  ir_val a;
  if (ir_is_void(dst)) {
    (void)ir_rval(a0);
    ir_note(0, eok_cast, 1);
    return ir_mk_void();
  }
  a = ir_rval(a0);
  if (ir_is_aggregate(dst)) {
    ir_note(0, eok_cast, 1);
    return ir_mk_value(a.s, dst);
  }
  if (ir_is_vec(dst) || ir_is_vec(a.t)) { /* a GNU vector cast reinterprets the bytes of an object of the same size */
    ir_val tmp;
    if (a.t == NULL || ir_size_of(dst) != ir_size_of(a.t) || ir_is_aggregate(a.t) || (ir_is_memval(a.t) && !ir_is_vec(a.t)) ||
        (ir_is_memval(dst) && !ir_is_vec(dst)))
      return ir_gap(dst, "cast (vector of another size or kind)", 0, (int)eok_cast);
    ir_note(0, eok_cast, 1);
    if (ir_is_vec(dst) && ir_is_vec(a.t)) return ir_mk_value(a.s, dst);
    if (ir_is_vec(dst)) { /* a scalar of the vector's size: stored into a fresh vector */
      tmp = ir_temp(dst);
      ir_emit(ir_fmt("(store %s %s %s)", a.ty, tmp.s, a.s));
      return ir_mk_value(tmp.s, dst);
    }
    return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(load %s %s)", ir_valtext(dst), a.s)), dst);
  }
  if (ir_is_i128(dst) || ir_is_i128(a.t)) {
    ir_note(0, eok_cast, 1);
    return ir_i128_conv(a, dst);
  }
  if (ir_is_fobj(dst) || (ir_is_fobj(a.t) && !ir_is_void(dst))) {
    ir_note(0, eok_cast, 1);
    if (ir_is_pointer(dst) || ir_is_pointer(a.t)) return ir_gap(dst, "cast (floating object and pointer)", 0, (int)eok_cast);
    return ir_x87_conv(a, dst);
  }
  if (ir_is_bool(dst)) {
    ir_note(0, eok_cast, 1);
    return ir_mk_bool(ir_to_bool(a));
  }
  if (a.t == NULL) {
    /* A bool value (a comparison, !, &&, ||) has no EDG type. It converts as the 0 or 1 it holds. */
    if (ir_is_integer(dst)) {
      ir_note(0, eok_cast, 1);
      return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(iconv %s %s)", ir_valtext(dst), a.s)), dst);
    }
    if (ir_is_float(dst)) {
      ir_note(0, eok_cast, 1);
      return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(u2f %s %s)", ir_valtext(dst), a.s)), dst);
    }
  }
  if (ir_is_integer(dst)) {
    if (ir_is_integer(a.t)) {
      if (strcmp(ir_valtext(dst), a.ty) == 0) return ir_mk_value(a.s, dst);
      return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(iconv %s %s)", ir_valtext(dst), a.s)), dst);
    }
    if (ir_is_float(a.t)) {
      ir_note(0, eok_cast, 1);
      return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(cf2i %s %s)", ir_valtext(dst), a.s)), dst);
    }
    if (ir_is_pointer(a.t)) {
      ir_note(0, eok_cast, 1);
      return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(p2i %s %s)", ir_valtext(dst), a.s)), dst);
    }
  } else if (ir_is_float(dst)) {
    if (ir_is_integer(a.t)) {
      ir_note(0, eok_cast, 1);
      return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(%s %s %s)", ir_is_signed(a.t) ? "i2f" : "u2f",
                                                        ir_valtext(dst), a.s)),
                         dst);
    }
    if (ir_is_float(a.t)) {
      if (strcmp(ir_valtext(dst), a.ty) == 0) return ir_mk_value(a.s, dst);
      return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(fconv %s %s)", ir_valtext(dst), a.s)), dst);
    }
  } else if (ir_is_pointer(dst)) {
    if (ir_is_pointer(a.t)) {
      if (strcmp(ir_valtext(dst), a.ty) == 0) return ir_mk_value(a.s, dst);
      return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(bitcast %s %s)", ir_valtext(dst), a.s)), dst);
    }
    if (ir_is_integer(a.t)) {
      ir_note(0, eok_cast, 1);
      return ir_mk_value(ir_let(ir_valtext(dst), ir_fmt("(i2p %s %s)", ir_valtext(dst), a.s)), dst);
    }
  }
  return ir_gap(dst, "cast", 0, (int)eok_cast);
}

/* ?: as control flow. A scalar or address result is a register assigned on each arm. */
static ir_val ir_question(an_expr_node_ptr e)
{
  an_expr_node_ptr c0 = ir_operand(e, 0), x = ir_operand(e, 1), y = ir_operand(e, 2);
  int d = ir_depth;
  char *cb;
  cb = ir_to_bool(ir_rval(c0));
  if (ir_is_void(e->type)) {
    ir_line(d, ir_fmt("(if %s", cb));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
    (void)ir_rval(x);
    ir_close(1);
    ir_line(d + 1, "(else");
    ir_depth = d + 2;
    (void)ir_rval(y);
    ir_close(1);
    ir_close(1);
    ir_depth = d;
    ir_note(0, eok_question, 1);
    return ir_mk_void();
  } else {
    char *r = ir_newreg();
    char *zero = ir_is_aggregate(e->type) ? ir_fmt("(null %s)", ir_valtext(e->type)) : ir_zero(e->type);
    ir_emit(ir_fmt("(let %s %s %s)", r, ir_valtext(e->type), zero));
    ir_line(d, ir_fmt("(if %s", cb));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
    {
      ir_val v = ir_rval(x);
      ir_emit(ir_fmt("(set %s %s)", r, v.s));
    }
    ir_close(1);
    ir_line(d + 1, "(else");
    ir_depth = d + 2;
    {
      ir_val v = ir_rval(y);
      ir_emit(ir_fmt("(set %s %s)", r, v.s));
    }
    ir_close(1);
    ir_close(1);
    ir_depth = d;
    ir_note(0, eok_question, 1);
    return ir_mk_value(r, e->type);
  }
}

/* && and || as control flow, with a bool register for the result. */
static ir_val ir_logic(an_expr_node_ptr e, int is_and)
{
  an_expr_node_ptr a0 = ir_operand(e, 0), a1 = ir_operand(e, 1);
  int d = ir_depth;
  char *ab = ir_to_bool(ir_rval(a0));
  char *r = ir_let("bool", is_and ? "(const bool 0)" : "(const bool 1)");
  if (is_and) {
    ir_line(d, ir_fmt("(if %s", ab));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
    {
      char *bb = ir_to_bool(ir_rval(a1));
      ir_emit(ir_fmt("(set %s %s)", r, bb));
    }
    ir_close(1);
    ir_close(1);
  } else {
    ir_line(d, ir_fmt("(if %s", ab));
    ir_line(d + 1, "(then)");
    ir_line(d + 1, "(else");
    ir_depth = d + 2;
    {
      char *bb = ir_to_bool(ir_rval(a1));
      ir_emit(ir_fmt("(set %s %s)", r, bb));
    }
    ir_close(1);
    ir_close(1);
  }
  ir_depth = d;
  ir_note(0, is_and ? eok_land : eok_lor, 1);
  return ir_mk_bool(r);
}

/* ================================================================ initializers */

/* One element of an aggregate constant: a direct base class or a non-static data member, in the order
   EDG's aggregate constants use (direct bases first, then the members). Returns -1 when the class has a
   virtual base. Named bit-fields are members (bf set); unnamed ones are skipped. */
struct ir_member {
  unsigned long long off;
  a_type_ptr t;
  a_field_ptr bf; /* the field when it is a bit-field (off is then its byte offset component), else NULL */
  a_field_ptr fld; /* the data member (NULL for a base): what a field designator of the constant list names */
};

static int ir_is_base_storage(a_class_type_supplement_ptr extra, a_field_ptr f)
{
  a_base_class_ptr b;
  if (extra == NULL) return 0;
  for (b = extra->direct_base_classes; b != NULL; b = b->next_direct) {
    if (b->is_virtual || b->offset != f->offset) continue;
    if (skip_typerefs(b->type) == skip_typerefs(f->type)) return 1;
    /* A base whose tail padding is reused (a non-POD base) gets a field of the EDG-made type "base without the
       padding", also named __b_N, and smaller than the base. It is the same storage as the base. */
    if (f->source_corresp.name != NULL && strncmp(f->source_corresp.name, "__b_", 4) == 0 &&
        f->type != NULL && ir_is_aggregate(f->type) && ir_size_of(f->type) <= ir_size_of(b->type)) {
      return 1;
    }
  }
  return 0;
}

/* A struct of exactly 16 bytes whose one member, at offset 0, is a long double or another such struct. A union is not
   one: a union with a long double is memory class or INTEGER class (the psABI merge), and a struct with a second member
   needs 32 bytes or shares the eightbyte. The unit tests cover the classes gcc gives. */
/* The most members a class has for its constant list (a class with more is refused: ir_class_members returns -1). A
   vulkan.hpp dispatch loader has over 256 function pointers. */
#define IR_MAX_MEMBERS 4096
static int ir_class_members(a_type_ptr t, ir_member *out, int max);

static int ir_is_x87_agg(a_type_ptr t)
{
  a_type_ptr s;
  ir_member mem[2];
  int n;
  if (t == NULL) return 0;
  s = skip_typerefs(t);
  if ((s->kind != tk_struct && s->kind != tk_class) || ir_size_of(s) != 16) return 0;
  n = ir_class_members(s, mem, 2);
  if (n != 1 || mem[0].bf != NULL || mem[0].off != 0) return 0;
  return ir_is_x87(mem[0].t) || ir_is_x87_agg(mem[0].t);
}

static int ir_class_members(a_type_ptr t, ir_member *out, int max)
{
  a_type_ptr s = skip_typerefs(t);
  int n = 0;
  a_class_type_supplement_ptr extra = s->variant.class_struct_union.extra_info;
  a_base_class_ptr b;
  a_field_ptr f;
  if (extra != NULL) {
    for (b = extra->direct_base_classes; b != NULL; b = b->next_direct) {
      /* A direct empty base takes no part in the lowered struct, and a constant list has no entry for it. */
      if (b->is_optimized_empty_base) continue;
      if (b->is_virtual || n >= max) return -1;
      out[n].off = (unsigned long long)b->offset;
      out[n].t = b->type;
      out[n].bf = NULL;
      out[n].fld = NULL;
      n++;
    }
  }
  for (f = s->variant.class_struct_union.field_list; f != NULL; f = f->next) {
    /* EDG adds a field __b_N for a base subobject that is already a direct base (same type, same offset).
       It is the same storage as that base, so it is not a second element. */
    if (ir_is_base_storage(extra, f)) continue;
    if (f->is_optimized_empty_class) continue; /* [[no_unique_address]] empty member: not in the lowered struct */
    /* An unnamed bit-field (padding, or :0) takes no initializer. */
    if (f->is_bit_field && (f->source_corresp.name == NULL || f->source_corresp.name[0] == '\0')) continue;
    if (n >= max) return -1;
    out[n].off = (unsigned long long)f->offset;
    out[n].t = f->type;
    out[n].bf = f->is_bit_field ? f : NULL;
    out[n].fld = f;
    n++;
  }
  /* The entries of an aggregate constant follow the layout of the lowered class, not "bases first": the vtable
     pointer comes before a non-polymorphic base that lies behind it (struct D : NonPolymorphic with a virtual
     function), and a polymorphic base comes before the bases declared ahead of it. So order the members by offset
     (stably: bit-fields of one storage unit share it and keep their order). */
  {
    int i, j;
    for (i = 1; i < n; i++) {
      ir_member m = out[i];
      for (j = i - 1; j >= 0 && out[j].off > m.off; j--) out[j + 1] = out[j];
      out[j + 1] = m;
    }
  }
  return n;
}

/* Store zero bytes over [off, off + n) of the object at base, in the widest naturally aligned integer stores.
   align is the object's alignment: no store is wider than it (the trailing zeros of a float[2][2] are two 4-byte
   stores, not one 8-byte store, which faults on a GPU when the array is not 8-byte aligned).
   Returns 0 (and emits nothing) when that would take more than 128 stores. */
/* 1 when the constant is the integer 0 (a repeated zero is a block of zero bytes). */
static int ir_const_is_zero(a_constant_ptr c)
{
  return c != NULL && c->kind == ck_integer && strcmp(ir_capture_constant(c), "0") == 0;
}

static int ir_zero_bytes(const char *base, unsigned long long off, unsigned long long n, unsigned long long align)
{
  unsigned long long cnt = 0, o = off, left = n;
  unsigned long long wmax = align >= 8 ? 8 : align >= 4 ? 4 : align >= 2 ? 2 : 1;
  while (left > 0) {
    unsigned long long w = (wmax >= 8 && o % 8 == 0 && left >= 8) ? 8 : (wmax >= 4 && o % 4 == 0 && left >= 4) ? 4
                           : (wmax >= 2 && o % 2 == 0 && left >= 2) ? 2 : 1;
    o += w;
    left -= w;
    if (++cnt > 128) {
      /* too many stores: one fill of the whole range (a call of memset in the emitter) */
      ir_emit(ir_fmt("(zero-fill %llu %s)", n, ir_subobject(base, off, integer_type(ik_unsigned_char), 0).s));
      return 1;
    }
  }
  o = off;
  left = n;
  while (left > 0) {
    unsigned long long w = (wmax >= 8 && o % 8 == 0 && left >= 8) ? 8 : (wmax >= 4 && o % 4 == 0 && left >= 4) ? 4
                           : (wmax >= 2 && o % 2 == 0 && left >= 2) ? 2 : 1;
    a_type_ptr it = w == 8 ? ir_i64_type(1) : integer_type(w == 4 ? ik_unsigned_int : w == 2 ? ik_unsigned_short : ik_unsigned_char);
    ir_val sub = ir_subobject(base, o, it, 0);
    ir_store(it, sub.s, ir_zero(it), 0);
    o += w;
    left -= w;
  }
  return 1;
}

/* Zero an object: a scalar store, or the zero stores over an aggregate's bytes (a pointer's zero is all-bits-zero
   on every target Path B emits). */
static void ir_zero_object(ir_val dst, a_type_ptr t)
{
  if (ir_is_memval(t)) {
    if (!ir_zero_bytes(dst.s, 0, ir_size_of(t), ir_align_of(t))) ir_emit("(unsupported init zero-aggregate)");
    return;
  }
  ir_store(t, dst.s, ir_zero(t), dst.vol);
}

/* The member a union's aggregate constant initializes: a ck_designator in front of the value names it, else it is
   the first non-empty initializable field (EDG's own rule in dump_initializer_part). *val is the value constant,
   NULL for an empty initializer. Returns NULL when there is no field to initialize. */
static a_field_ptr ir_union_member(a_type_ptr u, a_constant_ptr c, a_constant_ptr *val)
{
  a_constant_ptr ce = c->variant.aggregate.first_constant;
  a_field_ptr f = NULL;
  *val = NULL;
  if (ce != NULL && ce->kind == ck_designator) {
    f = ce->variant.designator.variant.field;
    ce = ce->next;
  } else {
    f = next_applicable_field(skip_typerefs(u)->variant.class_struct_union.field_list,
                              (a_next_field_options_set)(NF_INITIALIZABLE | NF_SKIP_OPTIMIZED_EMPTY_CLASS | NF_SKIP_PROPERTY_OR_EVENT));
  }
  *val = ce;
  return f;
}

/* ---------------------------------------------------------------- C ABI shape of aggregates by value

   A struct or class passed or returned by value follows the platform's C calling convention (System V x86-64 here), so
   that calls to and from code the C++ library, C and other compilers built agree: std::pair<bool, size_t> comes back from
   libstdc++'s hashtable policy in rax:rdx, a div_t from div(). The IR cannot say how, so every aggregate used in a
   (sret ...) or (byval ...) gets a module-level form
     (abi-type "NAME" SIZE ALIGN (leaf OFF K)...)   its scalars, K one of b h w l s d (QBE's names), at their offsets
     (abi-type "NAME" SIZE ALIGN (memory))          more than 16 bytes: passed in memory
     (abi-type "NAME" SIZE ALIGN (empty))           no data: not passed at all
     (abi-type "NAME" SIZE ALIGN (unsupported "WHY"))  a shape the emitter cannot describe (union, bit-field, long double)
   The emitter classifies the eightbytes from the leaves (QBE does it for its aggregate types). EDG's lowering has
   already turned classes with a non-trivial copy constructor or destructor into pointer arguments and results, so
   what reaches here is trivial aggregates, for which the Itanium C++ ABI follows the C rules. */
struct ir_leaf {
  unsigned long long off;
  char kind;
};

#define IR_LEAF_MAX 32

/* The kind 'f' is a _Float16 (class SSE), which QBE has no name for. Before the leaves are written: beside another member of its
   eightbyte it is that one's class (nothing beside a float, two bytes beside an integer), and an eightbyte of half floats alone is a
   double, or a float when the class ends within four bytes. */
static void ir_leaves_half(ir_leaf *lv, int *n, unsigned long long size)
{
  int i, j, m = 0;
  for (i = 0; i < *n; i++) {
    unsigned long long e = lv[i].off / 8;
    int integer = 0, sse = 0, first = 1;
    if (lv[i].kind != 'f') { lv[m++] = lv[i]; continue; }
    for (j = 0; j < *n; j++) {
      unsigned long long o = j < i && j >= m ? ~0ULL : lv[j].off;  /* (the ones gone already) */
      if (o / 8 != e) continue;
      if (lv[j].kind == 's' || lv[j].kind == 'd') sse = 1;
      else if (lv[j].kind != 'f') integer = 1;
      else if (j < i) first = 0;
    }
    if (integer) { lv[m] = lv[i]; lv[m++].kind = 'h'; }
    else if (!sse && first) { lv[m].off = e * 8; lv[m++].kind = size - e * 8 > 4 ? 'd' : 's'; }
  }
  *n = m;
}

/* A leaf list that still has a long double or _Float128 marker: the aggregate's class is not one the leaves describe. */
static int ir_leaves_have_m(const ir_leaf *lv, int n)
{
  int i;
  for (i = 0; i < n; i++) if (lv[i].kind == 'm') return 1;
  return 0;
}

static const char ir_why_vec[] = "vector";
#if defined(__aarch64__)
static const int ir_abi_half = 0;   /* (a homogeneous aggregate of half floats is in registers of its own there) */
#else
static const int ir_abi_half = 1;
#endif

/* The scalars of t at offset base: 1 on success, else 0 with the reason in *why. */
static int ir_abi_collect(a_type_ptr t, unsigned long long base, ir_leaf *lv, int *n, const char **why)
{
  a_type_ptr s = skip_typerefs(t);
  unsigned long long sz = ir_size_of(s);
  switch (s->kind) {
    case tk_integer: {
      char k = sz == 1 ? 'b' : sz == 2 ? 'h' : sz == 4 ? 'w' : sz == 8 ? 'l' : 0;
      if (sz == 16 && !is_bool_type(s)) { /* __int128: two INTEGER eightbytes (docs/notes/pathb-int128.md) */
        if (*n + 2 > IR_LEAF_MAX) { *why = "too many members"; return 0; }
        lv[*n].off = base; lv[*n].kind = 'l'; (*n)++;
        lv[*n].off = base + 8; lv[*n].kind = 'l'; (*n)++;
        return 1;
      }
      if (k == 0) { *why = "integer type of this size"; return 0; }
      if (*n >= IR_LEAF_MAX) { *why = "too many members"; return 0; }
      lv[*n].off = base; lv[*n].kind = k; (*n)++;
      return 1;
    }
    case tk_pointer:
      if (*n >= IR_LEAF_MAX) { *why = "too many members"; return 0; }
      lv[*n].off = base; lv[*n].kind = sz == 4 ? 'w' : 'l'; (*n)++;   /* ILP32 (linux_i686): a word */
      return 1;
    case tk_float:
      if (sz == 16) { /* long double or _Float128: class X87 or SSE, so two markers ('m') that a union merges (below) */
        if (*n + 2 > IR_LEAF_MAX) { *why = "too many members"; return 0; }
        lv[*n].off = base; lv[*n].kind = 'm'; (*n)++;
        lv[*n].off = base + 8; lv[*n].kind = 'm'; (*n)++;
        return 1;
      }
      if (sz != 4 && sz != 8 && (sz != 2 || !ir_abi_half)) { *why = "float of this size"; return 0; }
      if (*n >= IR_LEAF_MAX) { *why = "too many members"; return 0; }
      lv[*n].off = base; lv[*n].kind = sz == 2 ? 'f' : sz == 4 ? 's' : 'd'; (*n)++;
      return 1;
    case tk_ptr_to_member:
      if (sz != 8 && sz != 16) { *why = "pointer to member of this size"; return 0; }
      if (*n + 2 > IR_LEAF_MAX) { *why = "too many members"; return 0; }
      lv[*n].off = base; lv[*n].kind = 'l'; (*n)++;
      if (sz == 16) { lv[*n].off = base + 8; lv[*n].kind = 'l'; (*n)++; }
      return 1;
    case tk_array: {
      a_type_ptr el = s->variant.array.element_type;
      unsigned long long cnt = (unsigned long long)s->variant.array.variant.number_of_elements, esz = ir_size_of(el), i;
      if (s->variant.array.is_variable_size_array) { *why = "variable-length array"; return 0; }
      for (i = 0; i < cnt; i++) {
        if (!ir_abi_collect(el, base + i * esz, lv, n, why)) return 0;
      }
      return 1;
    }
    case tk_class:
    case tk_struct: {
      ir_member mem[IR_MAX_MEMBERS];
      int cnt = ir_class_members(t, mem, IR_MAX_MEMBERS), i, j;
      if (cnt < 0) { *why = "virtual base"; return 0; }
      for (i = 0; i < cnt; i++) {
        if (mem[i].bf != NULL && ir_is_i128(mem[i].t)) {
          /* A 128-bit bit-field makes every eightbyte its bits touch INTEGER: a byte leaf at the first byte of each
             (docs/notes/pathb-int128.md). */
          unsigned long long sbit = (base + (unsigned long long)mem[i].bf->offset) * 8ULL + (unsigned long long)mem[i].bf->offset_bit_remainder;
          unsigned long long b0 = sbit / 8, b1 = (sbit + (unsigned long long)mem[i].bf->bit_size - 1) / 8, eb;
          for (eb = b0 / 8; eb <= b1 / 8; eb++) {
            unsigned long long off = eb == b0 / 8 ? b0 : eb * 8, j2;
            int dup = 0;
            for (j2 = 0; j2 < (unsigned long long)*n; j2++) if (lv[j2].off == off) dup = 1;
            if (dup) continue;
            if (*n >= IR_LEAF_MAX) { *why = "too many members"; return 0; }
            lv[*n].off = off; lv[*n].kind = 'b'; (*n)++;
          }
          continue;
        }
        if (mem[i].bf != NULL) {
          /* A bit-field only makes its eightbyte INTEGER: one byte leaf at its byte offset (the size of the type is
             declared separately). Several fields in one byte give one leaf. */
          int dup = 0;
          for (j = 0; j < *n; j++) if (lv[j].off == base + mem[i].off && lv[j].kind == 'b') dup = 1;
          if (!dup) {
            if (*n >= IR_LEAF_MAX) { *why = "too many members"; return 0; }
            lv[*n].off = base + mem[i].off; lv[*n].kind = 'b'; (*n)++;
          }
          continue;
        }
        if (!ir_abi_collect(mem[i].t, base + mem[i].off, lv, n, why)) return 0;
      }
      return 1;
    }
    case tk_union: {
      /* The members overlap, so each eightbyte of the union is INTEGER when any member puts an integer or pointer in
         it, else SSE (the psABI merge). The union becomes leaves that are not its members': l (or w, h, b for a tail)
         for INTEGER, d or s for SSE. */
      /* Each member is classified on its own and folded into the eightbytes' classes, so a union of many members (dn2cpp's
         explicit layouts: a byte array and a padded struct per field) needs no room for all their leaves at once. */
      ir_leaf sub[IR_LEAF_MAX];
      int sn, k, i;
      a_field_ptr f;
      unsigned long long nb = (sz + 7) / 8;
      unsigned char *cl = (unsigned char *)calloc(nb ? nb : 1, 1);   /* per eightbyte: 1 INTEGER, 2 SSE, 4 long double */
      for (f = s->variant.class_struct_union.field_list; f != NULL; f = f->next) {
        sn = 0;
        if (f->is_bit_field) {
          sub[sn].off = 0; sub[sn].kind = 'b'; sn++;
        } else if (!ir_abi_collect(f->type, 0, sub, &sn, why)) {
          free(cl);
          return 0;
        }
        for (i = 0; i < sn; i++) {
          unsigned long long lo = sub[i].off, len = sub[i].kind == 'b' ? 1 : sub[i].kind == 'h' || sub[i].kind == 'f' ? 2 : (sub[i].kind == 'w' || sub[i].kind == 's') ? 4 : 8, e;
          unsigned char c = sub[i].kind == 'm' ? 4 : (sub[i].kind == 'f' || sub[i].kind == 's' || sub[i].kind == 'd') ? 2 : 1;
          for (e = lo / 8; e < nb && e * 8 < lo + len; e++) cl[e] |= c;
        }
      }
      for (k = 0; (unsigned long long)k < nb; k++) {
        int is_int = (cl[k] & 1) != 0, is_sse = (cl[k] & 2) != 0, is_m = (cl[k] & 4) != 0;
        unsigned long long left = sz - (unsigned long long)k * 8 < 8 ? sz - (unsigned long long)k * 8 : 8, off = (unsigned long long)k * 8;
        if (is_m && !is_int) { *why = "long double or _Float128 without an integer member in an eightbyte"; free(cl); return 0; }
        if (!is_int && !is_sse) continue;
        if (!is_int) {
          if (left == 2) {
            if (*n >= IR_LEAF_MAX) { *why = "too many members"; free(cl); return 0; }
            lv[*n].off = base + off; lv[*n].kind = 'f'; (*n)++;
            continue;
          }
          if (left != 8 && left != 4) { *why = "union with a float in an odd-sized eightbyte"; free(cl); return 0; }
          if (*n >= IR_LEAF_MAX) { *why = "too many members"; free(cl); return 0; }
          lv[*n].off = base + off; lv[*n].kind = left == 8 ? 'd' : 's'; (*n)++;
          continue;
        }
        while (left > 0) {
          /* the widest leaf that fits and is aligned where it lands: a 1-aligned union at an odd place in its struct
             (mrustc's C: memchr's Prefilter, a 4-byte union at offset 2) takes narrower leaves, still INTEGER */
          unsigned long long chunk = left >= 8 ? 8 : left >= 4 ? 4 : left >= 2 ? 2 : 1;
          while (chunk > 1 && (base + off) % chunk != 0) chunk /= 2;
          if (*n >= IR_LEAF_MAX) { *why = "too many members"; free(cl); return 0; }
          lv[*n].off = base + off; lv[*n].kind = chunk == 8 ? 'l' : chunk == 4 ? 'w' : chunk == 2 ? 'h' : 'b'; (*n)++;
          off += chunk; left -= chunk;
        }
      }
      free(cl);
      return 1;
    }
    case tk_vector:
      *why = ir_why_vec;
      return 0;
    default:
      *why = "type kind";
      return 0;
  }
}

/* An aggregate of at most 16 bytes with a vector in it (`struct { __m128i v; }`): of class SSE in the C convention, which the leaves do
   not describe. Between Path B routines it goes as a vector does, in memory (docs/notes/pathb-vectors.md). */
static int ir_is_vec_agg(a_type_ptr t)
{
  ir_leaf lv[IR_LEAF_MAX];
  int n = 0;
  const char *why = "";
  if (!ir_is_aggregate(t) || ir_size_of(t) > 16) return 0;
  return !ir_abi_collect(t, 0, lv, &n, &why) && why == ir_why_vec;
}

/* va_arg of a struct, class or union by value, System V x86-64. The va_list is the 24-byte tag { unsigned gp_offset;
   unsigned fp_offset; void *overflow_arg_area; void *reg_save_area; } that QBE's vastart fills (and glibc's v*printf read).
   QBE's own vaarg takes scalars only, so the psABI's algorithm is spelled out in IR, with the classification the
   by-value calls use (ir_abi_collect): an aggregate of up to 16 bytes whose eightbytes are INTEGER or SSE is fetched
   from the register save area, one eightbyte from the next general register slot (8 bytes at gp_offset) or the next
   vector slot (16 bytes at fp_offset), when enough of both kinds are left (gp_offset <= 48 - 8 * n_int and
   fp_offset <= 176 - 16 * n_sse); otherwise, and for every larger or memory-class aggregate (more than 16 bytes, a long
   double member), it is copied from overflow_arg_area, which then advances by the size rounded up to 8. An empty class
   takes nothing from the list. One aligned to 16 bytes is at a multiple of 16 in overflow_arg_area. An aggregate aligned to
   more, or a shape the by-value convention cannot describe, stays a gap marker. */
static ir_val ir_vaarg_aggregate(an_expr_node_ptr e, const char *ap)
{
  a_type_ptr t = e->type;
  unsigned long long size = ir_size_of(t), align = ir_align_of(t);
  ir_leaf lv[IR_LEAF_MAX];
  int n = 0, i, ngp = 0, nfp = 0, cls[2] = { 0, 0 }, reg = 0, d = ir_depth;
  const char *why = "";
  ir_val tmp;
  char *gp = NULL, *fp = NULL, *ok = NULL;
  if (ir_valist_ptr) {
    /* i386: the arguments are words on the stack, an aggregate copied there rounded up to 4 bytes; va_list points at the next one. */
    ir_note(0, eok_va_arg, 1);
    tmp = ir_temp(t);
    if (size > 0 && targ_sizeof_pointer == 8) {
      /* Windows x64 (mingw64): each argument is an 8-byte slot; an aggregate of 1, 2, 4 or 8 bytes is in it, any other is passed
         as the address of a copy the caller made */
      char *ov = ir_let("(ptr void)", ir_fmt("(load (ptr void) %s)", ap));
      char *src = (size == 1 || size == 2 || size == 4 || size == 8) ? ov : ir_let("(ptr void)", ir_fmt("(load (ptr void) %s)", ov));
      ir_emit(ir_fmt("(copy %llu %s %s)", size, tmp.s, src));
      ir_emit(ir_fmt("(store (ptr void) %s %s)", ap, ir_let("(ptr void)", ir_fmt("(offset %s 8)", ov))));
    } else if (size > 0) {
      char *ov = ir_let("(ptr void)", ir_fmt("(load (ptr void) %s)", ap));
      ir_emit(ir_fmt("(copy %llu %s %s)", size, tmp.s, ov));
      ir_emit(ir_fmt("(store (ptr void) %s %s)", ap, ir_let("(ptr void)", ir_fmt("(offset %s %llu)", ov, (size + 3) & ~3ULL))));
    }
    return ir_mk_addr(tmp.s, t, 0);
  }
  if (align > 16) return ir_gap(t, "op va_arg (aggregate aligned to more than 16 bytes)", 0, (int)eok_va_arg);
  if (size <= 16) {
    if (ir_abi_collect(t, 0, lv, &n, &why) && !ir_leaves_have_m(lv, n)) {
      reg = n > 0;
      for (i = 0; i < n; i++) {
        int c = (lv[i].kind == 'f' || lv[i].kind == 's' || lv[i].kind == 'd') ? 2 : 1, idx = (int)(lv[i].off / 8);
        if (idx > 1) { reg = 0; break; }
        if (cls[idx] == 0 || c == 1) cls[idx] = c;
      }
      if (n == 0) {
        ir_note(0, eok_va_arg, 1);
        tmp = ir_temp(t);
        return ir_mk_addr(tmp.s, t, 0);
      }
      if (reg) {
        for (i = 0; i < (int)((size + 7) / 8); i++) { if (cls[i] == 1) ngp++; else if (cls[i] == 2) nfp++; }   /* (0: padding, in no register) */
      }
    } else if (strcmp(why, "long double") != 0) {
      return ir_gap(t, ir_fmt("op va_arg (aggregate: %s)", why), 0, (int)eok_va_arg);
    }
  }
  ir_note(0, eok_va_arg, 1);
  tmp = ir_temp(t);
  if (reg) {
    char *pgp = ir_let("(ptr unsigned_int)", ir_fmt("(offset %s 0)", ap)), *pfp = ir_let("(ptr unsigned_int)", ir_fmt("(offset %s 4)", ap));
    gp = ir_let("unsigned_int", ir_fmt("(load unsigned_int %s)", pgp));
    fp = ir_let("unsigned_int", ir_fmt("(load unsigned_int %s)", pfp));
    ok = ir_let("bool", "(const bool 1)");
    if (ngp > 0) {
      ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(lt.u unsigned_int %s %s)", ir_k("unsigned_int", 48 - 8ULL * (unsigned long long)ngp), gp))));
      ir_line(d + 1, "(then");
      ir_line(d + 2, ir_fmt("(set %s (const bool 0))", ok));
      ir_close(1);
      ir_close(1);
    }
    if (nfp > 0) {
      ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(lt.u unsigned_int %s %s)", ir_k("unsigned_int", 176 - 16ULL * (unsigned long long)nfp), fp))));
      ir_line(d + 1, "(then");
      ir_line(d + 2, ir_fmt("(set %s (const bool 0))", ok));
      ir_close(1);
      ir_close(1);
    }
    ir_line(d, ir_fmt("(if %s", ok));
    ir_line(d + 1, "(then");
    ir_depth = d + 2;
    {
      char *prs = ir_let("(ptr void)", ir_fmt("(offset %s 16)", ap));
      char *rsa = ir_let("(ptr void)", ir_fmt("(load (ptr void) %s)", prs));
      char *gb = ir_let("(ptr void)", ir_fmt("(index %s %s 1)", rsa, ir_cv("long", gp)));
      char *fb = ir_let("(ptr void)", ir_fmt("(index %s %s 1)", rsa, ir_cv("long", fp)));
      int gi = 0, fi = 0;
      for (i = 0; i < (int)((size + 7) / 8); i++) {
        unsigned long long nb = size - 8ULL * (unsigned long long)i < 8 ? size - 8ULL * (unsigned long long)i : 8;
        if (cls[i] == 0) continue;
        char *src = cls[i] == 1 ? ir_let("(ptr void)", ir_fmt("(offset %s %d)", gb, 8 * gi++)) : ir_let("(ptr void)", ir_fmt("(offset %s %d)", fb, 16 * fi++));
        char *dst = ir_let("(ptr void)", ir_fmt("(offset %s %d)", tmp.s, 8 * i));
        ir_emit(ir_fmt("(copy %llu %s %s)", nb, dst, src));
      }
      if (ngp > 0) ir_emit(ir_fmt("(store unsigned_int %s %s)", pgp, ir_o2("wadd", "unsigned_int", gp, ir_k("unsigned_int", 8ULL * (unsigned long long)ngp))));
      if (nfp > 0) ir_emit(ir_fmt("(store unsigned_int %s %s)", pfp, ir_o2("wadd", "unsigned_int", fp, ir_k("unsigned_int", 16ULL * (unsigned long long)nfp))));
    }
    ir_close(1);
    ir_line(d + 1, "(else");
    ir_depth = d + 2;
  }
  {
    char *pov = ir_let("(ptr void)", ir_fmt("(offset %s 8)", ap));
    char *ov = ir_let("(ptr void)", ir_fmt("(load (ptr void) %s)", pov));
    if (align > 8) { /* the next multiple of 16 */
      char *at = ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", ov));
      char *up = ir_o2("and", "unsigned_long", ir_let("unsigned_long", ir_fmt("(wneg unsigned_long %s)", at)), ir_k("unsigned_long", 15));
      ov = ir_let("(ptr void)", ir_fmt("(index %s %s 1)", ov, ir_cv("long", up)));
    }
    ir_emit(ir_fmt("(copy %llu %s %s)", size, tmp.s, ov));
    ir_emit(ir_fmt("(store (ptr void) %s %s)", pov, ir_let("(ptr void)", ir_fmt("(offset %s %llu)", ov, (size + 7) & ~7ULL))));
  }
  if (reg) {
    ir_close(1);
    ir_close(1);
  }
  ir_depth = d;
  return ir_mk_addr(tmp.s, t, 0);
}

static ir_tab ir_abi_tab;

/* Whether a leaf sits at an offset its size does not divide (a packed struct's member). */
static int ir_leaves_unaligned(const ir_leaf *lv, int n)
{
  int i;
  for (i = 0; i < n; i++) {
    unsigned long long w = lv[i].kind == 'b' ? 1 : lv[i].kind == 'h' || lv[i].kind == 'f' ? 2 : (lv[i].kind == 'w' || lv[i].kind == 's') ? 4 : 8;
    if (lv[i].off % w != 0) return 1;
  }
  return 0;
}

/* Print the (abi-type ...) form of aggregate type t once. */
/* AArch64 (ir_a64_letter): an aggregate of at most 16 bytes, alignment at most 8, whose scalars are all integers (no
   floating member: an HFA is passed in the SIMD&FP registers, and is not described). */
static int ir_a64_small_int(a_type_ptr t)
{
  ir_leaf lv[IR_LEAF_MAX];
  int n = 0, i;
  const char *why = "";
  a_type_ptr s = skip_typerefs(t);
  if (ir_align_of(s) > 8 || ir_size_of(s) > 16) return 0;
  if (!ir_abi_collect(s, 0, lv, &n, &why)) return 0;
  if (ir_leaves_have_m((const ir_leaf *)lv, n)) return 0;
  for (i = 0; i < n; i++) if (lv[i].kind == 's' || lv[i].kind == 'd') return 0;
  return 1;
}

#if defined(__aarch64__) && defined(__APPLE__)
/* va_arg of an aggregate on Apple arm64. Apple's va_list is a plain pointer to the next stack slot, and every variadic argument
   (an aggregate too) is in the stack slots, 8-byte aligned: the aggregate is copied from the slot and the pointer advances by the
   size rounded up to 8. An over-aligned aggregate is a gap marker. */
static ir_val ir_vaarg_aggregate_apple(an_expr_node_ptr e, const char *ap)
{
  a_type_ptr t = e->type;
  unsigned long long size = ir_size_of(t);
  unsigned long long adv;
  ir_val tmp;
  char *cur, *next;
  if (size == 0 || ir_align_of(t) > 8)
    return ir_gap(t, "op va_arg (aggregate: empty or over-aligned on Apple arm64)", 0, (int)eok_va_arg);
  adv = (size + 7) / 8 * 8;
  ir_note(0, eok_va_arg, 1);
  tmp = ir_temp(t);
  cur = ir_let("(ptr char)", ir_fmt("(load (ptr char) %s)", ap));
  ir_copy(t, tmp.s, cur);
  next = ir_let("(ptr char)", ir_fmt("(offset %s %llu)", cur, adv));
  ir_emit(ir_fmt("(store (ptr char) %s %s)", ap, next));
  return ir_mk_addr(tmp.s, t, 0);
}
#endif

#if defined(__aarch64__) && defined(__linux__)
/* va_arg of a struct, class or union by value, AAPCS64. The va_list is the 32-byte { void *__stack; void *__gr_top;
   void *__vr_top; int __gr_offs; int __vr_offs; } that QBE's vastart fills. An aggregate of at most 16 bytes, alignment at
   most 8, with integer members only (ir_a64_small_int) takes nreg = (size + 7) / 8 general registers when __gr_offs + 8 *
   nreg <= 0: it is read from __gr_top + __gr_offs, and __gr_offs advances. Otherwise (the whole aggregate goes to the
   stack, the registers left stay unused) it is read from __stack, which advances by the size rounded up to 8. An aggregate
   with a floating member (an HFA is in the SIMD&FP registers) or of more than 16 bytes (passed by reference) is a gap
   marker. */
static ir_val ir_vaarg_aggregate_a64(an_expr_node_ptr e, const char *ap)
{
  a_type_ptr t = e->type;
  unsigned long long size = ir_size_of(t);
  int d = ir_depth, nreg, i;
  ir_val tmp;
  char *pgo, *go, *gtop, *base, *ok, *pov, *ov;
  if (size == 0) {
    ir_note(0, eok_va_arg, 1);
    tmp = ir_temp(t);
    return ir_mk_addr(tmp.s, t, 0);
  }
  if (ir_align_of(t) > 8 || size > 16 || !ir_a64_small_int(t))
    return ir_gap(t, "op va_arg (aggregate: not an integer aggregate of at most 16 bytes, AAPCS64)", 0, (int)eok_va_arg);
  nreg = (int)((size + 7) / 8);
  ir_note(0, eok_va_arg, 1);
  tmp = ir_temp(t);
  pgo = ir_let("(ptr int)", ir_fmt("(offset %s 24)", ap));
  go = ir_let("int", ir_fmt("(load int %s)", pgo));
  ok = ir_let("bool", "(const bool 1)");
  /* not enough registers: -8 * nreg < __gr_offs */
  ir_line(d, ir_fmt("(if %s", ir_let("bool", ir_fmt("(lt.s int (const int %d) %s)", -8 * nreg, go))));
  ir_line(d + 1, "(then");
  ir_line(d + 2, ir_fmt("(set %s (const bool 0))", ok));
  ir_close(1);
  ir_close(1);
  ir_line(d, ir_fmt("(if %s", ok));
  ir_line(d + 1, "(then");
  ir_depth = d + 2;
  {
    gtop = ir_let("(ptr void)", ir_fmt("(load (ptr void) %s)", ir_let("(ptr void)", ir_fmt("(offset %s 8)", ap))));
    base = ir_let("(ptr void)", ir_fmt("(index %s %s 1)", gtop, ir_cv("long", go)));
    for (i = 0; i < nreg; i++) {
      unsigned long long nb = size - 8ULL * (unsigned long long)i < 8 ? size - 8ULL * (unsigned long long)i : 8;
      char *src = ir_let("(ptr void)", ir_fmt("(offset %s %d)", base, 8 * i));
      char *dst = ir_let("(ptr void)", ir_fmt("(offset %s %d)", tmp.s, 8 * i));
      ir_emit(ir_fmt("(copy %llu %s %s)", nb, dst, src));
    }
    ir_emit(ir_fmt("(store int %s %s)", pgo, ir_o2("wadd", "int", go, ir_fmt("(const int %d)", 8 * nreg))));
  }
  ir_close(1);
  ir_line(d + 1, "(else");
  ir_depth = d + 2;
  pov = ir_let("(ptr void)", ir_fmt("(offset %s 0)", ap));
  ov = ir_let("(ptr void)", ir_fmt("(load (ptr void) %s)", pov));
  ir_emit(ir_fmt("(copy %llu %s %s)", size, tmp.s, ov));
  ir_emit(ir_fmt("(store (ptr void) %s %s)", pov, ir_let("(ptr void)", ir_fmt("(offset %s %llu)", ov, (size + 7) & ~7ULL))));
  ir_close(1);
  ir_close(1);
  ir_depth = d;
  return ir_mk_addr(tmp.s, t, 0);
}
#endif

static void ir_abi_note(a_type_ptr t)
{
  a_type_ptr s = skip_typerefs(t);
  if (ir_x87_mem(t)) { /* a long double (or X87-class struct) argument is 16 bytes in memory (class X87), like a large struct */
    static int done;
    if (!done) {
      done = 1;
      ir_buf_begin(&ir_out_types);
      fputs("(abi-type \"__nfcxx_ld\" 16 16 (memory))\n", nf_out);
      /* the x87 value is 10 bytes; the stores of the helpers and the thunks leave the rest unspecified */
      if (ir_borrow) fputs("(borrow-layout (struct \"__nfcxx_ld\") 16 16 (field \"bytes\" 0 (array 10 unsigned_char)))\n", nf_out);
      ir_buf_end(&ir_out_types);
    }
    return;
  }
  if (ir_is_vec(t)) { /* a vector between Path B routines: in memory, the result through a hidden pointer (sret) */
    static unsigned char done[8];   /* by log2 of the size: 8 to 64 bytes and more */
    /* QBE has no type alignment past 16, and a value of the memory class only goes through a pointer to the caller's copy:
       16 is enough, because the helpers read a vector through an aligned(1) type (ir_vh_ctype). */
    unsigned long long sz = ir_size_of(t), al = ir_align_of(t) > 16 ? 16 : ir_align_of(t);
    int k = 0;
    while (k < 7 && (1ULL << k) < sz) k++;
    if (!done[k]) {
      done[k] = 1;
      ir_buf_begin(&ir_out_types);
      fprintf(nf_out, "(abi-type \"__nfcxx_vec%llu\" %llu %llu (memory))\n", sz, sz, al);
      if (ir_borrow) fprintf(nf_out, "(borrow-layout (struct \"__nfcxx_vec%llu\") %llu %llu (field \"bytes\" 0 (array %llu unsigned_char)))\n", sz, sz, al, sz);
      ir_buf_end(&ir_out_types);
    }
    return;
  }
  if (ir_is_f128(t)) { /* _Float128 between Path B routines: in memory, the result through a hidden pointer (sret) */
    static int done;
    if (!done) {
      done = 1;
      ir_buf_begin(&ir_out_types);
      fputs("(abi-type \"__nfcxx_f128\" 16 16 (memory))\n", nf_out);
      if (ir_borrow) fputs("(borrow-layout (struct \"__nfcxx_f128\") 16 16 (field \"bytes\" 0 (array 16 unsigned_char)))\n", nf_out);
      ir_buf_end(&ir_out_types);
    }
    return;
  }
  if (ir_is_i128(t)) { /* __int128: two INTEGER eightbytes (System V), passed and returned in rax:rdx like a pair */
    static int done;
    if (!done) {
      done = 1;
      ir_buf_begin(&ir_out_types);
      fputs("(abi-type \"__nfcxx_i128\" 16 16 (leaf 0 l) (leaf 8 l))\n", nf_out);
      if (ir_borrow) fputs("(borrow-layout (struct \"__nfcxx_i128\") 16 16 (field \"bytes\" 0 (array 16 unsigned_char)))\n", nf_out);
      ir_buf_end(&ir_out_types);
    }
    return;
  }
  char *txt, *q1, *q2;
  ir_leaf lv[IR_LEAF_MAX];
  int n = 0, i;
  const char *why = "";
  unsigned long long size = ir_size_of(s), align = ir_align_of(s);
  int fresh = ir_tab_find(&ir_abi_tab, s) == NULL;
  if (!fresh) return;
  ir_tab_put(&ir_abi_tab, s, "x");
  txt = ir_capture_type(s, 1);
  q1 = strchr(txt, '"');
  q2 = strrchr(txt, '"');
  if (q1 == NULL || q2 == q1) return; /* not a named struct type */
  *q2 = '\0';
  ir_buf_begin(&ir_out_types);
  fprintf(nf_out, "(abi-type \"%s\" %llu %llu", q1 + 1, size, align);
  if (size > 16) {
    fputs(" (memory))\n", nf_out);
  } else if (!ir_abi_collect(s, 0, lv, &n, &why) && why == ir_why_vec) {
    fputs(" (memory))\n", nf_out);
  } else if (*why != '\0') {
    fprintf(nf_out, " (unsupported \"%s\"))\n", why);
  } else if (ir_leaves_unaligned(lv, n)) {
    /* a packed struct with a member off its alignment (libc's epoll_event: a u64 at 4) is MEMORY (System V psABI
       3.2.3: an object with unaligned fields has class MEMORY), as gcc passes it */
    fputs(" (memory))\n", nf_out);
  } else if (ir_leaves_have_m(lv, n)) { /* a bare long double or _Float128 (X87 or SSE class): not described */
    fprintf(nf_out, " (unsupported \"%s\"))\n", "long double or _Float128 member");
  } else if (n == 0) {
    fputs(" (empty))\n", nf_out);
  } else {
    ir_leaves_half(lv, &n, size);
    for (i = 0; i < n; i++) fprintf(nf_out, " (leaf %llu %c)", lv[i].off, lv[i].kind);
    fputs(")\n", nf_out);
  }
  ir_buf_end(&ir_out_types);

}

/* Store constant c (of type t) into the object at address dst. Arrays are element-wise, classes are
   member-wise, and the remaining elements of either are zeroed when they are scalars. */
static void ir_init_constant(ir_val dst, a_constant_ptr c, a_type_ptr t)
{
  a_type_ptr s = skip_typerefs(t);
  if (c->kind == ck_aggregate && s->kind == tk_array) {
    a_type_ptr elem = s->variant.array.element_type;
    unsigned long long n = (unsigned long long)s->variant.array.variant.number_of_elements;
    unsigned long long i = 0, esz = ir_size_of(elem);
    a_constant_ptr ce;
    for (ce = c->variant.aggregate.first_constant; ce != NULL && i < n; ce = ce->next, i++) {
      ir_val sub = ir_subobject(dst.s, i * esz, elem, 0);
      if (ce->kind == ck_init_repeat) {
        /* `T a[N] = {}` and friends: one constant repeated count times (a count that does not count whole elements is a
           multidimensional leaf count, which is not lowered) */
        a_constant_ptr rc = ce->variant.init_repeat.constant;
        unsigned long long cnt = (unsigned long long)ce->variant.init_repeat.count, j;
        if (cnt != 0 && rc != NULL && skip_typerefs(elem)->kind == tk_array) {
          /* A repeat over a multidimensional array counts innermost elements: `C[2][3] = {c}` repeats c six times
             (default member initializers of class elements, such as tile's `T x[ne] = {0}`). The leaves are stored
             in order from element i on; the count must cover whole elements. */
          a_type_ptr leaf = skip_typerefs(elem);
          unsigned long long lsz, per, covered, f;
          while (leaf->kind == tk_array) leaf = skip_typerefs(leaf->variant.array.element_type);
          lsz = ir_size_of(leaf);
          per = lsz != 0 ? ir_size_of(elem) / lsz : 0;
          if (per != 0 && cnt % per == 0 && cnt / per <= n - i) {
            covered = cnt / per;
            for (f = 0; f < cnt; f++) {
              ir_val sf = ir_subobject(dst.s, i * esz + f * lsz, leaf, 0);
              if (rc->kind == ck_aggregate || ir_is_aggregate(leaf)) {
                ir_init_constant(sf, rc, leaf);
              } else {
                ir_val v = ir_constant(rc, leaf);
                ir_store(leaf, sf.s, v.s, 0);
              }
            }
            i += covered - 1;
            continue;
          }
        }
        if (cnt == 0 || rc == NULL || skip_typerefs(elem)->kind == tk_array) {
          ir_note(4, dik_constant, 0);
          ir_emit("(unsupported init repeat)");
          return;
        }
        if (cnt > n - i) cnt = n - i;
        if (ir_const_is_zero(rc) && !ir_is_aggregate(elem)) {
          ir_zero_bytes(dst.s, i * esz, cnt * esz, ir_align_of(elem));
        } else {
          for (j = 0; j < cnt; j++) {
            ir_val sj = ir_subobject(dst.s, (i + j) * esz, elem, 0);
            if (rc->kind == ck_aggregate || ir_is_aggregate(elem)) {
              ir_init_constant(sj, rc, elem);
            } else {
              ir_val v = ir_constant(rc, elem);
              ir_store(elem, sj.s, v.s, 0);
            }
          }
        }
        i += cnt - 1;
        continue;
      }
      if (ce->kind == ck_aggregate || ir_is_aggregate(elem)) {
        ir_init_constant(sub, ce, elem);
      } else {
        ir_val v = ir_constant(ce, elem);
        ir_store(elem, sub.s, v.s, 0);
      }
    }
    /* The elements the list does not name are zero. A host unit of C zeroes them as one range (`unsigned char b[640] = {0}`
       is one memset, not 639 stores): byte-aligned elements past 32 bytes are a zero-fill (a call of memset), else the
       widest aligned stores, as `= {}` has them. A device unit's emitters may have no zero-fill, a volatile element keeps
       its own store, and C++ keeps the element-wise form of its goldens. */
    if (i < n && C_mode() && !ir_is_volatile(elem) && getenv("NFCXX_IR_DEVICE") == NULL) {
      unsigned long long left = (n - i) * esz;
      if (ir_align_of(elem) == 1 && left > 32)
        ir_emit(ir_fmt("(zero-fill %llu %s)", left, ir_subobject(dst.s, i * esz, integer_type(ik_unsigned_char), 0).s));
      else
        ir_zero_bytes(dst.s, i * esz, left, ir_align_of(elem));
      i = n;
    }
    for (; i < n; i++) ir_zero_object(ir_subobject(dst.s, i * esz, elem, 0), elem);
    ir_note(4, dik_constant, 1);
    return;
  }
  if (c->kind == ck_aggregate && (s->kind == tk_class || s->kind == tk_struct)) {
    ir_member mem[IR_MAX_MEMBERS];
    int n = ir_class_members(t, mem, IR_MAX_MEMBERS);
    int i = 0, desig;
    a_constant_ptr ce;
    if (n < 0) {
      ir_note(4, dik_constant, 0);
      ir_emit("(unsupported init virtual-base)");
      return;
    }
    {
      /* A bit-field is stored into its storage unit by read-modify-write, and the unit (a packed struct's narrowed one too)
         can reach bits that no field names: gcc zeroes the object before the list's stores, so those bits are zero.
         Without it the stack garbage that was there stays in them. Each unit is zeroed first, once. */
      int k;
      unsigned long long zend = 0, zstart = 0;
      for (k = 0; k < n; k++) {
        unsigned long long uoff = 0;
        unsigned unit = 0, boff = 0;
        if (mem[k].bf == NULL || ir_is_i128(mem[k].t) || !ir_bf_layout(mem[k].bf, ir_size_of(t), &uoff, &unit, &boff)) continue;
        if (zend != zstart && uoff >= zstart && uoff + unit <= zend) continue; /* the unit of the last field */
        if (!ir_zero_bytes(dst.s, uoff, unit, ir_align_of(t))) {
          ir_note(4, dik_constant, 0);
          ir_emit("(unsupported init zero-aggregate)");
          return;
        }
        zstart = uoff;
        zend = uoff + unit;
      }
    }
    /* The padding of a C struct (C only: the C++ goldens predate it) (between members and after the last one) is zero too: a constant that is copied as a whole
       (`static const struct S z = {...}; *p = z;`, with the object replaced by its initializer) copies the padding bytes,
       and a union over the struct (mruby's RVALUE: a header, then `char padding[24]` that stops 4 bytes short of the
       union's end) has live members there. The gaps are the bytes no member (or bit-field unit) covers. */
    if (C_mode() && s->kind == tk_struct && n > 0) {
      unsigned long long iv[2 * IR_MAX_MEMBERS][2];
      int ni = 0, a, b;
      unsigned long long end = 0, size = ir_size_of(t);
      for (a = 0; a < n; a++) {
        unsigned long long s0 = mem[a].off, e0;
        unsigned unit = 0, boff = 0;
        if (mem[a].bf != NULL) {
          if (!ir_bf_layout(mem[a].bf, size, &s0, &unit, &boff)) { ni = -1; break; }
          e0 = s0 + unit;
        } else {
          e0 = s0 + ir_size_of(mem[a].t);
        }
        if (e0 > s0) { iv[ni][0] = s0; iv[ni][1] = e0; ni++; }
      }
      for (a = 1; a < ni; a++) {   /* insertion sort by start */
        unsigned long long k0 = iv[a][0], k1 = iv[a][1];
        for (b = a - 1; b >= 0 && iv[b][0] > k0; b--) { iv[b + 1][0] = iv[b][0]; iv[b + 1][1] = iv[b][1]; }
        iv[b + 1][0] = k0; iv[b + 1][1] = k1;
      }
      for (a = 0; a < ni; a++) {
        if (iv[a][0] > end && !ir_zero_bytes(dst.s, end, iv[a][0] - end, ir_align_of(t))) {
          ir_note(4, dik_constant, 0);
          ir_emit("(unsupported init zero-aggregate)");
          return;
        }
        if (iv[a][1] > end) end = iv[a][1];
      }
      if (ni > 0 && end < size && !ir_zero_bytes(dst.s, end, size - end, ir_align_of(t))) {
        ir_note(4, dik_constant, 0);
        ir_emit("(unsupported init zero-aggregate)");
        return;
      }
    }
    /* A designated list (`(struct xa_limit){ .max = M, .min = 2 }` kept as a constant of a static or a constant
       initializer: lowering leaves a designator in front of the value of the member it names). The members it does not
       name are zero, so the object is zeroed first, and each designator moves the current member. */
    desig = c->variant.aggregate.first_constant != NULL && c->variant.aggregate.first_constant->kind == ck_designator;
    if (desig && !ir_zero_bytes(dst.s, 0, ir_size_of(t), ir_align_of(t))) {
      ir_note(4, dik_constant, 0);
      ir_emit("(unsupported init zero-aggregate)");
      return;
    }
    for (ce = c->variant.aggregate.first_constant; ce != NULL && i < n; ce = ce->next, i++) {
      if (ce->kind == ck_designator) {
        int j = -1, k;
        if (ce->variant.designator.is_field_designator) {
          for (k = 0; k < n; k++) {
            if (mem[k].fld != NULL && mem[k].fld == ce->variant.designator.variant.field) j = k;
          }
        }
        if (j < 0 || ce->next == NULL) {
          ir_note(4, dik_constant, 0);
          ir_emit("(unsupported init designator)");
          return;
        }
        i = j;
        ce = ce->next;
      }
      if (mem[i].bf != NULL) {
        ir_val v = ir_constant(ce, mem[i].t);
        ir_store_lv(ir_bf_lval(dst.s, mem[i].bf, t, mem[i].t, 0), v.s);
        continue;
      }
      {
        ir_val sub = ir_subobject(dst.s, mem[i].off, mem[i].t, 0);
        if (ce->kind == ck_aggregate || ir_is_aggregate(mem[i].t)) {
          ir_init_constant(sub, ce, mem[i].t);
        } else {
          ir_val v = ir_constant(ce, mem[i].t);
          ir_store(mem[i].t, sub.s, v.s, 0);
        }
      }
    }
    for (; i < n && !desig; i++) {
      if (mem[i].bf != NULL) {
        /* the value first, then the bit-field (see ir_float_builtin) */
        const char *zv = ir_is_i128(mem[i].t) ? ir_i128_lit(mem[i].t, 0, 0).s : ir_zero(mem[i].t);
        ir_store_lv(ir_bf_lval(dst.s, mem[i].bf, t, mem[i].t, 0), zv);
        continue;
      }
      ir_zero_object(ir_subobject(dst.s, mem[i].off, mem[i].t, 0), mem[i].t);
    }
    ir_note(4, dik_constant, 1);
    return;
  }
  if (c->kind == ck_aggregate && s->kind == tk_union) {
    /* One member is initialized (see ir_union_member); the rest of the union's bytes are zero. */
    a_constant_ptr val;
    a_field_ptr f = ir_union_member(t, c, &val);
    unsigned long long usz = ir_size_of(t);
    if (f == NULL || val == NULL || f->is_bit_field || ir_size_of(f->type) != usz) {
      if (!ir_zero_bytes(dst.s, 0, usz, ir_align_of(t))) {
        ir_note(4, dik_constant, 0);
        ir_emit("(unsupported init zero-aggregate)");
        return;
      }
    }
    if (f != NULL && val != NULL) {
      if (f->is_bit_field) {
        ir_val v = ir_constant(val, f->type);
        ir_store_lv(ir_bf_lval(dst.s, f, t, f->type, 0), v.s);
      } else {
        ir_val sub = ir_subobject(dst.s, (unsigned long long)f->offset, f->type, 0);
        if (val->kind == ck_aggregate || ir_is_aggregate(f->type)) {
          ir_init_constant(sub, val, f->type);
        } else {
          ir_val v = ir_constant(val, f->type);
          ir_store(f->type, sub.s, v.s, 0);
        }
      }
    }
    ir_note(4, dik_constant, 1);
    return;
  }
  if (c->kind == ck_aggregate && s->kind == tk_vector) { /* a vector: a store per element, the rest zero */
    a_type_ptr elem = s->variant.vector.element_type;
    unsigned long long esz = ir_size_of(elem), n = esz ? ir_size_of(t) / esz : 0, i = 0;
    a_constant_ptr ce;
    for (ce = c->variant.aggregate.first_constant; ce != NULL && i < n; ce = ce->next, i++) {
      ir_val v;
      if (ce->kind == ck_designator || ce->kind == ck_init_repeat || ce->kind == ck_aggregate) {
        ir_note(4, dik_constant, 0);
        ir_emit("(unsupported init vector-constant)");
        return;
      }
      v = ir_constant(ce, elem);
      ir_store(elem, ir_subobject(dst.s, i * esz, elem, 0).s, v.s, 0);
    }
    if (i < n && !ir_zero_bytes(dst.s, i * esz, (n - i) * esz, esz)) {
      ir_note(4, dik_constant, 0);
      ir_emit("(unsupported init vector-constant)");
      return;
    }
    ir_note(4, dik_constant, 1);
    return;
  }
  if (c->kind == ck_aggregate) {
    /* Any other aggregate kind with an initializer list: not lowered yet. */
    ir_note(4, dik_constant, 0);
    ir_emit("(unsupported init aggregate-constant)");
    return;
  }
  if (c->kind == ck_string && s->kind == tk_array) {
    ir_val src = ir_constant(c, t);
    if (ir_size_of(t) != ir_size_of(c->type)) {
      ir_note(4, dik_constant, 0);
      ir_emit("(unsupported init string-size)");
      return;
    }
    ir_copy(t, dst.s, src.s);
    ir_note(4, dik_constant, 1);
    return;
  }
  if (c->kind == ck_integer && ir_is_aggregate(t)) {
    /* An empty class (an allocator, a comparison object) initialized by `{}` has the constant 0 */
    ir_zero_object(dst, t);
    ir_note(4, dik_constant, 1);
    return;
  }
  if (ir_is_aggregate(t)) {
    ir_note(4, dik_constant, 0);
    ir_emit("(unsupported init aggregate-constant)");
    return;
  }
  {
    ir_val v = ir_constant(c, t);
    ir_store(t, dst.s, v.s, dst.vol);
    ir_note(4, dik_constant, 1);
  }
}

/* ================================================================ static initializers */

/* File-scope objects print their static initializer as items at byte offsets. There is no function to hold
   the stores that ir_init_constant emits for locals, so each element becomes one item at the same offset, in
   the same order and with the same member and base ordering:
     (scalar OFF TYPE (const TYPE V))  a number, or (null PTR) for a null pointer
     (addr OFF TYPE TARGET ADD)        an address: TARGET is @"x" or &"f", ADD is a byte addend
     (bytes OFF BYTES @"const")        the bytes of a string literal, copied into an array
     (zero OFF BYTES)                  elements the initializer does not name (trailing array elements)
   Bytes that no item covers are padding. Nothing here creates a register, so these items are valid at module
   scope. */
/* The number of elements an array initializer list covers (a repeat counts for its count). */
static unsigned long long ir_aggr_count(a_constant_ptr c)
{
  unsigned long long n = 0;
  a_constant_ptr ce;
  for (ce = c->variant.aggregate.first_constant; ce != NULL; ce = ce->next)
    n += ce->kind == ck_init_repeat ? (unsigned long long)ce->variant.init_repeat.count : 1;
  return n;
}

/* The size of a global whose type ends in a flexible array member that its initializer gives elements (or a string) to:
   GNU C lays the object out as sizeof the struct, or the offset of the member plus the elements, whichever is more. 0 when
   there is none. */
static unsigned long long ir_fam_end(a_variable_ptr var)
{
  a_type_ptr s = skip_typerefs(var->type);
  an_init_kind kind;
  an_initializer_ptr ini;
  ir_member mem[IR_MAX_MEMBERS];
  int n, i;
  a_constant_ptr ce;
  unsigned long long end, size = ir_size_of(var->type);
  if (s->kind != tk_struct && s->kind != tk_class) return 0;
  if (var->is_gnu_alias && var->aliased_variable != NULL) return 0;
  get_variable_initializer(var, NULL, &kind, &ini);
  if (kind != initk_static || ini == NULL || ini->constant == NULL || ini->constant->kind != ck_aggregate) return 0;
  n = ir_class_members(var->type, mem, IR_MAX_MEMBERS);
  if (n <= 0 || mem[n - 1].bf != NULL) return 0;
  {
    a_type_ptr m = skip_typerefs(mem[n - 1].t);
    if (m->kind != tk_array || ir_size_of(m) != 0 || m->variant.array.variant.number_of_elements != 0) return 0;
  }
  for (ce = ini->constant->variant.aggregate.first_constant, i = 0; ce != NULL && i < n - 1; ce = ce->next, i++) ;
  if (ce == NULL) return 0;
  if (ce->kind == ck_string) end = mem[n - 1].off + ir_size_of(ce->type);
  else if (ce->kind == ck_aggregate)
    end = mem[n - 1].off + ir_aggr_count(ce) * ir_size_of(skip_typerefs(mem[n - 1].t)->variant.array.element_type);
  else return 0;
  return end > size ? end : 0;
}

static void ir_gi_items(unsigned long long off, a_constant_ptr c, a_type_ptr t);

static void ir_gi_unsupported(const char *what)
{
  fprintf(nf_out, "\n    (unsupported init %s)", what);
}

/* A 128-bit bit-field of a static object at byte offset off, initialized to the integer constant c: one (bitfield ...)
   item per byte the field touches (the emitter puts each bit at its absolute position). Returns the byte after the field. */
static unsigned long long ir_gi_i128_bits(unsigned long long off, a_field_ptr f, a_constant_ptr c)
{
  unsigned long long lo, hi, start, width, i = 0;
  ir_i128_parts(c, &lo, &hi);
  start = off * 8ULL + (unsigned long long)f->offset * 8ULL + (unsigned long long)f->offset_bit_remainder;
  width = (unsigned long long)f->bit_size;
  while (i < width) {
    unsigned long long pos = start + i, bo = pos % 8, w = 8 - bo, v = 0, k;
    if (w > width - i) w = width - i;
    for (k = 0; k < w; k++) {
      unsigned long long bit = i + k;
      unsigned long long b = bit < 64 ? (lo >> bit) & 1ULL : (hi >> (bit - 64)) & 1ULL;
      v |= b << k;
    }
    fprintf(nf_out, "\n    (bitfield %llu 1 %llu %llu unsigned_char (const unsigned_char %llu))", pos / 8, bo, w, v);
    i += w;
  }
  return (start + width + 7) / 8 - off;
}

static void ir_gi_scalar(unsigned long long off, a_constant_ptr c, a_type_ptr t)
{
  const char *target = NULL;
  long long add = 0;
  if (ir_is_fobj(t) && (c->kind != ck_float || !ir_is_fobj(c->type) || ir_is_f128(t) != ir_is_f128(c->type))) {
    ir_note(3, (int)c->kind, 0);
    ir_gi_unsupported(ir_is_f128(t) ? "_Float128 constant" : "long double constant");
    return;
  }
  if (c->kind == ck_float && ir_is_fobj(t)) { /* two 64-bit items (a _Float128 is its 16 bytes of binary128 bits) */
    unsigned long long lo, hi;
    ir_x87_bytes(c, &lo, &hi);
    ir_note(3, ck_float, 1);
    fprintf(nf_out, "\n    (scalar %llu %s (const %s %llu))", off, ir_u64(), ir_u64(), lo);
    fprintf(nf_out, "\n    (scalar %llu %s (const %s %llu))", off + 8, ir_u64(), ir_u64(), hi);
    return;
  }
  if (c->kind == ck_integer && ir_is_i128(t)) { /* two 64-bit items (docs/notes/pathb-int128.md) */
    unsigned long long lo, hi;
    ir_i128_parts(c, &lo, &hi);
    ir_note(3, ck_integer, 1);
    fprintf(nf_out, "\n    (scalar %llu unsigned_long (const unsigned_long %llu))", off, lo);
    fprintf(nf_out, "\n    (scalar %llu unsigned_long (const unsigned_long %llu))", off + 8, hi);
    return;
  }
  if (c->kind == ck_integer || c->kind == ck_float) {
    ir_val v = ir_const_value(c, t);
    unsigned long long bits;
    const char *as = ir_nan_bits(c, t, &bits);
    ir_note(3, (int)c->kind, 1);
    if (as != NULL) {
      fprintf(nf_out, "\n    (scalar %llu %s (const %s %llu))", off, as, as, bits);
      return;
    }
    fprintf(nf_out, "\n    (scalar %llu %s %s)", off, ir_valtext(t), v.s);
    return;
  }
  if (c->kind == ck_reflection) {
    /* a std::meta::info element of static data (the arrays std::define_static_array and std::meta::expand make): a null
       pointer, as in ir_constant */
    ir_note(3, ck_reflection, 1);
    fprintf(nf_out, "\n    (scalar %llu %s %s)", off, ir_valtext(t), ir_zero(t));
    return;
  }
  if (c->kind == ck_string) {
    target = ir_string_data(c);
  } else if (c->kind == ck_address && c->variant.address.kind == abk_label && c->variant.address.offset == 0) {
    /* A static table of &&label: the label's id as a pointer-sized integer (ir_label_id). */
    ir_note(3, ck_address, 1);
    fprintf(nf_out, "\n    (scalar %llu %s (const %s %d))", off, ir_valtext(t), ir_valtext(t),
            ir_label_id((void *)c->variant.address.variant.label));
    return;
  } else if (c->kind == ck_address) {
    const char *addr_why = NULL; /* why the address has no symbol (ir_rout_addr), for the unsupported marker */
    add = (long long)c->variant.address.offset;
    switch (c->variant.address.kind) {
      case abk_routine:
        if (add == 0) {
          const char *sym = ir_rout_addr(c->variant.address.variant.routine, &addr_why);
          target = sym != NULL ? ir_fmt("&\"%s\"", sym) : NULL; /* NULL: the initializer is an unsupported marker */
        }
        break;
      case abk_variable:
        target = ir_global_op(c->variant.address.variant.variable);
        break;
      case abk_constant:
        if (c->variant.address.variant.constant->kind == ck_string) {
          target = ir_string_data(c->variant.address.variant.constant);
        }
        break;
      default:
        break;
    }
    if (target == NULL) {
      ir_note(3, ck_address, 0);
      ir_gi_unsupported(addr_why != NULL ? addr_why : "address-constant");
      return;
    }
    ir_note(3, ck_address, 1);
  } else {
    ir_note(3, (int)c->kind, 0);
    ir_gi_unsupported(ir_fmt("constant %s", nfcxx_ck_name(c->kind) != NULL ? nfcxx_ck_name(c->kind) : "?"));
    return;
  }
  fprintf(nf_out, "\n    (addr %llu %s %s %lld)", off, ir_valtext(t), target, add);
}

static void ir_gi_items(unsigned long long off, a_constant_ptr c, a_type_ptr t)
{
  a_type_ptr s = skip_typerefs(t);
  if (c == NULL) {
    fprintf(nf_out, "\n    (zero %llu %llu)", off, ir_size_of(t));
    return;
  }
  if (c->kind == ck_string && s->kind == tk_array) {
    /* A flexible array member (size 0) takes the whole string, as the object is sizeof the struct plus it (ir_fam_end). */
    unsigned long long sz = ir_size_of(t) == 0 ? ir_size_of(c->type) : ir_size_of(t);
    if (ir_size_of(t) != 0 && ir_size_of(t) != ir_size_of(c->type)) {
      ir_gi_unsupported("string-size");
      return;
    }
    fprintf(nf_out, "\n    (bytes %llu %llu %s)", off, sz, ir_string_data(c));
    return;
  }
  if (c->kind == ck_aggregate && s->kind == tk_vector) { /* a vector: its elements in order, the rest zero */
    a_type_ptr elem = s->variant.vector.element_type;
    unsigned long long esz = ir_size_of(elem), n = esz ? ir_size_of(t) / esz : 0, i = 0;
    a_constant_ptr ce;
    for (ce = c->variant.aggregate.first_constant; ce != NULL && i < n; ce = ce->next, i++) {
      if (ce->kind == ck_designator || ce->kind == ck_init_repeat || ce->kind == ck_aggregate) {
        ir_gi_unsupported("vector constant");
        return;
      }
      ir_gi_items(off + i * esz, ce, elem);
    }
    if (i < n) fprintf(nf_out, "\n    (zero %llu %llu)", off + i * esz, (n - i) * esz);
    return;
  }
  if (c->kind == ck_aggregate && s->kind == tk_array) {
    a_type_ptr elem = s->variant.array.element_type;
    unsigned long long n = (unsigned long long)s->variant.array.variant.number_of_elements;
    unsigned long long i = 0, esz = ir_size_of(elem);
    a_constant_ptr ce;
    if (n == 0 && ir_size_of(t) == 0) n = ir_aggr_count(c); /* a flexible array member: the elements the initializer gives */
    for (ce = c->variant.aggregate.first_constant; ce != NULL && i < n; ce = ce->next, i++) {
      if (ce->kind == ck_init_repeat) {
        a_constant_ptr rc = ce->variant.init_repeat.constant;
        unsigned long long cnt = (unsigned long long)ce->variant.init_repeat.count, j;
        /* A repeated string or aggregate that initializes a whole element of a multidimensional array (`char m[64][2] =
           { [0 ... 63] = "??" }`): count elements. */
        int whole = rc != NULL && skip_typerefs(elem)->kind == tk_array && (rc->kind == ck_string || rc->kind == ck_aggregate);
        if (cnt == 0 || rc == NULL || (skip_typerefs(elem)->kind == tk_array && !whole)) {
          ir_gi_unsupported("repeat");
          return;
        }
        if (cnt > n - i) cnt = n - i;
        if (ir_const_is_zero(rc) && !ir_is_aggregate(elem)) fprintf(nf_out, "\n    (zero %llu %llu)", off + i * esz, cnt * esz);
        else for (j = 0; j < cnt; j++) ir_gi_items(off + (i + j) * esz, rc, elem);
        i += cnt - 1;
        continue;
      }
      ir_gi_items(off + i * esz, ce, elem);
    }
    if (i < n) fprintf(nf_out, "\n    (zero %llu %llu)", off + i * esz, (n - i) * esz);
    return;
  }
  if (c->kind == ck_aggregate && (s->kind == tk_class || s->kind == tk_struct)) {
    ir_member mem[IR_MAX_MEMBERS];
    int n = ir_class_members(t, mem, IR_MAX_MEMBERS);
    int i = 0;
    a_constant_ptr ce;
    if (n < 0) {
      ir_gi_unsupported("virtual-base");
      return;
    }
    for (ce = c->variant.aggregate.first_constant; ce != NULL && i < n; ce = ce->next, i++) {
      if (mem[i].bf != NULL && ir_is_i128(mem[i].t)) {
        if (ce->kind != ck_integer) ir_gi_unsupported("bitfield");
        else ir_gi_i128_bits(off, mem[i].bf, ce);
        continue;
      }
      if (mem[i].bf != NULL) {
        unsigned long long uoff = 0;
        unsigned unit = 0, boff = 0;
        if (ce->kind != ck_integer || !ir_bf_layout(mem[i].bf, ir_size_of(t), &uoff, &unit, &boff)) {
          ir_gi_unsupported("bitfield");
          continue;
        }
        /* One item per bit-field; the consumer merges items that share a storage unit. */
        fprintf(nf_out, "\n    (bitfield %llu %u %u %u %s %s)", off + uoff, unit, boff, (unsigned)mem[i].bf->bit_size,
                ir_valtext(mem[i].t), ir_const_value(ce, mem[i].t).s);
        continue;
      }
      ir_gi_items(off + mem[i].off, ce, mem[i].t);
    }
    for (; i < n; i++) {
      if (mem[i].bf == NULL) fprintf(nf_out, "\n    (zero %llu %llu)", off + mem[i].off, ir_size_of(mem[i].t));
    }
    return;
  }
  if (c->kind == ck_integer && ir_is_aggregate(t)) {
    /* An empty class (an allocator, a comparison object) initialized by `{}` has the constant 0. Its one byte may
       share an offset with the first member (empty base optimization), so a size-1 object gets no item (uncovered
       bytes are zero anyway). */
    if (ir_size_of(t) != 1) fprintf(nf_out, "\n    (zero %llu %llu)", off, ir_size_of(t));
    return;
  }
  if (c->kind == ck_aggregate && s->kind == tk_union) {
    /* The initialized member, then zero for the rest of the union (see ir_union_member). */
    a_constant_ptr val;
    a_field_ptr f = ir_union_member(t, c, &val);
    unsigned long long usz = ir_size_of(t), done = 0;
    if (f != NULL && val != NULL) {
      if (f->is_bit_field && ir_is_i128(f->type)) {
        if (val->kind != ck_integer) {
          ir_gi_unsupported("bitfield");
          return;
        }
        done = ir_gi_i128_bits(off, f, val);
      } else if (f->is_bit_field) {
        unsigned long long uoff = 0;
        unsigned unit = 0, boff = 0;
        if (val->kind != ck_integer || !ir_bf_layout(f, usz, &uoff, &unit, &boff)) {
          ir_gi_unsupported("bitfield");
          return;
        }
        if (uoff > 0) fprintf(nf_out, "\n    (zero %llu %llu)", off, uoff);
        fprintf(nf_out, "\n    (bitfield %llu %u %u %u %s %s)", off + uoff, unit, boff, (unsigned)f->bit_size,
                ir_valtext(f->type), ir_const_value(val, f->type).s);
        done = uoff + unit;
      } else {
        ir_gi_items(off + (unsigned long long)f->offset, val, f->type);
        done = (unsigned long long)f->offset + ir_size_of(f->type);
      }
    }
    if (done < usz) fprintf(nf_out, "\n    (zero %llu %llu)", off + done, usz - done);
    return;
  }
  if (c->kind == ck_aggregate || ir_is_aggregate(t)) {
    ir_gi_unsupported("aggregate-constant");
    return;
  }
  ir_gi_scalar(off, c, t);
}

/* The initializer part of a (global ...) entry. See the item grammar above. Function-local statics take their
   initializer from the function's local-static-variable-init entry (get_variable_initializer). */
static void ir_global_init(a_variable_ptr var)
{
  unsigned long long size = ir_size_of(var->type);
  an_init_kind kind;
  an_initializer_ptr ini;
  if (var->is_gnu_alias && var->aliased_variable != NULL) {
    fputs(" (extern)", nf_out); /* __attribute__((alias)): the (alias ...) form defines the symbol */
    return;
  }
  get_variable_initializer(var, NULL, &kind, &ini);
  switch (kind) {
    case initk_static:
      fputs(" (init", nf_out);
      ir_gi_items(0, ini->constant, var->type);
      fputc(')', nf_out);
      break;
    case initk_zero:
      fprintf(nf_out, " (init (zero 0 %llu))", size);
      break;
    case initk_none:
      if (var->storage_class == sc_extern) fputs(" (extern)", nf_out);
      else fprintf(nf_out, " (init (zero 0 %llu))", size);
      break;
    case initk_dynamic:
      fprintf(nf_out, " (init (zero 0 %llu))", size);
      break;
    default:
      fputs(" (unsupported init binding)", nf_out);
      break;
  }
}

/* Is var a constant that gcc puts in read-only data: const, initialized with a constant, no mutable member? Its COMDAT section on
   Windows is .rdata$SYM, and GNU ld rejects a copy of the symbol in a .data$SYM section of another object. */
static int ir_var_is_rodata(a_variable_ptr var)
{
  an_init_kind kind;
  an_initializer_ptr init;
  a_type_ptr t = var->type;
  int is_const = 0;
  get_variable_initializer(var, (a_scope_ptr)NULL, &kind, &init);
  if (kind != (an_init_kind)initk_static) return 0;
  for (;;) {
    if (get_type_qualifiers(t) & TQ_VOLATILE) return 0;
    if (get_type_qualifiers(t) & TQ_CONST) is_const = 1;
    t = skip_typerefs(t);
    if (t->kind != tk_array) break;
    t = t->variant.array.element_type;
  }
  if ((t->kind == tk_class || t->kind == tk_struct || t->kind == tk_union) && t->variant.class_struct_union.any_mutable_member) return 0;
  return is_const;
}

/* Print the (global ...) entry of var into the module output. The entry is built in its own buffer, because
   printing the initializer can print other globals (address constants) and string data first. */
static void ir_global_print(a_variable_ptr var, const char *name)
{
  ir_buf g;
  ir_buf_open(&g);
  ir_buf_begin(&g);
  fprintf(nf_out, "(global %s ", name);
  nf_put_type(var->type);
  {
    unsigned long long fam = ir_fam_end(var);
    fprintf(nf_out, " %llu %llu", fam != 0 ? fam : ir_size_of(var->type), (unsigned long long)alignment_of_variable(var));
  }
  if (var->storage_class == sc_static) fputs(" (static)", nf_out);
  /* The one definition that the program has: a specialization that is not inline. An explicit instantiation is weak, and stays when the unit
     does not use it. */
  else if (var->is_template_variable && (var->explicit_instantiation || (var->is_specialized && !var->is_constexpr)) && !var->is_inline && !var->is_weak &&
           var->storage_class != sc_extern && !ir_force_weak) {
    if (var->explicit_instantiation) fputs(" (weak attr)", nf_out);
  }
  else if (var->comdat_group != NULL) fputs(" (weak)", nf_out); /* EDG: COMDAT, which c_gen_be.c writes as __weak__ */
  else if (var->is_weak || ir_force_weak) fputs(var->storage_class == sc_extern ? " (weak)" : " (weak attr)", nf_out); /* __attribute__((weak)): declaration / definition */
  if (ir_win64() && var->comdat_group != NULL && var->storage_class != sc_static && ir_var_is_rodata(var)) fputs(" (rodata)", nf_out);
  if (ir_var_is_thread(var)) fputs(" (thread)", nf_out); /* __thread / thread_local: one copy per thread */
#if GNU_EXTENSIONS_ALLOWED || MICROSOFT_EXTENSIONS_ALLOWED
  /* __attribute__((section("S"))): the global goes into section S, read-only (ro) when it is const. */
  if (var->section != NULL && var->storage_class != sc_extern)
    fprintf(nf_out, " (section \"%s\"%s)", var->section, (get_type_qualifiers(var->type) & TQ_CONST) ? " ro" : "");
  if (var->has_gnu_used_attribute && var->storage_class != sc_extern) fputs(" (used)", nf_out); /* kept though nothing refers to it */
#endif
  if (ir_proof) ir_proof_emit_annotates(var->source_corresp.attributes, nf_out, " ");
  ir_global_init(var);
  fputs(")\n", nf_out);
  ir_buf_end(&g);
  ir_buf_write(&g, ir_out_globals.f);
  ir_buf_close(&g);
}

/* ================================================================ statements */

static void ir_stmt(a_statement_ptr s, int d);

/* switch on a 128-bit value (docs/notes/pathb-int128.md). The IR's switch selects on a scalar, so the selector is the low
   64 bits when the value is the sign extension of them (a 64-bit value: the case labels are then longs), and a value no
   case label has otherwise, which lands on default. The labels of the switch are collected while its body is lowered
   (into a buffer, written after the selector is known). ir_sw holds one frame per open switch statement. */
#define IR_SW_MAX 1024
#define IR_SW_DEPTH 64
struct ir_cr {   /* a case range too big to list: the id of its label, the low bound and the count (64-bit) */
  int id;
  unsigned long long lo, n;
};
struct ir_swframe {
  int wide;
  int n;
  int nr;        /* the big case ranges of this (not 128-bit) switch: tested before the switch, see ir_case_range */
  int cap;
  struct ir_cr *ranges;
  unsigned long long vals[IR_SW_MAX];
};
static struct ir_swframe ir_sw[IR_SW_DEPTH];
static int ir_sw_n;

static void ir_sw_push(int wide)
{
  if (ir_sw_n >= IR_SW_DEPTH) abort();
  ir_sw[ir_sw_n].wide = wide;
  ir_sw[ir_sw_n].n = 0;
  ir_sw[ir_sw_n].nr = 0;
  ir_sw[ir_sw_n].cap = 0;
  ir_sw[ir_sw_n].ranges = NULL;
  ir_sw_n++;
}

static void ir_sw_pop(void)
{
  ir_sw_n--;
  free(ir_sw[ir_sw_n].ranges);
  ir_sw[ir_sw_n].ranges = NULL;
}

static void ir_sw_record(unsigned long long lo)
{
  struct ir_swframe *f = &ir_sw[ir_sw_n - 1];
  if (f->n < IR_SW_MAX) f->vals[f->n++] = lo;
}

/* The switch statement s whose selector v (a 128-bit value, the address of its object) is already lowered at depth d. */
static void ir_switch_wide(a_statement_ptr s, ir_val v, int d)
{
  ir_val t;
  char *sl, *fits, *cb, *sel;
  ir_buf body;
  unsigned long long cand = 0x8000000000000000ULL;
  int i, clash;
  struct ir_swframe *f;
  sl = ir_let("long", ir_fmt("(iconv long %s)", ir_i128_ret("unsigned_long", "lo64", v.s)));
  t = ir_temp(v.t);
  ir_i128_call("from_s64", ir_fmt("%s %s", t.s, sl));
  fits = ir_i128_ret("int", "eq", ir_fmt("%s %s", v.s, t.s));
  cb = ir_let("bool", ir_fmt("(ne int %s (const int 0))", fits));
  ir_sw_push(1);
  ir_buf_open(&body);
  ir_buf_begin(&body);
  ir_line(d + 1, "(body");
  ir_stmt(s->variant.switch_stmt.body_statement, d + 2);
  ir_close(1);
  ir_buf_end(&body);
  f = &ir_sw[ir_sw_n - 1];
  do { /* a value no label has */
    clash = 0;
    for (i = 0; i < f->n; i++) if (f->vals[i] == cand) clash = 1;
    if (clash) cand++;
  } while (clash);
  ir_sw_pop();
  ir_depth = d;
  sel = ir_let("long", ir_fmt("(const long %lld)", (long long)cand));
  ir_line(d, ir_fmt("(if %s", cb));
  ir_line(d + 1, "(then");
  ir_depth = d + 2;
  ir_emit(ir_fmt("(set %s %s)", sel, sl));
  ir_close(1);
  ir_close(1);
  ir_depth = d;
  ir_line(d, ir_fmt("(switch %s", sel));
  ir_buf_write(&body, nf_out);
  ir_buf_close(&body);
  ir_close(1);
}

/* __attribute__((cleanup(f))) on a local (C and C++): the front end leaves the call of f out of the IL ("the front end does
   not make that call explicit", il_def.h), so it is made here: `f(&var)` where the variable's scope ends, innermost first, on
   every path out of it. ir_cu_vars is the stack of the variables of the function that have a cleanup and whose declaration was
   passed. A block (and a for statement, whose first clause declares into its own scope) pops what it pushed, running the calls
   unless it ends in a return. A return runs all of them after the value is computed, a goto the ones above its label's count
   (ir_cu_scan, the labels' counts before the body is lowered; break and continue are gotos of the lowered IL). A `continue` the
   printer writes as (continue) ends the body, so it runs down to the count at the loop's entry.

   In C++ the cleanup is a frame of the exception tables too (be/nfcxx_ir_eh.h), from the end of the variable's initialization on: an
   exception runs it between the destructors of what was made after it and before it. A path that leaves the scope destroys objects
   in the code of the front end, which tells the region before each one; where that is a region outside of the frame, the call comes first
   (ir_cu_region), and the ones after it on this path do not make it again (IR_CU_RAN). The text then goes back into the region. */
enum { IR_CU_WAITS, IR_CU_LIVE, IR_CU_RAN };
typedef struct ir_cu_item {
  a_variable_ptr var;
  int state;
  a_statement_ptr decl, init;     /* waits for the end of the statement init; for the region of the object when it is NULL */
#if IR_EH_TABLES
  ir_eh_frame *frame, *was;       /* was: the innermost frame where the text goes on after a path that ran it */
#endif
} ir_cu_item;
static ir_cu_item *ir_cu_vars;
static int ir_cu_loop_h[256]; /* (IR_LOOP_MAX, below)  ir_cu_n at the entry of each open loop, by ir_loop_n */

static int ir_cu_is(a_variable_ptr v) { return v->cleanup_routine != NULL; }

static void ir_cu_reset(void)
{
  ir_cu_n = 0;
  while (ir_cu_labels != NULL) {
    ir_lbl_depth *r = ir_cu_labels;
    ir_cu_labels = r->next;
    free(r);
  }
}

/* the unit has such an attribute: functions are lowered with regions, also without exceptions (scripts/setup-pathb.sh) */
BEGIN_EDG_NAMESPACE
int nfcxx_cleanup_seen;
END_EDG_NAMESPACE

/* C++: the regions tell where the scopes end, and the cleanups are in the exception tables. */
static int ir_cu_eh(void)
{
#if IR_EH_TABLES
  return !C_mode() && (exceptions_enabled || nfcxx_cleanup_seen);
#else
  return 0;
#endif
}

static void ir_cu_live(ir_cu_item *c)
{
  c->state = IR_CU_LIVE;
#if IR_EH_TABLES
  if (ir_cu_eh()) {
    c->frame = ir_eh_frame_new();
    c->frame->parent = ir_eh_cur;
    c->frame->entry_region = ir_eh_region;
    c->frame->id = ++ir_eh_nframe;
    c->frame->cu = c->var;
    ir_eh_cur = c->frame;
    ir_eh_sync();
  }
#endif
}

static void ir_cu_add(a_variable_ptr v, int state, a_statement_ptr decl, a_statement_ptr init)
{
  if (ir_cu_n == ir_cu_cap) {
    ir_cu_cap = ir_cu_cap ? 2 * ir_cu_cap : 16;
    ir_cu_vars = (ir_cu_item *)realloc(ir_cu_vars, ir_cu_cap * sizeof *ir_cu_vars);
    if (ir_cu_vars == NULL) abort();
  }
  memset(&ir_cu_vars[ir_cu_n], 0, sizeof *ir_cu_vars);
  ir_cu_vars[ir_cu_n].var = v;
  ir_cu_vars[ir_cu_n].state = state;
  ir_cu_vars[ir_cu_n].decl = decl;
  ir_cu_vars[ir_cu_n].init = init;
  ir_cu_n++;
}
static void ir_cu_push(a_variable_ptr v)
{
  ir_cu_add(v, IR_CU_LIVE, NULL, NULL);
  ir_cu_live(&ir_cu_vars[ir_cu_n - 1]);
}

/* The call of the cleanup function of v, or the memory of an `omp allocate` given back. */
static int ir_omp_allocd_free(a_variable_ptr v, int d);
static void ir_cu_call(a_variable_ptr v, int d)
{
  if (v->cleanup_routine == NULL) (void)ir_omp_allocd_free(v, d);
  else ir_line(d, ir_fmt("(eval (call void &\"%s\" %s))", ir_rout_name(v->cleanup_routine), ir_var_addr(v, v->type, 0).s));
}

/* The calls of the cleanup functions of the variables above count `to`, most recent first. They stay on the stack: the code after a jump
   is still lowered, from the frame that ir_cu_run returns (ir_cu_back). */
static void *ir_cu_run(int to, int d)
{
  int i;
#if IR_EH_TABLES
  void *was = ir_eh_cur;
#else
  void *was = NULL;
#endif
  for (i = ir_cu_n - 1; i >= to; i--) {
    ir_cu_item *c = &ir_cu_vars[i];
    if (c->state == IR_CU_RAN) continue;
#if IR_EH_TABLES
    if (c->frame != NULL) {      /* an exception in it does not run it again */
      ir_eh_cur = c->frame->parent;
      ir_depth = d;
      ir_eh_sync();
    }
#endif
    ir_cu_call(c->var, d);
  }
  return was;
}

static void ir_cu_back(void *was)
{
#if IR_EH_TABLES
  ir_eh_cur = (ir_eh_frame *)was;
#else
  (void)was;
#endif
}

/* A scope ends at mark: run what it holds (emit: not when it ended in a return) and pop it. */
static void ir_cu_close(int mark, int d, int emit)
{
  if (ir_cu_n > mark) {
    if (emit) (void)ir_cu_run(mark, d);
#if IR_EH_TABLES
    {
      int i;
      for (i = mark; i < ir_cu_n && ir_cu_vars[i].state != IR_CU_LIVE; i++) ;
      if (i < ir_cu_n && ir_cu_vars[i].frame != NULL) ir_eh_cur = ir_cu_vars[i].frame->parent;
    }
#endif
    ir_cu_n = mark;
  }
}

/* The code goes to region r. */
static void ir_cu_region(unsigned long r)
{
#if IR_EH_TABLES
  int i, to;
  for (to = 0; to < ir_cu_n; to++) {
    ir_cu_item *c = &ir_cu_vars[to];
    unsigned long x = r;
    if (c->state == IR_CU_WAITS || c->frame == NULL) continue;
    while (x != c->frame->entry_region && x != null_eh_region_number && x < (unsigned long)ir_eh_nrt) x = ir_eh_rt[x].next;
    if (x != c->frame->entry_region) break;
    if (c->state == IR_CU_RAN) {      /* the text after a path that left */
      c->state = IR_CU_LIVE;
      ir_eh_cur = c->was;
    }
  }
  for (i = ir_cu_n - 1; i >= to; i--) {
    ir_cu_item *c = &ir_cu_vars[i];
    if (c->state != IR_CU_LIVE || c->frame == NULL) continue;
    c->was = ir_eh_cur;
    ir_eh_cur = c->frame->parent;
    ir_eh_region = c->frame->entry_region;
    ir_eh_sync();
    ir_cu_call(c->var, ir_depth);
    c->state = IR_CU_RAN;
  }
#else
  (void)r;
#endif
}

/* The object of the region r is made, or (null_eh_region_number) the statement after has been written: the cleanups that waited for it. */
static void ir_cu_wake(unsigned long r, a_statement_ptr after)
{
  int i;
  for (i = 0; i < ir_cu_n && ir_cu_vars[i].state != IR_CU_WAITS; i++) ;
  for (; i < ir_cu_n; i++) {
    ir_cu_item *c = &ir_cu_vars[i];
    if (c->state != IR_CU_WAITS) continue;
    if (c->init != NULL) {
      if (c->init != after && c->init != c->decl) return;
#if IR_EH_TABLES
    } else if (r == null_eh_region_number || ir_eh_region_var((int)r) != c->var) {
      return;
#endif
    }
    ir_cu_live(c);
  }
}
static void ir_cu_inited(unsigned long r) { ir_cu_wake(r, NULL); }
static void ir_cu_after(a_statement_ptr s) { if (ir_cu_n > 0) ir_cu_wake(null_eh_region_number, s); }

static void ir_cu_scan(a_statement_ptr s, int *n)
{
  a_statement_ptr t;
  an_il_entity_list_entry_ptr entry;
  if (s == NULL) return;
  switch (s->kind) {
    case stmk_block: {
      int saved = *n;
      for (t = s->variant.block.statements; t != NULL; t = t->next) ir_cu_scan(t, n);
      *n = saved;
      return;
    }
    case stmk_decl:
      for (entry = s->variant.decl.entities; entry != NULL; entry = entry->next)
        if (entry->entity.kind == iek_variable && ir_cu_is((a_variable_ptr)entry->entity.ptr)) (*n)++;
      return;
    case stmk_label: {
      ir_lbl_depth *r = (ir_lbl_depth *)malloc(sizeof *r);
      if (r == NULL) abort();
      r->lbl = (void *)s->variant.label.ptr;
      r->depth = *n;
      r->next = ir_cu_labels;
      ir_cu_labels = r;
      return;
    }
    case stmk_if:
    case stmk_if_consteval:
    case stmk_if_not_consteval:
      ir_cu_scan(s->variant.if_stmt.then_statement, n);
      ir_cu_scan(s->variant.if_stmt.else_statement, n);
      return;
    case stmk_while:
    case stmk_end_test_while:
      ir_cu_scan(s->variant.loop_statement, n);
      return;
    case stmk_for: {
      int saved = *n;
      if (s->variant.for_loop.extra_info != NULL) ir_cu_scan(s->variant.for_loop.extra_info->initialization, n);
      ir_cu_scan(s->variant.for_loop.statement, n);
      *n = saved;
      return;
    }
    case stmk_switch:
      ir_cu_scan(s->variant.switch_stmt.body_statement, n);
      return;
    default:
      return;
  }
}

/* A jump to label lbl leaves the variables above the label's count. For ir_cu_back, or NULL. */
static void *ir_cu_jump(void *lbl, int d)
{
  ir_lbl_depth *l;
  if (ir_cu_n == 0) return NULL;
  for (l = ir_cu_labels; l != NULL && l->lbl != lbl; l = l->next) ;
  return l != NULL && ir_cu_n > l->depth ? ir_cu_run(l->depth, d) : NULL;
}

/* `continue`. The lowered IL turns it into a goto to an unnamed label that ends the loop body. Each loop on the
   way down pushes that label (NULL when its body has none); a goto to the innermost loop's label prints as
   (continue), and the label itself is then dropped. A goto to the label of an outer loop (which source `continue`
   never produces) stays a goto, and keeps its label. */
#define IR_LOOP_MAX 256
static void *ir_loop_cont[IR_LOOP_MAX];
static int ir_loop_kept[IR_LOOP_MAX]; /* a plain goto reached this loop's label from an inner loop */
static int ir_loop_n;

/* The label that ends a loop body, or NULL: the last statement of the body (a block) is an unnamed label. */
static void *ir_cont_label(a_statement_ptr body)
{
  a_statement_ptr last = NULL, t;
  if (body == NULL || body->kind != stmk_block) return NULL;
  for (t = body->variant.block.statements; t != NULL; t = t->next) last = t;
  if (last == NULL || last->kind != stmk_label) return NULL;
  if (last->variant.label.ptr->source_corresp.name != NULL && last->variant.label.ptr->source_corresp.name[0] != '\0') return NULL;
  return last->variant.label.ptr;
}

static void ir_loop_push(a_statement_ptr body)
{
  if (ir_loop_n >= IR_LOOP_MAX) abort();
  ir_loop_cont[ir_loop_n] = ir_cont_label(body);
  ir_loop_kept[ir_loop_n] = 0;
  ir_cu_loop_h[ir_loop_n] = ir_cu_n;
  ir_loop_n++;
}

static void ir_loop_pop(void) { ir_loop_n--; }

static void ir_stmt_list(a_statement_ptr s, int d)
{
  for (; s != NULL; s = s->next) {
    ir_stmt(s, d);
    ir_cu_after(s);
  }
}

/* The loop-exit test: (if COND (then) (else (break))). */
static void ir_exit_unless(int d, an_expr_node_ptr cond)
{
  ir_tmp_scope tmps;
  char *cb;
  ir_depth = d;
  ir_tmp_begin(&tmps);
  cb = ir_to_bool(ir_rval(cond));
  ir_tmp_flush(&tmps, d);
  ir_tmp_end(&tmps, d);
  ir_line(d, ir_fmt("(if %s (then) (else (break)))", cb));
}

/* RISC-V's asm (NFCXX_IR_RV32, set by scripts/pathb-dump.rb): its constraint letters and register names, no x86 templates. */
static int ir_asm_riscv(void)
{
  static int on = -1;
  if (on < 0) on = getenv("NFCXX_IR_RV32") != NULL;
  return on;
}

/* ---- inline assembly. QBE has no inline asm, so only templates whose effect QBE can express are lowered:
     empty / nop / pause     nothing at the machine level. A memory clobber (and a basic asm, which gcc treats as
                             clobbering memory) is a compiler barrier, (barrier). Operands are allowed (below).
     mfence lfence sfence    (fence): a full hardware fence (stronger than the one asked for, so sound) and a barrier.
     lock; addl $0,(%rsp)    the same fence, written the old way
     ud2                     (trap): SIGILL, as the instruction does
     int $3                  raise(SIGTRAP), what the instruction does with no debugger attached
     rdtsc, lfence; rdtsc    (rdtsc): the 64-bit counter from a helper that executes the instruction; outputs "=a", "=d"
   Operands of an empty template: an input is evaluated and dropped, "+X" and unconstrained "=X" outputs keep their
   value (the instruction does not write them; the value of an "=X" register output is unspecified in gcc as well),
   and an output tied to an input ("=r"(x) : "0"(y)) receives the input value. A memory-capable output adds a barrier.
   Everything else (other instructions, register clobbers, asm goto, flag outputs, x87 constraints) stays an
   unsupported marker with the reason, and the emitter refuses the module with that text. */
enum { IR_ASM_NONE = 0, IR_ASM_EMPTY, IR_ASM_FENCE, IR_ASM_TRAP, IR_ASM_INT3, IR_ASM_RDTSC, IR_ASM_RDTSC_FENCE };

static int ir_asm_class(a_constant_ptr sc, int gnu_form)
{
  char key[96];
  size_t m = 0;
  unsigned long long i, n = (unsigned long long)sc->variant.string.length;
  const char *tx = sc->variant.string.value;
  static const char *const fences[] = {
    "mfence", "lfence", "sfence", "lock;addl$0,(%rsp)", "lock;addl$0,0(%rsp)", "lock;orl$0,(%rsp)", "lock;orl$0,0(%rsp)",
    "lock;addq$0,(%rsp)", "lock;addq$0,0(%rsp)", "lock;orq$0,(%rsp)", "lock;orq$0,0(%rsp)", NULL
  };
  static const char *const empties[] = { "", "nop", "pause", "rep;nop", "repnop", NULL };
  int k;
  /* Normal form: no blanks, lower case, instructions separated by single semicolons, "%%" read as "%". */
  for (i = 0; i < n; i++) {
    unsigned char c = (unsigned char)tx[i];
    if (c == '\0' || c == ' ' || c == '\t' || c == '\r') continue;
    if (c == '\n') c = ';';
    if (c == '%' && gnu_form && i + 1 < n && tx[i + 1] == '%') i++;
    if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
    if (c == ';' && (m == 0 || key[m - 1] == ';')) continue;
    if (m + 1 >= sizeof key) return IR_ASM_NONE;
    key[m++] = (char)c;
  }
  while (m > 0 && key[m - 1] == ';') m--;
  key[m] = '\0';
  if (ir_asm_riscv()) return m == 0 ? IR_ASM_EMPTY : IR_ASM_NONE; /* a RISC-V nop or pause stays an instruction */
  for (k = 0; empties[k] != NULL; k++) if (strcmp(key, empties[k]) == 0) return IR_ASM_EMPTY;
  for (k = 0; fences[k] != NULL; k++) if (strcmp(key, fences[k]) == 0) return IR_ASM_FENCE;
  if (strcmp(key, "ud2") == 0) return IR_ASM_TRAP;
  if (strcmp(key, "int$3") == 0 || strcmp(key, "int3") == 0) return IR_ASM_INT3;
  if (strcmp(key, "rdtsc") == 0) return IR_ASM_RDTSC;
  if (strcmp(key, "lfence;rdtsc") == 0 || strcmp(key, "mfence;rdtsc") == 0) return IR_ASM_RDTSC_FENCE;
  return IR_ASM_NONE;
}

/* Properties of an operand's constraint list: *mem_only (every alternative is a memory constraint), *mem_ok (some
   alternative may be memory), *tie (the digit of a tie to an output, else -1), *reg (the x86 register letter a or d
   when there is one, else 0), *bad (a flag output, an x87 register, or a tie among alternatives). */
static void ir_asm_constraints(an_asm_operand_ptr op, int *mem_only, int *mem_ok, int *tie, int *reg, int *bad)
{
  an_asm_operand_constraint_ptr c;
  int alts = 1, nonmem = 0, any = 0;
  *mem_only = 0; *mem_ok = 0; *tie = -1; *reg = 0; *bad = 0;
  for (c = op->constraints; c != NULL; c = c->next) {
    switch (c->kind) {
      case aoc_end_of_constraint: alts++; break;
      case aoc_mem_any: case aoc_mem_load: case aoc_mem_offset: case aoc_mem_nonoffset: case aoc_mem_autoinc:
      case aoc_mem_autodec: *mem_ok = 1; any = 1; break;
      case aoc_general: case aoc_any: *mem_ok = 1; nonmem = 1; any = 1; break;
      case aoc_cc: case aoc_reg_float_tos: case aoc_reg_float_second: *bad = 1; break;
      case aoc_reg_a: *reg = 'a'; nonmem = 1; any = 1; break;
      case aoc_reg_d: *reg = 'd'; nonmem = 1; any = 1; break;
      case aoc_match_0: case aoc_match_1: case aoc_match_2: case aoc_match_3: case aoc_match_4:
      case aoc_match_5: case aoc_match_6: case aoc_match_7: case aoc_match_8: case aoc_match_9:
        *tie = (int)c->kind - (int)aoc_match_0; nonmem = 1; any = 1; break;
      case aoc_mod_earlyclobber: case aoc_mod_commutative_ops: case aoc_mod_ignore: case aoc_mod_ignore_char:
      case aoc_mod_disparage_slightly: case aoc_mod_disparage_severely: break;
      default: nonmem = 1; any = 1; break;
    }
  }
  if (alts > 1 && *tie >= 0) *bad = 1;
  *mem_only = any && !nonmem;
}

/* An operand type this lowering moves as one scalar value. */
static int ir_asm_scalar(a_type_ptr t)
{
  return t != NULL && !ir_is_aggregate(t) && !ir_is_void(t);
}

/* A class, struct or union that a general register can hold: gcc passes its bytes ("+r"(o) of Highway's float16_t). */
static int ir_asm_reg_class(a_type_ptr t)
{
  long long n = t != NULL && ir_is_aggregate(t) && skip_typerefs(t)->kind != tk_array ? (long long)ir_size_of(t) : 0;
  return n == 1 || n == 2 || n == 4 || n == 8;
}

/* 24 operands: the wmma.mma of m8n32k16 (8 inout accumulators, 8 A and 8 B registers). */
#define IR_ASM_OPS_MAX 24

/* ---- PTX inline assembly. A template that starts with "mma.sync.aligned." (the tensor-core instructions of
   llama.cpp's mma.cuh), "wmma." (the wmma loads, stores and mma of lightning-indexer.cu), "ld." or "st." (CUB's loads
   and stores), or "cvta." and "cvt." (shared-state addresses) is not an x86 template: it is printed as
   (ptx-asm "TEMPLATE" (opnd KIND ARG TYPE)...), and the emitter (scripts/pathb-ptx-emit.rb, ptx_asm) lowers it to PTX.
   "ldmatrix." (the matrix loads of mma.cuh: outputs are the "=r" registers, the input is the "l" generic pointer to
   shared memory, which the emitter converts to a shared-state address) is one of them, and so is "movmatrix." (the
   warp's 8x8 transpose of mma.cuh's ggml_cuda_movmatrix, which needs CUDA 11.8: "=r" out, "r" in). "cp.async." (the
   16-byte global-to-shared copies of cp-async.cuh: "r" shared address, "l" global pointer; "cp.async.wait_all;" has
   no operands) is one too, and "griddepcontrol." (the programmatic-dependent-launch wait and trigger of sm_90+, the
   operand-less bodies of cudaGridDependencySynchronize and cudaTriggerProgrammaticLaunchCompletion). Clobbers are not
   carried: the emitter prints the statements in program order.
   KIND is out (a store-only output, ARG its address), inout ("+" constraint: ARG is its address, read first) or in
   (ARG its value). Operands are 2-, 4- or 8-byte integers, 4- or 8-byte floats, or pointers, in gcc's order (outputs
   first). Returns 1 when it printed the statement. */
static int ir_asm_ptx(an_asm_entry_ptr ae, int d)
{
  static const char *const prefixes[] = { "mma.sync.aligned.", "wmma.", "ldmatrix.", "movmatrix.", "cp.async.", "griddepcontrol.", "ld.", "st.", "cvta.", "cvt." };
  const char *tx;
  size_t n, k, plen = 0;
  int pi;
  an_asm_operand_ptr op;
  int nops = 0, bad = 0;
  char buf[8192], flat[4096];
  size_t m = 0;
  if (ae == NULL || ae->asm_string == NULL || ae->asm_string->kind != ck_string) return 0;
  if (getenv("NFCXX_IR_CSKY_BUILTINS") != NULL) return 0; /* csky's ld.w and st.w are not PTX */
  tx = ae->asm_string->variant.string.value;
  n = (size_t)ae->asm_string->variant.string.length;
  for (pi = 0; pi < (int)(sizeof prefixes / sizeof prefixes[0]); pi++) {
    size_t l = strlen(prefixes[pi]);
    if (n >= l && strncmp(tx, prefixes[pi], l) == 0) plen = l;
  }
  while (n > 0 && tx[n - 1] == '\0') n--; /* the length counts the terminator */
  /* The device unit of a .cu file (NFCXX_IR_DEVICE, scripts/pathb-dump.rb): every template with text is PTX. Its line
     ends and tabs are blanks in PTX, which the one-line form needs; a // comment would then take the rest. */
  if (plen == 0 && getenv("NFCXX_IR_DEVICE") != NULL && ir_asm_class(ae->asm_string, ae->gnu_asm_form) != IR_ASM_EMPTY &&
      n < sizeof flat) {
    for (k = 0; k < n; k++) {
      flat[k] = (tx[k] == '\n' || tx[k] == '\t' || tx[k] == '\r') ? ' ' : tx[k];
      if (k > 0 && tx[k] == '/' && tx[k - 1] == '/') bad = 1;
    }
    flat[n] = '\0';
    tx = flat;
    plen = 1;
  }
  if (plen == 0) return 0;
  for (k = 0; k < n; k++) if (tx[k] == '"' || tx[k] == '\\' || (unsigned char)tx[k] < 32) bad = 1;
  for (op = ae->operands; op != NULL && !bad; op = op->next, nops++) {
    a_type_ptr ot = op->expression != NULL ? op->expression->type : NULL;
    int sz = ot != NULL ? ir_size_of(ot) : 0;
    if (nops >= IR_ASM_OPS_MAX || ot == NULL || !ir_asm_scalar(ot) || ir_is_bool(ot) ||
        (sz != 2 && sz != 4 && sz != 8)) bad = 1;
    if ((op->modifiers & aom_output) != 0 && !op->expression->is_lvalue) bad = 1;
  }
  if (bad) {
    ir_line(d, "(unsupported stmt asm-operands)");
    return 1;
  }
  /* Evaluate the operands first: their statements are printed before the (ptx-asm) form. */
  buf[0] = '\0';
  m = (size_t)snprintf(buf, sizeof buf, "(ptx-asm \"%s\"", tx);
  for (op = ae->operands; op != NULL; op = op->next) {
    if (op->modifiers == aom_modify || op->modifiers == aom_output) {
      ir_val lv = ir_lval(op->expression);
      const char *kind = op->modifiers == aom_modify ? "inout" : "out";
      m += (size_t)snprintf(buf + m, sizeof buf - m, " (opnd %s %s %s)", kind, lv.s, ir_valtext(lv.t));
    } else {
      ir_val v = ir_rval(op->expression);
      m += (size_t)snprintf(buf + m, sizeof buf - m, " (opnd in %s %s)", v.s, ir_valtext(v.t));
    }
    if (m >= sizeof buf - 64) {
      ir_line(d, "(unsupported stmt asm-operands)");
      return 1;
    }
  }
  m += (size_t)snprintf(buf + m, sizeof buf - m, ")");
  ir_note(1, stmk_asm, 1);
  ir_line(d, buf);
  return 1;
}

/* ---- General x86 inline assembly. A template that none of the classes above knows is printed as
   (asm-block "HEX" (opnd KIND CODE SIZE ARG)...): the template in hex, so any byte can be in it, and each operand in gcc's
   order (outputs first). KIND is in (an input), out (a "=" output), inout (a "+" operand) or mem (a memory operand: ARG is
   its address; no copy in or out). CODE is the register constraint: r (any integer register), a b c d S D (that register),
   or a digit (the operand tied to that one). SIZE is the operand's size in bytes (0 for mem). ARG is the value (in) or the
   address (out, inout, mem). The SSA route emits a helper for the template (scripts/pathb-ssa-qbe.rb, asm_block_helper).
   Returns 1 when it printed the statement, 0 when the statement is outside this form (the caller refuses it). */
/* What one operand's first alternative allows: IR_AO_* bits. */
enum { IR_AO_REG = 1, IR_AO_MEM = 2, IR_AO_ADDR = 4, IR_AO_CC = 8, IR_AO_IMM_INT = 16, IR_AO_IMM_NUM = 32, IR_AO_IMM_SYM = 64,
       IR_AO_I = 128, IR_AO_J = 256, IR_AO_M = 512, IR_AO_K = 1024, IR_AO_N = 2048, IR_AO_L = 4096, IR_AO_E = 8192, IR_AO_Z = 16384 };

/* The constraints of the first alternative: *allow gets the IR_AO_* bits, *reg the register letter (0 for any), *tie the
   tied operand's digit (or 0), *cond the condition of a flag output. Returns 0 for a constraint outside the form. */
static int ir_asm_general_code(an_asm_operand_ptr op, int *allow, char *reg, char *tie, const char **cond)
{
  an_asm_operand_constraint_ptr c;
  *allow = 0; *reg = 0; *tie = 0; *cond = NULL;
  for (c = op->constraints; c != NULL; c = c->next) {
    if (c->kind == aoc_end_of_constraint) break; /* the first alternative, as cproc does */
    switch (c->kind) {
      case aoc_reg_a: *reg = 'a'; *allow |= IR_AO_REG; break;
      case aoc_reg_b: *reg = 'b'; *allow |= IR_AO_REG; break;
      case aoc_reg_sse: *reg = 'x'; *allow |= IR_AO_REG; break;
      case aoc_reg_c: *reg = 'c'; *allow |= IR_AO_REG; break;
      case aoc_reg_d: *reg = 'd'; *allow |= IR_AO_REG; break;
      case aoc_reg_si: *reg = 'S'; *allow |= IR_AO_REG; break;
      case aoc_reg_di: *reg = 'D'; *allow |= IR_AO_REG; break;
      case aoc_general: case aoc_any: case aoc_reg_integer: case aoc_reg_q: case aoc_reg_Q:
        if (!*reg) *reg = 'r';
        *allow |= IR_AO_REG;
        if (c->kind == aoc_any) *allow |= IR_AO_IMM_SYM; /* "X": the name of a function, for a %c or %cc */
        break;
      case aoc_match_0: case aoc_match_1: case aoc_match_2: case aoc_match_3: case aoc_match_4:
      case aoc_match_5: case aoc_match_6: case aoc_match_7: case aoc_match_8: case aoc_match_9:
        *tie = (char)('0' + ((int)c->kind - (int)aoc_match_0)); break;
      case aoc_mem_any: case aoc_mem_offset: case aoc_mem_nonoffset: case aoc_mem_autoinc: case aoc_mem_autodec:
        *allow |= IR_AO_MEM; break;
      case aoc_mem_load: *allow |= IR_AO_ADDR; break; /* the `p` constraint: an address operand */
      case aoc_imm_int: *allow |= IR_AO_IMM_INT; break;
      case aoc_imm_number: *allow |= IR_AO_IMM_NUM; break;
      case aoc_imm_symbol: *allow |= IR_AO_IMM_SYM; break;
      case aoc_imm_short_shift: *allow |= IR_AO_I; break;
      case aoc_imm_long_shift: *allow |= IR_AO_J; break;
      case aoc_imm_lea_shift: *allow |= IR_AO_M; break;
      case aoc_imm_signed8: *allow |= IR_AO_K; break;
      case aoc_imm_unsigned8: *allow |= IR_AO_N; break;
      case aoc_imm_and_zext: *allow |= IR_AO_L; break;
      case aoc_imm_sext32: *allow |= IR_AO_E; break;
      case aoc_imm_zext32: *allow |= IR_AO_Z; break;
      case aoc_cc: *allow |= IR_AO_CC; *cond = c->cond_code; break;
      case aoc_mod_earlyclobber: case aoc_mod_commutative_ops: case aoc_mod_ignore: case aoc_mod_ignore_char:
      case aoc_mod_disparage_slightly: case aoc_mod_disparage_severely: break;
      default: return 0; /* x87, floating-point and MMX constraints are outside this form */
    }
  }
  return 1;
}

/* The operand's value when it is an integer constant (an enk_constant ck_integer): 1, with *v set. */
static int ir_asm_int_const(an_expr_node_ptr e, long long *v)
{
  const char *t;
  char *end;
  if (e == NULL || e->kind != enk_constant || e->variant.constant.ptr->kind != ck_integer) return 0;
  if (!ir_is_integer(e->type) && !ir_is_pointer(e->type)) return 0;
  t = ir_capture_constant(e->variant.constant.ptr);
  *v = strtoll(t, &end, 10);
  if (*end != '\0') *v = (long long)strtoull(t, &end, 10);
  return *end == '\0';
}

static int ir_asm_sym_lval(an_expr_node_ptr e, const char **base, long long *off);

/* The pointer expression e when it is the address of a static object or a function plus a constant offset: 1, with the
   base's IR operand in *base and the offset in *off. EDG folds `&g`, `&g[2]` and `&g.m` only inside a constant expression,
   so the shapes of an operand are followed here. */
static int ir_asm_sym_const(an_expr_node_ptr e, const char **base, long long *off)
{
  a_constant_ptr c;
  const char *why = NULL, *sym;
  an_expr_node_ptr a0, a1;
  long long n;
  if (e == NULL) return 0;
  if (e->kind == enk_routine) {
    sym = ir_rout_addr(e->variant.routine.ptr, &why);
    if (sym == NULL) return 0;
    *base = ir_fmt("&\"%s\"", sym); *off = 0;
    return 1;
  }
  if (e->kind == enk_constant && e->variant.constant.ptr->kind == ck_address) {
    c = e->variant.constant.ptr;
    *off = (long long)c->variant.address.offset;
    if (c->variant.address.kind == abk_variable) { *base = ir_static_op(c->variant.address.variant.variable); return 1; }
    if (c->variant.address.kind == abk_routine) {
      sym = ir_rout_addr(c->variant.address.variant.routine, &why);
      if (sym == NULL) return 0;
      *base = ir_fmt("&\"%s\"", sym);
      return 1;
    }
    return 0;
  }
  if (e->kind != enk_operation) return 0;
  a0 = ir_operand(e, 0);
  a1 = ir_operand(e, 1);
  switch (e->variant.operation.kind) {
    case eok_cast:
      return a0 != NULL && a0->type != NULL && ir_is_pointer(a0->type) && ir_is_pointer(e->type) && ir_asm_sym_const(a0, base, off);
    case eok_array_to_pointer:
    case eok_address_of:
      return a0 != NULL && ir_asm_sym_lval(a0, base, off);
    case eok_padd:
    case eok_psubtract:
      if (a0 == NULL || !ir_is_pointer(e->type) || !ir_asm_sym_const(a0, base, off) || !ir_osz_const(a1, &n)) return 0;
      n *= (long long)ir_size_of(skip_typerefs(e->type)->variant.pointer.type);
      *off += e->variant.operation.kind == eok_padd ? n : -n;
      return 1;
    default:
      return 0;
  }
}

/* The lvalue e is a static object (or a part of one): its base and offset, as ir_asm_sym_const. */
static int ir_asm_sym_lval(an_expr_node_ptr e, const char **base, long long *off)
{
  an_expr_node_ptr a0, a1;
  long long n;
  if (e == NULL) return 0;
  if (e->kind == enk_variable) {
    a_variable_ptr var = e->variant.variable.ptr;
    if (!var_has_static_or_thread_storage_duration(var) || var->is_thread_local || ir_tab_find(&ir_slots, var) != NULL) return 0;
    *base = ir_global_op(var); *off = 0;
    return 1;
  }
  if (e->kind == enk_routine) return ir_asm_sym_const(e, base, off);
  if (e->kind != enk_operation) return 0;
  a0 = ir_operand(e, 0);
  a1 = ir_operand(e, 1);
  switch (e->variant.operation.kind) {
    case eok_dot_field: {
      a_field_ptr f;
      if (a0 == NULL || a1 == NULL || a1->kind != enk_field) return 0;
      f = a1->variant.field.ptr;
      if (f->is_bit_field || !ir_asm_sym_lval(a0, base, off)) return 0;
      *off += (long long)f->offset;
      return 1;
    }
    case eok_subscript:
      if (a0 == NULL || e->type == NULL || !ir_asm_sym_const(a0, base, off) || !ir_osz_const(a1, &n)) return 0;
      *off += n * (long long)ir_size_of(e->type);
      return 1;
    case eok_indirect:
      return ir_asm_sym_const(a0, base, off);
    default:
      return 0;
  }
}

/* The local register variable (`register int n asm("a7")`) an input or output operand names, as its register's number; else 0. */
static a_named_register ir_asm_reg_of(an_expr_node_ptr e)
{
  a_variable_ptr var;
  while (e != NULL && e->kind == enk_operation && e->variant.operation.kind == eok_cast) e = ir_operand(e, 0);
  if (e == NULL || e->kind != enk_variable) return anr_invalid;
  var = e->variant.variable.ptr;
  return var->asm_name_is_valid ? anr_invalid : var->asm_name_or_reg.reg;
}

/* 1 when constant v meets one of the immediate constraints in allow. */
static int ir_asm_imm_fits(int allow, long long v)
{
  if (allow & (IR_AO_IMM_INT | IR_AO_IMM_NUM)) return 1;
  if (ir_asm_riscv()) /* gcc's: I is 12 bits signed, J is zero, K is 5 bits unsigned (csrwi) */
    return ((allow & IR_AO_I) && v >= -2048 && v <= 2047) || ((allow & IR_AO_J) && v == 0) || ((allow & IR_AO_K) && v >= 0 && v < 32);
  if ((allow & IR_AO_I) && v >= 0 && v < 32) return 1;
  if ((allow & IR_AO_J) && v >= 0 && v < 64) return 1;
  if ((allow & IR_AO_M) && v >= 0 && v < 4) return 1;
  if ((allow & IR_AO_K) && v >= -128 && v <= 127) return 1;
  if ((allow & IR_AO_N) && v >= 0 && v <= 255) return 1;
  if ((allow & IR_AO_L) && (v == 0xff || v == 0xffff)) return 1;
  if ((allow & IR_AO_E) && v >= -2147483648LL && v <= 2147483647LL) return 1;
  if ((allow & IR_AO_Z) && v >= 0 && v <= 4294967295LL) return 1;
  return 0;
}

/* 1 when e names an object (a memory operand's expression is an lvalue the front end may have marked as a value). */
static an_expr_node_ptr ir_asm_strip_decay(an_expr_node_ptr e)
{
  while (e != NULL && e->kind == enk_operation && e->variant.operation.kind == eok_array_to_pointer) e = ir_operand(e, 0);
  return e;
}

static int ir_asm_lvalue_shape(an_expr_node_ptr e)
{
  e = ir_asm_strip_decay(e);
  if (e == NULL) return 0;
  if (e->is_lvalue || e->kind == enk_variable) return 1;
  if (e->kind != enk_operation) return 0;
  switch (e->variant.operation.kind) {
    case eok_indirect: case eok_subscript: case eok_dot_field: case eok_points_to_field: return 1;
    default: return 0;
  }
}

/* How one operand is passed: kind (in out inout mem flag imm sym), code and the argument. Returns 0 when the operand is
   outside the form. ir_asm_plan only decides; the caller evaluates the expressions. */
typedef struct { const char *kind; char code[16]; long long ival, off; const char *base; } ir_asm_plan;

static int ir_asm_plan_op(an_asm_operand_ptr op, ir_asm_plan *pl)
{
  int allow, out = (op->modifiers & aom_output) != 0;
  char reg, tie;
  const char *cond;
  an_expr_node_ptr e = op->expression;
  a_type_ptr ot = e != NULL ? e->type : NULL;
  long long v;
  if (ot == NULL || !ir_asm_general_code(op, &allow, &reg, &tie, &cond)) return 0;
  pl->code[0] = '\0'; pl->base = NULL; pl->ival = pl->off = 0;
  if (allow & IR_AO_CC) {
    /* =@cc<cond>: an output only; the condition is a setcc suffix */
    size_t i;
    if (!out || op->modifiers != aom_output || cond == NULL || cond[0] == '\0' || strlen(cond) > 4) return 0;
    for (i = 0; cond[i] != '\0'; i++) if (cond[i] < 'a' || cond[i] > 'z') return 0;
    if (!ir_is_integer(ot) || (ir_size_of(ot) != 1 && ir_size_of(ot) != 2 && ir_size_of(ot) != 4 && ir_size_of(ot) != 8)) return 0;
    if (!e->is_lvalue) return 0;
    pl->kind = "flag"; snprintf(pl->code, sizeof pl->code, "%s", cond);
    return 1;
  }
  if (tie) {
    pl->code[0] = tie; pl->code[1] = '\0';
  } else if (!out && ir_asm_int_const(e, &v) && (allow & ~(IR_AO_REG | IR_AO_MEM | IR_AO_ADDR | IR_AO_IMM_SYM)) &&
             ir_asm_imm_fits(allow, v)) {
    pl->kind = "imm"; pl->code[0] = 'i'; pl->code[1] = '\0'; pl->ival = v;
    return 1;
  } else if (!out && (allow & (IR_AO_IMM_INT | IR_AO_IMM_SYM | IR_AO_ADDR)) && ir_asm_sym_const(e, &pl->base, &pl->off)) {
    pl->kind = "sym"; pl->code[0] = 'i'; pl->code[1] = '\0';
    return 1;
  } else if (!out && !(allow & (IR_AO_REG | IR_AO_MEM | IR_AO_ADDR)) && (allow & (IR_AO_IMM_INT | IR_AO_IMM_SYM)) &&
             (ir_is_integer(ot) || ir_is_pointer(ot)) && !ir_is_bool(ot)) {
    /* An immediate that is a constant only after inlining and folding (the kernel's `"i"(1 << (bit & 7))` and
       `"i"(&caps[bit >> 3])` of a parameter `bit`): the value is passed and the SSA route reads it as a constant
       (scripts/pathb-ssa-qbe.rb, asm_block_lines), refusing the function when it is not one. */
    pl->kind = ir_is_pointer(ot) ? "symv" : "immv"; pl->code[0] = 'i'; pl->code[1] = '\0';
    return 1;
  } else if (allow & (IR_AO_REG | IR_AO_ADDR)) {
    pl->code[0] = (allow & IR_AO_REG) ? (reg ? reg : 'r') : 'r'; pl->code[1] = '\0';
    if (ir_asm_riscv()) {
      a_named_register r = ir_asm_reg_of(e);
      if (r >= anr_riscv_x0 && r <= anr_riscv_x31) snprintf(pl->code, sizeof pl->code, "%s", named_register_names[r]);
    }
  } else if (allow & IR_AO_MEM) {
    pl->code[0] = 'm'; pl->code[1] = '\0';
  } else {
    return 0;
  }
  if (pl->code[0] == 'm') {
    pl->kind = "mem";
    /* a const object with a constant initializer reaches here folded to its value (the kernel's `static const u16 ds` of
       mds_clear_cpu_buffers): the operand is read from a stack copy of it */
    if (!out && e->kind == enk_constant && ir_asm_scalar(ot) && !ir_is_bool(ot)) return 1;
    return ir_asm_lvalue_shape(e);
  }
  if (pl->code[0] != 'x' && pl->code[0] != 'r' && out && !e->is_lvalue) return 0;
  if (out && !e->is_lvalue) return 0;
  pl->kind = out ? (op->modifiers == aom_modify ? "inout" : "out") : "in";
  return 1;
}

/* A growing string for the (asm-block ...) text. */
typedef struct { char *s; size_t len, cap; } ir_sbuf;
static void ir_sbuf_add(ir_sbuf *b, const char *s)
{
  size_t n = strlen(s);
  if (b->len + n + 1 > b->cap) {
    b->cap = (b->len + n + 1) * 2 + 64;
    b->s = (char *)realloc(b->s, b->cap);
  }
  memcpy(b->s + b->len, s, n + 1);
  b->len += n;
}

/* A register clobber's name for the helper ("ax", "r12"), or NULL when it cannot be honoured. *ignore is set for the clobbers
   that need nothing (memory, flags, SSE registers the helper's call already clobbers). */
static const char *ir_asm_clobber(a_named_register r, int *ignore)
{
  *ignore = 0;
  if (r == anr_memory || r == anr_flags) { *ignore = 1; return NULL; }
  if (r >= anr_f0 && r <= anr_f15) { *ignore = 1; return NULL; }
  if (r == anr_a || r == anr_b || r == anr_c || r == anr_d || r == anr_si || r == anr_di || (r >= anr_r8 && r <= anr_r15) ||
      (r >= anr_csky_r0 && r <= anr_csky_r7) || (r >= anr_riscv_x0 && r <= anr_riscv_x31)) /* (named only for their targets) */
    return named_register_names[r];
  return NULL;
}

static void ir_emit_goto(a_label_ptr lbl, int d);

static ir_val ir_asm_out_lval(an_expr_node_ptr e);

#if !defined(__aarch64__)
/* The template of a gnu-form x86 asm with its `%v` read: a `v` where the function has AVX, else nothing (`%vcvttsd2si`). The helper's parser does
   the rest, `{att|intel}` included. Returns tx, or a new text with its length in *n. */
static const char *ir_asm_x86_text(const char *tx, size_t *n)
{
  size_t i, m = 0, len = *n;
  char *out = (char *)malloc(len + 1), *isas = NULL;
  int found = 0;
  for (i = 0; i < len; i++) {
    if (tx[i] != '%' || i + 1 == len) { out[m++] = tx[i]; continue; }
    if (tx[++i] != 'v') { out[m++] = '%'; out[m++] = tx[i]; continue; }
    if (!found) isas = ir_omp_function_isas();
    found = 1;
    if (isas != NULL && strstr(isas, "|avx|") != NULL) out[m++] = 'v';
  }
  if (!found) { free(out); return tx; }
  out[m] = '\0';
  *n = m;
  return out;
}

/* An asm statement with vector operands (`asm("vcvttsd2si %1, %0" : "=r"(i) : "x"(v))`): the C++ compiler's, in a vector helper that has the
   operands by value. One output or none; returns 0 for the ones that are none of these. */
static int ir_asm_vector(an_asm_entry_ptr ae)
{
  an_asm_operand_ptr op, dst = NULL;
  a_named_register_list_ptr cl;
  const char *tx = ae->asm_string->variant.string.value;
  size_t n = (size_t)ae->asm_string->variant.string.length, k;
  char *outs = (char *)"", *ins = (char *)"", *init = (char *)"", *body, *text;
  ir_val ops[IR_ASM_OPS_MAX], at, v;
  int nops = 0, nin = 0, vec = 0, sep = 0;
  while (n > 0 && tx[n - 1] == '\0') n--;
  if (!ae->gnu_asm_form || ae->is_asm_goto) return 0;
  for (op = ae->operands; op != NULL; op = op->next, nops++) {
    int allow, out = (op->modifiers & aom_output) != 0;
    char reg, tie;
    const char *cond;
    an_expr_node_ptr e = op->expression;
    if (nops >= IR_ASM_OPS_MAX || e == NULL || e->type == NULL || !ir_asm_general_code(op, &allow, &reg, &tie, &cond) || (allow & IR_AO_CC)) return 0;
    if (ir_is_vec(e->type)) vec = 1;
    else if (!(ir_is_float(e->type) && ir_size_of(e->type) <= 8) && !ir_asm_scalar(e->type)) return 0;
    if (ir_vh_ctype(e->type) == NULL || (out && (dst != NULL || !e->is_lvalue)) || (!tie && !(allow & (IR_AO_REG | IR_AO_MEM)))) return 0;
    if (out) dst = op;
  }
  if (!vec) return 0;
  text = (char *)malloc(4 * n + 1);
  for (k = 0; k < n; k++) sprintf(text + 4 * k, "\\%03o", (unsigned char)tx[k]);
  text[4 * n] = '\0';
  if (dst != NULL) at = ir_lval(dst->expression);
  for (op = ae->operands; op != NULL; op = op->next) {
    int allow, out = (op->modifiers & aom_output) != 0;
    char reg, tie, code[8], *name;
    const char *cond;
    a_type_ptr t = op->expression->type;
    ir_asm_general_code(op, &allow, &reg, &tie, &cond);
    if (tie) snprintf(code, sizeof code, "%c", tie);
    else if (allow & IR_AO_REG) snprintf(code, sizeof code, "%c", reg ? reg : ir_is_vec(t) ? 'x' : 'r');
    else snprintf(code, sizeof code, "m");
    name = op->name != NULL ? ir_fmt("[%s] ", op->name) : (char *)"";
    if (out) outs = ir_fmt("%s\"%s%s\"(r)", name, (op->modifiers & aom_input) != 0 ? "+" : "=", code);
    if (out && (op->modifiers & aom_input) == 0) continue;
    v = out ? ir_load(at) : op->expression->is_lvalue ? ir_load(ir_lval(op->expression)) : ir_rval(op->expression);
    ops[nin] = v;
    if (out) init = ir_fmt(" = %sa%d", ir_is_vec(t) ? "*" : "", nin);
    else ins = ir_fmt("%s%s%s\"%s\"(%sa%d)", ins, *ins ? ", " : "", name, code, ir_is_vec(t) ? "*" : "", nin);
    nin++;
  }
  body = ir_fmt("({ %s __asm__ volatile(\"%s\" : %s : %s", dst != NULL ? ir_fmt("%s r%s;", ir_vh_ctype(dst->expression->type), init) : "", text, outs, ins);
  for (cl = ae->clobbers; cl != NULL; cl = cl->next) {
    if (cl->reg == anr_flags) continue;
    body = ir_fmt("%s%s\"%s\"", body, sep ? ", " : " : ", named_register_names[cl->reg]);
    sep = 1;
  }
  body = ir_fmt("%s); %s})", body, dst != NULL ? "r; " : "");
  v = ir_vh_call(dst != NULL ? dst->expression->type : NULL, body, ops, nin, NULL, "asm with a vector");
  if (dst != NULL && ir_is_vec(dst->expression->type)) ir_copy(dst->expression->type, at.s, v.s);
  else if (dst != NULL) ir_store_lv(at, v.s);
  return 1;
}
#endif

static int ir_asm_general(an_asm_entry_ptr ae, int d)
{
  an_asm_operand_ptr op;
  a_named_register_list_ptr cl;
  const char *tx;
  size_t n, k;
  int nops = 0, ok = 1, i, nlabels = 0;
  ir_val sel = ir_mk_void();
  ir_asm_plan plans[IR_ASM_OPS_MAX];
  ir_sbuf b = { NULL, 0, 0 };
  char *hex;
  if (ae == NULL || ae->asm_string == NULL || ae->asm_string->kind != ck_string) return 0;
  tx = ae->asm_string->variant.string.value;
  n = (size_t)ae->asm_string->variant.string.length;
  while (n > 0 && tx[n - 1] == '\0') n--; /* the length counts the terminator */
#if !defined(__aarch64__)
  if (!ir_asm_riscv() && ir_asm_vector(ae)) return 1;
  if (!ir_asm_riscv() && ae->gnu_asm_form) tx = ir_asm_x86_text(tx, &n);
#endif
  if (ae->is_asm_goto) {
    a_label_list_ptr ll;
    for (ll = ae->labels; ll != NULL; ll = ll->next) nlabels++;
    if (nlabels == 0 || nlabels > 8) return 0;
  }
  /* Validate every operand before anything is printed: a refusal must not leave statements behind. */
  for (op = ae->operands; op != NULL && ok; op = op->next, nops++) {
    a_type_ptr ot = op->expression != NULL ? op->expression->type : NULL;
    int is_mem, is_imm;
    if (nops >= IR_ASM_OPS_MAX || ot == NULL || op->expression == NULL) { ok = 0; break; }
    if (!ir_asm_plan_op(op, &plans[nops])) { ok = 0; break; }
    is_mem = strcmp(plans[nops].kind, "mem") == 0;
    is_imm = strcmp(plans[nops].kind, "imm") == 0 || strcmp(plans[nops].kind, "sym") == 0 || strcmp(plans[nops].kind, "flag") == 0 ||
             strcmp(plans[nops].kind, "immv") == 0 || strcmp(plans[nops].kind, "symv") == 0;
    if (is_mem || is_imm) continue;
    if (ir_is_float(ot) != (strcmp(plans[nops].code, "x") == 0)) { ok = 0; break; } /* (RISC-V's x10 is a register's name) */
    if (ir_is_float(ot) && ir_size_of(ot) != 4 && ir_size_of(ot) != 8) { ok = 0; break; }
    /* a bool takes the byte of an output (the setcc of the kernel's CC_OUT(nz) fallback, `"=qm"(diff)`), not an input: that needs a 0 or 1 */
    if (!ir_is_float(ot) && ((!ir_asm_scalar(ot) && !ir_asm_reg_class(ot)) || (ir_is_bool(ot) && strcmp(plans[nops].kind, "out") != 0) || (ir_size_of(ot) != 1 && ir_size_of(ot) != 2 &&
                                                              ir_size_of(ot) != 4 && ir_size_of(ot) != 8))) { ok = 0; break; }
  }
  if (!ok) return 0;
  for (cl = ae->clobbers; cl != NULL; cl = cl->next) {
    int ignore;
    if (ir_asm_clobber(cl->reg, &ignore) == NULL && !ignore) return 0;
  }
  /* The template: a basic asm (no operands, no `%` processing) writes its `%` twice for the helper's parser. */
  hex = (char *)malloc(4 * n + 1);
  for (k = 0, i = 0; k < n; k++) {
    sprintf(hex + 2 * i, "%02x", (unsigned char)tx[k]); i++;
    if (!ae->gnu_asm_form && tx[k] == '%') { sprintf(hex + 2 * i, "%02x", (unsigned char)'%'); i++; }
  }
  hex[2 * i] = '\0';
  ir_sbuf_add(&b, "(asm-block \"");
  ir_sbuf_add(&b, hex);
  ir_sbuf_add(&b, "\"");
  free(hex);
  /* Evaluate the operands: their statements are printed before the (asm-block ...) form. */
  nops = 0;
  for (op = ae->operands; op != NULL; op = op->next, nops++) {
    char text[96];
    ir_val v;
    const char *kind = plans[nops].kind;
    int is_mem = strcmp(kind, "mem") == 0;
    if (is_mem && ir_asm_strip_decay(op->expression)->kind == enk_constant) {
      a_type_ptr ct = op->expression->type;
      v = ir_temp(ct);
      ir_store(ct, v.s, ir_rval(op->expression).s, 0);
    } else if (is_mem) {
      v = ir_lval(ir_asm_strip_decay(op->expression));
    } else if (strcmp(kind, "imm") == 0) {
      v = ir_mk_value(ir_fmt("(const long %lld)", plans[nops].ival), op->expression->type);
    } else if (strcmp(kind, "sym") == 0) {
      v = ir_mk_value((char *)plans[nops].base, op->expression->type);
    } else if (strcmp(kind, "out") == 0 || strcmp(kind, "inout") == 0 || strcmp(kind, "flag") == 0) {
      v = ir_asm_out_lval(op->expression);
    } else if (ir_asm_reg_class(op->expression->type)) {
      long long sz = (long long)ir_size_of(op->expression->type);
      const char *it = sz == 1 ? "unsigned_char" : sz == 2 ? "unsigned_short" : sz == 4 ? "unsigned_int" : "unsigned_long";
      v = ir_mk_value(ir_let(it, ir_fmt("(load %s %s)", it, ir_rval(op->expression).s)), op->expression->type);
    } else {
      v = ir_rval(op->expression);
    }
    snprintf(text, sizeof text, " (opnd %s \"%s\" %d ", kind, plans[nops].code, is_mem ? 0 : (int)ir_size_of(op->expression->type));
    ir_sbuf_add(&b, text);
    ir_sbuf_add(&b, v.s);
    /* NAME (the operand's [name]) and, for a symbol, OFF follow only when there is something to say: the common form is unchanged */
    if (strcmp(kind, "sym") == 0 || (op->name != NULL && op->name[0] != '\0')) {
      ir_sbuf_add(&b, " \"");
      ir_sbuf_add(&b, op->name != NULL ? op->name : "");
      ir_sbuf_add(&b, "\"");
    }
    if (strcmp(kind, "sym") == 0) { snprintf(text, sizeof text, " %lld", plans[nops].off); ir_sbuf_add(&b, text); }
    ir_sbuf_add(&b, ")");
  }
  if (nlabels > 0) {
    /* asm goto: the helper writes the number (from 1) of the label it left by into a cell, 0 when it falls through; the
       statements after the block jump on it. The cell is the last operand and is not counted in the template's numbers. */
    a_label_list_ptr ll;
    sel = ir_temp(integer_type(ik_int));
    ir_sbuf_add(&b, " (opnd gsel \"\" 4 ");
    ir_sbuf_add(&b, sel.s);
    ir_sbuf_add(&b, ")");
    for (ll = ae->labels; ll != NULL; ll = ll->next) {
      ir_sbuf_add(&b, " (label \"");
      ir_sbuf_add(&b, ll->label->source_corresp.name != NULL ? ll->label->source_corresp.name : "");
      ir_sbuf_add(&b, "\")");
    }
  }
  for (cl = ae->clobbers; cl != NULL; cl = cl->next) {
    int ignore;
    const char *nm = ir_asm_clobber(cl->reg, &ignore);
    if (nm != NULL) { ir_sbuf_add(&b, " (clobber \""); ir_sbuf_add(&b, nm); ir_sbuf_add(&b, "\")"); }
  }
  ir_sbuf_add(&b, ")");
  ir_note(1, stmk_asm, 1);
  ir_line(d, b.s);
  free(b.s);
  if (nlabels > 0) {
    a_label_list_ptr ll;
    int num = 1;
    for (ll = ae->labels; ll != NULL; ll = ll->next, num++) {
      ir_line(d, ir_fmt("(if (eq int %s (const int %d))", ir_load(sel).s, num));
      ir_line(d + 1, "(then");
      ir_emit_goto(ll->label, d + 2);
      ir_close(1);
      ir_close(1);
    }
  }
  return 1;
}

/* (goto LABEL), or (continue) when the label ends the loop being lowered. */
static void ir_emit_goto(a_label_ptr lbl, int d)
{
  if (ir_loop_n > 0 && ir_loop_cont[ir_loop_n - 1] == (void *)lbl) {
    void *was;
    was = ir_cu_run(ir_cu_loop_h[ir_loop_n - 1], d); /* the body ends here: its cleanups run */
    ir_fact_jump((void *)lbl, d);
    ir_line(d, "(continue)");
    ir_cu_back(was);
    return;
  }
  {
    int i;
    for (i = 0; i < ir_loop_n - 1; i++)
      if (ir_loop_cont[i] == (void *)lbl) ir_loop_kept[i] = 1;
  }
  {
    void *was = ir_cu_jump((void *)lbl, d);
    ir_fact_jump((void *)lbl, d);
    ir_line(d, ir_fmt("(goto %s)", ir_tab_get(&ir_labels, lbl, ir_name_or(lbl->source_corresp.name, "label"), "")));
    if (was != NULL) ir_cu_back(was);
  }
}

/* The address-taken labels of the function body (a GNU `goto *p` can reach only those). */
static void ir_agl_scan(a_statement_ptr s, a_label_ptr *out, int *n, int max)
{
  a_statement_ptr t;
  if (s == NULL) return;
  switch (s->kind) {
    case stmk_block:
      for (t = s->variant.block.statements; t != NULL; t = t->next) ir_agl_scan(t, out, n, max);
      return;
    case stmk_label:
      if (s->variant.label.ptr->address_taken && *n < max) out[(*n)++] = s->variant.label.ptr;
      return;
    case stmk_if:
    case stmk_if_consteval:
    case stmk_if_not_consteval:
      ir_agl_scan(s->variant.if_stmt.then_statement, out, n, max);
      ir_agl_scan(s->variant.if_stmt.else_statement, out, n, max);
      return;
    case stmk_while:
    case stmk_end_test_while:
      ir_agl_scan(s->variant.loop_statement, out, n, max);
      return;
    case stmk_for:
      if (s->variant.for_loop.extra_info != NULL) ir_agl_scan(s->variant.for_loop.extra_info->initialization, out, n, max);
      ir_agl_scan(s->variant.for_loop.statement, out, n, max);
      return;
    case stmk_switch:
      ir_agl_scan(s->variant.switch_stmt.body_statement, out, n, max);
      return;
    default:
      return;
  }
}

#define IR_AGL_MAX 4096
/* A function with many address-taken labels (an interpreter loop: QuickJS's has about 250, a `goto *` after every opcode)
   would get one switch of that many cases per `goto *`, a quadratic number of edges that QBE cannot take. From
   IR_AGD_MIN labels on, each `goto *` stores the label id in a slot of the function and jumps to the one switch that
   ir_assigned_goto_tail writes at the end of the body. */
#define IR_AGD_MIN 16
static const char *ir_agd_slot; /* the slot of the shared switch's selector, or NULL: no `goto *` of this function shares it */
static int ir_agd_n;
static a_label_ptr ir_agd_lbls[IR_AGL_MAX];

/* The end of a function that has a value, without one. Undefined in C++; in C only when the caller uses the value (C11 6.9.1p12), so the
   function returns whatever: 0. */
static void ir_no_value(int d, a_type_ptr ret)
{
  if (!C_mode()) ir_line(d, ir_ubsan ? "(unreachable missing-return)" : "(unreachable)");
  else if (ir_is_memval(ret) || ir_is_aggregate(ret)) ir_line(d, "(return)");
  else ir_line(d, ir_fmt("(return %s)", ir_zero(ret)));
}

/* `goto *p`: a switch on the pointer's value over the ids of the address-taken labels, each case a goto. */
static void ir_assigned_goto(a_statement_ptr s, int d)
{
  static a_label_ptr lbls[IR_AGL_MAX];
  int n = 0, i;
  ir_val v;
  char *sel;
  ir_tmp_scope tmps;
  ir_note(1, stmk_assigned_goto, 1);
  ir_depth = d;
  ir_tmp_begin(&tmps);
  v = ir_rval(s->expr);
  ir_tmp_flush(&tmps, d);
  ir_tmp_end(&tmps, d);
  sel = ir_let("unsigned_long", ir_fmt("(p2i unsigned_long %s)", v.s));
  if (ir_cur_scope != NULL) ir_agl_scan(ir_cur_scope->assoc_block, lbls, &n, IR_AGL_MAX);
  if (n >= IR_AGD_MIN) {
    if (ir_agd_slot == NULL) {
      ir_agd_slot = ir_tab_add(&ir_slots, NULL, "agd", "$");
      ir_buf_begin(&ir_slot_buf);
      fprintf(nf_out, "\n  (slot %s unsigned_long 8 8)", ir_agd_slot + 1);
      ir_buf_end(&ir_slot_buf);
      memcpy(ir_agd_lbls, lbls, (size_t)n * sizeof lbls[0]);
      ir_agd_n = n;
    }
    ir_line(d, ir_fmt("(store unsigned_long %s %s)", ir_agd_slot, sel));
    ir_line(d, "(goto \"__agd\")");
    return;
  }
  ir_line(d, ir_fmt("(switch %s", sel));
  ir_line(d + 1, "(body");
  for (i = 0; i < n; i++) {
    ir_line(d + 2, ir_fmt("(case (const unsigned_long %d))", ir_label_id((void *)lbls[i])));
    ir_line(d + 2, ir_fmt("(goto %s)", ir_tab_get(&ir_labels, lbls[i], ir_name_or(lbls[i]->source_corresp.name, "label"), "")));
  }
  ir_line(d + 2, "(default)");
  ir_line(d + 2, "(unreachable)");
  ir_close(1);
  ir_close(1);
}

/* The shared switch of the function's `goto *` (ir_assigned_goto), after the last statement, which does not fall into it. */
static void ir_assigned_goto_tail(int fell_off_void)
{
  int i;
  char *sel;
  if (ir_agd_slot == NULL) return;
  if (fell_off_void) ir_line(1, "(return)");
  ir_line(1, "(label \"__agd\")");
  /* the selector is a label's id, a small number: its low 32 bits, which need one range test, not two */
  sel = ir_let("unsigned_long", ir_fmt("(load unsigned_long %s)", ir_agd_slot));
  sel = ir_let("unsigned_int", ir_fmt("(iconv unsigned_int %s)", sel));
  ir_line(1, ir_fmt("(switch %s", sel));
  ir_line(2, "(body");
  for (i = 0; i < ir_agd_n; i++) {
    ir_line(3, ir_fmt("(case (const unsigned_int %d))", ir_label_id((void *)ir_agd_lbls[i])));
    ir_line(3, ir_fmt("(goto %s)", ir_tab_get(&ir_labels, ir_agd_lbls[i], ir_name_or(ir_agd_lbls[i]->source_corresp.name, "label"), "")));
  }
  ir_line(3, "(default)");
  ir_line(3, "(unreachable)");
  ir_close(1);
  ir_close(1);
}

/* The location an asm output operand writes: its lvalue, or, for the stack-pointer register variable, a fresh temporary holding the
   register's value (the write is dropped: gcc's "+r"(current_stack_pointer) names rsp itself, which the template does not change). */
static ir_val ir_asm_out_lval(an_expr_node_ptr e)
{
  a_variable_ptr rv = ir_expr_reg_var(e);
  if (rv != NULL && ir_var_is_sp(rv) && ir_size_of(e->type) == 8) {
    ir_val t = ir_temp(e->type);
    ir_store(e->type, t.s, ir_let(ir_valtext(e->type), "(sp)"), 0);
    return t;
  }
  return ir_lval(e);
}

static void ir_asm_stmt(an_asm_entry_ptr ae, int d)
{
  if (ir_asm_ptx(ae, d)) return;
  /* A template no class knows: the general form (below). */
  if (ae != NULL && ae->asm_string != NULL && ae->asm_string->kind == ck_string &&
      (ir_asm_class(ae->asm_string, ae->gnu_asm_form) == IR_ASM_NONE || ae->is_asm_goto) && ir_asm_general(ae, d)) return;
  const char *why = NULL;
  int cls = IR_ASM_NONE, mem = 0, nout = 0, nin = 0, idx = 0, got_a = 0, got_d = 0;
  a_named_register_list_ptr cl;
  an_asm_operand_ptr op;
  if (ae == NULL || ae->asm_string == NULL || ae->asm_string->kind != ck_string) why = "asm-template";
  else {
    cls = ir_asm_class(ae->asm_string, ae->gnu_asm_form);
    if (cls == IR_ASM_NONE) why = "asm-template";
  }
  if (why == NULL && !ae->gnu_asm_form) mem = 1; /* basic asm: gcc treats it as clobbering memory */
  if (why == NULL && ae->is_asm_goto) why = "asm-goto";
  if (why == NULL) {
    for (cl = ae->clobbers; cl != NULL; cl = cl->next) {
      if (cl->reg == anr_memory) mem = 1;
      else if (cl->reg != anr_flags) why = "asm-clobbers";
    }
  }
  /* Operands are validated before anything is printed. */
  if (why == NULL && ae->operands != NULL && cls != IR_ASM_EMPTY && cls != IR_ASM_RDTSC && cls != IR_ASM_RDTSC_FENCE) {
    why = "asm-operands";
  }
  for (op = (why == NULL ? ae->operands : NULL); op != NULL && why == NULL; op = op->next, idx++) {
    int mem_only, mem_ok, tie, reg, bad;
    int is_out = (op->modifiers & aom_output) != 0;
    a_type_ptr ot = op->expression != NULL ? op->expression->type : NULL;
    ir_asm_constraints(op, &mem_only, &mem_ok, &tie, &reg, &bad);
    if (idx >= IR_ASM_OPS_MAX || ot == NULL || bad) { why = "asm-operands"; break; }
    if (is_out) {
      nout++;
      if (nin > 0 || !op->expression->is_lvalue) { why = "asm-operands"; break; } /* outputs come first and are lvalues */
      if (mem_ok) mem = 1;
      if (cls == IR_ASM_EMPTY) {
        if (!mem_ok && !ir_asm_scalar(ot) && !ir_asm_reg_class(ot)) why = "asm-operands";
        if (ir_asm_reg_class(ot)) mem = 1;
      } else if (op->modifiers != aom_output || (reg != 'a' && reg != 'd') || !ir_is_integer(ot) || ir_is_bool(ot) ||
                 (ir_size_of(ot) != 4 && ir_size_of(ot) != 8)) {
        why = "asm-operands"; /* rdtsc: exactly "=a" and "=d", integers of 4 or 8 bytes */
      } else if (reg == 'a') {
        got_a++;
      } else {
        got_d++;
      }
    } else {
      nin++;
      if (cls != IR_ASM_EMPTY) { why = "asm-operands"; break; }
      if (tie >= 0) {
        /* tied to a plain output of the same IR type, or of the same size when one is a pointer and the other an integer
           (the kernel's absolute_pointer(): `asm("" : "=r"(ul) : "0"(ptr))`) */
        an_asm_operand_ptr o2 = ae->operands;
        int j;
        for (j = 0; j < tie && o2 != NULL; j++) o2 = o2->next;
        if (o2 == NULL || o2->modifiers != aom_output || o2->expression == NULL || !ir_asm_scalar(o2->expression->type) ||
            !ir_asm_scalar(ot) ||
            (strcmp(ir_valtext(o2->expression->type), ir_valtext(ot)) != 0 &&
             !(ir_size_of(o2->expression->type) == ir_size_of(ot) && !ir_is_bool(ot) && !ir_is_bool(o2->expression->type) &&
               ((ir_is_pointer(ot) && ir_is_integer(o2->expression->type)) || (ir_is_integer(ot) && ir_is_pointer(o2->expression->type)))))) {
          why = "asm-operands";
        }
      } else if (!mem_ok && !ir_asm_scalar(ot) && !ir_asm_reg_class(ot)) {
        why = "asm-operands"; /* an aggregate needs a memory alternative */
      }
    }
  }
  if (why == NULL && ae->operands != NULL && cls != IR_ASM_EMPTY && (nout != 2 || got_a != 1 || got_d != 1)) why = "asm-operands";
  ir_note(1, stmk_asm, why == NULL);
  if (why != NULL && strcmp(why, "asm-template") == 0 && ae != NULL && ae->asm_string != NULL &&
      ae->asm_string->kind == ck_string) {
    /* the template text makes the refusal readable: refused: (unsupported stmt asm-template "mfence") */
    char shown[64];
    const char *tx2 = ae->asm_string->variant.string.value;
    size_t k, m = 0;
    for (k = 0; k < (size_t)ae->asm_string->variant.string.length && tx2[k] != '\0' && m < sizeof shown - 1; k++) {
      char c = tx2[k];
      if (c == '\n' || c == '\t') c = ' ';
      if (c == '"' || c == '\\' || (unsigned char)c < 32 || (unsigned char)c > 126) c = '?';
      if (c == ' ' && m > 0 && shown[m - 1] == ' ') continue;
      shown[m++] = c;
    }
    shown[m] = '\0';
    ir_line(d, ir_fmt("(unsupported stmt asm-template \"%s\")", shown));
    return;
  } else if (why != NULL) {
    ir_line(d, ir_fmt("(unsupported stmt %s)", why));
    return;
  }
  ir_depth = d;
  switch (cls) {
    case IR_ASM_FENCE:
      ir_line(d, "(fence)");
      return;
    case IR_ASM_TRAP:
      ir_line(d, "(trap)");
      return;
    case IR_ASM_INT3:
      ir_line(d, "(eval (call void &\"raise\" (const int 5)))");
      if (mem) ir_line(d, "(barrier)");
      return;
    case IR_ASM_RDTSC:
    case IR_ASM_RDTSC_FENCE:
      if (cls == IR_ASM_RDTSC_FENCE) ir_line(d, "(fence)");
      if (ae->operands == NULL) {
        ir_line(d, "(eval (rdtsc))");
      } else {
        char *r = ir_let("unsigned_long", "(rdtsc)");
        ir_val lv[2];
        char *vs[2];
        int i = 0;
        for (op = ae->operands; op != NULL; op = op->next, i++) {
          int mo, mk, ti, rg, bd;
          ir_asm_constraints(op, &mo, &mk, &ti, &rg, &bd);
          lv[i] = ir_lval(op->expression);
          if (rg == 'd') vs[i] = ir_let("unsigned_long", ir_fmt("(cshr unsigned_long %s (const unsigned_long 32))", r));
          else vs[i] = ir_let("unsigned_long", ir_fmt("(and unsigned_long %s (const unsigned_long 4294967295))", r));
        }
        for (i = 0; i < 2; i++) {
          char *conv = vs[i];
          if (strcmp(ir_valtext(lv[i].t), "unsigned_long") != 0) {
            conv = ir_let(ir_valtext(lv[i].t), ir_fmt("(iconv %s %s)", ir_valtext(lv[i].t), vs[i]));
          }
          ir_store_lv(lv[i], conv);
        }
      }
      if (mem) ir_line(d, "(barrier)");
      return;
    default:
      break;
  }
  /* An empty template with operands. */
  if (ae->operands != NULL) {
    ir_val lv[IR_ASM_OPS_MAX], tv[IR_ASM_OPS_MAX];
    int tied[IR_ASM_OPS_MAX];
    int n = 0, i;
    for (op = ae->operands; op != NULL; op = op->next, n++) {
      int mo, mk, ti, rg, bd;
      ir_asm_constraints(op, &mo, &mk, &ti, &rg, &bd);
      tied[n] = -1;
      if ((op->modifiers & aom_output) != 0) {
        lv[n] = ir_asm_out_lval(op->expression);
      } else if (ti >= 0) {
        tv[n] = ir_rval(op->expression);
        tied[n] = ti;
      } else if ((mo || (mk && !ir_asm_scalar(op->expression->type))) && op->expression->is_lvalue) {
        (void)ir_lval(op->expression);
      } else {
        (void)ir_rval(op->expression);
      }
    }
    for (i = 0; i < n; i++) {
      if (tied[i] >= 0) {
        char *v = tv[i].s;
        const char *to = ir_valtext(lv[tied[i]].t);
        if (strcmp(to, ir_valtext(tv[i].t)) != 0)   /* a pointer and an integer of one size: the same bits */
          v = ir_let(to, ir_is_pointer(tv[i].t) ? ir_fmt("(p2i %s %s)", to, v) : ir_fmt("(i2p %s %s)", to, v));
        ir_store_lv(lv[tied[i]], v);
      }
    }
  }
  if (mem) ir_line(d, "(barrier)");
}


/* [[likely]] and [[unlikely]] on the statement of an if arm: a (likely) or (unlikely) statement at the start of the arm. A
   consumer that does not use branch weights ignores it; the QBE emitter puts the unlikely arm out of line. */
static void ir_branch_hint(a_statement_ptr s, int d)
{
  /* The front end wraps the statement of an arm in a block, and puts the attribute on the statement inside it. The
     standard counts a path as including a statement it contains, so the first statement of the arm speaks for the arm. */
  while (s != NULL && !s->is_likely && !s->is_unlikely && s->kind == stmk_block && s->variant.block.statements != NULL)
    s = s->variant.block.statements;
  if (s == NULL || s->is_likely == s->is_unlikely) return; /* neither, or both (the front end rejects that) */
  ir_line(d, s->is_likely ? "(likely)" : "(unlikely)");
}

/* Whether the file of position SEQ is outside every directory of NFCXX_PATHB_TOOLCHAIN_DIRS (unset: nothing is user-system). */
static int ir_borrow_user_system(a_seq_number seq)
{
  const char *dirs = getenv("NFCXX_PATHB_TOOLCHAIN_DIRS");
  a_const_char *fname = NULL, *full = NULL;
  a_line_number line = 0;
  a_boolean at_end = FALSE;
  char real[4096];
  const char *p, *e;
  if (dirs == NULL) return 0;
  /* The PHYSICAL file (physical_line TRUE: #line directives and linemarkers are ignored, so a header cannot take a toolchain
     header's name). An entry that is no real file has no full name. */
  {
    a_source_file_ptr sf = source_file_for_seq(seq, &line, &at_end, /*physical_line=*/TRUE);
    (void)fname;
    if (sf == NULL) return 1;
    full = sf->full_name;
  }
  if (full == NULL || realpath(full, real) == NULL) return 1;
  for (p = dirs; *p != 0; p = *e == ':' ? e + 1 : e) {
    size_t n;
    e = strchr(p, ':');
    if (e == NULL) e = p + strlen(p);
    n = (size_t)(e - p);
    if (n > 0 && strncmp(real, p, n) == 0 && (real[n] == '/' || p[n - 1] == '/')) return 0;
  }
  return 1;
}

/* (loc "FILE" LINE) for the statement about to be lowered, when it differs from the last one printed in this function. */
static void ir_loc_stmt(a_statement_ptr s, int d)
{
  a_const_char *fname = NULL, *full = NULL;
  a_line_number line = 0;
  a_boolean at_end = FALSE;
  char *q, *o;
  const char *c;
  if (!ir_loc || s == NULL || s->position.seq == 0) return;
  if (conv_seq_to_file_and_line(s->position.seq, &fname, &full, &line, &at_end) == NULL || fname == NULL) return;
  fname = nfcxx_map_name(fname, "debug");
  if (ir_loc_file != NULL && strcmp(ir_loc_file, fname) == 0 && ir_loc_line == (unsigned long long)line) return;
  free(ir_loc_file);
  ir_loc_file = strdup(fname);
  ir_loc_line = (unsigned long long)line;
  q = o = (char *)malloc(2 * strlen(fname) + 1);
  for (c = fname; *c != 0; c++) {
    if (*c == '"' || *c == '\\') *o++ = '\\';
    *o++ = *c;
  }
  *o = 0;
  ir_line(d, ir_fmt("(loc \"%s\" %llu)", q, ir_loc_line));
  free(q);
}

/* The statement is lowered again in a new place (the step of a loop): print its location even if it is the last one. */
static void ir_loc_again(a_statement_ptr s, int d)
{
  free(ir_loc_file);
  ir_loc_file = NULL;
  ir_loc_stmt(s, d);
}

static void ir_zero_object(ir_val dst, a_type_ptr t);

/* A local of kind initk_zero, or with a partial dynamic initialization, is zeroed at its declaration, as c_gen_be.c's
   start_initializer_assignments does. `half2 s[8] = {{0.0f, 0.0f}};` is one: IL lowering makes the constructor calls
   of s[0], and the IL has no statement for s[1..7], which are value-initialized. An initialization that is still a
   stmk_init statement after the declaration is lowered whole, zero tail included, by ir_stmt_init. */
static int ir_init_follows(a_statement_ptr s, a_variable_ptr var)
{
  for (s = s->next; s != NULL; s = s->next)
    if (s->kind == stmk_init && s->variant.dynamic_init != NULL && s->variant.dynamic_init->variable == var) return 1;
  return 0;
}

/* __attribute__((uninitialized)) on a variable: -ftrivial-auto-var-init leaves it alone. The attribute is in the harness's
   attribute table (scripts/setup-pathb.sh), as an unrecognized-kind entry that EDG keeps on the variable. */
static int ir_var_uninitialized_attr(a_variable_ptr var)
{
  an_attribute_ptr ap;
  for (ap = var->source_corresp.attributes; ap != NULL; ap = ap->next)
    if (ap->name != NULL && strcmp(ap->name, "uninitialized") == 0) return 1;
  return 0;
}

static void ir_decl_zero(a_statement_ptr s)
{
  an_il_entity_list_entry_ptr entry;
  for (entry = s->variant.decl.entities; entry != NULL; entry = entry->next) {
    a_variable_ptr var;
    an_init_kind kind;
    an_initializer_ptr ini;
    if (entry->entity.kind != iek_variable) continue;
    var = (a_variable_ptr)entry->entity.ptr;
    if (var_has_static_or_thread_storage_duration(var) || var->storage_class == sc_extern) continue;
    get_variable_initializer(var, ir_cur_scope, &kind, &ini);
    if ((kind == initk_zero ||
         (kind == initk_dynamic && var->initializer.dynamic != NULL && var->initializer.dynamic->is_partially_initialized)) &&
        !ir_init_follows(s, var)) {
      ir_zero_marking = ir_borrow && ir_is_class_type(var->type);
      ir_tmp_init_var = var;
      {
        ir_val at = ir_var_addr(var, var->type, ir_is_volatile(var->type));
        ir_tmp_init_var = NULL;
        ir_zero_object(at, var->type);
      }
      ir_zero_marking = 0;
    }
    /* -ftrivial-auto-var-init=zero: an automatic variable with no initializer is all-bits-zero from its declaration (padding
       too, as gcc's), each time the declaration is reached. A jump past the declaration skips the zeroing, as in gcc. A
       variable-length array has a stmk_vla_decl, not this; a reference has an initializer by the language. */
    else if ((ir_auto_zero || ir_auto_pattern) && kind == initk_none && !var->is_vla && !ir_is_ref_type(var->type) && !ir_var_uninitialized_attr(var) &&
             !ir_init_follows(s, var)) {
      ir_val dst = ir_var_addr(var, var->type, ir_is_volatile(var->type));
      /* (a bool's pattern is false: 0xFE is not a value of the type) */
      if (ir_auto_zero || is_bool_type(var->type)) ir_zero_object(dst, var->type);
      else {
        const char *p = ir_let("(ptr void)", ir_fmt("(bitcast (ptr void) %s)", dst.s));
        ir_emit(ir_fmt("(eval (call (ptr void) &\"memset\" %s (const int 254) (const unsigned_long %llu)))", p,
                       (unsigned long long)ir_size_of(var->type)));
      }
    }
  }
}

/* NFCXX_IR_FRESH=1: (life-start $"x") at the declaration of an automatic scalar with no initializer. Its value becomes
   indeterminate each time the declaration is reached (C11 6.2.4p6; in C++ it is a new object), so in a loop what an earlier round left in
   it is dead there, which nothing else in the IR says: the slots are the function's. The SSA conversion (scripts/pathb-ssa.rb) then
   carries no value of it around the loop. A jump past the declaration skips it and keeps the value, as the language has it. */
static int ir_fresh = 0;

static void ir_decl_fresh(a_statement_ptr s)
{
  an_il_entity_list_entry_ptr entry;
  if (!ir_fresh || IR_SCOPE_FACTS() || ir_auto_zero || ir_auto_pattern) return;
  for (entry = s->variant.decl.entities; entry != NULL; entry = entry->next) {
    a_variable_ptr var;
    an_init_kind kind;
    an_initializer_ptr ini;
    const char *op;
    if (entry->entity.kind != iek_variable) continue;
    var = (a_variable_ptr)entry->entity.ptr;
    if (var_has_static_or_thread_storage_duration(var) || var->storage_class == sc_extern || var->is_vla) continue;
    /* the two pointers of a user-declared reduction's expression, which are set before it (nfcxx_omp.h) */
    if (var->source_corresp.name != NULL && strncmp(var->source_corresp.name, "__nfcxx_omp_", 12) == 0) continue;
    if (ir_is_ref_type(var->type) || ir_is_volatile(var->type) || ir_is_aggregate(var->type) ||
        skip_typerefs(var->type)->kind == tk_array) continue;
    get_variable_initializer(var, ir_cur_scope, &kind, &ini);
    if (kind != initk_none || ir_init_follows(s, var)) continue;
    op = ir_var_addr(var, var->type, 0).s;
    if (strncmp(op, "$\"", 2) == 0) ir_emit(ir_fmt("(life-start %s)", op));
  }
}

/* A static local with __attribute__((used)) is emitted where it is declared though nothing refers to it: the kernel's __ADDRESSABLE(sym)
   (`static void *__used __section(".discard.addressable") x = (void *)&sym;` inside static_call(name)), whose only job is to make this
   object reference sym, so that its symbol table has it (objtool looks the static call's key up there). Other static locals are
   printed at their first use. */
static void ir_decl_used_static(a_statement_ptr s)
{
  an_il_entity_list_entry_ptr entry;
  for (entry = s->variant.decl.entities; entry != NULL; entry = entry->next) {
    a_variable_ptr var;
    if (entry->entity.kind != iek_variable) continue;
    var = (a_variable_ptr)entry->entity.ptr;
    if (var->has_gnu_used_attribute && var->storage_class != sc_extern && var_has_static_or_thread_storage_duration(var) &&
        !ignore_variable_in_back_end(var))
      (void)ir_global_op(var);
  }
}

#if GNU_EXTENSIONS_ALLOWED
/* A GNU case range `case LO ... HI:` of up to IR_CASE_RANGE_MAX values is one (case V) label for each value, one after
   the other: they all mark the same place. A bigger range (`-5000000000L ... 5000000000L`) is a label here and a
   compare pair before the switch: the switch statement (stmk_switch below) writes `(if (le.u (wsub x LO) (HI - LO))
   (goto L))` for it, one unsigned compare of x - LO in 64 bits, which is LO <= x <= HI in the selector's own signedness.
   The ranges are disjoint from the other labels (the front end refuses overlaps), so the order of the tests does not
   matter. (The front end gave only LO before, and the other values of the range went to the default label.) */
#define IR_CASE_RANGE_MAX 1024
static int ir_case_range_ids;
static void ir_case_range(a_switch_case_entry_ptr entry, int d)
{
  a_type_ptr t = entry->case_value->type;
  unsigned long long lo, hi, lo_hi, hi_hi, n, i;
  int sgn = ir_is_signed(t);
  const char *vt = ir_valtext(t);
  ir_i128_parts(entry->case_value, &lo, &lo_hi);
  ir_i128_parts(entry->range_end, &hi, &hi_hi);
  /* The refusal comes after the first label: code in a switch body before its first label is unreachable, and the emitter
     leaves unreachable code out, a refusal marker included. */
  if (ir_size_of(t) > 8 || (sgn ? (long long)hi < (long long)lo : hi < lo) || ir_sw_n == 0 || ir_sw[ir_sw_n - 1].wide) {
    ir_line(d, ir_fmt("(case %s)", ir_const_value(entry->case_value, t).s));
    ir_line(d, "(unsupported stmt switch-case-range)");
    return;
  }
  n = hi - lo + 1; /* modulo 2^64: a range that spans the whole of a 64-bit type wraps to 0 (every value matches) */
  if (n == 0 || n > IR_CASE_RANGE_MAX) {
    struct ir_swframe *f = &ir_sw[ir_sw_n - 1];
    if (f->nr == f->cap) {
      f->cap = f->cap ? 2 * f->cap : 4;
      f->ranges = (struct ir_cr *)realloc(f->ranges, f->cap * sizeof *f->ranges);
      if (f->ranges == NULL) abort();
    }
    f->ranges[f->nr].id = ir_case_range_ids++;
    f->ranges[f->nr].lo = lo;
    f->ranges[f->nr].n = n;
    f->nr++;
    ir_line(d, ir_fmt("(label \"__case_range_%d\")", f->ranges[f->nr - 1].id));
    return;
  }
  for (i = 0; i < n; i++) {
    unsigned long long v = lo + i;
    if (sgn) ir_line(d, ir_fmt("(case (const %s %lld))", vt, (long long)v));
    else ir_line(d, ir_fmt("(case (const %s %llu))", vt, v));
  }
}
#endif

static a_variable_ptr ir_omp_makes(a_statement_ptr s);
/* The statement after s that initializes v, or NULL. */
static a_statement_ptr ir_cu_init_of(a_statement_ptr s, a_variable_ptr v)
{
  for (s = s->next; s != NULL; s = s->next) {
    an_expr_node_ptr f;
    if (ir_omp_makes(s) != v) continue;
    if (v->init_kind != (an_init_kind)initk_none) return s;
    /* a constructor: without an initialization of the variable, anything else is a statement of the program */
    f = s->expr != NULL && s->expr->kind == enk_operation ? ir_operand(s->expr, 0) : NULL;
    return f != NULL && f->kind == enk_routine && f->variant.routine.ptr->special_kind == (a_special_function_kind)sfk_constructor ? s : NULL;
  }
  return NULL;
}

/* A declaration of locals with __attribute__((cleanup(f))): they join the stack of ir_cu_push. */
static void ir_decl_cleanup(a_statement_ptr s, int d)
{
  an_il_entity_list_entry_ptr entry;
  int some = 0;
  ir_depth = d;
  for (entry = s->variant.decl.entities; entry != NULL; entry = entry->next) {
    a_variable_ptr v = (a_variable_ptr)entry->entity.ptr;
    a_statement_ptr init = s;
    if (entry->entity.kind != iek_variable || !ir_cu_is(v)) continue;
#if IR_EH_TABLES
    if (ir_cu_eh()) {
      if (ir_eh_has_region(v)) init = NULL;
      else if ((init = ir_cu_init_of(s, v)) == NULL) init = s;
    }
#endif
    ir_cu_add(v, IR_CU_WAITS, s, init);
    some = 1;
  }
  if (some) ir_cu_after(s);
}

/* The registration of a function-local static's destructor. EDG guards it with the variable's initialization guard,
   but when the initializer is a constant (`static std::vector<int> v;`: a constexpr constructor) it makes the
   initialization a static one and leaves no guard, since a back end that promotes local statics to file scope (the C
   generator) has the registration in its own once-only code. Here the registration would run at every call and destroy
   the object once per call at exit (a double free). ir_guard_depth counts the enclosing initialization guards (an `if`
   EDG marked is_initialization_guard); a `__cxa_atexit` of a variable's address outside of one, in a function that is
   not an initialization routine, gets a guard of its own: a once-only flag, set under __cxa_guard_acquire as EDG's. */
static int ir_guard_depth;
static int ir_atexit_guards;

static int ir_is_unguarded_atexit(an_expr_node_ptr e)
{
  an_expr_node_ptr f, obj;
  const char *name;
  if (e == NULL || ir_guard_depth > 0 || ir_cur_rout == NULL || ir_cur_rout->is_initialization_routine) return 0;
  name = ir_cur_rout->source_corresp.name;
  if (name != NULL && strncmp(name, IL_LOWERING_INIT_ROUTINE_PREFIX, strlen(IL_LOWERING_INIT_ROUTINE_PREFIX)) == 0) return 0;
  if (e->kind != enk_operation || e->variant.operation.kind != eok_call) return 0;
  f = ir_operand(e, 0);
  if (f == NULL || f->kind != enk_routine || f->variant.routine.ptr->source_corresp.name == NULL ||
      strcmp(f->variant.routine.ptr->source_corresp.name, "__cxa_atexit") != 0)
    return 0;
  obj = ir_operand(e, 2);
  return obj != NULL && obj->kind == enk_constant && obj->variant.constant.ptr->kind == ck_address &&
         obj->variant.constant.ptr->variant.address.kind == abk_variable;
}

/* Lower the statement of e (such a call) under the guard:
   if (*(char *)g == 0) if (__cxa_guard_acquire(&g)) { e; __cxa_guard_release(&g); } */
static void ir_guarded_atexit(an_expr_node_ptr e, int d)
{
  char *g = ir_fmt("__nfcxx_atexit_guard.%d", ir_atexit_guards++);
  char *b, *flag, *acq;
  ir_tmp_scope tmps;
  fprintf(ir_out_globals.f, "(global \"%s\" unsigned_long 8 8 (static) (init (zero 0 8)))\n", g);
  ir_depth = d;
  flag = ir_let("unsigned_char", ir_fmt("(load unsigned_char @\"%s\")", g));
  b = ir_let("bool", ir_fmt("(eq unsigned_char %s (const unsigned_char 0))", flag));
  ir_line(d, ir_fmt("(if %s", b));
  ir_line(d + 1, "(then");
  ir_depth = d + 2;
  acq = ir_let("int", ir_fmt("(call int &\"__cxa_guard_acquire\" @\"%s\")", g));
  b = ir_let("bool", ir_fmt("(ne int %s (const int 0))", acq));
  ir_line(d + 2, ir_fmt("(if %s", b));
  ir_line(d + 3, "(then");
  ir_tmp_begin(&tmps);
  ir_depth = d + 4;
  (void)ir_rval(e);
  ir_tmp_flush(&tmps, d + 4);
  ir_tmp_end(&tmps, d + 4);
  ir_depth = d + 4;
  ir_emit(ir_fmt("(eval (call void &\"__cxa_guard_release\" @\"%s\"))", g));
  ir_close(4); /* then, if (acquire), then, if (flag) */
}

#include "nfcxx_omp.h"
#include "nfcxx_nested_ir.h"

/* ir_vh_target with the instruction sets of the unit before them (its -m options, which are macros here): a helper is compiled by itself,
   and the units of a program that have other ones must not share it. */
static char *ir_vh_unit_target(void)
{
  static const char base[] = "|mmx|sse|sse2|fxsr|sahf|cx16|";
  static char *unit;
  char *own = ir_vh_target();
  if (unit == NULL) {
    char *p = nfcxx_omp_isas() != NULL ? strdup(nfcxx_omp_isas()) : NULL;
    unit = (char *)"";
    for (p = p != NULL ? strtok(p, "|") : NULL; p != NULL; p = strtok(NULL, "|"))
      if (strstr(base, ir_fmt("|%s|", p)) == NULL) unit = ir_fmt("%s%s\"%s\"", unit, *unit ? "," : "", p);
    unit = strdup(unit);
  }
  return *own == '\0' ? unit : *unit == '\0' ? own : ir_fmt("%s,%s", unit, own);
}

static void ir_stmt(a_statement_ptr s, int d)
{
  int loop;
  ir_depth = d;
  if (s == NULL) {
    ir_line(d, "(nil-stmt)");
    return;
  }
  if (ir_omp && (s->has_associated_pragma || s->kind == stmk_expr || s == ir_omp_last || s == ir_omp_done || s == ir_omp_walk_at || ir_omp_inside(s) != NULL) && ir_omp_stmt(s, d)) return;
  if (s->kind != stmk_block && s->kind != stmk_empty && s->kind != stmk_label) ir_loc_stmt(s, d);
  switch (s->kind) {
    case stmk_empty:
      ir_note(1, stmk_empty, 1);
      return;
    case stmk_expr: {
      ir_tmp_scope tmps;
      ir_note(1, stmk_expr, 1);
      if (ir_is_unguarded_atexit(s->expr)) {
        ir_guarded_atexit(s->expr, d);
        return;
      }
      ir_tmp_begin(&tmps);
      (void)ir_rval(s->expr);
      ir_tmp_flush(&tmps, d);
      ir_tmp_end(&tmps, d);
      ir_omp_declares_vla(s, d);
      return;
    }
#if IR_EH_TABLES
    case stmk_try_block:
      ir_note(1, stmk_try_block, 1);
      ir_eh_try(s, d);
      return;
#endif
    case stmk_block: {
      ir_decl_rec *mark = ir_decl_top;
      a_scope_ptr cl_scope = s->variant.block.extra_info != NULL ? ir_cl_enter(s->variant.block.extra_info->assoc_scope) : NULL;
      int cu_mark = ir_cu_n;
      ir_omp_scope *omp_mark = ir_omp_enter(s->variant.block.extra_info != NULL ? s->variant.block.extra_info->assoc_scope : NULL);
      ir_note(1, stmk_block, 1);
      ir_line(d, "(block");
      ir_fact_block_vars(s, d + 1);
      ir_nest_block(s, d + 1);
      ir_stmt_list(s->variant.block.statements, d + 1);
      ir_omp_leave(omp_mark);
      ir_cu_close(cu_mark, d + 1, !ir_ends_in_return(s));
      if (!ir_block_leaves_locals(s)) ir_fact_close_to(mark, d + 1, !ir_ends_in_return(s));
      ir_cl_leave(cl_scope, d + 1, !ir_ends_in_return(s));
      ir_close(1);
      return;
    }
    case stmk_if: {
      char *cb;
      ir_tmp_scope tmps;
      ir_note(1, stmk_if, 1);
      ir_depth = d;
      ir_tmp_begin(&tmps);
      cb = ir_to_bool(ir_rval(s->expr));
      ir_tmp_flush(&tmps, d);
      ir_tmp_end(&tmps, d);
      ir_line(d, ir_fmt("(if %s", cb));
      ir_line(d + 1, "(then");
      ir_branch_hint(s->variant.if_stmt.then_statement, d + 2);
      if (s->is_initialization_guard) ir_guard_depth++;
      ir_stmt(s->variant.if_stmt.then_statement, d + 2);
      if (s->is_initialization_guard) ir_guard_depth--;
      ir_close(1);
      if (s->variant.if_stmt.else_statement != NULL) {
        ir_line(d + 1, "(else");
        ir_branch_hint(s->variant.if_stmt.else_statement, d + 2);
        ir_stmt(s->variant.if_stmt.else_statement, d + 2);
        ir_close(1);
      }
      ir_close(1);
      return;
    }
    /* `if constexpr`, `if consteval`: the run-time code has only the branch that is taken (as c_gen_be.c puts it out).
       An instantiated template has its untaken branch replaced by an empty statement already. */
    case stmk_constexpr_if: {
      a_constexpr_if_ptr cip = s->variant.constexpr_if;
      ir_note(1, stmk_constexpr_if, 1);
      if (cip->value) ir_stmt(cip->then_statement, d);
      else if (cip->else_statement != NULL) ir_stmt(cip->else_statement, d);
      return;
    }
    case stmk_if_consteval:
      ir_note(1, stmk_if_consteval, 1);
      if (s->variant.if_stmt.else_statement != NULL) ir_stmt(s->variant.if_stmt.else_statement, d);
      return;
    case stmk_if_not_consteval:
      ir_note(1, stmk_if_not_consteval, 1);
      ir_stmt(s->variant.if_stmt.then_statement, d);
      return;
    case stmk_while:
      ir_note(1, stmk_while, 1);
      loop = ir_loop_cur;
      ir_loop_cur = ++ir_loop_seq;
      ir_line(d, "(loop");
      ir_line(d + 1, "(body");
      ir_exit_unless(d + 2, s->expr);
      ir_loop_push(s->variant.loop_statement);
      ir_stmt(s->variant.loop_statement, d + 2);
      ir_loop_pop();
      ir_close(1);
      ir_line(d + 1, "(step)");
      ir_close(1);
      ir_loop_cur = loop;
      return;
    case stmk_end_test_while:
      ir_note(1, stmk_end_test_while, 1);
      loop = ir_loop_cur;
      ir_loop_cur = ++ir_loop_seq;
      ir_line(d, "(loop");
      ir_line(d + 1, "(body");
      ir_loop_push(s->variant.loop_statement);
      ir_stmt(s->variant.loop_statement, d + 2);
      ir_loop_pop();
      ir_close(1);
      ir_line(d + 1, "(step");
      ir_loc_again(s, d + 2);
      ir_exit_unless(d + 2, s->expr);
      ir_close(1);
      ir_close(1);
      ir_loop_cur = loop;
      return;
    case stmk_for: {
      a_for_loop_ptr extra = s->variant.for_loop.extra_info;
      int cu_mark = ir_cu_n;
      ir_omp_scope *omp_mark = ir_omp_enter(extra != NULL ? extra->for_init_scope : NULL);
      ir_note(1, stmk_for, 1);
      if (extra != NULL && extra->initialization != NULL) ir_stmt(extra->initialization, d);
      loop = ir_loop_cur;
      ir_loop_cur = ++ir_loop_seq;
      ir_line(d, "(loop");
      ir_line(d + 1, "(body");
      if (s->expr != NULL) ir_exit_unless(d + 2, s->expr);
      ir_loop_push(s->variant.for_loop.statement);
      ir_stmt(s->variant.for_loop.statement, d + 2);
      ir_loop_pop();
      ir_close(1);
      ir_line(d + 1, "(step");
      if (extra != NULL && extra->increment != NULL) {
        ir_tmp_scope tmps;
        ir_loc_again(s, d + 2);
        ir_depth = d + 2;
        ir_tmp_begin(&tmps);
        (void)ir_rval(extra->increment);
        ir_tmp_flush(&tmps, d + 2);
        ir_tmp_end(&tmps, d + 2);
      }
      ir_close(1);
      ir_close(1);
      ir_loop_cur = loop;
      ir_omp_leave(omp_mark);
      ir_cu_close(cu_mark, d, 1);
      return;
    }
    case stmk_switch: {
      ir_val v;
      ir_tmp_scope tmps;
      ir_note(1, stmk_switch, 1);
      ir_depth = d;
      ir_tmp_begin(&tmps);
      v = ir_rval(s->expr);
      ir_tmp_flush(&tmps, d);
      if (ir_is_i128(v.t)) { /* a 128-bit selector: see ir_switch_wide, which reads v (its temporaries stay open) */
        ir_switch_wide(s, v, d);
        ir_tmp_end(&tmps, d);
        return;
      }
      ir_tmp_end(&tmps, d);
      {
        ir_buf body;
        struct ir_swframe *f;
        int i;
        char *sel = v.s;
        /* The body is written into a buffer first: the big case ranges in it are tested before the switch. */
        ir_sw_push(0);
        ir_buf_open(&body);
        ir_buf_begin(&body);
        ir_line(d + 1, "(body");
        ir_stmt(s->variant.switch_stmt.body_statement, d + 2);
        ir_close(1);
        ir_buf_end(&body);
        f = &ir_sw[ir_sw_n - 1];
        ir_depth = d;
        if (f->nr > 0) sel = ir_let("unsigned_long", ir_fmt("(iconv unsigned_long %s)", v.s));
        for (i = 0; i < f->nr; i++) {
          char *x = ir_let("unsigned_long", ir_fmt("(wsub unsigned_long %s (const unsigned_long %llu))", sel, f->ranges[i].lo));
          char *c = f->ranges[i].n == 0 ? ir_let("bool", "(const bool 1)")
                    : ir_let("bool", ir_fmt("(le.u unsigned_long %s (const unsigned_long %llu))", x, f->ranges[i].n - 1));
          ir_line(d, ir_fmt("(if %s", c));
          ir_line(d + 1, "(then");
          ir_line(d + 2, ir_fmt("(goto \"__case_range_%d\")", f->ranges[i].id));
          ir_close(1);
          ir_close(1);
        }
        ir_sw_pop();
        ir_depth = d;
        ir_line(d, ir_fmt("(switch %s", v.s));
        ir_buf_write(&body, nf_out);
        ir_buf_close(&body);
        ir_close(1);
      }
      return;
    }
    case stmk_switch_case: {
      a_switch_case_entry_ptr entry = s->variant.switch_case.extra_info;
      ir_note(1, stmk_switch_case, 1);
      if (entry != NULL && entry->case_value != NULL) {
        if (ir_sw_n > 0 && ir_sw[ir_sw_n - 1].wide) { /* label of a 128-bit switch: a long, when it fits one */
          unsigned long long lo, hi;
          ir_i128_parts(entry->case_value, &lo, &hi);
          if (hi != ((long long)lo < 0 ? ~0ULL : 0ULL) || ir_sw[ir_sw_n - 1].n >= IR_SW_MAX) {
            ir_line(d, "(unsupported stmt switch-case-128)");
          } else {
            ir_sw_record(lo);
            ir_line(d, ir_fmt("(case (const long %lld))", (long long)lo));
          }
        } else {
#if GNU_EXTENSIONS_ALLOWED
          if (entry->range_end != NULL) {
            ir_case_range(entry, d);
            return;
          }
#endif
          ir_line(d, ir_fmt("(case %s)", ir_const_value(entry->case_value, entry->case_value->type).s));
        }
      } else {
        ir_line(d, "(default)");
      }
      return;
    }
    case stmk_goto:
      ir_note(1, stmk_goto, 1);
      ir_emit_goto(s->variant.label.ptr, d);
      return;
    case stmk_assigned_goto:
      ir_assigned_goto(s, d);
      return;
    case stmk_label:
      ir_note(1, stmk_label, 1);
      if (ir_loop_n > 0 && ir_loop_cont[ir_loop_n - 1] == (void *)s->variant.label.ptr && !ir_loop_kept[ir_loop_n - 1])
        return; /* the end of the loop body: fall-through reaches the step */
      ir_line(d, ir_fmt("(label %s)",
                        ir_tab_get(&ir_labels, s->variant.label.ptr,
                                   ir_name_or(s->variant.label.ptr->source_corresp.name, "label"), "")));
      return;
    case stmk_return:
      ir_note(1, stmk_return, 1);
      {
      void *was;
      /* The borrow facts close the open locals after the value is computed and before the return (flag only). */
      if (s->expr == NULL) {
        /* Falling off the end of a non-void function is undefined; main returns 0 (see ir_function). */
        was = ir_cu_run(0, d);
        ir_fact_close_all(d);
        if (ir_is_void(ir_ret_type) || ir_is_memval(ir_ret_type)) ir_line(d, "(return)");
        else if (ir_in_main) ir_line(d, ir_fmt("(return %s)", ir_zero(ir_ret_type)));
        else ir_no_value(d, ir_ret_type);
      } else {
        /* The temporaries of the returned expression end with the locals, after the value is computed or copied. */
        ir_tmp_scope tmps;
        ir_val v;
        ir_tmp_begin(&tmps);
        v = ir_rval(s->expr);
        if (!ir_is_void(s->expr->type) && ir_is_memval(ir_ret_type)) ir_copy(ir_ret_type, ir_sret, v.s);
        ir_tmp_flush(&tmps, d);
        was = ir_cu_run(0, d);
        ir_fact_close_all(d);
        ir_tmp_end(&tmps, d);
        if (ir_is_void(s->expr->type) || ir_is_memval(ir_ret_type)) ir_line(d, "(return)");
        else ir_line(d, ir_fmt("(return %s)", v.s));
      }
      ir_cu_back(was);
      }
      return;
    case stmk_decl:
      /* The declaration point. Storage is per function, so nothing is printed, except the borrow facts (flag only)
         and the zeroing of a local that its initialization does not cover all of (ir_decl_zero). */
      ir_note(1, stmk_decl, 1);
      ir_omp_declares(s, d);
      ir_fact_decl(s, d);
      ir_decl_used_static(s);
      ir_decl_zero(s);
      ir_decl_fresh(s);
      ir_decl_cleanup(s, d);
      return;
    case stmk_set_vla_size: {
      /* The dimension of a VLA type is evaluated here, once, into its dimension variable. */
      a_vla_dimension_ptr dim = s->variant.vla_dimension;
      ir_note(1, stmk_set_vla_size, 1);
#if !LOWER_VARIABLE_LENGTH_ARRAYS
      if (dim != NULL && dim->dimension_variable != NULL && dim->dimension_expr != NULL) (void)ir_rval(dim->dimension_expr);
#else
      (void)dim;
#endif
      return;
    }
    case stmk_vla_decl:
      /* A variable-length array gets its storage here; a typedef of a variably modified type has none. */
#if !LOWER_VARIABLE_LENGTH_ARRAYS
      if (!s->variant.vla.is_typedef_decl && s->variant.vla.variant.variable->is_vla) {
        ir_vla_alloc(s->variant.vla.variant.variable);
      } else
#endif
      {
        ir_note(1, stmk_vla_decl, 1);
      }
      return;
    case stmk_asm:
      /* Inline assembly: ir_asm_stmt lowers the subset QBE can express and marks the rest unsupported. */
      ir_asm_stmt(s->variant.asm_entry, d);
      return;
    case stmk_init: {
      /* An initializer is a full expression: its temporaries end after the store or constructor call. */
      ir_tmp_scope tmps;
      ir_tmp_begin(&tmps);
      {
        a_variable_ptr var = s->variant.dynamic_init->variable;
        if (var != NULL && var->lowering_generated && ir_is_aggregate(var->type)) ir_tmp_init_var = var;
      }
      ir_stmt_init(s, d);
      ir_tmp_init_var = NULL;
      ir_tmp_flush(&tmps, d);
      ir_tmp_end(&tmps, d);
      return;
    }
    default:
      ir_note(1, (int)s->kind, 0);
      ir_line(d, ir_fmt("(unsupported stmt %s)",
                        nfcxx_stmk_name(s->kind) != NULL ? nfcxx_stmk_name(s->kind) : "?"));
      return;
  }
}

/* The dynamic initialization of a variable (stmk_init). */
static void ir_stmt_init(a_statement_ptr s, int d)
{
  a_dynamic_init_ptr init = s->variant.dynamic_init;
  ir_note(1, stmk_init, 1);
  if (init->variable == NULL) {
    ir_line(d, "(unsupported init no-variable)");
    return;
  }
  if (init->kind == dik_constant) {
    ir_val dst = ir_var_addr(init->variable, init->variable->type, ir_is_volatile(init->variable->type));
    ir_zero_marking = ir_borrow && ir_is_class_type(init->variable->type);
    ir_init_constant(dst, init->variant.constant.ptr, init->variable->type);
    ir_zero_marking = 0;
    return;
  }
  if (init->kind == dik_expression) {
    ir_val v = ir_rval(init->variant.expression);
    ir_val dst = ir_var_addr(init->variable, init->variable->type, ir_is_volatile(init->variable->type));
    if (ir_is_aggregate(dst.t)) ir_copy(dst.t, dst.s, v.s);
    else ir_store(dst.t, dst.s, v.s, dst.vol);
    ir_note(4, dik_expression, 1);
    return;
  }
  if (init->kind == dik_constructor && init->variant.constructor.ptr != NULL &&
      !init->variant.constructor.is_copy_constructor_with_implied_source && !init->variant.constructor.is_array_copy &&
      !init->variant.constructor.value_initialization) {
    /* A constructor call on the object: (eval (call void &"ctor" OBJ ARG*)). DO_IL_LOWERING expands every
       constructor into an explicit call before we see the IL, so this form is not reached on the programs in
       tests (it is the shape the unlowered IL would need); array copies, implied copy sources and value
       initialization stay unsupported. */
    a_routine_ptr ctor = init->variant.constructor.ptr;
    a_type_ptr ct = skip_typerefs(ctor->type);
    if (ct->variant.routine.extra_info == NULL || !ct->variant.routine.extra_info->has_ellipsis) {
      ir_val dst = ir_var_addr(init->variable, init->variable->type, 0);
      char *args = ir_fmt(" %s", dst.s);
      an_expr_node_ptr arg;
      for (arg = init->variant.constructor.args; arg != NULL; arg = arg->next) {
        ir_val a = ir_rval(arg);
        if (ir_is_aggregate(a.t)) {
          ir_val tmp = ir_temp(a.t);
          ir_copy(a.t, tmp.s, a.s);
          args = ir_fmt("%s %s", args, tmp.s);
        } else {
          args = ir_fmt("%s %s", args, a.s);
        }
      }
      ir_note(4, dik_constructor, 1);
      ir_line(d, ir_fmt("(eval (call void &\"%s\"%s))", ir_rout_name(ctor), args));
      return;
    }
  }
  ir_note(4, (int)init->kind, 0);
  ir_line(d, ir_fmt("(unsupported init %s)",
                    nfcxx_dik_name(init->kind) != NULL ? nfcxx_dik_name(init->kind) : "?"));
}

/* 1 when the body statement ends in a return (so no fall-through marker is needed). */
static int ir_ends_in_return(a_statement_ptr body)
{
  a_statement_ptr last = NULL, p;
  if (body == NULL) return 0;
  if (body->kind == stmk_return) return 1;
  if (body->kind != stmk_block) return 0;
  for (p = body->variant.block.statements; p != NULL; p = p->next) last = p;
  return last != NULL && ir_ends_in_return(last);
}

/* ================================================================ routines and module */

/* A source name as a quoted atom, with a placeholder when it has none. */
static void nf_put_quoted_name(const char *name)
{
  const char *n = ir_name_or(name, "tmp"), *p;
  for (p = n; (unsigned char)*p > ' ' && *p != 127 && *p != '"' && *p != '\\'; p++) {}
  if (*p != '\0') {
    nf_put_quoted(n, strlen(n));
  } else {   /* as at the uses of the name: a letter outside ASCII is its UTF-8 */
    fprintf(nf_out, "\"%s\"", n);
  }
}

/* Startup and exit markers of a function: (constructor [PRIO]) and (destructor [PRIO]). A routine runs before main
   when it has __attribute__((constructor [(PRIO)])), or when it is an initialization routine made by IL lowering
   (the __sti__ routine that runs a translation unit's dynamic initializers; with GNU init_priority there is one
   per priority, and rout->init_priority is that priority). The C back end marks the same routines with
   __attribute__((constructor)) (or a .ctors.N section for a priority), which is what path A runs. A destructor
   routine (__attribute__((destructor [(PRIO)]))) runs at exit. Without a PRIO the routine has the default
   priority, which runs after every prioritized one. A consumer must keep these routines whatever refers to them. */
static void ir_startup_markers(a_routine_ptr rout)
{
  const char *name = rout->source_corresp.name;
  int ctor = 0, dtor = 0;
  unsigned long long cprio = 0, dprio = 0;
  if (rout->is_initialization_routine) {
    ctor = 1;
    if (rout->has_ctor_priority && has_gnu_routine_supp(rout)) cprio = (unsigned long long)gnu_routine_supp(rout)->ctor_priority;
  } else if (name != NULL && strncmp(name, IL_LOWERING_INIT_ROUTINE_PREFIX, strlen(IL_LOWERING_INIT_ROUTINE_PREFIX)) == 0) {
    ctor = 1;
    cprio = (unsigned long long)rout->init_priority;
  }
  if (rout->is_finalization_routine) {
    dtor = 1;
    if (rout->has_dtor_priority && has_gnu_routine_supp(rout)) dprio = (unsigned long long)gnu_routine_supp(rout)->dtor_priority;
  }
  if (ctor) {
    if (cprio != 0) fprintf(nf_out, "\n  (constructor %llu)", cprio);
    else fputs("\n  (constructor)", nf_out);
  }
  if (dtor) {
    if (dprio != 0) fprintf(nf_out, "\n  (destructor %llu)", dprio);
    else fputs("\n  (destructor)", nf_out);
  }
}

/* A local entity: a member of a class, or a lambda's operator(), declared in a function. Its mangled name starts _ZZ, and
   EDG's source correspondence names the enclosing routine. */
static int ir_is_local_entity(a_routine_ptr rout)
{
  const char *n = rout->source_corresp.name;
  return rout->source_corresp.enclosing_routine != NULL || (n != NULL && strncmp(n, "_ZZ", 3) == 0);
}

static int ir_nest_down;                 /* the functions whose nested ones are being lowered */

/* Lower one routine body into the function output. Same selection as the IL dump (stage 1). */
/* The thread_local variable of a wrapper `_ZTW<name>` */
static a_variable_ptr ir_tls_wrapper_var(a_routine_ptr rout)
{
  a_variable_ptr v;
  for (v = il_header.primary_scope->variables; v != NULL; v = v->next)
    if (ir_var_is_thread(v) && v->init_routine.thread.wrapper == rout) return v;
  return NULL;
}

static void ir_function(a_routine_ptr rout)
{
  a_scope_ptr scope;
  a_variable_ptr param;
  a_type_ptr fn_type, ret;
  ir_buf params, body, hdr;
  /* An ifunc routine with its resolver is the IFUNC symbol (ir_alias), not the wrapper EDG lowered it to */
  if (rout->is_ifunc && has_gnu_routine_supp(rout) && gnu_routine_supp(rout)->aliased_routine != NULL) return;
  struct ir_pending {
    a_variable_ptr var;
    char *reg;
  } *pending = NULL; /* every scalar parameter: each is stored into its slot below, however many there are */
  int npending = 0, capending = 0;
  const char *x87_unsupported = NULL; /* a long double function whose C-convention entry thunk cannot be made */
  int x87_ints = 0;
  unsigned long long x87_stack = 0;
  a_variable_ptr tls_var = NULL;

  if (ignore_routine_in_back_end(rout)) return;
  if (rout->function_def_number == NULL_function_def_number) return;
  if (ir_tls_wrapper(rout)) tls_var = ir_tls_wrapper_var(rout);
  if (tls_var != NULL && tls_var->storage_class == sc_extern) return; /* the unit that defines the variable has it */
#if MAINTAIN_NEEDED_FLAGS
  if (!rout->definition_needed && tls_var == NULL) return;
#endif /* MAINTAIN_NEEDED_FLAGS */
  /* A body kept only for inlining is not a stand-alone definition: a gnu_inline function (definition_for_inlining_only;
     the C library has the real one) is skipped. suppress_inline_body without that flag is an inline member of an
     `extern template` class such as std::allocator<char>::allocate, whose copy gcc inlines in the C back end's
     output. Path B has no inliner, so that body is emitted (weak), and the emitter keeps it only when something
     refers to it. An intrinsic body (ir_intr_only) is emitted from the queue of those referred to (ir_intr_want). */
  if (ir_intr_only(rout) || ir_c99_inline_only(rout) ? !ir_intr_draining : rout->suppress_inline_body && rout->definition_for_inlining_only) return;
  scope = scope_for_routine(rout);
  if (scope == NULL || scope->assoc_block == NULL) return;
  ir_omp_hids = NULL;                /* the clauses of the function before */
  nfcxx_nested *nest = NULL, *inner;
  char *nest_params = NULL, *nest_args = NULL;     /* of its second entry (ir_nest_entry_text) */
  if (*nfcxx_nested_list() != NULL) {
    nest = nfcxx_nested_find(rout);
    if (nest != NULL && (nest->lowered || !ir_nest_down)) return;       /* with the function around it */
    ir_nest_down++;
    for (inner = *nfcxx_nested_list(); inner != NULL; inner = inner->next) if (inner->around == rout) ir_function(inner->rout);
    ir_nest_down--;
    for (inner = *nfcxx_nested_list(); inner != NULL; inner = inner->next) if (inner->around == rout) inner->slot = NULL;
    if (nest != NULL) nest->lowered = 1;
  }
  ir_nest_cur = nest;
  ir_nest_env = NULL;

  fn_type = skip_typerefs(rout->type);
  ret = fn_type->variant.routine.return_type;

  ir_nreg = 0;
  ir_sret = NULL;
  ir_va_init = NULL;
  int a64_va = ir_a64_on() && fn_type->variant.routine.extra_info != NULL && fn_type->variant.routine.extra_info->has_ellipsis && ir_a64_rout(rout);
  ir_ret_type = ret;
  ir_in_main = rout->source_corresp.name != NULL && strcmp(rout->source_corresp.name, "main") == 0;
  ir_cur_rout = rout;
  ir_slots.n = 0;
  ir_labels.n = 0;
  ir_agd_slot = NULL;
  ir_loop_n = 0;
  ir_decl_top = NULL;
  ir_obl_n = 0;
  ir_cur_scope = scope;
  ir_buf_open(&ir_slot_buf);

  /* Parameters: a hidden result pointer first, then one register per parameter. Aggregate parameters are
     byval: the register is the address of the callee's copy, and the variable is that copy. */
  ir_buf_open(&params);
  ir_buf_begin(&params);
  if ((ir_is_cabi_agg(ret) || ir_is_sseobj(ret)) && !ir_x87_kind(ret)) {
    ir_sret = ir_newreg();
    ir_abi_note(ret);
    fprintf(nf_out, " (sret %s ", ir_sret);
    if (ir_is_i128(ret) || ir_is_sseobj(ret) || (ir_ld_is_struct() && ir_x87_mem(ret))) fputs(ir_abi_ty(ret), nf_out);
    else nf_put_type(ret);
    fputc(')', nf_out);
  }
  if (!a64_va && ir_x87_kind(ret) && fn_type->variant.routine.extra_info != NULL && fn_type->variant.routine.extra_info->has_ellipsis) {
    /* variadic: the result pointer is the first parameter (see ir_call) */
    ir_sret = ir_newreg();
    fprintf(nf_out, " (param %s \"__ldret\" (ptr %s))", ir_sret, ir_capture_type(ret, 0));
    x87_unsupported = "variadic function returning long double";
  }
  if (nest != NULL && nest->needs) {
    ir_nest_env = ir_newreg();
    fprintf(nf_out, " (param %s \"env\" (ptr void))", ir_nest_env);
    nest_params = ir_sret != NULL ? ir_fmt(" (sret %s %s)", ir_sret, ir_abi_ty(ret)) : ir_dup("");
    nest_args = ir_sret != NULL ? ir_fmt(" (sret %s %s)", ir_abi_ty(ret), ir_sret) : ir_dup("");
    nest_params = ir_fmt("%s (param %%e \"env\" (ptr void) (static-chain))", nest_params);
    nest_args = ir_fmt("%s %%e", nest_args);
  }
  for (param = scope->variant.routine.parameters; param != NULL; param = param->next) {
    char *reg = ir_newreg();
    if (nest_params != NULL && ir_is_memval(param->type)) {
      nest_params = ir_fmt("%s (param %s \"a\" (byval %s %llu %llu))", nest_params, reg, ir_abi_ty(param->type), ir_size_of(param->type), ir_align_of(param->type));
      nest_args = ir_fmt("%s (byval %s %s)", nest_args, ir_abi_ty(param->type), reg);
    } else if (nest_params != NULL) {
      nest_params = ir_fmt("%s (param %s \"a\" %s)", nest_params, reg, ir_capture_type(param->type, 0));
      nest_args = ir_fmt("%s %s", nest_args, reg);
    }
    fprintf(nf_out, " (param %s ", reg);
    nf_put_quoted_name(param->source_corresp.name);
    if (ir_is_memval(param->type)) {
      ir_abi_note(param->type);
      fputs(" (byval ", nf_out);
      if (ir_x87_mem(param->type) || ir_is_i128(param->type) || ir_is_sseobj(param->type)) fputs(ir_abi_ty(param->type), nf_out);
      else nf_put_type(param->type);
      /* the copy's size and alignment (ir_size_of, ir_align_of): a consumer copies the object without knowing the struct */
      fprintf(nf_out, " %llu %llu", ir_size_of(param->type), ir_align_of(param->type));
      fputs("))", nf_out);
      ir_tab_put(&ir_slots, param, reg);
    } else {
      fputc(' ', nf_out);
      nf_put_type(param->type);
#if defined(__aarch64__)
      /* the hidden result pointer of a class result EDG lowered into the first parameter: a call to this definition from
         the module passes the destination as that argument (scripts/pathb-ssa-qbe.rb, hidden_defs) */
      if (param == scope->variant.routine.parameters && ir_makes_first_arg_def(fn_type)) fputs(" (hidden-result)", nf_out);
#endif
      if (ir_restrict_attr && ir_is_restrict_ro(param->type)) fputs(" (noalias-ro)", nf_out);
      fputc(')', nf_out);
      if (npending == capending) {
        capending = capending == 0 ? 16 : capending * 2;
        pending = (struct ir_pending *)realloc(pending, capending * sizeof *pending);
        if (pending == NULL) abort();
      }
      pending[npending].var = param;
      pending[npending].reg = reg;
      npending++;
    }
  }
  if (ir_a64_on() && x87_unsupported == NULL && ir_a64_rout(rout)) {
    char cls[256], res;
    if (!ir_a64_sig_scope(scope, fn_type, cls, sizeof cls, &res)) x87_unsupported = "long double function with a small aggregate parameter";
  }
  if (ir_x87_kind(ret) && x87_unsupported == NULL) {
    /* the result of a long double function is written through a trailing pointer (x87 thunks) */
    ir_sret = ir_newreg();
    fprintf(nf_out, " (param %s \"__ldret\" (ptr %s))", ir_sret, ir_capture_type(ret, 0));
    {
      int ints = 0, sse = 0;
      unsigned long long stack = 0;
      for (param = scope->variant.routine.parameters; param != NULL; param = param->next)
        if (!ir_x87_param(param->type, &ints, &sse, &stack) && !ir_a64_on()) x87_unsupported = "long double function with a small aggregate parameter";
      x87_ints = ints;
      x87_stack = stack;
    }
  }
  if (a64_va) {
    /* AArch64: the body is no variadic function. Its entry thunk (F, "entry" with a "." after the classes) saves the argument registers,
       makes the va_list that va_start gives, and passes its address last. Every call goes through a thunk that calls F. */
    ir_va_init = ir_newreg();
    fprintf(nf_out, " (param %s \"__va_init\" (ptr void))", ir_va_init);
  } else if (fn_type->variant.routine.extra_info != NULL && fn_type->variant.routine.extra_info->has_ellipsis) {
    fputs(" (ellipsis)", nf_out);
  }
  ir_buf_end(&params);

  /* Body. Scalar parameters are copied into slots first, so that every named variable has an address. */
  ir_buf_open(&body);
  ir_buf_begin(&body);
#if IR_EH_TABLES
  ir_eh_begin(rout);
#endif
  if (IR_A64_ABI && !ir_a64_on() && ir_a64_refuse_sig(fn_type))
    ir_emit("(unsupported long double calling convention on aarch64: NFCXX_LONG_DOUBLE_ABI=off)");
  free(ir_loc_file);
  ir_loc_file = NULL;
  if (ir_borrow) {
    /* (decl REG KIND) for each parameter: ref for a reference, param for an object. The parameters are open locals. */
    int i;
    for (i = 0; i < npending; i++) {
      ir_line(1, ir_fmt("(decl %s %s)", pending[i].reg, ir_is_ref_type(pending[i].var->type) ? "ref" : "param"));
    }
    for (param = scope->variant.routine.parameters; param != NULL; param = param->next) {
      if (ir_is_memval(param->type)) {
        const char *reg = ir_tab_find(&ir_slots, param);
        if (reg != NULL) ir_line(1, ir_fmt("(decl %s param)", reg));
      }
    }
    for (param = scope->variant.routine.parameters; param != NULL; param = param->next) ir_fact_open(param);
    ir_tmp_mark(1, 1);
  }
  {
    int i;
    for (i = 0; i < npending; i++) {
      ir_val slot;
      ir_depth = 1;
      slot = ir_var_addr(pending[i].var, pending[i].var->type, 0);
      /* The checker finds a parameter's slot by the parameter's name. Unnamed parameters all print as "tmp", and
         their slots are tmp, tmp.1, ...: a slot of another name is declared here. */
      if (ir_borrow && strcmp(slot.s, ir_fmt("$\"%s\"", ir_name_or(pending[i].var->source_corresp.name, "tmp"))) != 0) {
        ir_line(1, ir_fmt("(decl %s val)", slot.s));
      }
      ir_store(pending[i].var->type, slot.s, pending[i].reg, 0);
    }
  }
  free(pending);
  {
    int n = 0;
    ir_cu_reset();
    ir_cu_scan(scope->assoc_block, &n);
  }
  if (IR_SCOPE_FACTS()) {
    /* The open-local count at each label, before any jump is lowered (a forward goto needs its target's count). */
    int n = ir_decl_n;
    ir_lbl_free();
    ir_scan_labels(scope->assoc_block, &n);
    ir_labels_scanned = 1;
  }
  (void)ir_cl_enter(scope);
  if (nest != NULL) ir_nest_omp_scopes(nest);
  (void)ir_omp_enter(scope);
  ir_nest_fill(ir_omp ? scope : NULL, 1);
  if (scope->assoc_block->kind == stmk_block) {
    ir_stmt_list(scope->assoc_block->variant.block.statements, 1);
  } else {
    ir_stmt(scope->assoc_block, 1);
  }
  ir_omp_leave(NULL);
  /* The function's locals and parameters end here, unless the body ends in a return (which closed them). */
  ir_cu_close(0, 1, !ir_ends_in_return(scope->assoc_block));
  ir_fact_close_to(NULL, 1, !ir_ends_in_return(scope->assoc_block));
  ir_cl_leave(scope, 1, !ir_ends_in_return(scope->assoc_block));
  if (!ir_ends_in_return(scope->assoc_block)) ir_tmp_mark(1, 0);
  /* Falling off the end of a non-void routine is UB in C++; main returns 0. Both forms are explicit. */
  if (!ir_is_void(ret) && !ir_ends_in_return(scope->assoc_block)) {
    if (strcmp(rout->source_corresp.name != NULL ? rout->source_corresp.name : "", "main") == 0) {
      ir_line(1, ir_fmt("(return %s)", ir_zero(ret)));
    } else {
      ir_no_value(1, ret);
    }
  }
  ir_assigned_goto_tail(ir_is_void(ret) && !ir_ends_in_return(scope->assoc_block));
#if IR_EH_TABLES
  ir_eh_end_body(); /* the landing pads: (eh-pad N ...) after the body's statements */
#endif
  ir_buf_end(&body);

  /* Output: header, slots, body. */
  ir_buf_open(&hdr);
  ir_buf_begin(&hdr);
  fputs("\n(function ", nf_out);
  nf_put_quoted_name(ir_rout_name(rout));
  fputs("\n  (ret ", nf_out);
  if (ir_is_memval(ret)) fputs("void", nf_out); /* the result goes through (sret ...) or the trailing pointer */
  else nf_put_unqualified_type(skip_typerefs(ret));
  if (!ir_is_memval(ret)) ir_layout_note(ret); /* (a pointer that is only handed on: no slot has its type) */
  fputs(")\n  (params", nf_out);
  ir_buf_end(&hdr);

  ir_buf_begin(&ir_out_funcs);
  ir_buf_write(&hdr, nf_out);
  ir_buf_write(&params, nf_out);
  fputs(")", nf_out);
  if (rout->nfcxx_unchecked) fputs("\n  (unchecked)", nf_out); /* [[nfcxx::unchecked]]: the borrow checker does not check this function */
  if (ir_proof) {
    int pidx = 0;
    a_variable_ptr pvar;
    if (ir_proof_is_noexcept(rout)) fputs("\n  (noexcept)", nf_out);
    ir_proof_emit_annotates(rout->source_corresp.attributes, nf_out, "\n  ");
    for (pvar = scope->variant.routine.parameters; pvar != NULL; pvar = pvar->next, pidx++) {
      if (ir_is_ref_type(pvar->type)) fprintf(nf_out, "\n  (param-nonnull %d)", pidx);
    }
  }
  /* (system): the function is declared in a system header (libstdc++, libc). The borrow checker trusts a declared contract of
     such a function instead of checking its body against it (docs/notes/pathb-borrowck.md, "System functions"). */
  {
    /* An entry point lowering adds for a constructor or destructor (the complete-object one of a class with a virtual
       base) has no position of its own: it is the primary routine's. */
    a_routine_ptr at = rout;
#if DO_IL_LOWERING && IA64_ABI
    if (at->source_corresp.decl_position.seq == 0 && at->primary_ctor_or_dtor != NULL) at = at->primary_ctor_or_dtor;
#endif
    if (ir_borrow && at->source_corresp.decl_position.seq != 0 && seq_is_in_system_header(at->source_corresp.decl_position.seq))
    {
      fputs("\n  (system)", nf_out);
      /* (user-system): the header is in none of the compiler's own include directories (NFCXX_PATHB_TOOLCHAIN_DIRS, a ':'-list of
         real paths that pathb-dump sets): a program header with #pragma GCC system_header or in a -isystem directory. The checker
         does not trust its functions by name (a program function named like a library one is analysed by its body). */
      if (ir_borrow_user_system(at->source_corresp.decl_position.seq)) fputs("\n  (user-system)", nf_out);
    }
  }
#if GNU_EXTENSIONS_ALLOWED || MICROSOFT_EXTENSIONS_ALLOWED
  if (ir_noinline_attr && rout->never_inline) fputs("\n  (noinline)", nf_out); /* __attribute__((noinline)) */
  /* __attribute__((used)): kept though nothing refers to it (a static function the kernel's asm-offsets.c only uses for its asm
     statements, `static void __used common(void)`, which kbuild reads from the assembly). A root of pruning, as a variable's (used). */
  if (rout->has_gnu_used_attribute) fputs("\n  (used)", nf_out);
  /* __attribute__((always_inline)): the inliner inlines every call it can, whatever the callee's size and the module's growth (the
     kernel's `static __always_inline __init` helpers read __initdata that an out-of-line copy in .text may not). */
  /* C, and the device unit of a .cu file, where it is __forceinline__ (a call there costs a stack frame of its struct arguments and
     result, in memory); the C++ library headers of a host unit keep the size caps */
  if (rout->always_inline && (C_mode() || getenv("NFCXX_IR_DEVICE") != NULL)) fputs("\n  (always-inline)", nf_out);
  /* __attribute__((section("S"))): the function goes into section S (the kernel's __init: .init.text; .noinstr.text, .head.text, ...),
     allocated and executable. The inliner does not inline such a function (its body would leave the section). */
  if (has_gnu_routine_supp(rout) && gnu_routine_supp(rout)->section != NULL && gnu_routine_supp(rout)->section[0] != '\0')
    fprintf(nf_out, "\n  (section \"%s\")", gnu_routine_supp(rout)->section);
#endif
  /* A local entity (a member of a class, or a lambda's operator(), defined in a function) has the linkage of that function:
     EDG gives it internal storage class, which it does not have. It is weak below, as a copy of an inline function. */
  if (rout->storage_class == sc_static && !ir_is_local_entity(rout)) fputs("\n  (static)", nf_out);
  /* The routine that runs the unit's initializers is the unit's own, as gcc's _GLOBAL__sub_I_NAME is: its name holds the file's,
     and two objects of one program can be made of files of one name. */
  else if (rout->source_corresp.name != NULL && strncmp(rout->source_corresp.name, IL_LOWERING_INIT_ROUTINE_PREFIX, strlen(IL_LOWERING_INIT_ROUTINE_PREFIX)) == 0)
    fputs("\n  (static)", nf_out);
  /* An explicit instantiation (template void f<16>(...);) is the one definition the program has for that instance: a
     strong symbol that is a root of pruning, as a plain function is. Its implicit instances in other units stay weak. */
  else if (rout->explicit_instantiation) ;
  /* So is an explicit specialization that is not inline (template <> int h<int>(int) { ... }), whether this unit uses it or not */
  else if (rout->is_template_function && rout->is_specialized && !rout->is_inline && !rout->is_constexpr && !rout->use_comdat &&
           !rout->suppress_inline_body && !rout->is_weak && !ir_is_local_entity(rout)) ;
  /* one unit defines it, for the others; of an inline or template variable each unit that uses it does (weak, below) */
  else if (tls_var != NULL && tls_var->comdat_group == NULL && !tls_var->is_weak) ;
  /* Windows x64: libstdc++.a defines std::type_info::operator== as an ordinary symbol, which GNU ld rejects next to the COMDAT copy
     that C++23's inline definition makes (as with MinGW gcc 13 at -O0; later headers say always_inline). It is local to the unit. */
  else if (ir_win64() && ir_rout_sym(rout) != NULL && strcmp(ir_rout_sym(rout), "_ZNKSt9type_infoeqERKS_") == 0) fputs("\n  (static)", nf_out);
  else if (rout->use_comdat || rout->suppress_inline_body) fputs("\n  (weak)", nf_out); /* EDG: COMDAT (inline, template), written as __weak__ by c_gen_be.c */
  /* An implicit instance of a function template is one of the copies of its COMDAT group: weak, as the C back end writes it.
     EDG does not always flag these as COMDAT. */
  else if (rout->is_template_function) fputs("\n  (weak)", nf_out);
  /* An inline function (C++ inline: an in-class definition, a defaulted member, an inline template member) has a copy in
     each unit that uses it, one COMDAT group: weak, as EDG marks it for the C back end. Out-of-line members are not. In C an
     inline function that reaches here is an external definition (an `extern` declaration of it in the unit: the kernel's
     `inline int task_curr(...)`, declared in sched.h): one strong symbol, as gcc emits it. An inline definition that no
     `extern` declaration completes was skipped above. */
  else if ((rout->is_inline && !C_mode()) || ir_is_local_entity(rout)) fputs("\n  (weak)", nf_out);
  else if (rout->is_weak && rout->source_corresp.name != NULL && strncmp(rout->source_corresp.name, "_ZT", 3) == 0)
    fputs("\n  (weak)", nf_out); /* the _ZTW wrapper / _ZTH function of a thread_local: every unit that uses the variable defines it */
  else if (rout->is_weak) fputs("\n  (weak attr)", nf_out); /* __attribute__((weak)) definition: an interface symbol, kept by pruning */
  ir_startup_markers(rout);
#if IR_EH_TABLES
  ir_eh_header(nf_out);
#endif
  ir_buf_write(&ir_slot_buf, nf_out);
  if (ir_borrow) {
    int i;
    for (i = 0; i < ir_obl_n; i++) fprintf(nf_out, "\n  (drop-obligation %s object %s)", ir_obl[i] + 1, ir_obl[i]);
    ir_tmp_write(body.data, body.len, nf_out);
    for (i = 0; i < ir_obl_n; i++) free(ir_obl[i]);
    ir_obl_n = 0;
  } else if (ir_scopes) {
    ir_cl_write(body.data, body.len, nf_out);
  } else {
    ir_buf_write(&body, nf_out);
  }
  ir_fact_forget();
  fputs(")\n", nf_out);
  ir_kernel_attrs(rout);
  ir_buf_end(&ir_out_funcs);

  ir_buf_close(&hdr);
  ir_buf_close(&params);
  ir_buf_close(&body);
  ir_buf_close(&ir_slot_buf);

  /* A long double function is also defined under its own symbol, the C-convention entry (returns in st(0)): what its
     address is (ir_rout_addr). A static one gets a local entry, which the emitter keeps when the function is kept. */
  if (nest != NULL && nest->needs) {      /* no other name: its address is a trampoline (ir_nest_address) */
    if (!ir_x87_kind(ret)) ir_nest_entry_text(nest, nest_params, nest_args, ir_is_memval(ret) ? "void" : ir_valtext(ret));
    return;
  }
  if (!ir_a64_on() && ir_x87_kind(ret) && x87_unsupported == NULL && ir_rout_sym(rout) != NULL && ir_rout_sym(rout)[0] != '\0') {
    int weak = rout->use_comdat || rout->suppress_inline_body || rout->is_weak;
    ir_x87_thunk(ir_rout_sym(rout), 1, ir_x87_kind(ret),
                 rout->storage_class == sc_static ? "local" : weak ? "weak" : "global", x87_ints, x87_stack);
  }
  if (ir_a64_on() && x87_unsupported == NULL && ir_a64_rout(rout) && ir_rout_sym(rout) != NULL && ir_rout_sym(rout)[0] != '\0') {
    /* AArch64: the C-convention entry of the routine, which calls __nfcxx_ldr_<symbol> (scripts/pathb-a64-thunks.rb) */
    char cls[256], res;
    int weak = rout->use_comdat || rout->suppress_inline_body || rout->is_weak;
    if (ir_a64_sig_scope(scope, fn_type, cls, sizeof cls - 1, &res))
      ir_a64_form("entry", ir_rout_sym(rout), rout->storage_class == sc_static ? "local" : weak ? "weak" : "global", a64_va ? ir_fmt("%s.", cls) : cls, res);
  }
}

/* Print a routine of the unit, and drop the text it was made of. Not where strings of one function are used by a later one: the
   records of the borrow checker, the regions of OpenMP, and the function around a nested one. */
static void ir_function_top(a_routine_ptr rout)
{
  ir_text_on = !ir_borrow && !ir_scopes && !ir_proof && !ir_omp && *nfcxx_nested_list() == NULL;
  ir_function(rout);
  if (ir_text_on) {
    ir_slots.n = ir_labels.n = 0;
    ir_sret = ir_va_init = NULL;
    ir_agd_slot = NULL;
    ir_text_end();
  }
  ir_text_on = 0;
}

/* With -fno-exceptions the loops over an array of objects are the unit's own, not the C++ runtime's __cxa_vec_ctor and the others
   (be/nfcxx_vec_rt.cpp): nothing can throw, and such a program may be linked without libstdc++. Device code has its own rules for
   those names (scripts/pathb-spirv-emit.rb), and so do the borrow checker and the prover. */
#include "nfcxx_vec_rt.h"
static char ir_vec_used[sizeof ir_vec_rt / sizeof ir_vec_rt[0]];
static const char *ir_vec_name(const char *n)
{
  size_t i;
  if (strncmp(n, "__cxa_vec_", 10) != 0 || exceptions_enabled || ir_borrow || ir_proof || targ_sizeof_pointer != 8 || targ_sizeof_long != 8 ||
      getenv("NFCXX_IR_DEVICE") != NULL) return n;
  for (i = 0; i < sizeof ir_vec_rt / sizeof ir_vec_rt[0]; i++) {
    if (strcmp(ir_vec_rt[i].name + 8, n + 6) != 0) continue;
    ir_vec_used[i] = 1;
    return ir_vec_rt[i].name;
  }
  return n;
}
/* The IR of those that the unit calls, and of those that they call. */
static void ir_vec_routines(void)
{
  size_t i, j, n = sizeof ir_vec_rt / sizeof ir_vec_rt[0];
  int more = 1;
  while (more) {
    more = 0;
    for (i = 0; i < n; i++) {
      if (ir_vec_used[i] != 1) continue;
      ir_vec_used[i] = 2;
      more = 1;
      for (j = 0; j < n; j++)
        if (!ir_vec_used[j] && strstr(ir_vec_rt[i].ir, ir_fmt("&\"%s\"", ir_vec_rt[j].name)) != NULL) ir_vec_used[j] = 1;
      ir_buf_begin(&ir_out_funcs);
      fputc('\n', nf_out);
      fputs(ir_vec_rt[i].ir, nf_out);
      ir_buf_end(&ir_out_funcs);
    }
  }
}

/* The `_ZTH<name>` initialization routine of a thread_local variable (EDG routine->is_tls_init_alias). IL lowering
   gives it no body: it is "an alias for the __tls_init routine" of the translation unit, which runs the dynamic
   initialization of every thread_local object defined here once per thread (a thread_local guard). c_gen_be.c writes
   `.global _ZTH..; _ZTH.. = __tls_init` for an externally visible one and a one-line routine that calls __tls_init for a
   static one. The IR has no aliases, so both become that routine. The storage class is the variable's: extern means
   the variable is defined in another unit (no definition here: the `_ZTW` wrapper refers to a weak undefined
   function), unspecified is external and (weak) as EDG sets is_weak, static is internal. The wrappers `_ZTW<name>`
   have an ordinary body and are printed by ir_function. */
static void ir_tls_init_alias(a_routine_ptr rout, a_scope_ptr scope)
{
  a_routine_ptr r, tls_init = NULL;
  a_variable_ptr v;
  int comdat = rout->use_comdat, weak = rout->is_weak;
  if (rout->storage_class == sc_extern) return;
  for (v = scope->variables; v != NULL; v = v->next) {
    if (!ir_var_is_thread(v) || v->init_routine.thread.init_routine != rout) continue;
    if (v->comdat_group != NULL) comdat = 1;
    weak = v->is_weak;
  }
  for (r = scope->routines; r != NULL; r = r->next) {
    if (r->is_tls_init_routine && r->function_def_number != NULL_function_def_number) tls_init = r;
  }
  ir_buf_begin(&ir_out_funcs);
  fputs("\n(function ", nf_out);
  nf_put_quoted_name(ir_rout_name(rout));
  fputs("\n  (ret void)\n  (params)", nf_out);
  if (rout->storage_class == sc_static) fputs("\n  (static)", nf_out);
  /* An inline or template variable: every unit that uses it defines the routine. Otherwise this unit alone defines it, for the
     units that declare the variable extern (their weak reference would stay null): an ordinary symbol, as gcc's, though EDG
     marks it weak (it is weak only when the variable is). */
  else if (comdat) fputs("\n  (weak)", nf_out);
  else if (weak) fputs("\n  (weak attr)", nf_out);
  if (tls_init != NULL) fprintf(nf_out, "\n  (eval (call void &\"%s\"))", ir_rout_name(tls_init));
  fputs("\n  (return))\n", nf_out);
  ir_buf_end(&ir_out_funcs);
}

static void ir_alias(const char *name, const char *target, const char *kind, int weak)
{
  if (name == NULL || target == NULL) return;
  ir_buf_begin(&ir_out_funcs);
  fputs("\n(alias ", nf_out);
  nf_put_quoted_name(name);
  fputc(' ', nf_out);
  nf_put_quoted_name(target);
  fprintf(nf_out, " %s%s)\n", kind, weak ? " weak" : "");
  ir_buf_end(&ir_out_funcs);
}

/* Contracts (docs/notes/antt-contracts.md): NFCXX_IR_CONTRACTS=FILE names a file with one form per line,
   (contract (at "FILE" LINE) (name "N") ...), written by scripts/antt-contracts.rb --ir from the magic comments of the
   source. AT is the line of the comment's last line: the contract is the one of the function defined next, the routine
   with a body whose declaration is on the nearest line below LINE in a file of that name. The module gets the form
   (contract "SYMBOL" (at ...) (name ...) ...), with the function's own symbol, after the functions; a contract with no
   function below it becomes (unsupported contract N: ...). Without the variable the IR is the same as before. */
static const char *ir_path_base(const char *p)
{
  const char *s = strrchr(p, '/');
  return s != NULL ? s + 1 : p;
}

static void ir_contracts(a_scope_ptr scope, const char *primary)
{
  const char *path = getenv("NFCXX_IR_CONTRACTS");
  FILE *f;
  char *line = NULL;
  size_t cap = 0;
  ssize_t n;
  if (path == NULL || path[0] == 0) return;
  f = fopen(path, "r");
  if (f == NULL) {
    fprintf(stderr, "nfcxx_ir: cannot read NFCXX_IR_CONTRACTS=%s\n", path);
    exit(1);
  }
  while ((n = getline(&line, &cap, f)) > 0) {
    static const char head[] = "(contract (at \"";
    char *fileq, *end;
    unsigned long long at_line, best_line = 0;
    a_routine_ptr rout, best = NULL;
    char at_file[1024];
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
    if (n == 0) continue;
    if (strncmp(line, head, sizeof head - 1) != 0 || (fileq = strchr(line + sizeof head - 1, '"')) == NULL ||
        (size_t)(fileq - (line + sizeof head - 1)) >= sizeof at_file) {
      fprintf(stderr, "nfcxx_ir: NFCXX_IR_CONTRACTS: not a (contract (at \"FILE\" LINE) ...) form: %s\n", line);
      exit(1);
    }
    memcpy(at_file, line + sizeof head - 1, (size_t)(fileq - (line + sizeof head - 1)));
    at_file[fileq - (line + sizeof head - 1)] = 0;
    at_line = strtoull(fileq + 1, &end, 10);
    if (strcmp(ir_path_base(at_file), ir_path_base(primary)) != 0) continue; /* a contract of another file of the same list */
    for (rout = scope->routines; rout != NULL; rout = rout->next) {
      a_const_char *fname = NULL, *full = NULL;
      a_line_number l = 0;
      a_boolean at_end = FALSE;
      if (rout->function_def_number == NULL_function_def_number || rout->source_corresp.decl_position.seq == 0) continue;
      if (conv_seq_to_file_and_line(rout->source_corresp.decl_position.seq, &fname, &full, &l, &at_end) == NULL || fname == NULL) continue;
      if (strcmp(ir_path_base(fname), ir_path_base(at_file)) != 0 || (unsigned long long)l <= at_line) continue;
      if (best == NULL || (unsigned long long)l < best_line) {
        best = rout;
        best_line = (unsigned long long)l;
      }
    }
    if (best == NULL) {
      const char *nm = strstr(line, "(name \"");
      char name[256] = "?";
      if (nm != NULL) {
        size_t k = 0;
        for (nm += 7; *nm != 0 && *nm != '"' && k + 1 < sizeof name; nm++) name[k++] = *nm;
        name[k] = 0;
      }
      fprintf(stdout, "(unsupported contract %s: no function is defined below %s:%llu)\n", name, at_file, at_line);
      continue;
    }
    fputs("(contract ", stdout);
    nf_out = stdout;
    nf_put_quoted_name(ir_rout_sym(best));
    fprintf(stdout, " %s\n", line + sizeof "(contract " - 1);
  }
  free(line);
  fclose(f);
}

static void ir_print_module(void);

/* Entry point. Called by back_end() when NFCXX_PATHB_MODE=ir.
   NFCXX_IR_BORROW_OUT=PATH (pathb-dump.rb --borrow-out): the module is printed twice from the one parse, by two processes: a
   child writes what `--borrow --ir-loc` prints to PATH (-fborrowck, docs/notes/pathb-borrowck.md, "Speed"), and this one prints the compile's IR as
   usual. The printer's state is all set below here, so the child's output is that of a run of its own. The child's messages
   are the compile's own, so they are dropped. This process does not wait for the child, which would hold up the compile: the
   child writes PATH.part, which becomes PATH once it is whole, and leaves an empty PATH.none when it could not write it (none of
   these when it crashed). */
void nfcxx_ir_back_end(void)
{
#if !defined(_WIN32)
  const char *borrow_out = getenv("NFCXX_IR_BORROW_OUT");
  pid_t child = -1;
  if (borrow_out != NULL && borrow_out[0] != 0) {
    fflush(stdout);
    fflush(stderr);
    child = fork();
    if (child == 0) {
      setenv("NFCXX_PATHB_BORROW", "1", 1);
      setenv("NFCXX_IR_LOC", "1", 1);
      unsetenv("NFCXX_IR_FRESH");
      unsetenv("NFCXX_IR_NOINLINE");
      unsetenv("NFCXX_IR_VEC_HELPERS");
      unsetenv("NFCXX_PATHB_STATS");
      char *part = ir_fmt("%s.part", borrow_out);
      if (freopen("/dev/null", "r", stdin) != NULL && freopen("/dev/null", "w", stderr) != NULL && freopen(part, "w", stdout) != NULL) {
        ir_print_module();
        if (fflush(stdout) == 0 && !ferror(stdout) && rename(part, borrow_out) == 0) _exit(0); /* (not exit: the front end's files are the parent's) */
      }
      if (freopen(ir_fmt("%s.none", borrow_out), "w", stdout) == NULL) _exit(EXIT_FAILURE);
      _exit(EXIT_FAILURE);
    }
  }
#endif
  ir_print_module();
}

static void ir_print_module(void)
{
  a_scope_ptr scope = il_header.primary_scope;
  const char *file_name = il_header.primary_source_file->file_name;
  const char *slash = strrchr(file_name, '/');
  a_variable_ptr var;
  an_asm_entry_ptr aep;
  a_routine_ptr rout;
  const char *ov = getenv("NFCXX_IR_OVERFLOW");

  ir_trap_overflow = ov != NULL && strcmp(ov, "trap") == 0;
  {
    const char *nw = getenv("NFCXX_IR_NSW");
    ir_nsw = nw != NULL && strcmp(nw, "1") == 0;
  }
  {
    /* NFCXX_IR_SANITIZE=undefined | CHECK[,CHECK...]: the driver's -fsanitize= (docs/notes/ubsan.md). Signed overflow is
       the one check that is off by default; the others (divide, shift, bounds, null, unreachable, float cast) are always on
       and only gain a report. */
    const char *sz = getenv("NFCXX_IR_SANITIZE");
    ir_ubsan = sz != NULL && sz[0] != 0;
    if (ir_ubsan && (strstr(sz, "undefined") != NULL || strstr(sz, "signed-integer-overflow") != NULL)) ir_trap_overflow = 1;
  }
  {
    const char *lc = getenv("NFCXX_IR_LOC");
    ir_loc = ir_ubsan || (lc != NULL && strcmp(lc, "1") == 0);
  }
  {
    const char *bf = getenv("NFCXX_PATHB_BORROW");
    ir_borrow = bf != NULL && strcmp(bf, "1") == 0;
  }
  {
    const char *sf = getenv("NFCXX_IR_SCOPES");
    ir_scopes = sf != NULL && strcmp(sf, "1") == 0;
  }
  {
    const char *fr = getenv("NFCXX_IR_FRESH");
    ir_fresh = fr != NULL && strcmp(fr, "1") == 0;
  }
  {
    const char *az = getenv("NFCXX_IR_AUTO_INIT");
    ir_auto_zero = az != NULL && strcmp(az, "zero") == 0;
    ir_auto_pattern = az != NULL && strcmp(az, "pattern") == 0;
  }
  {
    const char *nf = getenv("NFCXX_IR_NOINLINE");
    ir_noinline_attr = nf != NULL && strcmp(nf, "1") == 0;
  }
  {
    const char *ra = getenv("NFCXX_IR_RESTRICT");
    ir_restrict_attr = ra != NULL && strcmp(ra, "1") == 0;
  }
  {
    const char *vp = getenv("NFCXX_IR_VALIST_PTR");
    ir_valist_ptr = vp != NULL && strcmp(vp, "1") == 0;
  }
  {
    const char *pf = getenv("NFCXX_IR_PROOF");
    ir_proof = pf != NULL && strcmp(pf, "1") == 0;
  }
  ir_proof_decls_n = 0;
  nf_ld_blob = 1; /* long double types print as a 16-byte array in the IR */
  ir_buf_open(&ir_out_globals);
  ir_buf_open(&ir_out_types);
  ir_buf_open(&ir_out_data);
  ir_buf_open_file(&ir_out_funcs);
  ir_mod.n = 0;
  ir_ext_vars.n = 0;
  for (var = scope->variables; var != NULL; var = var->next) {
    if (!var->is_weakref && !ignore_variable_in_back_end(var) && !is_template_dependent_type(var->type)) (void)ir_var_object(var);
  }
  ir_omp_module();

  /* A weakref variable first: its target is then printed as the weak declaration the weakref makes it. */
  for (var = scope->variables; var != NULL; var = var->next) {
    if (var->is_weakref && var->aliased_variable != NULL && !ignore_variable_in_back_end(var)) (void)ir_global_op(var);
  }
  /* File-scope asm (the .incbin that defines a .cu's device image, and any other top-level asm): one (asm-decl HEX) form
     per declaration, the text in hex. pathb-ssa-build writes it into the object as it is (a pathb-text marker). */
  for (aep = scope->asm_entries; aep != NULL; aep = aep->next) {
    const char *text = aep->asm_string->variant.string.value;
    size_t k, n = (size_t)aep->asm_string->variant.string.length;
    fputs("(asm-decl ", ir_out_globals.f);
    for (k = 0; k < n; k++) fprintf(ir_out_globals.f, "%02x", (unsigned char)text[k]);
    fputs(")\n", ir_out_globals.f);
  }
  for (var = scope->variables; var != NULL; var = var->next) {
    /* Variables of a dependent type (the function parameter packs of libstdc++'s templates) have no object. */
    if (!ignore_variable_in_back_end(var) && !is_template_dependent_type(var->type) && !ir_var_is_reg(var)) (void)ir_global_op(var);
  }
  ir_nest_module();
  for (rout = scope->routines; rout != NULL; rout = rout->next) ir_reserve_name(ir_rout_sym(rout));
  for (rout = scope->routines; rout != NULL; rout = rout->next) {
    if (rout->is_tls_init_alias && rout->function_def_number == NULL_function_def_number) ir_tls_init_alias(rout, scope);
    else {
      ir_proof_record_rout(rout);
      ir_function_top(rout);
    }
  }
  if (ir_proof && ir_proof_decls_n > 0) {
    size_t i;
    ir_buf_begin(&ir_out_funcs);
    for (i = 0; i < ir_proof_decls_n; i++) {
      a_routine_ptr r = ir_proof_decls[i];
      fputs("\n(fn-decl ", nf_out);
      nf_put_quoted_name(ir_rout_sym(r));
      if (ir_proof_is_noexcept(r)) fputs(" (noexcept)", nf_out);
      ir_proof_emit_annotates(r->source_corresp.attributes, nf_out, " ");
      fputs(")", nf_out);
    }
    ir_buf_end(&ir_out_funcs);
  }
  ir_nest_entries();
  /* The intrinsic bodies the emitted ones refer to; emitting one can queue more. */
  ir_intr_draining = 1;
  { size_t i; for (i = 0; i < ir_intr_n; i++) ir_function_top(ir_intr_q[i]); }
  ir_intr_draining = 0;
  ir_intr_n = 0;
  ir_vec_routines();
  /* GNU ifunc (__attribute__((ifunc("resolver")))): an IFUNC symbol whose value is what its resolver returns, as gcc
     emits it (.type NAME, @gnu_indirect_function). The routine has no body here (ir_function skips it). A resolver that
     this unit does not define is refused by name (an unsupported top-level form). */
  for (rout = scope->routines; rout != NULL; rout = rout->next) {
    a_routine_ptr t;
    if (!rout->is_ifunc || !has_gnu_routine_supp(rout)) continue;
    t = gnu_routine_supp(rout)->aliased_routine;
    if (t != NULL && t->function_def_number != NULL_function_def_number) {
      ir_alias(ir_rout_sym(rout), ir_rout_sym(t), "ifunc", 0);
    } else if (t == NULL) {
      ir_buf_begin(&ir_out_funcs);
      fprintf(nf_out, "\n(unsupported ifunc %s: no resolver)", ir_rout_sym(rout));
      ir_buf_end(&ir_out_funcs);
    } else {
      ir_buf_begin(&ir_out_funcs);
      fprintf(nf_out, "\n(unsupported ifunc %s: resolver %s is not defined in this unit)", ir_rout_sym(rout), ir_rout_sym(t));
      ir_buf_end(&ir_out_funcs);
    }
  }
  /* GNU alias attributes: (alias NAME TARGET function|object [weak]), when the target is defined in this unit. */
  for (rout = scope->routines; rout != NULL; rout = rout->next) {
    a_routine_ptr t;
    int depth;
    if (!has_gnu_routine_supp(rout) || rout->implicit_alias || rout->is_ifunc || rout->is_weakref ||
        rout->function_def_number != NULL_function_def_number) {
      continue;
    }
    for (t = gnu_routine_supp(rout)->aliased_routine, depth = 0;      /* an alias of an alias is one of the function */
         t != NULL && depth < 64 && t->function_def_number == NULL_function_def_number && has_gnu_routine_supp(t) && !t->is_ifunc && !t->is_weakref &&
         gnu_routine_supp(t)->aliased_routine != NULL; depth++) t = gnu_routine_supp(t)->aliased_routine;
    if (t == NULL || t->function_def_number == NULL_function_def_number) continue;
    ir_alias(ir_rout_sym(rout), ir_rout_sym(t), "function", rout->is_weak);
  }
  for (var = scope->variables; var != NULL; var = var->next) {
    if (var->is_gnu_alias && !var->is_weakref && var->aliased_variable != NULL && !ignore_variable_in_back_end(var)) {
      ir_alias(ir_var_sym(var), ir_var_sym(var->aliased_variable), "object", var->is_weak);
    }
  }

  if (ir_borrow) ir_layout_flush();
  nf_out = stdout;
  /* The scalar sizes are EDG's for the target. A consumer that assumes a layout (the QBE emitter: LP64) checks them. */
  fprintf(stdout, "(ir-module \"%s\" (layout (short %llu) (int %llu) (long %llu) (long_long %llu) (pointer %llu) (float %llu) (double %llu) (long_double %llu)))\n",
          slash != NULL ? slash + 1 : file_name, (unsigned long long)targ_sizeof_short, (unsigned long long)targ_sizeof_int,
          (unsigned long long)targ_sizeof_long, (unsigned long long)targ_sizeof_long_long, (unsigned long long)targ_sizeof_pointer,
          (unsigned long long)targ_sizeof_float, (unsigned long long)targ_sizeof_double, (unsigned long long)targ_sizeof_long_double);
  ir_buf_write(&ir_out_types, stdout);
  ir_buf_write(&ir_out_globals, stdout);
  ir_buf_write(&ir_out_data, stdout);
  ir_buf_write(&ir_out_funcs, stdout);
  ir_contracts(scope, file_name);
  if (fflush(stdout) != 0 || ferror(stdout)) ir_write_failed();
  if (getenv("NFCXX_PATHB_STATS") != NULL) ir_print_stats();
}
