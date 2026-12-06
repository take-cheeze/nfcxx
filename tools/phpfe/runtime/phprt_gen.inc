/* Generators (Zend/zend_generators.c): a call of a generator function makes a Generator (phprt_gen_new) holding its
 * arguments; the first resume calls the function again on the generator's own stack (a ucontext), where the body runs
 * until a yield switches back to the resumer. The try handlers the body pushed are set aside while it is suspended
 * (they live in the one handler stack), and an exception out of the body is rethrown by the resumer. Included at the end
 * of phprt_obj.c. */
#include <sys/mman.h>
#include <ucontext.h>

#define GEN_STACK (8u << 20) /* reserved, not committed (MAP_NORESERVE) */

enum { GEN_NEW, GEN_SUSPENDED, GEN_RUNNING, GEN_DONE };

typedef struct PGen {
  PFn fn;
  PV *args;
  int nargs;
  PObj *self;
  PClass *called;
  ucontext_t ctx, caller;
  char *stack;
  int state;
  int past_first;      /* resumed after its first yield: rewind() fails */
  int threw;           /* ended by an exception: no return value */
  PV key, value, sent, retval;
  int64_t largest_key; /* the auto keys continue from the largest integer key */
  PV exc;              /* the exception out of the body, for the resumer */
  int has_exc;
  PV throw_in;         /* Generator::throw's exception, thrown at the yield */
  int throw_pending;
  jmp_buf *saved_h;    /* the body's handlers while suspended */
  int *saved_sil;
  int nsaved, capsaved;
  int base;            /* nhandlers when resumed */
  struct PGen *prev;   /* the generator running when this one was resumed */
} PGen;

static PGen *cur_gen;
static PV *gen_starting_args;
static PClass *generator_class;

int phprt_gen_starting(PV *args) {
  if (gen_starting_args && gen_starting_args == args) {
    gen_starting_args = NULL;
    return 1;
  }
  return 0;
}

void phprt_gen_new(PV *ret, PFn fn, PV *args, int nargs, PObj *self, PClass *called) {
  PGen *g = xalloc(sizeof *g);
  memset(g, 0, sizeof *g);
  g->fn = fn;
  g->nargs = nargs;
  g->args = xalloc(sizeof(PV) * (size_t)(nargs ? nargs : 1));
  for (int i = 0; i < nargs; i++) {
    if (args[i].tag == PHP_REFERENCE) {
      ref_of(&args[i])->rc++;
      g->args[i] = args[i];
    } else {
      g->args[i] = pv_copy(&args[i]);
    }
  }
  g->self = self;
  g->called = called;
  g->largest_key = -1;
  PObj *o = new_obj(generator_class);
  o->native = g;
  set_pobj(ret, o);
}

static void gen_main(void) {
  PGen *volatile g = cur_gen;
  jmp_buf *jb = phprt_try_push();
  if (setjmp(*jb) == 0) {
    gen_starting_args = g->args;
    g->fn(&g->retval, g->args, g->nargs, g->self, g->called);
    phprt_try_pop();
  } else {
    g->exc = cur_exc;
    set_null(&cur_exc);
    g->has_exc = 1;
    g->threw = 1;
  }
  g->state = GEN_DONE;
  set_null(&g->key);
  set_null(&g->value);
  nhandlers = g->base;
  cur_gen = g->prev;
  setcontext(&g->caller);
}

