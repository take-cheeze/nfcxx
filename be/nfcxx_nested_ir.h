/* nfcxx Path B: GCC's nested functions in C, the back end's part (docs/notes/pathb-nested.md). Included by nfcxx_ir.c;
   be/nfcxx_nested.h has the front end's.

   A nested function that uses variables of the functions around it takes one more parameter, before its own: the address of
   its environment, an array of pointers in the frame of the function around it. An element is the address of a variable, or
   the environment of another nested function that it calls. The array is filled where the function around it is entered. With
   OpenMP it is filled at the entry of the block the function stands in: in a construct, that block's variables are the
   thread's own, and outside one the function sees the variables from before any `private`, as GCC's does.

   The address of such a function is that of a trampoline, a few instructions in front of the array that load the environment
   into the static chain register and jump to the function's second entry, NAME.entry (__nfcxx_trampoline, be/nfcxx_ldrt.c). A
   nested function that uses nothing of the functions around it is an ordinary static function.

   A nested function is lowered before the one around it, which then knows what to put in the array. */

#define IR_NEST_TRAMP 48             /* the bytes kept for a trampoline, on any target; the array follows */

static nfcxx_nested *ir_nest_cur;    /* the nested function being lowered */
static char *ir_nest_env;            /* and its environment parameter */

/* ---- what each one uses ---- */

static int ir_nest_in_scopes(a_scope_ptr s, a_variable_ptr var)
{
  a_variable_ptr v;
  a_scope_ptr c;
  for (v = s->variables; v != NULL; v = v->next) if (v == var) return 1;
  for (v = s->nonstatic_variables; v != NULL; v = v->next) if (v == var) return 1;
  if (s->kind == sck_function) for (v = s->variant.routine.parameters; v != NULL; v = v->next) if (v == var) return 1;
  for (c = s->scopes; c != NULL; c = c->next) if (c->kind != sck_function && ir_nest_in_scopes(c, var)) return 1;
  return 0;
}

/* Is var a variable of a function around n? */
static int ir_nest_outer(nfcxx_nested *n, a_variable_ptr var)
{
  for (; n != NULL; n = nfcxx_nested_find(n->around)) {
    a_scope_ptr s = scope_for_routine(n->around);
    if (s != NULL && ir_nest_in_scopes(s, var)) return 1;
  }
  return 0;
}

/* Is r one of the functions around n? */
static int ir_nest_within(nfcxx_nested *n, a_routine_ptr r)
{
  for (; n != NULL; n = nfcxx_nested_find(n->around)) if (n->around == r) return 1;
  return 0;
}

static nfcxx_nested *ir_nest_walked; /* the function whose body is walked; NULL when it is not a nested one */
static int ir_nest_changed;

static void ir_nest_need(nfcxx_nested *n)
{
  if (n->needs) return;
  n->needs = 1;
  ir_nest_changed = 1;
}

/* The nested function n uses what the function r has: so does each function between them. */
static void ir_nest_uses(nfcxx_nested *n, a_routine_ptr r)
{
  for (; n != NULL && ir_nest_within(n, r); n = nfcxx_nested_find(n->around)) {
    ir_nest_need(n);
    if (n->around == r) break;
  }
}

static void ir_nest_uses_var(nfcxx_nested *n, a_variable_ptr var)
{
  nfcxx_nested *k;
  int i;
  if (n == NULL || var_has_static_or_thread_storage_duration(var)) return;
  if (ir_nest_in_scopes(scope_for_routine(n->rout), var)) return;
  for (k = n; k != NULL; k = nfcxx_nested_find(k->around)) {
    if (ir_nest_in_scopes(scope_for_routine(k->around), var)) {
      for (i = 0; i < n->nuses && n->uses[i] != var; i++) ;
      if (i == n->nuses) {
        n->uses = (a_variable_ptr *)realloc(n->uses, (size_t)(n->nuses + 1) * sizeof *n->uses);
        if (n->uses == NULL) abort();
        n->uses[n->nuses++] = var;
      }
      ir_nest_uses(n, k->around);
      return;
    }
  }
}

static void ir_nest_expr(an_expr_node_ptr e, an_expr_or_stmt_traversal_block_ptr tb)
{
  (void)tb;
  if (e->kind == enk_variable) ir_nest_uses_var(ir_nest_walked, e->variant.variable.ptr);
  /* the size of such a type is read from variables that no expression names */
  if (ir_nest_walked != NULL && e->type != NULL && is_variably_modified_type(e->type)) ir_nest_uses(ir_nest_walked, ir_nest_walked->around);
  if (e->kind == enk_routine) {
    nfcxx_nested *to = nfcxx_nested_find(e->variant.routine.ptr);
    if (to != NULL && to->needs) ir_nest_uses(ir_nest_walked, to->around);
  }
}

