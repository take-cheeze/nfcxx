/* The run time of the OCaml bytecode front end (tools/ocamlbc/ocaml_lower.cpp, docs/notes/ocaml-pathb.md).

   The program is linked with OCaml's own bytecode runtime (libcamlrun.a: the GC, the primitives, the startup code).
   This file defines `caml_interprete`, so the interpreter of libcamlrun (interp.o, which defines nothing else) is not
   linked: every call of it, the program's start and the callbacks from C (caml_callback), comes here and runs the
   lowered regions.

   The state that crosses a region boundary is `struct ocst` (the layout the IR reads: sp, accu, env, extra_args, the pc
   of a raise). Everything else is the interpreter's: Caml_state->extern_sp and trapsp, return frames and trap frames
   on the OCaml stack, closures whose code pointers point into ocb_code. */
#define CAML_INTERNALS
#define CAML_NAME_SPACE
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <caml/alloc.h>
#include <caml/backtrace.h>
#include <caml/callback.h>
#include <caml/domain_state.h>
#include <caml/fail.h>
#include <caml/fix_code.h>
#include <caml/instruct.h>
#include <caml/interp.h>
#include <caml/memory.h>
#include <caml/minor_gc.h>
#include <caml/misc.h>
#include <caml/mlvalues.h>
#include <caml/signals.h>
#include <caml/stacks.h>
#include <caml/startup.h>
#include <caml/sys.h>

/* The offsets ocaml_lower.cpp writes into the IR. */
_Static_assert(offsetof(caml_domain_state, young_limit) == 0 * 8, "young_limit");
_Static_assert(offsetof(caml_domain_state, young_ptr) == 1 * 8, "young_ptr");
_Static_assert(offsetof(caml_domain_state, extern_sp) == 20 * 8, "extern_sp");
_Static_assert(offsetof(caml_domain_state, trapsp) == 21 * 8, "trapsp");
_Static_assert(Max_young_wosize == 256, "Max_young_wosize");

struct ocst {
  value *sp;
  value accu;
  value env;
  intnat extra_args;
  code_t pc; /* the instruction that raised (kStatusRaise...) */
};

enum { kStatusRaise = 1, kStatusStop = 2, kStatusNoEntry = 3, kStatusReraise = 5, kStatusRaiseNotrace = 6 };

/* The data file written by ocaml_lower. */
typedef long (*ocb_fn)(long *, long);
extern int32_t ocb_code[];
extern const size_t ocb_code_size;
extern char ocb_data[];
extern const size_t ocb_data_size;
extern const int ocb_nregions;
extern const int32_t ocb_region_start[];
extern const ocb_fn ocb_fns[];

static int32_t *region_of; /* code word -> region */
static size_t code_words;

extern int caml_callback_depth;
extern value caml_global_data;

/* ---- helpers called from the IR ------------------------------------------------------------------------------- */

/* The slow path of Alloc_small: Caml_state->young_ptr has been lowered already, the roots are on the stack
   (Setup_for_gc). Afterwards young_ptr is the new block's header. */
void ocrt_alloc_small_slow(intnat wosize) {
  caml_alloc_small_dispatch(wosize, CAML_DO_TRACK | CAML_FROM_CAML, 1, NULL);
}

value ocrt_closure_shr(value *sp, intnat nvars, value code) {
  value accu = caml_alloc_shr(2 + nvars, Closure_tag);
  for (intnat i = 0; i < nvars; i++) caml_initialize(&Field(accu, i + 2), sp[i]);
  Code_val(accu) = (code_t)code;
  Closinfo_val(accu) = Make_closinfo(0, 2);
  return accu;
}

value ocrt_closurerec_shr(value *sp, intnat blksize, intnat envofs, intnat nvars) {
  value accu = caml_alloc_shr(blksize, Closure_tag);
  for (intnat i = 0; i < nvars; i++) caml_initialize(&Field(accu, envofs + i), sp[i]);
  return accu;
}