/* Runs G until its next yield or its end; an exception out of it is thrown here. */
static void gen_resume(PGen *g) {
  if (g->state == GEN_RUNNING) phprt_fatal("Error", "Cannot resume an already running generator");
  if (g->state == GEN_DONE) return;
  int line = phprt_line, cline = phprt_caller_line, strict = phprt_strict;
  const char *file = phprt_file;
  PClass *scope = phprt_scope;
  g->base = nhandlers;
  while (nhandlers + g->nsaved > caphandlers) {
    caphandlers = caphandlers ? caphandlers * 2 : 16;
    handlers = realloc(handlers, sizeof(jmp_buf) * (size_t)caphandlers);
    handler_silence = realloc(handler_silence, sizeof(int) * (size_t)caphandlers);
  }
  if (g->nsaved) {
    memcpy(&handlers[nhandlers], g->saved_h, sizeof(jmp_buf) * (size_t)g->nsaved);
    memcpy(&handler_silence[nhandlers], g->saved_sil, sizeof(int) * (size_t)g->nsaved);
    nhandlers += g->nsaved;
    g->nsaved = 0;
  }
  g->prev = cur_gen;
  cur_gen = g;
  if (g->state == GEN_NEW) {
    g->stack = mmap(NULL, GEN_STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (g->stack == MAP_FAILED) {
      fflush(stdout);
      fprintf(stderr, "PHP Fatal error:  out of memory for a generator's stack\n");
      exit(255);
    }
    getcontext(&g->ctx);
    g->ctx.uc_stack.ss_sp = g->stack;
    g->ctx.uc_stack.ss_size = GEN_STACK;
    g->ctx.uc_link = NULL;
    makecontext(&g->ctx, gen_main, 0);
  } else {
    g->past_first = 1;
  }
  g->state = GEN_RUNNING;
  swapcontext(&g->caller, &g->ctx);
  phprt_line = line;
  phprt_caller_line = cline;
  phprt_strict = strict;
  phprt_file = file;
  phprt_scope = scope;
  if (g->state == GEN_DONE && g->stack) {
    munmap(g->stack, GEN_STACK);
    g->stack = NULL;
  }
  if (g->has_exc) {
    g->has_exc = 0;
    PV e = g->exc;
    set_null(&g->exc);
    phprt_throw(&e);
  }
}

/* In the body: KEY => VALUE out to the resumer; the value sent back (or an exception thrown in) when resumed. */
static void gen_suspend(PGen *g, PV *sent_out) {
  int n = nhandlers - g->base;
  if (n > g->capsaved) {
    g->capsaved = n * 2;
    g->saved_h = realloc(g->saved_h, sizeof(jmp_buf) * (size_t)g->capsaved);
    g->saved_sil = realloc(g->saved_sil, sizeof(int) * (size_t)g->capsaved);
  }
  memcpy(g->saved_h, &handlers[g->base], sizeof(jmp_buf) * (size_t)n);
  memcpy(g->saved_sil, &handler_silence[g->base], sizeof(int) * (size_t)n);
  g->nsaved = n;
  nhandlers = g->base;
  int line = phprt_line, strict = phprt_strict;
  const char *file = phprt_file;
  PClass *scope = phprt_scope;
  g->state = GEN_SUSPENDED;
  cur_gen = g->prev;
  swapcontext(&g->ctx, &g->caller);
  /* resumed (gen_resume set cur_gen and restored the handlers) */
  phprt_line = line;
  phprt_strict = strict;
  phprt_file = file;
  phprt_scope = scope;
  if (g->throw_pending) {
    g->throw_pending = 0;
    PV e = g->throw_in;
    set_null(&g->throw_in);
    phprt_throw(&e);
  }
  if (sent_out) *sent_out = g->sent;
  set_null(&g->sent);
}

static PGen *running_gen(void) {
  if (!cur_gen) phprt_fatal("Error", "Cannot yield outside a generator");
  return cur_gen;
}

void phprt_yield(PV *dst, const PV *key, const PV *value) {
  PGen *g = running_gen();
  if (key) {
    g->key = pv_copy(key);
    if (g->key.tag == PHP_LONG && g->key.v > g->largest_key) g->largest_key = g->key.v;
  } else {
    set_long(&g->key, ++g->largest_key);
  }
  if (value) g->value = pv_copy(value);
  else set_null(&g->value);
  PV sent = {0};
  set_null(&sent);
  gen_suspend(g, &sent);
  phprt_assign(dst, &sent);
}

static PGen *gen_of(const PV *v) {
  const PV *d = deref(v);
  if (d->tag == PHP_OBJECT && obj(d)->cls == generator_class) return obj(d)->native;
  return NULL;
}

static void gen_ensure(PGen *g) {
  if (g->state == GEN_NEW) gen_resume(g);
}

/* yield from: the inner generator's (or array's, or Traversable's) keys and values, then its return value. */
void phprt_yield_from(PV *dst, const PV *src) {
  PGen *g = running_gen();
  const PV *s = deref(src);
  PGen *in = gen_of(s);
  if (in) {
    if (in == g) phprt_fatal("Error", "Impossible to yield from the Generator being currently run");
    gen_ensure(in);
    while (in->state != GEN_DONE) {
      g->key = pv_copy(&in->key);
      g->value = pv_copy(&in->value);
      PV sent = {0};
      set_null(&sent);
      /* an exception thrown into the outer generator goes into the inner one */
      int n = nhandlers - g->base;
      (void)n;
      if (setjmp(*(jmp_buf *)phprt_try_push()) != 0) {
        /* Generator::throw on the outer one: thrown in the inner one */
        PV e = cur_exc;
        set_null(&cur_exc);
        in->throw_in = e;
        in->throw_pending = 1;
        gen_resume(in);
        continue;
      }
      gen_suspend(g, &sent);
      phprt_try_pop();
      in->sent = sent;
      gen_resume(in);
    }
    if (in->threw) set_null(dst);
    else phprt_assign(dst, &in->retval);
    return;
  }
  if (s->tag == PHP_ARRAY) {
    PArr *a = arr(s);
    a->rc++;
    for (int64_t e = 0; e < a->n; e++) {
      if (a->vals[e].tag == PHP_UNDEF) continue;
      g->key = pv_copy(&a->keys[e]);
      g->value = pv_copy(&a->vals[e]);
      gen_suspend(g, NULL);
    }
    set_null(dst);
    return;
  }
  if (s->tag == PHP_OBJECT && instance_of_class(obj(s)->cls, lookup_class("Traversable", 11))) {
    PV it = {0}, pos = {0}, k = {0}, v = {0};
    set_null(&k);
    set_null(&v);
    phprt_fe_reset(&it, &pos, s);
    while (phprt_fe_fetch(&it, &pos, &k, &v)) {
      g->key = pv_copy(&k);
      g->value = pv_copy(&v);
      gen_suspend(g, NULL);
    }
    set_null(dst);
    return;
  }
  phprt_fatal("Error", "Can use \"yield from\" only with arrays and Traversables");
}

/* foreach over a generator: rewind() unless it has ended */
void phprt_gen_traverse(PObj *o) {
  PGen *g = o->native;
  if (g->state == GEN_DONE) phprt_fatal("Exception", "Cannot traverse an already closed generator");
}

/* ---- the Generator class */
static void m_gen_current(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)args, (void)nargs, (void)called;
  PGen *g = self->native;
  gen_ensure(g);
  if (g->state == GEN_DONE) set_null(ret);
  else *ret = pv_copy(&g->value);
}
static void m_gen_key(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)args, (void)nargs, (void)called;
  PGen *g = self->native;
  gen_ensure(g);
  if (g->state == GEN_DONE) set_null(ret);
  else *ret = pv_copy(&g->key);
}
static void m_gen_next(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)args, (void)nargs, (void)called;
  PGen *g = self->native;
  gen_ensure(g);
  gen_resume(g);
  set_null(ret);
}
static void m_gen_valid(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)args, (void)nargs, (void)called;
  PGen *g = self->native;
  gen_ensure(g);
  set_bool(ret, g->state != GEN_DONE);
}
static void m_gen_rewind(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)args, (void)nargs, (void)called;
  PGen *g = self->native;
  gen_ensure(g);
  if (g->past_first) phprt_fatal("Exception", "Cannot rewind a generator that was already run");
  set_null(ret);
}
static void m_gen_send(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)called;
  PGen *g = self->native;
  gen_ensure(g);
  if (g->state != GEN_DONE) {
    g->sent = nargs > 0 ? pv_copy(&args[0]) : phprt_null_value;
    gen_resume(g);
  }
  if (g->state == GEN_DONE) set_null(ret);
  else *ret = pv_copy(&g->value);
}
static void m_gen_throw(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)called;
  PGen *g = self->native;
  if (nargs < 1) phprt_fatal("ArgumentCountError", "Generator::throw() expects exactly 1 argument, 0 given");
  gen_ensure(g);
  if (g->state == GEN_DONE) phprt_throw(&args[0]);
  g->throw_in = pv_copy(&args[0]);
  g->throw_pending = 1;
  gen_resume(g);
  if (g->state == GEN_DONE) set_null(ret);
  else *ret = pv_copy(&g->value);
}
static void m_gen_getreturn(PV *ret, PV *args, int nargs, PObj *self, PClass *called) {
  (void)args, (void)nargs, (void)called;
  PGen *g = self->native;
  if (g->state != GEN_DONE || g->threw)
    phprt_fatal("Exception", "Cannot get return value of a generator that hasn't returned");
  *ret = pv_copy(&g->retval);
}

static void init_generator_class(void) {
  PClass *c = builtin_class("Generator", NULL, PHPCLASS_FINAL);
  c->native = 1;
  phprt_class_iface(c, "Iterator");
  phprt_class_method(c, "current", m_gen_current, PHPM_PUBLIC, 0, NULL);
  phprt_class_method(c, "key", m_gen_key, PHPM_PUBLIC, 0, NULL);
  phprt_class_method(c, "next", m_gen_next, PHPM_PUBLIC, 0, NULL);
  phprt_class_method(c, "valid", m_gen_valid, PHPM_PUBLIC, 0, NULL);
  phprt_class_method(c, "rewind", m_gen_rewind, PHPM_PUBLIC, 0, NULL);
  phprt_class_method(c, "send", m_gen_send, PHPM_PUBLIC, 0, NULL);
  phprt_class_method(c, "throw", m_gen_throw, PHPM_PUBLIC, 0, NULL);
  phprt_class_method(c, "getReturn", m_gen_getreturn, PHPM_PUBLIC, 0, NULL);
  phprt_class_end(c);
  generator_class = c;
}