static void ir_nest_constant(a_constant_ptr c, an_expr_or_stmt_traversal_block_ptr tb)
{
  (void)tb;
  if (c->kind == ck_address && c->variant.address.kind == abk_routine) {
    nfcxx_nested *to = nfcxx_nested_find(c->variant.address.variant.routine);
    if (to != NULL && to->needs) ir_nest_uses(ir_nest_walked, to->around);
  }
}

static void ir_nest_statement(a_statement_ptr s, an_expr_or_stmt_traversal_block_ptr tb)
{
  (void)tb;
  if (s->has_associated_pragma || (s->kind == stmk_block && s->variant.block.extra_info != NULL &&
      s->variant.block.extra_info->assoc_scope != NULL && s->variant.block.extra_info->assoc_scope->pragmas != NULL))
    ir_nest_walked->directives = 1;
}

/* A directive's clauses name variables that no expression has. */
static void ir_nest_named(nfcxx_nested *n)
{
  nfcxx_nested *k;
  a_scope_ptr s;
  a_variable_ptr v;
  for (k = n; k != NULL; k = nfcxx_nested_find(k->around)) {
    for (s = k->scope; s != NULL; s = s->parent) {
      for (v = s->nonstatic_variables; v != NULL; v = v->next)
        if (v->source_corresp.name != NULL && nfcxx_omp_names(v->source_corresp.name, strlen(v->source_corresp.name))) ir_nest_uses_var(n, v);
      if (s->kind != sck_function) continue;
      for (v = s->variant.routine.parameters; v != NULL; v = v->next)
        if (v->source_corresp.name != NULL && nfcxx_omp_names(v->source_corresp.name, strlen(v->source_corresp.name))) ir_nest_uses_var(n, v);
      break;
    }
  }
}

/* Before anything is lowered: names of their own for the nested functions (bar.0, as GCC's), and which ones need an environment. */
static void ir_nest_module(void)
{
  nfcxx_nested *n, *rev = NULL, *next;
  int id = 0;
  for (n = *nfcxx_nested_list(); n != NULL; n = next) { next = n->next; n->next = rev; rev = n; }
  *nfcxx_nested_list() = rev;        /* in the order of the source */
  for (n = rev; n != NULL; n = n->next) {
    const char *was = ir_name_or(n->rout->source_corresp.name, "nested");
    n->rout->source_corresp.name = ir_fmt("%s.%d", was, id++);
  }
  do {
    ir_nest_changed = 0;
    for (n = rev; n != NULL; n = n->next) {
      an_expr_or_stmt_traversal_block tb;
      a_scope_ptr s = scope_for_routine(n->rout);
      if (s == NULL || s->assoc_block == NULL) continue;
      clear_expr_or_stmt_traversal_block(&tb);
      tb.process_expr = ir_nest_expr;
      tb.process_constant = ir_nest_constant;
      tb.process_statement = ir_nest_statement;
      tb.process_non_dynamic_constants = TRUE;
      ir_nest_walked = n;
      n->directives = ir_omp && s->pragmas != NULL;
      traverse_statement(s->assoc_block, &tb);
      if (ir_omp && n->directives) ir_nest_named(n);
    }
  } while (ir_nest_changed);
}

/* ---- the environment ---- */

/* The element of the current function's environment for key: its value, a pointer of type pt. */
static char *ir_nest_part_value(const void *key, a_variable_ptr var, char *pt)
{
  nfcxx_nested *n = ir_nest_cur;
  int i;
  for (i = 0; i < n->nparts && n->parts[i].key != key; i++) ;
  if (i == n->nparts) {
    n->parts = (struct ir_nest_part *)realloc(n->parts, (size_t)(n->nparts + 1) * sizeof *n->parts);
    if (n->parts == NULL) abort();
    n->parts[i].key = key;
    n->parts[i].var = var;
    n->nparts++;
  }
  return ir_let(pt, ir_fmt("(load %s %s)", pt, ir_let(ir_fmt("(ptr %s)", pt), ir_fmt("(offset %s %d)", ir_nest_env, IR_NEST_TRAMP + 8 * i))));
}

/* Is var a variable of a function around the one being lowered? */
static int ir_nest_is_outer(a_variable_ptr var)
{
  return ir_nest_cur != NULL && !var_has_static_or_thread_storage_duration(var) &&
         !ir_nest_in_scopes(ir_cur_scope, var) && ir_nest_outer(ir_nest_cur, var);
}

