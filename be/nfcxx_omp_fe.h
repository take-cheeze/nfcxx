/* nfcxx Path B: `#pragma omp` lines in the front end (scripts/setup-pathb.sh includes this in its copies of EDG's preproc.c,
   pragma.c and statements.c). With NFCXX_IR_OPENMP=1 in the environment (scripts/pathb-dump.rb --openmp) such a line is kept
   in the IL as an unrecognized pragma, its text macro-expanded, bound to the statement that follows it; be/nfcxx_omp.h lowers
   it. Without the variable every unknown pragma is ignored, as before. */
#ifndef NFCXX_OMP_FE_H
#define NFCXX_OMP_FE_H
#include <stdlib.h>
#include <string.h>

inline int nfcxx_openmp_on(void)
{
  static int on = -1;
  if (on < 0) { const char *v = getenv("NFCXX_IR_OPENMP"); on = v != NULL && strcmp(v, "1") == 0; }
  return on;
}

/* Every `omp` line of the source, by its place: the text as written (file-scope directives are read from it), and whether
   the line got a statement. passed: the front end read past it without giving it one. That also happens when it looks
   ahead to tell a declaration from an expression, and the line is bound when the tokens are read again; only a line
   passed and never bound is lost, which be/nfcxx_omp.h reports. */
typedef struct nfcxx_omp_text {
  unsigned long seq, column;
  char *text;
  int passed, bound;
  struct nfcxx_omp_text *next;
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

/* Does an `omp` line have this word? */
inline int nfcxx_omp_names(const char *id, size_t len)
{
  nfcxx_omp_text *t;
  const char *p;
  for (t = *nfcxx_omp_list(); t != NULL; t = t->next)
    for (p = t->text; *p != '\0';) {
      size_t n = strspn(p, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_");
      if (n == len && strncmp(p, id, n) == 0) return 1;
      p += n != 0 ? n : 1;
    }
  return 0;
}
#endif

#ifdef NFCXX_OMP_STATEMENTS
BEGIN_EDG_NAMESPACE
/* Called where the pragmas before the current token have no statement of their own to bind to: before `}`, before an empty
   statement's `;`, before a declaration. A stand-alone directive (barrier, taskwait, ...) is allowed there: it is
   bound to an empty statement made for it. Other pragmas get the usual diagnostic. */
static void nfcxx_omp_bind_stand_alone(a_boolean diagnose)
{
  a_pending_pragma_list **list = &scope_stack[depth_scope_stack].curr_construct_pragmas;
  int omp = 0;
  if (nfcxx_openmp_on() && *list != NULL) {
    for (a_shared_pending_pragma &spp : **list) {
      if (spp->descr_ptr->kind == (a_pragma_kind)pk_unrecognized) omp = 1;
    }
  }
  if (omp && !scope_stack_top().in_disambiguation) {
    a_statement_ptr esp = add_statement_at_stmt_pos(stmk_empty, &pos_curr_token, /*compiler_generated=*/TRUE);
    process_curr_construct_pragmas((a_symbol_ptr)NULL, esp);
  } else if (diagnose) {
    cannot_bind_to_curr_construct();
  }
}
END_EDG_NAMESPACE
#endif
