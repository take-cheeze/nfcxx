/* Fiber contexts run on their own native stacks, with independent PHP execution state. */
typedef struct {
  jmp_buf *handlers;
  int nhandlers, caphandlers;
  int *handler_silence, *handler_guards;
  MagicGuard *guards;
  int nguards, capguards;
  PV exception;
  PArr *symtab;
  PGen *generator;
  PV *starting_args;
  PClass *scope;
  const char *file;
  int line, caller_line, strict, silence, keep_ref;
} FiberVM;

typedef struct PFiber PFiber;
typedef struct {
  ucontext_t ctx;
  FiberVM vm;
  PFiber *fiber;
} FiberCaller;

enum { FIBER_NEW, FIBER_RUNNING, FIBER_SUSPENDED, FIBER_DONE };

struct PFiber {
  PObj *owner;
  PCall callback;
  ucontext_t ctx;
  FiberVM vm;
  FiberCaller *caller;
  void *stack;
  size_t stack_size;
  int state;
  int threw, throwing;
  PV args, input, output, result, exception;
};

static PFiber *active_fiber;

static FiberVM fiber_vm_save(void) {
  return (FiberVM){
    .handlers = handlers, .nhandlers = nhandlers, .caphandlers = caphandlers,
    .handler_silence = handler_silence, .handler_guards = handler_guards,
    .guards = mguards, .nguards = nmguards, .capguards = capmguards,
    .exception = cur_exc, .symtab = cur_symtab, .generator = cur_gen,
    .starting_args = gen_starting_args, .scope = phprt_scope, .file = phprt_file,
    .line = phprt_line, .caller_line = phprt_caller_line, .strict = phprt_strict,
    .silence = phprt_silence, .keep_ref = phprt_keep_ref
  };
}

static void fiber_vm_restore(FiberVM vm) {
  handlers = vm.handlers;
  nhandlers = vm.nhandlers;
  caphandlers = vm.caphandlers;
  handler_silence = vm.handler_silence;
  handler_guards = vm.handler_guards;
  mguards = vm.guards;
  nmguards = vm.nguards;
  capmguards = vm.capguards;
  cur_exc = vm.exception;
  cur_symtab = vm.symtab;
  cur_gen = vm.generator;
  gen_starting_args = vm.starting_args;
  phprt_scope = vm.scope;
  phprt_file = vm.file;
  phprt_line = vm.line;
  phprt_caller_line = vm.caller_line;
  phprt_strict = vm.strict;
  phprt_silence = vm.silence;
  phprt_keep_ref = vm.keep_ref;
}

static void fiber_main(void) {
  PFiber *f = active_fiber;
  if (setjmp(*(jmp_buf *)phprt_try_push()) == 0) {
    phprt_call_spread(&f->callback, &f->result, &f->args);
    phprt_try_pop();
  } else {
    phprt_exc_take(&f->exception);
    f->threw = 1;
  }
  set_null(&f->args);
  set_null(&f->output);
  f->state = FIBER_DONE;
  f->vm = fiber_vm_save();
  FiberCaller *caller = f->caller;
  fiber_vm_restore(caller->vm);
  active_fiber = caller->fiber;
  setcontext(&caller->ctx);
  abort();
}