static ir_val ir_nest_var(a_variable_ptr var, a_type_ptr t, int vol)
{
  char *pt = ir_ptext(t);
  if (ir_nest_env == NULL) return ir_gap(t, "a variable of an enclosing function", 2, (int)enk_variable);
  return ir_mk_addr(ir_nest_part_value(var, var, pt), t, vol);
}

/* The environment of the nested function n, seen from the function being lowered; NULL when there is none here. */
static char *ir_nest_env_of(nfcxx_nested *n)
{
  if (n == ir_nest_cur) return ir_nest_env;
  if (n->around == ir_cur_rout) return n->slot != NULL ? ir_let("(ptr void)", ir_fmt("(bitcast (ptr void) %s)", n->slot)) : NULL;
  if (ir_nest_cur == NULL || ir_nest_env == NULL || !ir_nest_within(ir_nest_cur, n->around)) return NULL;
  return ir_nest_part_value(n, NULL, ir_dup("(ptr void)"));
}

/* The nested function r of the environment kind, or NULL: an ordinary function. */
static nfcxx_nested *ir_nest_of(a_routine_ptr r)
{
  nfcxx_nested *n = *nfcxx_nested_list() != NULL ? nfcxx_nested_find(r) : NULL;
  return n != NULL && n->needs ? n : NULL;
}

/* The address of r as a value of type t: a trampoline when it has an environment (*out set, 1), else 0. */
static int ir_nest_address(a_routine_ptr r, a_type_ptr t, ir_val *out)
{
  nfcxx_nested *n = ir_nest_of(r);
  char *env, *pt = (char *)ir_valtext(t);
  a_type_ptr ft;
  if (n == NULL) return 0;
  ft = skip_typerefs(r->type);
#if defined(__APPLE__)
  *out = ir_gap(t, "the address of a nested function that uses variables of the function around it (no executable stack)", 2, (int)enk_routine);
  return 1;
#endif
  if (ir_win64() || ir_x87_ret_rout(r) || ir_a64_needs(ft) ||
      (ft->variant.routine.extra_info != NULL && ft->variant.routine.extra_info->has_ellipsis)) {
    *out = ir_gap(t, "the address of a nested function that uses variables of the function around it (its target or its type)", 2, (int)enk_routine);
    return 1;
  }
  env = ir_nest_env_of(n);
  if (env == NULL) { *out = ir_gap(t, "the environment of a nested function", 2, (int)enk_routine); return 1; }
  n->entry = 1;
  env = ir_let("(ptr void)", ir_fmt("(call (ptr void) &\"__nfcxx_trampoline\" %s &\"%s.entry\")", env, ir_rout_name(r)));
  *out = ir_mk_value(ir_let(pt, ir_fmt("(bitcast %s %s)", pt, env)), t);
  return 1;
}

/* Fill the environments of the nested functions of the function being lowered: of all, or of those that stand in scope. */
static void ir_nest_fill(a_scope_ptr scope, int d)
{
  nfcxx_nested *n;
  int i;
  if (*nfcxx_nested_list() == NULL) return;
  for (n = *nfcxx_nested_list(); n != NULL; n = n->next) {
    if (n->around != ir_cur_rout || !n->needs || !n->lowered || (scope != NULL && n->scope != scope)) continue;
    ir_depth = d;
    n->slot = ir_tab_get(&ir_slots, n, ir_fmt("%s.env", n->rout->source_corresp.name), "$");
    ir_buf_begin(&ir_slot_buf);
    fprintf(nf_out, "\n  (slot %s (array %d (ptr void)) %d 16)", n->slot + 1, IR_NEST_TRAMP / 8 + n->nparts, IR_NEST_TRAMP + 8 * n->nparts);
    ir_buf_end(&ir_slot_buf);
  }
  for (n = *nfcxx_nested_list(); n != NULL; n = n->next) {   /* after the slots: one can have the environment of another */
    char *base;
    if (n->around != ir_cur_rout || !n->needs || !n->lowered || (scope != NULL && n->scope != scope)) continue;
    base = ir_let("(ptr (ptr void))", ir_fmt("(bitcast (ptr (ptr void)) %s)", n->slot));
    for (i = 0; i < n->nparts; i++) {
      char *v;
      if (n->parts[i].var != NULL) v = ir_let("(ptr void)", ir_fmt("(bitcast (ptr void) %s)", ir_var_addr(n->parts[i].var, n->parts[i].var->type, 0).s));
      else v = ir_nest_env_of((nfcxx_nested *)n->parts[i].key);
      if (v == NULL) { ir_emit("(unsupported nested-function \"the environment of a nested function is not made here\")"); continue; }
      ir_emit(ir_fmt("(store (ptr void) %s %s)", ir_let("(ptr (ptr void))", ir_fmt("(index %s (const int %d) 8)", base, IR_NEST_TRAMP / 8 + i)), v));
    }
  }
}

