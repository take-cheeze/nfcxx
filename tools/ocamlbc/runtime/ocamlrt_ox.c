/* The run time of the OCaml bytecode front end for OxCaml (tools/ocamlbc/ocaml_lower.cpp, docs/notes/ocaml-pathb.md).

   The OxCaml counterpart of ocamlrt.c (OCaml 4.14). The program is linked with OxCaml's bytecode runtime
   (libcamlrun.a: the GC, domains, fibers, the primitives, the startup code). This file defines
   `caml_bytecode_interpreter`, so interp.o (which defines nothing else) is not linked: the program's start, every
   callback from C and every domain's entry come here and run the lowered regions.

   The state that crosses a region boundary is `struct ocst`: sp, accu, env, extra_args, the pc of a raise or of an
   instruction the dispatcher runs itself, and Caml_state (thread-local, so the regions get it from here).
   Everything else is the interpreter's (runtime/interp.c): the current fiber's stack and its sp
   (Caml_state->current_stack), trap frames linked by Caml_state->trap_sp_off, return frames, closures whose code
   pointers point into ocb_code. The instructions the regions hand back (kStatusInterp: the effect handler and
   stack-switching instructions, MAKE_FAUX_MIXEDBLOCK) and the return at the top of a fiber's stack follow interp.c's
   definitions. */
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
#include <caml/domain.h>
#include <caml/domain_state.h>
#include <caml/fail.h>
#include <caml/fiber.h>
#include <caml/fix_code.h>
#include <caml/instruct.h>
#include <caml/interp.h>
#include <caml/memory.h>
#include <caml/minor_gc.h>
#include <caml/misc.h>
#include <caml/mlvalues.h>
#include <caml/signals.h>
#include <caml/startup.h>
#include <caml/sys.h>

/* The offsets ocaml_lower.cpp writes into the IR. */
_Static_assert(offsetof(caml_domain_state, young_limit) == 0 * 8, "young_limit");
_Static_assert(offsetof(caml_domain_state, young_ptr) == 1 * 8, "young_ptr");
_Static_assert(offsetof(caml_domain_state, current_stack) == 5 * 8, "current_stack");
_Static_assert(offsetof(caml_domain_state, action_pending) == 11 * 8, "action_pending");
_Static_assert(offsetof(caml_domain_state, trap_sp_off) == 71 * 8, "trap_sp_off");
_Static_assert(offsetof(struct stack_info, sp) == 0 * 8, "stack_info.sp");
_Static_assert(offsetof(struct stack_info, handler) == 2 * 8, "stack_info.handler");
_Static_assert(Stack_padding_word == 0, "Stack_high is the handler's address");
_Static_assert(Max_young_wosize == 256, "Max_young_wosize");
_Static_assert(Make_closinfo(0, 2, 1) == ((1UL << 55) + 5), "Make_closinfo");

/* What ocamlc -output-complete-exe would generate. APPENDED: the debug events are in a trailer after the
   executable (ocaml-build.sh appends it), which backtraces read. */
const enum caml_byte_program_mode caml_byte_program_mode = APPENDED;
#ifndef OCRT_STDLIB_DIR
#define OCRT_STDLIB_DIR "/usr/local/lib/ocaml"
#endif
const char_os *caml_runtime_standard_library_default = OCRT_STDLIB_DIR;

struct ocst {
  value *sp;
  value accu;
  value env;
  intnat extra_args;
  code_t pc; /* the instruction that raised (kStatusRaise...) or that the dispatcher runs (kStatusInterp) */
  caml_domain_state *cs;
};

enum {
  kStatusRaise = 1,
  kStatusStop = 2,
  kStatusNoEntry = 3,
  kStatusReraise = 5,
  kStatusRaiseNotrace = 6,
  kStatusInterp = 7,
  kStatusFiberReturn = 9
};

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

/* Stack_threshold_ptr(stk) - stk, in bytes: the same for every fiber (the guard pages, if any, are a whole number of
   pages). The regions add it to Caml_state->current_stack. */
intnat ocrt_stack_threshold_off;