static void fiber_start_context(PFiber *f) {
  long page = sysconf(_SC_PAGESIZE);
  if (page <= 0 || getcontext(&f->ctx) == -1)
    phprt_fatal("FiberError", "Cannot initialize fiber context");
  size_t guard = (size_t) page;
  f->stack_size = GEN_STACK + 2 * guard;
  f->stack = mmap(NULL, f->stack_size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (f->stack == MAP_FAILED) {
    f->stack = NULL;
    phprt_fatal("FiberError", "Cannot allocate fiber stack");
  }
  char *usable = (char *) f->stack + guard;
  if (mprotect(usable, GEN_STACK, PROT_READ | PROT_WRITE) == -1) {
    munmap(f->stack, f->stack_size);
    f->stack = NULL;
    phprt_fatal("FiberError", "Cannot protect fiber stack");
  }
  f->ctx.uc_stack.ss_sp = usable;
  f->ctx.uc_stack.ss_size = GEN_STACK;
  f->ctx.uc_link = NULL;
  makecontext(&f->ctx, fiber_main, 0);
  f->vm = (FiberVM){.file = phprt_file, .line = phprt_line, .caller_line = phprt_caller_line};
}

static void fiber_resume(PFiber *f, PV *out) {
  FiberCaller caller = {.vm = fiber_vm_save(), .fiber = active_fiber};
  f->caller = &caller;
  f->state = FIBER_RUNNING;
  active_fiber = f;
  fiber_vm_restore(f->vm);
  if (swapcontext(&caller.ctx, &f->ctx) == -1) abort();
  f->caller = NULL;
  if (f->state == FIBER_DONE) {
    munmap(f->stack, f->stack_size);
    f->stack = NULL;
    free(f->vm.handlers);
    free(f->vm.handler_silence);
    free(f->vm.handler_guards);
    free(f->vm.guards);
    f->vm = (FiberVM){0};
    if (f->threw) {
      PV e = f->exception;
      set_null(&f->exception);
      phprt_throw(&e);
    }
  }
  *out = f->output;
  set_null(&f->output);
}

static void fiber_suspend(PFiber *f, const PV *value, PV *out) {
  f->output = pv_copy(value);
  f->state = FIBER_SUSPENDED;
  f->vm = fiber_vm_save();
  FiberCaller *caller = f->caller;
  fiber_vm_restore(caller->vm);
  active_fiber = caller->fiber;
  if (swapcontext(&f->ctx, &caller->ctx) == -1) abort();
  PV input = f->input;
  set_null(&f->input);
  int throwing = f->throwing;
  f->throwing = 0;
  if (throwing) phprt_throw(&input);
  *out = input;
}

void phprt_fiber_builtin(PV *r, PV *args, int nargs) {
  PStr *op = to_str(deref(&args[0]));
  if (!strcmp(op->s, "current")) {
    if (active_fiber) set_pobj(r, active_fiber->owner);
    else set_null(r);
    return;
  }
  if (nargs < 2) phprt_fatal("ArgumentCountError", "__phprt_fiber(): missing argument");
  const PV *arg = deref(&args[1]);
  if (!strcmp(op->s, "suspend")) {
    if (!active_fiber) phprt_fatal("FiberError", "Cannot suspend outside of a fiber");
    fiber_suspend(active_fiber, arg, r);
    return;
  }
  if (arg->tag != PHP_OBJECT || obj(arg)->cls != lookup_class("Fiber", 5))
    phprt_fatal("TypeError", "__phprt_fiber(): expected a Fiber");
  PObj *owner = obj(arg);
  PFiber *f = owner->native;
  if (!strcmp(op->s, "init")) {
    if (f) phprt_fatal("FiberError", "Cannot call constructor twice");
    if (nargs < 3) phprt_fatal("ArgumentCountError", "__phprt_fiber(): missing callback");
    PCall callback;
    phprt_resolve_callable(&callback, &args[2]);
    f = xalloc(sizeof *f);
    memset(f, 0, sizeof *f);
    f->owner = owner;
    f->callback = callback;
    if (callback.name) f->callback.name = cstr(callback.name)->s;
    owner->native = f;
    set_null(r);
    return;
  }
  int state = f ? f->state : FIBER_NEW;
  if (!strcmp(op->s, "state")) { set_long(r, state); return; }
  if (!strcmp(op->s, "return")) {
    if (state == FIBER_NEW)
      phprt_fatal("FiberError", "Cannot get fiber return value: The fiber has not been started");
    if (state != FIBER_DONE)
      phprt_fatal("FiberError", "Cannot get fiber return value: The fiber has not returned");
    if (f->threw) phprt_fatal("FiberError", "Cannot get fiber return value: The fiber threw an exception");
    *r = pv_copy(&f->result);
    return;
  }
  if (nargs < 3) phprt_fatal("ArgumentCountError", "__phprt_fiber(): missing argument");
  const PV *value = deref(&args[2]);
  if (!strcmp(op->s, "start")) {
    if (state != FIBER_NEW) phprt_fatal("FiberError", "Cannot start a fiber that has already been started");
    if (!f) phprt_fatal("FiberError", "Cannot start a fiber without a callback");
    if (value->tag != PHP_ARRAY) phprt_fatal("TypeError", "__phprt_fiber(): expected an array of arguments");
    f->args = pv_copy(value);
    fiber_start_context(f);
  } else {
    int throwing = !strcmp(op->s, "throw");
    if (!throwing && strcmp(op->s, "resume")) phprt_fatal("Error", "__phprt_fiber(): unknown operation");
    if (state != FIBER_SUSPENDED) phprt_fatal("FiberError", "Cannot resume a fiber that is not suspended");
    f->input = pv_copy(value);
    f->throwing = throwing;
  }
  fiber_resume(f, r);
}