/* With OpenMP, the block s is entered: the nested functions that stand in it. A jump into the block would pass the code by. */
static void ir_nest_into(a_statement_ptr s, an_expr_or_stmt_traversal_block_ptr tb)
{
  if (s->kind == stmk_label) tb->result = TRUE;
}
static void ir_nest_block(a_statement_ptr s, int d)
{
  nfcxx_nested *n;
  a_scope_ptr scope = s->variant.block.extra_info != NULL ? s->variant.block.extra_info->assoc_scope : NULL;
  a_statement_ptr t;
  if (!ir_omp || scope == NULL || scope == ir_cur_scope) return;
  for (n = *nfcxx_nested_list(); n != NULL && (n->scope != scope || !n->needs || !n->lowered); n = n->next) ;
  if (n == NULL) return;
  {
    an_expr_or_stmt_traversal_block tb;
    clear_expr_or_stmt_traversal_block(&tb);
    tb.process_statement = ir_nest_into;
    traverse_statement(s, &tb);
    for (t = s->variant.block.statements; t != NULL; t = t->next) if (t->kind == stmk_switch_case) tb.result = TRUE;
    if (tb.result) { ir_line(d, "(unsupported nested-function \"in a block with a label or a case of its own, with OpenMP\")"); return; }
  }
  ir_nest_fill(scope, d);
}

/* The blocks around a nested function, for the names in a directive's clauses; and the variables there that it uses have their
   address in a register from its start on, as a parameter in memory has: a construct replaces that where it makes a copy. */
static void ir_nest_omp_scopes(nfcxx_nested *n)
{
  a_scope_ptr chain[64], s;
  nfcxx_nested *k;
  int c = 0;
  if (!ir_omp) return;
  for (k = n; k != NULL; k = nfcxx_nested_find(k->around)) {
    for (s = k->scope; s != NULL && c < 64; s = s->parent) {
      chain[c++] = s;
      if (s->kind == sck_function) break;
    }
  }
  while (c > 0) (void)ir_omp_enter(chain[--c]);
  ir_depth = 1;
  for (c = 0; n->directives && ir_nest_env != NULL && c < n->nuses; c++)
    ir_tab_put(&ir_slots, n->uses[c], ir_nest_var(n->uses[c], n->uses[c]->type, 0).s);
}

/* The function n is lowered: the text of its second entry, which a trampoline jumps to, is kept until it is known to be needed. The
   environment arrives in the static chain register, and the rest as in any call. params and args: of n, the
   environment %e among them. */
static void ir_nest_entry_text(nfcxx_nested *n, const char *params, const char *args, const char *rty)
{
  const char *name = ir_rout_name(n->rout);
  n->text = strcmp(rty, "void") == 0
    ? ir_fmt("\n(function \"%s.entry\"\n  (ret void)\n  (params%s)\n  (static)\n"
             "  (eval (call void &\"%s\"%s))\n  (return))\n", name, params, name, args)
    : ir_fmt("\n(function \"%s.entry\"\n  (ret %s)\n  (params%s)\n  (static)\n"
             "  (let %%r %s (call %s &\"%s\"%s))\n  (return %%r))\n", name, rty, params, rty, rty, name, args);
}

static void ir_nest_entries(void)
{
  nfcxx_nested *n;
  for (n = *nfcxx_nested_list(); n != NULL; n = n->next) {
    if (!n->entry || n->text == NULL) continue;
    ir_buf_begin(&ir_out_funcs);
    fputs(n->text, nf_out);
    ir_buf_end(&ir_out_funcs);
  }
}

/* The environments that a construct finds made (ir_omp_outer): all threads and tasks use the one there is. */
static void ir_nest_omp_outer(void)
{
  nfcxx_nested *n;
  ir_omp_scope *r;
  for (n = *nfcxx_nested_list(); n != NULL; n = n->next) {
    if (n->around != ir_cur_rout || n->slot == NULL) continue;
    for (r = ir_omp_scopes; r != NULL && r->scope != n->scope; r = r->prev) ;
    if (r != NULL) fprintf(nf_out, "\n%*s(v %s shared (array %d (ptr void)) %d 16 \"env\")", 2 * ir_depth + 2, "", n->slot, IR_NEST_TRAMP / 8 + n->nparts,
                           IR_NEST_TRAMP + 8 * n->nparts);
  }
}