value ocrt_makeblock_shr(value accu, value *sp, intnat wosize, intnat tag) {
  value block = caml_alloc_shr(wosize, tag);
  caml_initialize(&Field(block, 0), accu);
  for (intnat i = 1; i < wosize; i++) caml_initialize(&Field(block, i), sp[i - 1]);
  return block;
}

void ocrt_restart(struct ocst *st) {
  intnat num_args = Wosize_val(st->env) - 3;
  st->sp -= num_args;
  for (intnat i = 0; i < num_args; i++) st->sp[i] = Field(st->env, i + 3);
  st->env = Field(st->env, 2);
  st->extra_args += num_args;
}

/* GRAB with too few arguments: the partial application, then a return. `restart` is the RESTART before the GRAB. */
long ocrt_grab_partial(struct ocst *st, value restart) {
  mlsize_t num_args = 1 + st->extra_args, i;
  value *sp = st->sp;
  value accu;
  /* Setup_for_gc: env is the one root outside the stack. */
  sp -= 1;
  sp[0] = st->env;
  Caml_state->extern_sp = sp;
  accu = caml_alloc_small(num_args + 3, Closure_tag);
  sp = Caml_state->extern_sp;
  st->env = sp[0];
  sp += 1;
  Field(accu, 2) = st->env;
  for (i = 0; i < num_args; i++) Field(accu, i + 3) = sp[i];
  Code_val(accu) = (code_t)restart;
  Closinfo_val(accu) = Make_closinfo(0, 2);
  sp += num_args;
  long pc = (long)sp[0];
  st->env = sp[1];
  st->extra_args = Long_val(sp[2]);
  sp += 3;
  st->sp = sp;
  st->accu = accu;
  return pc;
}

/* GETDYNMET (and GETPUBMET without its cache): the method of `tag` in obj's table. */
value ocrt_getdynmet(value obj, value tag) {
  value meths = Field(obj, 0);
  int li = 3, hi = Field(meths, 0), mi;
  while (li < hi) {
    mi = ((li + hi) >> 1) | 1;
    if (tag < Field(meths, mi))
      hi = mi - 2;
    else
      li = mi;
  }
  return Field(meths, li - 1);
}

/* ---- the dispatcher ------------------------------------------------------------------------------------------ */

static void build_region_index(void) {
  code_words = ocb_code_size / sizeof(opcode_t);
  region_of = malloc(code_words * sizeof *region_of);
  if (region_of == NULL) caml_fatal_error("ocamlrt: out of memory");
  for (int r = 0; r < ocb_nregions; r++) {
    size_t end = r + 1 < ocb_nregions ? (size_t)ocb_region_start[r + 1] : code_words;
    for (size_t w = (size_t)ocb_region_start[r]; w < end; w++) region_of[w] = r;
  }
}