/* ---- helpers called from the IR ------------------------------------------------------------------------------- */

/* The slow path of Alloc_small: young_ptr has been lowered already, the roots are on the stack (Setup_for_gc).
   Afterwards young_ptr is the new block's header. */
void ocrt_alloc_small_slow(intnat wosize) {
  caml_alloc_small_dispatch(Caml_state, wosize, CAML_DO_TRACK | CAML_FROM_CAML, 1, NULL);
}

value ocrt_closure_shr(value *sp, intnat nvars, value code) {
  value accu = caml_alloc_shr(2 + nvars, Closure_tag);
  for (intnat i = 0; i < nvars; i++) caml_initialize(&Field(accu, i + 2), sp[i]);
  Code_val(accu) = (code_t)code;
  Closinfo_val(accu) = Make_closinfo(0, 2, 1);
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

/* GRAB with too few arguments: the partial application, then do_return. `restart` is the RESTART before the GRAB.
   Returns the code pointer to go on at, or kStatusFiberReturn at the top of a fiber's stack. */
long ocrt_grab_partial(struct ocst *st, value restart) {
  caml_domain_state *cs = st->cs;
  mlsize_t num_args = 1 + st->extra_args, i;
  value *sp = st->sp;
  value accu;
  /* Setup_for_gc: env is the one root outside the stack. */
  sp -= 1;
  sp[0] = st->env;
  cs->current_stack->sp = sp;
  accu = caml_alloc_small(num_args + 3, Closure_tag);
  sp = cs->current_stack->sp;
  st->env = sp[0];
  sp += 1;
  Field(accu, 2) = st->env;
  for (i = 0; i < num_args; i++) Field(accu, i + 3) = sp[i];
  Code_val(accu) = (code_t)restart;
  Closinfo_val(accu) = Make_closinfo(0, 2, 1);
  sp += num_args;
  st->accu = accu;
  if (sp == Stack_high(cs->current_stack)) {
    st->sp = sp;
    return kStatusFiberReturn;
  }
  long pc = (long)sp[0];
  st->env = sp[1];
  st->extra_args = Long_val(sp[2]);
  sp += 3;
  st->sp = sp;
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

/* What to do on the resumed stack after a context switch to a continuation (interp.c). */
enum resume_action { Resume_call_fn, Resume_return, Resume_raise, Resume_reraise };

extern value caml_restore_raw_backtrace(value exn, value backtrace);

/* interp.c's Setup_for_c_call / Restore_after_c_call around the runtime calls of the instructions below; `pc` is the
   address after the opcode, as in interp.c. */
#define Setup_for_c_call \
  { sp -= 2; sp[0] = env; sp[1] = (value)(pc + 1); cs->current_stack->sp = sp; }
#define Restore_after_c_call \
  { sp = cs->current_stack->sp; env = *sp; sp += 2; caml_update_young_limit_after_c_call(cs); }

value caml_bytecode_interpreter(code_t prog, asize_t prog_size, value initial_env, intnat initial_extra_args) {
  (void)prog_size;
  if (prog == NULL) {
    /* caml_thread_code rewrites each opcode as caml_instr_table[op] - caml_instr_base: make that the identity, so
       the code array keeps its opcodes. Then what interp.c's initialization does. */
    static void *table[FIRST_UNIMPLEMENTED_OP];
    static char base[1];
    for (int i = 0; i < FIRST_UNIMPLEMENTED_OP; i++) table[i] = (void *)((uintptr_t)base + (uintptr_t)i);
    caml_init_thread_code((const void *const *)table, base);
    build_region_index();
    caml_register_generational_global_root(&caml_global_data);
    caml_init_callbacks();
    return Val_unit;
  }

  caml_domain_state *cs = Caml_state;
  ocrt_stack_threshold_off = (char *)Stack_threshold_ptr(cs->current_stack) - (char *)cs->current_stack;

  /* The registers: sp, accu, env, extra_args live in st while a region runs and in these locals in between. */
  struct ocst st;
  value *sp;
  value accu, env;
  intnat extra_args;
  code_t pc;
  value resume_fn = Val_unit, resume_arg = Val_unit;
  enum resume_action resume_action = Resume_return;
  struct stack_info *resume_tail = NULL;

  volatile value raise_exn_bucket = Val_unit;
  volatile value raise_async_exn_bucket = Val_unit;
  struct longjmp_buffer raise_buf, raise_async_buf;
  struct caml_exception_context exception_ctx = {&raise_buf, cs->local_roots, &raise_exn_bucket,
                                                  cs->current_stack->id};
  struct caml_exception_context exception_ctx_async = {&raise_async_buf, cs->local_roots, &raise_async_exn_bucket,
                                                        cs->current_stack->id};
  struct caml_exception_context *volatile initial_external_raise = cs->external_raise;
  struct caml_exception_context *volatile initial_external_raise_async = cs->external_raise_async;
  volatile intnat initial_trap_sp_off = cs->trap_sp_off;
  volatile intnat initial_stack_words = Stack_high(cs->current_stack) - cs->current_stack->sp;

  if (sigsetjmp(raise_buf.buf, 0)) {
    /* An exception raised by C code (a primitive, the GC, caml_raise_zero_divide ...). Its pc is on the stack
       already (Setup_for_c_call). */
    cs = Caml_state;
    sp = cs->current_stack->sp;
    accu = raise_exn_bucket;
    if (caml_backtrace_active) caml_stash_backtrace(accu, sp, 0);
    goto raise_notrace;
  }
  cs->external_raise = &exception_ctx;

  if (sigsetjmp(raise_async_buf.buf, 0)) {
    /* An asynchronous exception: it skips the handlers of this invocation (interp.c). */
    cs = Caml_state;
    sp = cs->current_stack->sp;
    accu = raise_async_exn_bucket;
    if (caml_backtrace_active) caml_stash_backtrace(accu, sp, 0);
    cs->external_raise = initial_external_raise;
    cs->external_raise_async = initial_external_raise_async;
    cs->trap_sp_off = initial_trap_sp_off;
    cs->current_stack->sp = Stack_high(cs->current_stack) - initial_stack_words;
    return Make_exception_result(accu);
  }
  cs->external_raise_async = &exception_ctx_async;

  cs->trap_sp_off = 1;
  sp = cs->current_stack->sp;
  pc = prog;
  extra_args = initial_extra_args;
  env = initial_env;
  accu = Val_int(0);

  for (;;) {
  check_stacks:
    if (!(pc >= (code_t)ocb_code && pc < (code_t)ocb_code + code_words)) {
      /* Code outside the program: callback.c's callback_code, { STOP }. */
      if (*pc == STOP) goto stop;
      caml_fatal_error("ocamlrt: opcode %d outside the program's code", (int)*pc);
    }
    /* check_stacks and CHECK_SIGNALS / process_signal of interp.c, before every region entry. */
    if (sp < Stack_threshold_ptr(cs->current_stack)) {
      cs->current_stack->sp = sp;
      if (!caml_try_realloc_stack(Stack_threshold_words)) {
        sp -= 2;
        sp[0] = env;
        sp[1] = (value)(pc + 1);
        cs->current_stack->sp = sp;
        caml_raise_stack_overflow();
      }
      sp = cs->current_stack->sp;
    }
    if (Caml_check_gc_interrupt(cs)) {
      /* Setup_for_event: accu + a C_CALL frame + a RETURN 1 frame. */
      sp -= 6;
      sp[0] = accu;
      sp[1] = Val_unit;
      sp[2] = Val_unit;
      sp[3] = (value)pc;
      sp[4] = env;
      sp[5] = Val_long(extra_args);
      cs->current_stack->sp = sp;
      caml_process_pending_actions();
      sp = cs->current_stack->sp;
      accu = sp[0];
      pc = (code_t)sp[3];
      env = sp[4];
      extra_args = Long_val(sp[5]);
      sp += 6;
    }
    ocrt_stack_threshold_off = (char *)Stack_threshold_ptr(cs->current_stack) - (char *)cs->current_stack;
    {
      size_t off = (size_t)(pc - (code_t)ocb_code);
      st.sp = sp;
      st.accu = accu;
      st.env = env;
      st.extra_args = extra_args;
      st.cs = cs;
      long next = ocb_fns[region_of[off]]((long *)&st, (long)off);
      sp = st.sp;
      accu = st.accu;
      env = st.env;
      extra_args = st.extra_args;
      switch (next) {
        case kStatusRaise:
        case kStatusReraise:
          if (caml_backtrace_active) {
            *--sp = (value)st.pc;
            caml_stash_backtrace(accu, sp, next == kStatusReraise);
          }
          goto raise_notrace;
        case kStatusRaiseNotrace:
          goto raise_notrace;
        case kStatusStop:
          goto stop;
        case kStatusNoEntry:
          caml_fatal_error("ocamlrt: no entry at code offset %ld", (long)off);
        case kStatusFiberReturn:
          goto fiber_return;
        case kStatusInterp:
          pc = st.pc;
          goto interp_one;
        default:
          pc = (code_t)next;
          continue;
      }
    }

  /* The instructions the regions hand back, as interp.c runs them. pc is the opcode's address; interp.c's pc is the
     address after it (`pc + 1` below). */
  interp_one: {
    opcode_t op = *pc;
    pc++;
    switch (op) {
      case MAKE_FAUX_MIXEDBLOCK: {
        mlsize_t wosize = *pc++;
        tag_t tag = *pc++;
        /* The major heap whatever the size: caml_alloc_shr_reserved and caml_initialize never trigger a GC. */
        value block = caml_alloc_shr_reserved(wosize, tag, Faux_mixed_block_sentinel);
        caml_initialize(&Field(block, 0), accu);
        for (mlsize_t i = 1; i < wosize; i++) caml_initialize(&Field(block, i), *sp++);
        accu = block;
        continue;
      }
      case CONTINUE:
      case DISCONTINUE:
        resume_action = op == CONTINUE ? Resume_return : Resume_raise;
        resume_arg = sp[0];
        resume_tail = Ptr_val(Field(accu, 1));
        Setup_for_c_call;
        accu = caml_continuation_use_noexc(accu);
        Restore_after_c_call;
        sp -= 4;
        sp[0] = Val_long(cs->trap_sp_off);
        sp[1] = Val_long(0);
        sp[2] = (value)pc;
        sp[3] = env;
        sp[4] = Val_long(extra_args);
        goto do_resume;
      case DISCONTINUE_WITH_BACKTRACE: {
        value bt = sp[1];
        resume_action = Resume_reraise;
        resume_arg = sp[0];
        resume_tail = Ptr_val(Field(accu, 1));
        Setup_for_c_call;
        caml_restore_raw_backtrace(resume_arg, bt);
        accu = caml_continuation_use_noexc(accu);
        Restore_after_c_call;
        sp -= 3;
        sp[0] = Val_long(cs->trap_sp_off);
        sp[1] = Val_long(0);
        sp[2] = (value)pc;
        sp[3] = env;
        sp[4] = Val_long(extra_args);
        goto do_resume;
      }
      case CONTINUETERM:
      case DISCONTINUETERM:
        resume_action = op == CONTINUETERM ? Resume_return : Resume_raise;
        resume_arg = sp[0];
        resume_tail = Ptr_val(Field(accu, 1));
        Setup_for_c_call;
        accu = caml_continuation_use_noexc(accu);
        Restore_after_c_call;
        sp = sp + *pc - 2;
        sp[0] = Val_long(cs->trap_sp_off);
        sp[1] = Val_long(extra_args);
        goto do_resume;
      case DISCONTINUE_WITH_BACKTRACETERM: {
        value bt = sp[1];
        resume_action = Resume_reraise;
        resume_arg = sp[0];
        resume_tail = Ptr_val(Field(accu, 1));
        Setup_for_c_call;
        caml_restore_raw_backtrace(resume_arg, bt);
        accu = caml_continuation_use_noexc(accu);
        Restore_after_c_call;
        sp = sp + *pc - 2;
        sp[0] = Val_long(cs->trap_sp_off);
        sp[1] = Val_long(extra_args);
        goto do_resume;
      }
      case PERFORM: {
        value cont;
        struct stack_info *old_stack = cs->current_stack;
        struct stack_info *parent_stack = Stack_parent(old_stack);
        if (Stack_handle_effect(old_stack) == Val_unit) {
          Setup_for_c_call;
          accu = caml_make_unhandled_effect_exn(accu);
          Restore_after_c_call;
          if (caml_backtrace_active) {
            *--sp = (value)(pc - 1);
            caml_stash_backtrace(accu, sp, 0);
          }
          goto raise_notrace;
        }
        /* Alloc_small with Enter_gc (Setup_for_gc: accu, env, pc). */
        sp -= 3;
        sp[0] = accu;
        sp[1] = env;
        sp[2] = (value)pc;
        cs->current_stack->sp = sp;
        cont = caml_alloc_small(2, Cont_tag);
        sp = cs->current_stack->sp;
        accu = sp[0];
        env = sp[1];
        sp += 3;
        old_stack = cs->current_stack;
        parent_stack = Stack_parent(old_stack);

        sp -= 4;
        sp[0] = Val_long(cs->trap_sp_off);
        sp[1] = (value)pc;
        sp[2] = env;
        sp[3] = Val_long(extra_args);

        old_stack->sp = sp;
        cs->current_stack = parent_stack;
        caml_fiber_switched();
        sp = parent_stack->sp;
        Stack_parent(old_stack) = NULL;
        Cont_fiber(cont) = Val_ptr(old_stack);
        Cont_last_fiber(cont) = Val_ptr(old_stack);

        cs->trap_sp_off = Long_val(sp[0]);
        extra_args = Long_val(sp[1]);
        sp--;
        sp[0] = accu;
        sp[1] = cont;
        sp[2] = Val_ptr(old_stack);
        accu = Stack_handle_effect(old_stack);
        pc = Code_val(accu);
        env = accu;
        extra_args += 2;
        continue;
      }
      case REPERFORMTERM: {
        value eff = accu;
        value cont = sp[0];
        struct stack_info *cont_tail = Ptr_val(sp[1]);
        struct stack_info *self = cs->current_stack;
        struct stack_info *parent = Stack_parent(cs->current_stack);
        sp = sp + *pc - 2;
        sp[0] = Val_long(cs->trap_sp_off);
        sp[1] = Val_long(extra_args);
        if (Stack_handle_effect(self) == Val_unit) {
          Setup_for_c_call;
          resume_arg = caml_make_unhandled_effect_exn(eff);
          accu = caml_continuation_use(cont);
          Restore_after_c_call;
          resume_action = Resume_raise;
          resume_tail = cont_tail;
          goto do_resume;
        }
        self->sp = sp;
        cs->current_stack = parent;
        sp = parent->sp;
        caml_fiber_switched();
        Stack_parent(self) = NULL;
        Stack_parent(cont_tail) = self;
        Field(cont, 1) = Val_ptr(self);
        cs->trap_sp_off = Long_val(sp[0]);
        extra_args = Long_val(sp[1]);
        sp--;
        sp[0] = eff;
        sp[1] = cont;
        sp[2] = Val_ptr(self);
        accu = Stack_handle_effect(self);
        pc = Code_val(accu);
        env = accu;
        extra_args += 2;
        continue;
      }
      case WITH_STACK:
      case WITH_STACK_PREEMPTIBLE: {
        int pre = op == WITH_STACK_PREEMPTIBLE;
        value valuec = accu;
        value exnc = sp[0];
        value effc = sp[1];
        value htick = pre ? sp[2] : Val_unit;
        Setup_for_c_call;
        accu = pre ? caml_alloc_stack_preemptible(valuec, exnc, effc, htick) : caml_alloc_stack(valuec, exnc, effc);
        Restore_after_c_call;
        resume_action = Resume_call_fn;
        resume_fn = sp[2 + pre];
        resume_arg = sp[3 + pre];
        resume_tail = NULL;
        sp += 4 + pre - 5;
        sp[0] = Val_long(cs->trap_sp_off);
        sp[1] = Val_long(0);
        sp[2] = (value)pc;
        sp[3] = env;
        sp[4] = Val_long(extra_args);
        goto do_resume;
      }
      default:
        caml_fatal_error("ocamlrt: instruction %d handed to the dispatcher", (int)op);
    }
  }

  do_resume: {
    struct stack_info *stk = Ptr_val(accu);
    if (stk == NULL) {
      Setup_for_c_call;
      caml_raise_continuation_already_resumed();
    }
    if (resume_tail == NULL) resume_tail = stk;
    Stack_parent(resume_tail) = cs->current_stack;
    cs->current_stack->sp = sp;
    cs->current_stack = stk;
    sp = cs->current_stack->sp;
    caml_fiber_switched();
    cs->trap_sp_off = Long_val(sp[0]);
    switch (resume_action) {
      case Resume_call_fn:
        sp[0] = resume_arg;
        accu = resume_fn;
        pc = Code_val(accu);
        env = accu;
        extra_args = 0;
        continue;
      case Resume_return:
        accu = resume_arg;
        pc = (code_t)sp[1];
        env = sp[2];
        extra_args = Long_val(sp[3]);
        sp += 4;
        continue;
      case Resume_raise:
      case Resume_reraise:
        accu = resume_arg;
        if (caml_backtrace_active) caml_stash_backtrace(accu, sp, resume_action == Resume_reraise);
        goto raise_notrace;
    }
  }

  /* do_return at the top of a fiber's stack: back to the parent fiber, into the handler's value case. */
  fiber_return: {
    struct stack_info *old_stack = cs->current_stack;
    struct stack_info *parent_stack = Stack_parent(old_stack);
    value hval = Stack_handle_value(old_stack);
    cs->current_stack = parent_stack;
    sp = cs->current_stack->sp;
    caml_free_stack(old_stack);
    caml_fiber_switched();
    cs->trap_sp_off = Long_val(sp[0]);
    extra_args = Long_val(sp[1]);
    sp++;
    sp[0] = accu;
    accu = hval;
    pc = Code_val(accu);
    env = accu;
    continue;
  }

  raise_notrace:
    if (cs->trap_sp_off > 0) {
      if (Stack_handle_exception(cs->current_stack) == Val_unit) {
        cs->external_raise = initial_external_raise;
        cs->external_raise_async = initial_external_raise_async;
        cs->trap_sp_off = initial_trap_sp_off;
        cs->current_stack->sp = Stack_high(cs->current_stack) - initial_stack_words;
        return Make_exception_result(accu);
      } else {
        /* The exception leaves the fiber: into the handler's exception case on the parent fiber. */
        struct stack_info *old_stack = cs->current_stack;
        struct stack_info *parent_stack = Stack_parent(old_stack);
        value hexn = Stack_handle_exception(old_stack);
        old_stack->sp = sp;
        cs->current_stack = parent_stack;
        sp = cs->current_stack->sp;
        caml_fiber_switched();
        caml_free_stack(old_stack);
        cs->trap_sp_off = Long_val(sp[0]);
        extra_args = Long_val(sp[1]);
        sp++;
        sp[0] = accu;
        accu = hexn;
        pc = Code_val(accu);
        env = accu;
        continue;
      }
    }
    sp = Stack_high(cs->current_stack) + cs->trap_sp_off;
    pc = Trap_pc(sp);
    cs->trap_sp_off = Long_val(Trap_link(sp));
    env = sp[2];
    extra_args = Long_val(sp[3]);
    sp += 4;
    goto check_stacks;
  }

stop:
  cs->external_raise = initial_external_raise;
  cs->external_raise_async = initial_external_raise_async;
  cs->trap_sp_off = initial_trap_sp_off;
  cs->current_stack->sp = sp;
  return accu;
}

int main(int argc, char **argv) {
  (void)argc;
  caml_startup_code((code_t)ocb_code, ocb_code_size, ocb_data, ocb_data_size, NULL, 0, 0,
                    (char_os const *const *)argv);
  caml_do_exit(0);
  return 0;
}
