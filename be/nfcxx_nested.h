/* nfcxx Path B: GCC's nested functions in C, the front end's part (scripts/setup-pathb.sh puts the hooks in its copies of EDG's
   decls.c, func_def.c, symbol_ref.c, scope_stk.c and il.c). EDG refuses a function body in a block, and a use of a variable of the function around it.
   Here such a body is scanned where it stands, as a lambda's is, and the routine is a static one without linkage: it hides
   and never meets a routine of the same name outside. be/nfcxx_nested_ir.h passes it the addresses of the variables it uses.
   A nested routine is noted with the function around it.
   The size of a variable-length array of the function around it stays out of reach (EDG's error for any such variable): it is found
   when that function is lowered, which is after the nested one. */
#ifndef NFCXX_NESTED_H
#define NFCXX_NESTED_H
#include <stdlib.h>
BEGIN_EDG_NAMESPACE

struct ir_nest_part {
  const void *key;                   /* a variable, or the nfcxx_nested of a routine: its environment */
  a_variable_ptr var;                /* NULL for an environment */
};

typedef struct nfcxx_nested {
  a_routine_ptr rout, around;
  a_scope_ptr scope;                 /* the block it stands in */
  struct nfcxx_nested *next;
  /* be/nfcxx_nested_ir.h */
  int needs, lowered, entry;         /* it has an environment; it is lowered; its address is taken */
  int directives;                    /* it has OpenMP directives */
  int nparts, nuses;
  struct ir_nest_part *parts;        /* what is in the environment */
  a_variable_ptr *uses;              /* the variables around it that it names */
  const char *slot;                  /* where it is, while the function around it is lowered */
  char *text;                        /* the function a trampoline jumps to */
} nfcxx_nested;

inline nfcxx_nested **nfcxx_nested_list(void)
{
  static nfcxx_nested *list;
  return &list;
}

inline nfcxx_nested *nfcxx_nested_find(a_routine_ptr rout)
{
  nfcxx_nested *n;
  for (n = *nfcxx_nested_list(); n != NULL; n = n->next) if (n->rout == rout) return n;
  return NULL;
}

/* A block of a C function: GCC's C takes a function there (C++ has lambdas instead). */
inline a_boolean nfcxx_nested_place(void)
{
  return C_mode() && gnu_mode && depth_innermost_function_scope != NO_SCOPE_DEPTH;
}

/* Is the function declaration at hand an `auto` one: of a nested function that is defined later in the block? */
inline a_boolean *nfcxx_nested_auto(void)
{
  static a_boolean is_auto;
  return &is_auto;
}

inline a_boolean nfcxx_nested_own(a_boolean is_definition)
{
  return nfcxx_nested_place() && (is_definition || *nfcxx_nested_auto());
}

/* What an `auto` declaration in this block declared. */
inline a_symbol_ptr nfcxx_nested_prior(a_symbol_header_ptr name)
{
  a_symbol_ptr s;
  for (s = name->symbol; s != NULL; s = s->next)
    if (s->kind == (a_symbol_kind)sk_routine && s->decl_scope == scope_stack[decl_scope_level].number) return s;
  return NULL;
}

inline void nfcxx_nested_note(a_routine_ptr rout)
{
  nfcxx_nested *n;
  if (!nfcxx_nested_place() || nfcxx_nested_find(rout) != NULL) return;
  n = (nfcxx_nested *)calloc(1, sizeof *n);
  if (n == NULL) abort();
  n->rout = rout;
  n->around = scope_stack[depth_innermost_function_scope].assoc_routine;
  n->scope = ensure_il_scope_exists(&scope_stack_top());
  n->next = *nfcxx_nested_list();
  *nfcxx_nested_list() = n;
}
END_EDG_NAMESPACE
#endif