value caml_interprete(code_t prog, asize_t prog_size) {
  (void)prog_size;
  if (prog == NULL) {
    /* caml_thread_code rewrites each opcode as caml_instr_table[op] - caml_instr_base: make that the identity, so
       the code array keeps its opcodes. */
    static void *table[FIRST_UNIMPLEMENTED_OP];
    static char base[1];
    for (int i = 0; i < FIRST_UNIMPLEMENTED_OP; i++) table[i] = (void *)((uintptr_t)base + (uintptr_t)i);
    caml_init_thread_code(table, base);
    build_region_index();
    return Val_unit;
  }

  struct ocst st;
  struct longjmp_buffer raise_buf;
  struct longjmp_buffer *volatile initial_external_raise = Caml_state->external_raise;
  struct caml__roots_block *volatile initial_local_roots = Caml_state->local_roots;
  volatile intnat initial_sp_offset = (char *)Caml_state->stack_high - (char *)Caml_state->extern_sp;
  code_t pc;
  caml_callback_depth++;

  if (sigsetjmp(raise_buf.buf, 0)) {
    /* An exception raised by C code (a primitive, the GC, caml_raise_zero_divide ...). Its pc is on the stack
       already (Setup_for_c_call). */
    Caml_state->local_roots = initial_local_roots;
    st.sp = Caml_state->extern_sp;
    st.accu = Caml_state->exn_bucket;
    if (Caml_state->backtrace_active) caml_stash_backtrace(st.accu, st.sp, 0);
    goto raise_notrace;
  }
  Caml_state->external_raise = &raise_buf;

  st.sp = Caml_state->extern_sp;
  st.extra_args = 0;
  st.env = Atom(0);
  st.accu = Val_int(0);
  pc = prog;

  for (;;) {
    if (pc >= (code_t)ocb_code && pc < (code_t)ocb_code + code_words) {
      /* check_stacks and process_actions of interp.c, before every region entry. */
      if (st.sp < Caml_state->stack_threshold) {
        Caml_state->extern_sp = st.sp;
        caml_realloc_stack(Stack_threshold / sizeof(value));
        st.sp = Caml_state->extern_sp;
      }
      if (caml_something_to_do) {
        value *sp = st.sp - 6;
        sp[0] = st.accu;
        sp[1] = Val_unit;
        sp[2] = Val_unit;
        sp[3] = (value)pc;
        sp[4] = st.env;
        sp[5] = Val_long(st.extra_args);
        Caml_state->extern_sp = sp;
        caml_process_pending_actions();
        sp = Caml_state->extern_sp;
        st.accu = sp[0];
        pc = (code_t)sp[3];
        st.env = sp[4];
        st.extra_args = Long_val(sp[5]);
        st.sp = sp + 6;
      }
      size_t off = (size_t)(pc - (code_t)ocb_code);
      long next = ocb_fns[region_of[off]]((long *)&st, (long)off);
      switch (next) {
        case kStatusRaise:
        case kStatusReraise:
          if (Caml_state->backtrace_active) {
            *--st.sp = (value)st.pc;
            caml_stash_backtrace(st.accu, st.sp, next == kStatusReraise);
          }
          goto raise_notrace;
        case kStatusRaiseNotrace:
          goto raise_notrace;
        case kStatusStop:
          goto stop;
        case kStatusNoEntry:
          caml_fatal_error("ocamlrt: no entry at code offset %ld", (long)off);
        default:
          pc = (code_t)next;
          continue;
      }
    } else {
      /* Code outside the program: callback.c's callback_code (ACC n, APPLY n, POP 1, STOP). */
      switch (pc[0]) {
        case ACC:
          st.accu = st.sp[pc[1]];
          pc += 2;
          continue;
        case APPLY:
          st.extra_args = pc[1] - 1;
          st.env = st.accu;
          pc = Code_val(st.accu);
          continue;
        case POP:
          st.sp += pc[1];
          pc += 2;
          continue;
        case STOP:
          goto stop;
        default:
          caml_fatal_error("ocamlrt: opcode %d outside the program's code", (int)pc[0]);
      }
    }

  raise_notrace:
    if ((char *)Caml_state->trapsp >= (char *)Caml_state->stack_high - initial_sp_offset) {
      Caml_state->external_raise = initial_external_raise;
      Caml_state->extern_sp = (value *)((char *)Caml_state->stack_high - initial_sp_offset);
      caml_callback_depth--;
      return Make_exception_result(st.accu);
    }
    st.sp = Caml_state->trapsp;
    pc = Trap_pc(st.sp);
    Caml_state->trapsp = st.sp + Long_val(Trap_link_offset(st.sp));
    st.env = st.sp[2];
    st.extra_args = Long_val(st.sp[3]);
    st.sp += 4;
  }

stop:
  Caml_state->external_raise = initial_external_raise;
  Caml_state->extern_sp = st.sp;
  caml_callback_depth--;
  return st.accu;
}

int main(int argc, char **argv) {
  (void)argc;
  caml_startup_code((code_t)ocb_code, ocb_code_size, ocb_data, ocb_data_size, NULL, 0, 0, argv);
  caml_do_exit(0);
  return 0;
}
